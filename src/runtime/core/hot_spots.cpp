#include "core/hot_spots.h"
#include "common/environment.h"
#include "common/log.h"
#include "core/capture.h"
#include "core/elf.h"
#include "core/hle.h"
#include "core/linker.h"
#include "core/profile.h"
#include "core/thread.h"
#include "core/thread_api.h"
#include "core/wait.h"
#include "platform/cpu_affinity.h"
#include "platform/profile.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <tuple>

namespace venture::hot_spots {
namespace {
constexpr auto relaxed = std::memory_order_relaxed;
// The session capture (core/capture.h) samples faster, more threads, with stacks.
unsigned capture_option(const char* name, unsigned fallback) {
  const auto* e = environment::getenv(name);
  return e && *e ? unsigned(std::strtoul(e, nullptr, 10)) : fallback;
}
const unsigned kHz = capture::enabled() ? std::clamp(capture_option("VENTURE_CAPTURE_HZ", 250), 10u, 1000u) : 100;
const std::size_t kTargets = capture::enabled() ? std::clamp(capture_option("VENTURE_CAPTURE_THREADS", 8), 1u, 32u) : 4;
const bool kStacks = capture::enabled() && capture_option("VENTURE_CAPTURE_STACKS", 1) != 0;
constexpr std::size_t kPending = 8192;  // translated samples awaiting their thread's lookup
constexpr std::size_t kShown = 64;      // places a thread's line lists
constexpr std::int64_t kResolveSpacingNs = 250'000'000;
constexpr std::size_t kRecent = 1024;   // a thread's last ten seconds of samples, with their times

const bool on = [] {
  if (profile::enabled) return false;  // VENTURE_PROFILE samples these threads itself
  const auto* e = environment::getenv("VENTURE_HOT_SPOTS");
  return !(e && std::string_view(e) == "0");
}();

// Where a sample landed. Guest code by its block's PC; the rest by name.
struct Spot {
  // pending: translated code its thread has not looked up yet (recent samples only)
  enum Kind : std::uint8_t { guest, hle, compile, host, unresolved, pending } kind;
  std::uint64_t value;  // guest PC, HLE id (| syscall detail << 32), host IP
  auto operator<=>(const Spot&) const = default;
};
struct Recent {
  std::int64_t ns = 0;
  Spot spot{Spot::unresolved, 0};
};
struct Thread {
  GuestThread* guest = nullptr;  // null once detached (under lifetime)
  const Cpu* cpu = nullptr;
  std::int32_t tid = 0;
  platform::ProfileThread native;
  std::mutex lifetime;  // held while sampling and by detach
  std::mutex mutex;     // pending and counts
  std::vector<std::uintptr_t> pending;
  std::vector<std::uint64_t> pending_slots;  // each pending sample's index in recent
  std::atomic<bool> has_pending{false};
  std::array<Recent, kRecent> recent{};
  std::uint64_t recent_next = 0;
  std::map<Spot, std::uint64_t> counts;
  std::uint64_t samples = 0, ticks = 0;  // counted, and looked at, this minute
  std::uint64_t cpu_last = 0, cpu_second = 0;  // sampler only
  // The scheduler's account (sampler only): the last cumulative reading, and
  // this minute's CPU time, run-queue delay and preemptions.
  platform::ProfileSched sched_last;
  bool sched_known = false;
  std::uint64_t minute_cpu_ns = 0, minute_runq_ns = 0, minute_involuntary = 0;
  std::int64_t resolved_ns = 0;               // owner only
  std::int64_t woke_ns = 0;                   // owner only
  // Running time by core kind (hybrid CPUs), between waking and the next wait.
  std::atomic<std::uint64_t> performance_ns{0}, efficiency_ns{0};
};
// Each logical CPU's kind on a hybrid CPU: 1 performance, 2 efficiency; empty
// when every core is the same kind or the OS does not say.
const std::vector<std::uint8_t> core_kinds = [] {
  std::vector<std::uint8_t> kinds;
  const auto cpus = platform::host_cpus();
  if (cpus.empty() || !std::ranges::all_of(cpus, &platform::HostCpu::efficiency_known)) return kinds;
  const auto [low, high] = std::ranges::minmax(cpus, {}, &platform::HostCpu::efficiency_class);
  if (low.efficiency_class == high.efficiency_class) return kinds;
  for (const auto& cpu : cpus) {
    if (cpu.index >= kinds.size()) kinds.resize(cpu.index + 1, 0);
    kinds[cpu.index] = cpu.efficiency_class == high.efficiency_class ? 1 : 2;
  }
  return kinds;
}();
std::mutex registry;
std::vector<std::shared_ptr<Thread>> threads;
thread_local Thread* mine = nullptr;
// Held by the sampler while it looks at threads. At exit it is taken for good,
// so the sampler is still before static objects (the JIT's among them) go.
std::mutex sampling;
std::atomic<bool> stopping{false};

std::string hex(std::uint64_t v) { return std::format("{:x}", v); }

// Guest PCs to library symbols (when the library has them) or library+offset.
struct Images {
  struct Symbol { GuestAddr begin, end; std::string name; };
  struct Image { GuestAddr begin, end, base; std::string name; std::vector<Symbol> symbols; };
  std::vector<Image> images;
  bool load() {
    images.clear();
    return Linker::get().try_for_each_image([&](const Library& library) {
      const auto* loaded = dynamic_cast<const elf::Image*>(&library);
      if (!loaded) return;
      Image entry{loaded->map_start, loaded->map_start + loaded->map_size, loaded->load_bias, loaded->soname(), {}};
      for (const auto& symbol : loaded->symbols()) {
        if (!symbol.shndx || !symbol.name || !symbol.size || ((symbol.info & 15) != 2 && (symbol.info & 15) != 10))
          continue;
        const auto begin = loaded->load_bias + symbol.value;
        entry.symbols.push_back({begin, begin + symbol.size, loaded->symbol_name(symbol)});
      }
      std::ranges::sort(entry.symbols, {}, &Symbol::begin);
      images.push_back(std::move(entry));
    });
  }
  std::string name(GuestAddr pc) const {
    for (const auto& image : images) {
      if (pc < image.begin || pc >= image.end) continue;
      auto it = std::ranges::upper_bound(image.symbols, pc, {}, &Symbol::begin);
      if (it != image.symbols.begin() && pc < std::prev(it)->end) return image.name + "!" + std::prev(it)->name;
      return image.name + "+" + hex(pc - image.base);
    }
    return "guest+" + hex(pc);
  }
};

std::string host_name(std::uintptr_t ip, const std::vector<platform::ProfileModule>& modules) {
  for (const auto& m : modules)
    if (ip >= m.begin && ip < m.end) {
      if (m.begin == platform::profile_image_base()) return "Venture";
      return m.name;
    }
  return "host";
}

// Names of places, loading what each kind needs the first time it is asked.
struct Namer {
  Images images;
  bool loaded = false;
  std::vector<platform::ProfileModule> modules;
  std::string operator()(const Spot& place) {
    switch (place.kind) {
      case Spot::guest:
        if (!loaded) {
          images.load();
          loaded = true;
        }
        return images.name(place.value);
      case Spot::hle: {
        const auto& f = hle::function(hle::FunctionId(std::uint32_t(place.value)));
        auto text = "hle:" + f.library + "!" + f.name;
        if (const auto detail = std::uint32_t(place.value >> 32)) text += " " + syscall_name(detail);
        return text;
      }
      case Spot::compile: return place.value ? "JIT idle work in a futex wait" : "JIT compile";
      case Spot::host:
        if (modules.empty()) modules = platform::profile_modules();
        return host_name(std::uintptr_t(place.value), modules);
      case Spot::unresolved: return "JIT code (unresolved)";
      case Spot::pending: return "JIT code (not looked up yet)";
    }
    return "?";
  }
};

void summarize(std::uint64_t ticks_per_thread) {
  std::vector<std::shared_ptr<Thread>> all;
  {
    std::lock_guard lock(registry);
    all = threads;
  }
  Namer namer;
  std::map<std::int32_t, std::string> names;
  if (std::vector<std::pair<std::int32_t, std::string>> list; threads::try_list(list)) names.insert(list.begin(), list.end());
  struct Line { std::string thread; std::uint64_t samples, ticks; std::map<Spot, std::uint64_t> counts; double efficiency = -1; std::string sched; };
  std::vector<Line> lines;
  for (const auto& t : all) {
    Line line;
    {
      std::lock_guard lock(t->mutex);
      if (!t->samples) { t->ticks = 0; continue; }
      line = {{}, t->samples, t->ticks, std::move(t->counts)};
      const auto p = t->performance_ns.exchange(0, relaxed), e = t->efficiency_ns.exchange(0, relaxed);
      if (p + e) line.efficiency = double(e) / double(p + e);
      // Runnable but waiting for a CPU, as a share of the time it wanted one.
      if (t->minute_cpu_ns + t->minute_runq_ns && t->minute_cpu_ns)
        line.sched = std::format("; waited for a CPU {:.1f}% of its runnable time ({:.0f} ms), preempted {}x",
                                 100.0 * double(t->minute_runq_ns) / double(t->minute_cpu_ns + t->minute_runq_ns),
                                 double(t->minute_runq_ns) / 1e6, t->minute_involuntary);
      t->minute_cpu_ns = t->minute_runq_ns = t->minute_involuntary = 0;
      t->counts.clear();
      t->samples = t->ticks = 0;
    }
    const auto name = names.find(t->tid);
    line.thread = name != names.end() && !name->second.empty() ? name->second : std::format("thread {}", t->tid);
    lines.push_back(std::move(line));
  }
  std::ranges::sort(lines, std::greater{}, &Line::samples);
  (void)ticks_per_thread;
  for (auto& line : lines) {
    std::map<std::string, std::uint64_t> merged;
    for (const auto& [place, n] : line.counts) merged[namer(place)] += n;
    std::vector<Place> places;
    for (auto& [text, n] : merged) places.push_back({text, n});
    log::info("hot", "{}{}", format(line.thread, line.samples, line.ticks, std::move(places), line.efficiency), line.sched);
  }
}

void run() {
  using clock = std::chrono::steady_clock;
  const auto period = std::chrono::nanoseconds(1'000'000'000 / kHz);
  auto next = clock::now(), choose = next, minute = next + std::chrono::seconds(60);
  std::vector<std::shared_ptr<Thread>> targets;
  for (;;) {
    next += period;
    std::this_thread::sleep_until(next);
    const auto now = clock::now();
    if (now - next > std::chrono::milliseconds(100)) next = now;  // fell behind: no burst
    if (now >= choose) {
      // The busiest guest threads of the last second.
      choose = now + std::chrono::seconds(1);
      std::vector<std::pair<std::uint64_t, std::shared_ptr<Thread>>> busy;
      {
        std::lock_guard lock(registry);
        std::erase_if(threads, [](const auto& t) { return !t->guest && t.use_count() == 1; });
        for (const auto& t : threads) {
          std::uint64_t ns = 0;
          if (!t->guest || !platform::profile_cpu_time(t->native, ns)) continue;
          const auto delta = ns >= t->cpu_second && t->cpu_second ? ns - t->cpu_second : 0;
          t->cpu_second = ns;
          platform::ProfileSched sched;
          const bool known = platform::profile_sched(t->native, sched);
          std::uint64_t runq = 0, voluntary = 0, involuntary = 0;
          if (known && t->sched_known) {
            runq = sched.runq_ns >= t->sched_last.runq_ns ? sched.runq_ns - t->sched_last.runq_ns : 0;
            voluntary = sched.voluntary >= t->sched_last.voluntary ? sched.voluntary - t->sched_last.voluntary : 0;
            involuntary = sched.involuntary >= t->sched_last.involuntary ? sched.involuntary - t->sched_last.involuntary : 0;
            {
              std::lock_guard counts(t->mutex);
              t->minute_cpu_ns += delta;
              t->minute_runq_ns += runq;
              t->minute_involuntary += involuntary;
            }
          }
          if (known) t->sched_last = sched;
          const bool account = known && t->sched_known;
          t->sched_known = known;
          if (delta || runq)
            capture::thread_cpu(t->tid, delta, account, runq, std::uint32_t(std::min<std::uint64_t>(voluntary, 0xffffffffu)),
                                std::uint32_t(std::min<std::uint64_t>(involuntary, 0xffffffffu)));
          if (delta > 10'000'000) busy.emplace_back(delta, t);  // 1% of a core or more
        }
      }
      std::ranges::sort(busy, std::greater{}, &decltype(busy)::value_type::first);
      targets.clear();
      for (std::size_t i = 0; i < busy.size() && i < kTargets; ++i) targets.push_back(busy[i].second);
    }
    std::unique_lock quiet(sampling);
    if (stopping.load(relaxed)) {
      quiet.release();  // left locked: the process is ending
      return;
    }
    for (const auto& t : targets) {
      std::lock_guard pin(t->lifetime);
      if (!t->guest) continue;
      platform::ProfileSample sample;
      sample.frames_only = kStacks;
      if (!platform::profile_sample(t->native, t->cpu, nullptr, sample)) continue;
      const auto host_call = t->guest->host_call.load(relaxed);
      const auto compiling = t->guest->jit_compiling.load(relaxed);
      const bool idle_working = t->guest->idle_working.load(relaxed);
      std::uint64_t call_value = host_call ? host_call - 1 : 0;
      if (host_call) {
        // libc's syscall(): which one (a sched_yield spin, a futex wake).
        const auto detail = t->guest->syscall_detail.load(relaxed);
        if (detail && hle::function(hle::FunctionId(host_call - 1)).name == "syscall")
          call_value |= std::uint64_t(detail) << 32;
      }
      // Running since the last look, or blocked in the kernel: count only running.
      const auto ran = t->cpu_last && sample.cpu_ns >= t->cpu_last ? sample.cpu_ns - t->cpu_last : 0;
      t->cpu_last = sample.cpu_ns;
      std::lock_guard lock(t->mutex);
      ++t->ticks;
      if (ran * 2 < std::uint64_t(period.count())) continue;
      ++t->samples;
      Spot spot{Spot::host, sample.ip};
      if (compiling) spot = {Spot::compile, idle_working ? 1u : 0u};
      else if (idle_working) spot = {Spot::compile, 1};
      else if (sample.translated) {
        if (t->pending.size() < kPending) {
          t->pending.push_back(sample.ip);
          t->pending_slots.push_back(t->recent_next);
          t->has_pending.store(true, std::memory_order_release);
          spot = {Spot::pending, 0};
        } else spot = {Spot::unresolved, 0};
      } else if (host_call) spot = {Spot::hle, call_value};
      if (spot.kind != Spot::pending) ++t->counts[spot];
      const auto at = monotonic_ns();
      t->recent[t->recent_next++ % kRecent] = {at, spot};
      if (capture::enabled()) {
        // The stack: the return address, then the frame records' (repeats dropped).
        std::array<std::uint64_t, 18> stack{};
        std::size_t depth = 0;
        if (sample.guest_lr) stack[depth++] = sample.guest_lr;
        for (unsigned i = 0; i < sample.frame_count && depth < stack.size(); ++i)
          if (!depth || stack[depth - 1] != sample.frame_returns[i]) stack[depth++] = sample.frame_returns[i];
        capture::sample(t->tid, at, std::uint8_t(spot.kind), spot.kind == Spot::pending ? sample.ip : spot.value,
                        std::span(stack.data(), depth), sample.processor);
      }
    }
    if (now >= minute) {
      minute += std::chrono::seconds(60);
      summarize(60 * kHz);
    }
  }
}

void stop_at_exit() {
  stopping.store(true, relaxed);
  sampling.lock();  // never unlocked
}

void start() {
  static std::once_flag once;
  std::call_once(once, [] {
    if (!platform::profile_supported()) return;
    // Registered now, after the objects the sampler reads were made, so it
    // runs before their destructors.
    std::atexit(stop_at_exit);
    std::thread(run).detach();
  });
}
}  // namespace

bool enabled() noexcept { return on; }

void attach(GuestThread& thread) {
  if (!on || !thread.has_cpu()) return;
  auto t = std::make_shared<Thread>();
  t->guest = &thread;
  t->cpu = &thread.cpu();
  t->tid = thread.tid();
  t->native = platform::profile_current_thread();
  mine = t.get();
  {
    std::lock_guard lock(registry);
    threads.push_back(std::move(t));
  }
  start();
}

void detach(GuestThread& thread) {
  if (!on) return;
  // Usually on the thread's own host thread; a GuestThread destroyed from
  // another one is found in the registry.
  std::vector<std::shared_ptr<Thread>> found;
  if (mine && mine->guest == &thread) {
    std::lock_guard pin(mine->lifetime);
    mine->guest = nullptr;
    mine->cpu = nullptr;
    mine = nullptr;
    return;
  }
  {
    std::lock_guard lock(registry);
    found = threads;
  }
  for (const auto& t : found) {
    std::lock_guard pin(t->lifetime);
    if (t->guest != &thread) continue;
    t->guest = nullptr;
    t->cpu = nullptr;
  }
}

void woke(GuestThread& thread) noexcept {
  if (auto* t = mine; t && t->guest == &thread && !core_kinds.empty()) t->woke_ns = monotonic_ns();
}

void resolve(GuestThread& thread) noexcept {
  auto* t = mine;
  if (!t || t->guest != &thread) return;
  if (t->woke_ns) {
    // Where it ran since it woke: the core it is on now, about to wait.
    const auto cpu = platform::current_cpu();
    if (cpu >= 0 && std::size_t(cpu) < core_kinds.size() && core_kinds[std::size_t(cpu)]) {
      const auto ran = std::uint64_t(std::max<std::int64_t>(0, monotonic_ns() - t->woke_ns));
      (core_kinds[std::size_t(cpu)] == 1 ? t->performance_ns : t->efficiency_ns).fetch_add(ran, relaxed);
    }
    t->woke_ns = 0;
  }
  if (!t->has_pending.load(std::memory_order_acquire)) return;
  const auto now = monotonic_ns();
  if (now - t->resolved_ns < kResolveSpacingNs) return;
  t->resolved_ns = now;
  try {
    std::vector<std::uintptr_t> ips;
    std::vector<std::uint64_t> slots;
    {
      std::lock_guard lock(t->mutex);
      ips.swap(t->pending);
      slots.swap(t->pending_slots);
      t->has_pending.store(false, relaxed);
    }
    std::vector<GuestAddr> pcs(ips.size());
    thread.cpu().resolve_code(ips.data(), pcs.data(), ips.size());
    std::lock_guard lock(t->mutex);
    for (std::size_t i = 0; i < pcs.size(); ++i) {
      const Spot spot = pcs[i] ? Spot{Spot::guest, pcs[i]} : Spot{Spot::unresolved, 0};
      capture::code(ips[i], pcs[i]);
      ++t->counts[spot];
      // The same sample in the recent ring, unless it has been overwritten since.
      if (i < slots.size() && t->recent_next - slots[i] <= kRecent) {
        auto& r = t->recent[slots[i] % kRecent];
        if (r.spot.kind == Spot::pending) r.spot = spot;
      }
    }
  } catch (...) {
  }
}

std::string syscall_name(std::uint32_t detail) {
  const auto number = (detail & 0xffff) - 1;
  const auto op = (detail >> 16) & 0xff;
  switch (number) {
    case 98: {
      static constexpr const char* ops[] = {"wait", "wake", "fd", "requeue", "cmp_requeue", "wake_op", "lock_pi",
                                            "unlock_pi", "trylock_pi", "wait_bitset", "wake_bitset"};
      return op && op - 1 < std::size(ops) ? std::format("futex {}", ops[op - 1]) : "futex";
    }
    case 124: return "sched_yield";
    case 101: return "nanosleep";
    case 115: return "clock_nanosleep";
    case 113: return "clock_gettime";
    case 63: return "read";
    case 64: return "write";
    case 56: return "openat";
    case 57: return "close";
    case 222: return "mmap";
    case 215: return "munmap";
    case 226: return "mprotect";
    case 233: return "madvise";
    case 29: return "ioctl";
    case 22: return "epoll_pwait";
    case 73: return "ppoll";
    case 178: return "gettid";
    case 172: return "getpid";
    case 129: return "kill";
    case 131: return "tgkill";
    case 167: return "prctl";
    case 278: return "getrandom";
    default: return std::format("#{}", number);
  }
}

namespace {
std::mutex shared_naming;
Namer shared_namer;
std::int64_t shared_named_ns = 0;
Namer& refreshed_namer() {
  if (const auto now = monotonic_ns(); now - shared_named_ns > 30'000'000'000) {
    shared_namer = {};
    shared_named_ns = now;
  }
  return shared_namer;
}
}  // namespace

std::string place_name(std::uint8_t kind, std::uint64_t value) {
  if (kind == Spot::host || kind > Spot::pending) return {};
  std::lock_guard lock(shared_naming);
  return refreshed_namer()({Spot::Kind(kind), value});
}

std::string guest_address_name(std::uint64_t address) {
  std::lock_guard lock(shared_naming);
  auto text = refreshed_namer()({Spot::guest, address});
  return text.starts_with("guest+") ? std::string() : text;
}

std::string during(std::int32_t tid, std::int64_t begin_ns, std::int64_t end_ns) {
  if (!on || end_ns <= begin_ns) return {};
  std::shared_ptr<Thread> found;
  {
    std::lock_guard lock(registry);
    for (const auto& t : threads)
      if (t->tid == tid && (!found || t->guest)) found = t;
  }
  if (!found) return {};
  std::map<Spot, std::uint64_t> counts;
  std::uint64_t total = 0;
  {
    std::lock_guard lock(found->mutex);
    const auto last = found->recent_next, first = last > kRecent ? last - kRecent : 0;
    for (auto i = first; i < last; ++i) {
      const auto& r = found->recent[i % kRecent];
      if (r.ns < begin_ns || r.ns > end_ns) continue;
      ++counts[r.spot];
      ++total;
    }
  }
  if (total < 3) return {};
  // One namer for all callers (core/frame_path's analyser), refreshed now and then
  // as libraries load.
  std::map<std::string, std::uint64_t> merged;
  {
    std::lock_guard lock(shared_naming);
    auto& namer = refreshed_namer();
    for (const auto& [spot, n] : counts) merged[namer(spot)] += n;
  }
  std::vector<std::pair<std::uint64_t, std::string>> ranked;
  for (auto& [name, n] : merged) ranked.emplace_back(n, name);
  std::ranges::sort(ranked, std::greater{});
  std::string out = std::format("{} samples:", total);
  for (std::size_t i = 0; i < ranked.size() && i < 4; ++i)
    out += std::format("{} {:.0f}% {}", i ? "," : "", 100.0 * double(ranked[i].first) / double(total), ranked[i].second);
  return out;
}

std::string format(const std::string& thread, std::uint64_t samples, std::uint64_t ticks, std::vector<Place> places,
                   double efficiency) {
  std::ranges::sort(places, [](const Place& a, const Place& b) { return std::tie(b.samples, a.name) < std::tie(a.samples, b.name); });
  std::string out = std::format("{} {} samples ({:.0f}% of {} looks running{}):", thread, samples,
                                ticks ? 100.0 * double(samples) / double(ticks) : 0.0, ticks,
                                efficiency >= 0 ? std::format(", {:.0f}% on efficiency cores", 100 * efficiency) : "");
  std::uint64_t shown = 0;
  for (std::size_t i = 0; i < places.size() && i < kShown; ++i) {
    out += std::format("{} {} {}", i ? "," : "", places[i].samples, places[i].name);
    shown += places[i].samples;
  }
  if (shown < samples) out += std::format(", {} elsewhere", samples - shown);
  return out;
}
}  // namespace venture::hot_spots
