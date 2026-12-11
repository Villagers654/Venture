#include "core/frame_path.h"

#include "core/gpu_frames.h"
#include "core/hot_spots.h"
#include "common/environment.h"
#include "common/log.h"
#include "core/stall_watch.h"
#include "core/thread_api.h"
#include "platform/profile.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <condition_variable>
#include <cstring>
#include <format>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>

namespace venture::frame_path {
namespace {
constexpr auto relaxed = std::memory_order_relaxed;
constexpr std::int64_t kMinWaitNs = 100'000;
constexpr std::size_t kRing = 1 << 15;  // a few seconds of waits in a busy game
constexpr std::size_t kDepth = 5;
constexpr std::size_t kPerMinute = 600;  // frames analysed at most, a minute
constexpr std::size_t kShown = 4;

const bool on = [] {
  const auto* e = environment::getenv("VENTURE_FRAME_PATH");
  return !(e && std::string_view(e) == "0");
}();

// A seqlock per entry: odd while written.
struct Entry {
  std::atomic<std::uint64_t> seq{0};
  std::atomic<std::int32_t> tid{0}, waker{0};
  std::atomic<std::uint32_t> os_tid{0};
  std::atomic<std::uint8_t> kind{0};
  std::atomic<std::uint64_t> object{0};
  std::atomic<std::int64_t> begin{0}, end{0};
};
std::array<Entry, kRing> ring;
std::atomic<std::uint64_t> head{0};

std::vector<Interval> read_ring(std::int64_t since_ns) {
  std::vector<Interval> out;
  const auto last = head.load(std::memory_order_acquire);
  const auto first = last > kRing ? last - kRing : 0;
  out.reserve(std::size_t(std::min<std::uint64_t>(last - first, 4096)));
  for (auto i = last; i-- > first;) {
    const auto& e = ring[i % kRing];
    const auto before = e.seq.load(std::memory_order_acquire);
    if (before != 2 * i + 2) continue;  // being written, or overwritten since
    Interval v;
    v.tid = e.tid.load(relaxed);
    v.os_tid = e.os_tid.load(relaxed);
    v.waker = e.waker.load(relaxed);
    v.kind = Kind(e.kind.load(relaxed));
    v.object = e.object.load(relaxed);
    v.begin_ns = e.begin.load(relaxed);
    v.end_ns = e.end.load(relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (e.seq.load(relaxed) != before) continue;
    if (v.end_ns < since_ns) {
      // Entries go in roughly in end order; a few later ones may still follow.
      if (v.end_ns < since_ns - 1'000'000'000) break;
      continue;
    }
    out.push_back(std::move(v));
  }
  return out;
}

struct Frame {
  std::int32_t tid;
  std::uint32_t os_tid;
  std::int64_t begin, end, period;
};
std::mutex mutex;
std::condition_variable wake;
std::vector<Frame> pending;
// Held by the analyser while it reads the stall watch and thread names. At
// exit it is taken for good, so nothing is read during static destruction.
std::mutex analysing;
std::atomic<bool> stopping{false};

const char* kind_text(Kind k) {
  switch (k) {
    case Kind::futex: return "futex";
    case Kind::timeout: return "timed wait";
    case Kind::sleep: return "sleep";
    case Kind::host: return "host call";
  }
  return "?";
}

std::string ms(std::int64_t ns) { return std::format("{:.1f} ms", ns / 1e6); }

struct Tally {
  std::uint64_t frames = 0;
  std::int64_t excess_ns = 0, total_ns = 0;
  std::string example;  // the costliest frame's path, with times
  std::int64_t example_ns = 0;
};

void run() {
  using clock = std::chrono::steady_clock;
  auto window = clock::now();
  std::unordered_map<std::string, Tally> tallies;
  std::uint64_t long_frames = 0, analysed = 0;
  std::int64_t long_excess = 0;
  for (;;) {
    std::vector<Frame> frames;
    {
      std::unique_lock lock(mutex);
      wake.wait_until(lock, window + std::chrono::seconds(60), [] { return !pending.empty(); });
      frames.swap(pending);
    }
    std::unique_lock quiet(analysing);
    if (stopping.load(relaxed)) {
      quiet.release();  // left locked: the process is ending
      return;
    }
    if (!frames.empty()) {
      // The waits ending a frame's last wait may be written a moment after it.
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      std::int64_t since = frames.front().begin;
      for (const auto& f : frames) since = std::min(since, f.begin);
      auto waits = read_ring(since);
      // The host calls the stall watch saw, by OS thread.
      for (auto source : {stall_watch::xr_calls(), stall_watch::vulkan_events()})
        for (const auto& e : source)
          if (e.ns >= kMinWaitNs && e.start_ns + e.ns >= since)
            waits.push_back({0, e.os_tid, Kind::host, e.name ? e.name : "?", e.object, e.start_ns, e.start_ns + e.ns, 0});
      Names names;
      if (std::vector<std::pair<std::int32_t, std::string>> list; threads::try_list(list))
        names.insert(list.begin(), list.end());
      for (const auto& f : frames) {
        ++long_frames;
        long_excess += std::max<std::int64_t>(0, f.end - f.begin - f.period);
        if (analysed >= kPerMinute) continue;
        ++analysed;
        const auto steps = path(waits, f.tid, f.os_tid, f.begin, f.end, names);
        auto& t = tallies[signature(steps)];
        ++t.frames;
        t.total_ns += f.end - f.begin;
        t.excess_ns += std::max<std::int64_t>(0, f.end - f.begin - f.period);
        if (f.end - f.begin > t.example_ns) {
          t.example_ns = f.end - f.begin;
          // Its GPU time: near the frame's length, the GPU held it up.
          const auto gpu = gpu_frames::gpu_ns_of(f.end);
          auto shown = steps;
          for (auto& s : shown)
            if (s.what == "ran" && s.tid) s.detail = hot_spots::during(s.tid, s.begin_ns, s.end_ns);
          t.example = (gpu >= 0 ? std::format("GPU {}; ", ms(gpu)) : std::string()) + describe(shown);
        }
      }
    }
    if (clock::now() - window < std::chrono::seconds(60)) continue;
    window = clock::now();
    if (!long_frames) continue;
    std::vector<std::pair<std::string, Tally>> ranked(tallies.begin(), tallies.end());
    std::ranges::sort(ranked, std::greater{}, [](const auto& p) { return p.second.excess_ns; });
    log::info("frame-path", "{} slow frames, {} over their display periods{}", long_frames, ms(long_excess),
              analysed < long_frames ? std::format(" ({} traced)", analysed) : "");
    for (std::size_t i = 0; i < ranked.size() && i < kShown; ++i) {
      const auto& [key, t] = ranked[i];
      log::info("frame-path", "#{} {} frames, {} over, mean {}: {} | worst {}: {}", i + 1, t.frames, ms(t.excess_ns),
                ms(t.total_ns / std::int64_t(t.frames)), key, ms(t.example_ns), t.example);
    }
    tallies.clear();
    long_frames = analysed = 0;
    long_excess = 0;
  }
}

void stop_at_exit() {
  stopping.store(true, relaxed);
  analysing.lock();  // never unlocked
}

void start() {
  static std::once_flag once;
  std::call_once(once, [] {
    std::atexit(stop_at_exit);  // after what the analyser reads was made
    std::thread(run).detach();
  });
}

std::string thread_label(std::int32_t tid, std::uint32_t os_tid, const Names& names) {
  if (tid)
    if (const auto it = names.find(tid); it != names.end() && !it->second.empty()) return it->second;
  return tid ? std::format("thread {}", tid) : std::format("host thread {}", os_tid);
}
}  // namespace

bool enabled() noexcept { return on; }

void wait_ended(std::int32_t tid, Kind kind, std::uint64_t object, std::int64_t begin_ns, std::int64_t end_ns,
                std::int32_t waker) noexcept {
  if (!on || end_ns - begin_ns < kMinWaitNs) return;
  const auto i = head.fetch_add(1, relaxed);
  auto& e = ring[i % kRing];
  e.seq.store(2 * i + 1, relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  e.tid.store(tid, relaxed);
  e.os_tid.store(platform::profile_thread_id(), relaxed);
  e.waker.store(waker, relaxed);
  e.kind.store(std::uint8_t(kind), relaxed);
  e.object.store(object, relaxed);
  e.begin.store(begin_ns, relaxed);
  e.end.store(end_ns, relaxed);
  e.seq.store(2 * i + 2, std::memory_order_release);
}

void frame_ended(std::int32_t tid, std::int64_t now_ns, std::int64_t period_ns) {
  gpu_frames::frame_ended(now_ns, period_ns);
  if (!on) return;
  static std::int64_t last_ns = 0;  // only the frame-ending thread writes it
  static std::uint32_t os_tid = 0;
  if (!last_ns) start();
  if (!os_tid) os_tid = platform::profile_thread_id();
  const auto begin = last_ns;
  last_ns = now_ns;
  if (!begin || period_ns <= 0 || (now_ns - begin) * 2 <= period_ns * 3) return;
  {
    std::lock_guard lock(mutex);
    if (pending.size() >= 64) return;
    pending.push_back({tid, os_tid, begin, now_ns, period_ns});
  }
  wake.notify_one();
}

std::vector<Step> path(const std::vector<Interval>& waits, std::int32_t tid, std::uint32_t os_tid, std::int64_t begin_ns,
                       std::int64_t end_ns, const Names& names) {
  std::vector<Step> steps;
  std::vector<std::int32_t> seen;
  // Guest threads' OS threads, from their own waits: host calls go by OS thread.
  std::map<std::int32_t, std::uint32_t> os_of;
  for (const auto& w : waits)
    if (w.tid && w.os_tid) os_of[w.tid] = w.os_tid;
  if (tid && !os_tid)
    if (const auto it = os_of.find(tid); it != os_of.end()) os_tid = it->second;
  for (std::size_t depth = 0; depth < kDepth && end_ns > begin_ns; ++depth) {
    const auto span = end_ns - begin_ns;
    // The thread's waits in the window, grouped by what it waited in and who
    // ended them: many short waits for one thread add up like one long one.
    struct Group { std::int64_t ns = 0, first = 0, last = 0; std::size_t waits = 0; };
    std::map<std::pair<std::string, std::int32_t>, Group> groups;
    std::int64_t waited = 0;
    for (const auto& w : waits) {
      const bool mine = w.tid ? w.tid == tid : os_tid && w.os_tid == os_tid;
      if (!mine) continue;
      const auto from = std::max(w.begin_ns, begin_ns), to = std::min(w.end_ns, end_ns);
      if (to <= from) continue;
      waited += to - from;
      auto& g = groups[{w.kind == Kind::host ? w.name : kind_text(w.kind), w.waker}];
      if (!g.waits++) g.first = from, g.last = to;
      g.ns += to - from;
      g.first = std::min(g.first, from);
      g.last = std::max(g.last, to);
    }
    const auto label = thread_label(tid, os_tid, names);
    const auto biggest = std::ranges::max_element(groups, {}, [](const auto& g) { return g.second.ns; });
    // Mostly running: this thread's own work held the frame up.
    if (biggest == groups.end() || biggest->second.ns * 4 < span) {
      Step ran{label, "ran", std::max<std::int64_t>(0, span - std::min(waited, span)), 1, {}};
      ran.tid = tid;
      ran.begin_ns = begin_ns;
      ran.end_ns = end_ns;
      steps.push_back(std::move(ran));
      break;
    }
    const auto& [key, group] = *biggest;
    Step step{label, key.first, group.ns, group.waits, {}};
    seen.push_back(tid);
    const auto next = key.second;
    if (!next || std::ranges::find(seen, next) != seen.end()) {
      steps.push_back(std::move(step));
      break;
    }
    step.woken_by = thread_label(next, 0, names);
    steps.push_back(std::move(step));
    // What the waking thread did while this one waited.
    tid = next;
    const auto os = os_of.find(next);
    os_tid = os != os_of.end() ? os->second : 0;
    begin_ns = group.first;
    end_ns = group.last;
  }
  return steps;
}

std::string signature(const std::vector<Step>& steps) {
  std::string out;
  for (const auto& s : steps) {
    if (!out.empty()) out += " > ";
    out += s.what == "ran" ? s.thread + " running" : s.thread + " in " + s.what;
    if (!s.woken_by.empty()) out += " (woken by " + s.woken_by + ")";
  }
  return out;
}

std::string describe(const std::vector<Step>& steps) {
  std::string out;
  for (const auto& s : steps) {
    if (!out.empty()) out += " > ";
    out += std::format("{} {} {}{}", s.thread, s.what == "ran" ? "ran" : "in " + s.what, ms(s.ns),
                       s.waits > 1 ? std::format(" ({} waits)", s.waits) : "");
    if (!s.detail.empty()) out += " [" + s.detail + "]";
  }
  return out;
}
}  // namespace venture::frame_path
