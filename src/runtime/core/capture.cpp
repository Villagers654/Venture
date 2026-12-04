#include "core/capture.h"

#include "common/environment.h"
#include "common/log.h"
#include "core/elf.h"
#include "core/gpu_frames.h"
#include "core/hot_spots.h"
#include "core/linker.h"
#include "core/thread_api.h"
#include "dynarmic/interface/profiling.h"
#include "platform/process_info.h"
#include "platform/profile.h"
#include "platform/timed_wait.h"
#include <miniz.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace venture::capture {
namespace {
constexpr auto relaxed = std::memory_order_relaxed;
constexpr std::int64_t kMinNs = 20'000;             // waits and host calls kept
constexpr std::size_t kRing = 1 << 19;              // events between drains (every 50 ms)
constexpr std::int64_t kKeepNs = 20'000'000'000;    // raw events kept for windows
constexpr std::int64_t kBeforeNs = 2'500'000'000;   // a hitch window: before the late frame
constexpr std::int64_t kAfterNs = 500'000'000;    // and after it
constexpr std::int64_t kWindowSpacingNs = 15'000'000'000;
constexpr std::int64_t kPeriodicNs = 300'000'000'000;  // a plain window every five minutes
constexpr std::int64_t kPeriodicLengthNs = 3'000'000'000;
constexpr std::size_t kMaxWindows = 128;
constexpr std::int64_t kWindowWaitNs = 100'000;  // waits a window keeps
constexpr std::size_t kMaxStackDepth = 24;

// A function's static: other modules' static initializers ask (core/hot_spots).
bool flag() {
  static const bool value = [] {
    const auto* e = environment::getenv("VENTURE_CAPTURE");
    if (e && *e) return std::string_view(e) != "0";
#ifdef VENTURE_DIAG_BUILD
    return true;
#else
    return false;
#endif
  }();
  return value;
}

enum Type : std::uint16_t { wait_event = 1, host_event, frame_event, sample_event, cpu_event, code_event };
// One event. Wait: t0..t1, x object, y site, v its caller, z waker, w late (us, capped), aux kind.
// Host call: t0..t1, x object, y name (pointer, a string id once written), aux kind.
// Frame: t0 end, t1 period. Sample: t0 time, x value, y stack id, aux kind.
// Sample: z host CPU + 1 (0 unknown).
// Thread CPU: t0 time, x CPU ns in the last second; aux 1 when the scheduler's
// account follows: y run-queue ns, z involuntary and w voluntary switches.
// Code: x host address, y guest PC.
struct Event {
  std::uint16_t type = 0;
  std::uint16_t aux = 0;
  std::int32_t tid = 0;
  std::int64_t t0 = 0, t1 = 0;
  std::uint64_t x = 0, y = 0;
  std::uint32_t z = 0, w = 0;
  std::uint64_t v = 0;  // wait: the call site's caller
};
static_assert(sizeof(Event) == 56);
struct Slot {
  std::atomic<std::uint64_t> seq{0};
  Event e;
};
// Made once and never freed: threads still running at exit may put into it.
Slot* ring = nullptr;
std::atomic<std::uint64_t> head{0};
std::atomic<std::uint64_t> dropped{0};
std::once_flag started;

void start();

void put(const Event& e) noexcept {
  if (!ring) return;
  const auto i = head.fetch_add(1, relaxed);
  auto& s = ring[i & (kRing - 1)];
  s.e = e;
  s.seq.store(i + 1, std::memory_order_release);
}

// The writer's file: chunks of "VCAP", type, raw size, compressed size, zlib data.
enum Chunk : std::uint32_t {
  header = 1, strings, threads, modules, stacks, minute, seconds, window, marks, place_names,
  sched, placement, cores
};
struct Out {
  std::string bytes;
  template <class T> void put(const T& v) { bytes.append(reinterpret_cast<const char*>(&v), sizeof v); }
  void text(std::string_view s) {
    const auto n = std::uint16_t(std::min<std::size_t>(s.size(), 65535));
    put(n);
    bytes.append(s.data(), n);
  }
};

struct Key {  // minute sums
  std::int32_t tid;
  std::uint8_t kind;
  std::uint64_t a, b;
  auto operator<=>(const Key&) const = default;
};
struct WaitSum { std::uint64_t n = 0, total = 0, max = 0, late_total = 0, late_max = 0; std::map<std::int32_t, std::uint32_t> wakers; };
struct HostSum { std::uint64_t n = 0, total = 0, max = 0; };
struct FrameRow { std::int32_t tid; std::int64_t end, period, gpu = -1; };
struct Second {
  std::int64_t ns = 0;
  std::uint64_t cpu_ns = 0, faults = 0, read_bytes = 0, machine_busy = 0, machine_total = 0, private_bytes = 0;
  std::int64_t hard_faults = -1;
  std::uint32_t mhz = 0, max_mhz = 0;
  float celsius = 0;
  std::uint64_t jit_blocks = 0, jit_ns = 0, events = 0, lost = 0;
};
static_assert(sizeof(Second) == 112);  // tools/capture_report.py reads it as is

// Stacks: interned by the sampler thread alone; new ones queue for the writer.
struct StackTable {
  std::unordered_map<std::string, std::uint32_t> ids;
  std::mutex mutex;  // the queue
  std::string queued;
};
StackTable stack_table;

struct Writer {
  std::FILE* file = nullptr;
  std::uint64_t tail = 0;
  std::deque<Event> recent;
  // Minute sums.
  std::int64_t minute_begin = 0;
  std::map<Key, std::uint64_t> samples;
  std::map<Key, WaitSum> waits;
  std::map<Key, HostSum> hosts;
  std::vector<FrameRow> frames;  // this minute's, GPU time filled in late
  std::vector<Event> cpu;        // this minute's thread CPU seconds
  std::unordered_map<std::uint64_t, std::uint64_t> code;  // translated code's host address to guest PC
  std::size_t frames_timed = 0;
  std::vector<Second> secs;
  std::map<std::pair<std::int32_t, std::uint16_t>, std::uint32_t> placed;  // (tid, host CPU) -> samples
  Out core_clocks;  // per second: time, count, MHz by logical CPU
  // Strings: host call names by pointer.
  std::unordered_map<const char*, std::uint32_t> names;
  Out new_names;
  // Hitch detection and windows.
  std::int64_t last_frame = 0, last_period = 0;
  std::int32_t frame_tid = 0;
  struct Pending { std::int64_t trigger, begin, end; std::uint8_t reason; };
  std::vector<Pending> pending;
  std::int64_t last_window = 0, next_periodic = 0;
  std::size_t windows = 0;
  std::size_t modules_written = 0, threads_written = 0;
  std::map<std::int32_t, std::string> thread_names;
  // Places and stack addresses named so far (kind, value; kind 255: an address).
  std::set<std::pair<std::uint8_t, std::uint64_t>> named;
  std::vector<std::uint64_t> stack_addresses;  // seen in new stacks, not yet named

  void take_stacks() {
    std::string raw;
    {
      std::lock_guard q(stack_table.mutex);
      raw.swap(stack_table.queued);
    }
    if (raw.empty()) return;
    chunk(stacks, raw);
    // Each record: id, depth, depth addresses.
    for (std::size_t at = 0; at + 5 <= raw.size();) {
      const auto depth = std::uint8_t(raw[at + 4]);
      at += 5;
      for (unsigned i = 0; i < depth && at + 8 <= raw.size(); ++i, at += 8) {
        std::uint64_t a;
        std::memcpy(&a, raw.data() + at, 8);
        if (stack_addresses.size() < 1'000'000) stack_addresses.push_back(a);
      }
    }
  }

  void write_names(const std::map<Key, std::uint64_t>& places) {
    Out o;
    const auto add = [&](std::uint8_t kind, std::uint64_t value) {
      if (!named.emplace(kind, value).second) return;
      const auto text = kind == 255 ? hot_spots::guest_address_name(value) : hot_spots::place_name(kind, value);
      if (text.empty()) return;
      o.put(kind);
      o.put(value);
      o.text(text);
    };
    for (const auto& [k, n] : places)
      if (k.kind <= 2) add(k.kind, k.a);
    for (const auto a : stack_addresses) add(255, a);
    stack_addresses.clear();
    if (named.size() > 2'000'000) named.clear();
    chunk(place_names, o.bytes);
  }

  void chunk(Chunk type, const std::string& raw) {
    if (!file || raw.empty()) return;
    mz_ulong size = mz_compressBound(mz_ulong(raw.size()));
    std::string packed(size, '\0');
    if (mz_compress2(reinterpret_cast<unsigned char*>(packed.data()), &size,
                     reinterpret_cast<const unsigned char*>(raw.data()), mz_ulong(raw.size()), 6) != MZ_OK)
      return;
    const std::uint32_t head[4] = {0x50414356u /* "VCAP" */, type, std::uint32_t(raw.size()), std::uint32_t(size)};
    std::fwrite(head, sizeof head, 1, file);
    std::fwrite(packed.data(), 1, size, file);
  }

  std::uint32_t name_id(const char* name) {
    if (!name) name = "?";
    const auto [it, added] = names.try_emplace(name, std::uint32_t(names.size() + 1));
    if (added) {
      new_names.put(it->second);
      new_names.text(name);
    }
    return it->second;
  }

  void drain() {
    const auto end = head.load(std::memory_order_acquire);
    if (end - tail > kRing) {
      dropped.fetch_add(end - tail - kRing, relaxed);
      tail = end - kRing;
    }
    for (; tail < end; ++tail) {
      auto& s = ring[tail & (kRing - 1)];
      auto seq = s.seq.load(std::memory_order_acquire);
      if (seq != tail + 1) {
        // A writer between its fetch_add and its store: give it a moment.
        for (int i = 0; i < 1000 && seq < tail + 1; ++i) {
          std::this_thread::yield();
          seq = s.seq.load(std::memory_order_acquire);
        }
        if (seq != tail + 1) {
          dropped.fetch_add(1, relaxed);
          continue;
        }
      }
      Event e = s.e;
      if (s.seq.load(std::memory_order_acquire) != tail + 1) {  // overwritten while copied
        dropped.fetch_add(1, relaxed);
        continue;
      }
      take(e);
    }
  }

  void take(Event& e) {
    switch (e.type) {
      case wait_event: {
        auto& w = waits[{e.tid, std::uint8_t(e.aux), e.y, e.v}];
        const auto ns = std::uint64_t(e.t1 - e.t0);
        ++w.n;
        w.total += ns;
        w.max = std::max(w.max, ns);
        w.late_total += std::uint64_t(e.w) * 1000;
        w.late_max = std::max<std::uint64_t>(w.late_max, std::uint64_t(e.w) * 1000);
        if (e.z && w.wakers.size() < 8) ++w.wakers[std::int32_t(e.z)];
        break;
      }
      case host_event: {
        e.y = name_id(reinterpret_cast<const char*>(e.y));
        auto& h = hosts[{e.tid, std::uint8_t(e.aux), e.y, 0}];
        const auto ns = std::uint64_t(e.t1 - e.t0);
        ++h.n;
        h.total += ns;
        h.max = std::max(h.max, ns);
        break;
      }
      case frame_event: {
        frames.push_back({e.tid, e.t0, e.t1});
        if (frame_tid == 0 || e.tid == frame_tid) {
          frame_tid = e.tid;
          if (last_frame) {
            const auto gap = e.t0 - last_frame;
            if (gap > std::max<std::int64_t>(50'000'000, 3 * std::max<std::int64_t>(e.t1, 1)))
              hitch(e.t0, last_frame);
          }
          last_frame = e.t0;
          last_period = e.t1;
        }
        break;
      }
      case sample_event:
        ++samples[{e.tid, std::uint8_t(e.aux), e.x, e.y}];
        if (e.z && placed.size() < 100'000) ++placed[{e.tid, std::uint16_t(e.z - 1)}];
        break;
      case cpu_event: cpu.push_back(e); break;
      case code_event:
        if (code.size() < 1'000'000) code[e.x] = e.y;
        return;
      default: break;
    }
    recent.push_back(e);
  }

  void hitch(std::int64_t at, std::int64_t previous) {
    if (windows + pending.size() >= kMaxWindows) return;
    if (!pending.empty() && at - pending.back().trigger < kWindowSpacingNs) {
      pending.back().end = std::max(pending.back().end, at + kAfterNs);  // the same episode
      return;
    }
    if (last_window && at - last_window < kWindowSpacingNs) return;
    pending.push_back({at, std::min(previous, at) - kBeforeNs, at + kAfterNs, 1});
  }

  void write_window(const Pending& p) {
    // The events in the window, in time order, as columns (they pack better).
    std::vector<Event> rows;
    for (const auto& e : recent) {
      if (e.type == host_event || e.type == wait_event) {
        if (e.t1 < p.begin || e.t0 > p.end) continue;
        if (e.type == wait_event && e.t1 - e.t0 < kWindowWaitNs) continue;
      } else if (e.t0 < p.begin || e.t0 > p.end) continue;
      rows.push_back(e);
      auto& r = rows.back();
      if (r.type == sample_event && r.aux == 5) {  // translated code, by guest PC once looked up
        if (const auto it = code.find(r.x); it != code.end() && it->second) r.aux = 0, r.x = it->second;
        else r.aux = 6;
      }
    }
    std::ranges::stable_sort(rows, {}, &Event::t0);
    Out o;
    o.put(p.trigger);
    o.put(p.reason);
    o.put(p.begin);
    o.put(p.end);
    o.put(std::uint32_t(rows.size()));
    std::int64_t last = p.begin;
    for (const auto& e : rows) o.put(e.type);
    for (const auto& e : rows) o.put(e.aux);
    for (const auto& e : rows) o.put(e.tid);
    for (const auto& e : rows) {  // time since the event before
      o.put(e.t0 - last);
      last = e.t0;
    }
    for (const auto& e : rows) o.put(e.t1 - (e.type == host_event || e.type == wait_event ? e.t0 : 0));
    for (const auto& e : rows) o.put(e.x);
    for (const auto& e : rows) o.put(e.y);
    for (const auto& e : rows) o.put(e.z);
    for (const auto& e : rows) o.put(e.w);
    for (const auto& e : rows) o.put(e.v);
    flush_names();
    chunk(window, o.bytes);
    ++windows;
    last_window = p.trigger;
  }

  void flush_names() {
    if (!new_names.bytes.empty()) {
      chunk(strings, new_names.bytes);
      new_names.bytes.clear();
    }
  }

  void write_modules() {
    // Guest libraries (for symbols offline) and the host's modules (for host
    // addresses, and a native guest's frames on an arm64 host).
    Out o;
    std::size_t count = 0;
    Linker::get().try_for_each_image([&](const Library& library) {
      const auto* image = dynamic_cast<const elf::Image*>(&library);
      if (!image) return;
      ++count;
      o.put(std::uint8_t(0));
      o.put(std::uint64_t(image->map_start));
      o.put(std::uint64_t(image->map_start + image->map_size));
      o.put(std::uint64_t(image->load_bias));
      o.text(image->soname());
    });
    if (count == modules_written) return;
    modules_written = count;
    for (const auto& m : platform::profile_modules()) {
      o.put(std::uint8_t(1));
      o.put(std::uint64_t(m.begin));
      o.put(std::uint64_t(m.end));
      o.put(std::uint64_t(m.begin));
      o.text(m.path.empty() ? m.name : m.path);
    }
    chunk(modules, o.bytes);
  }

  void write_threads() {
    std::vector<std::pair<std::int32_t, std::string>> list;
    if (!threads::try_list(list)) return;
    Out o;
    bool any = false;
    for (auto& [tid, name] : list) {
      auto& known = thread_names[tid];
      if (known == name) continue;
      known = name;
      o.put(tid);
      o.text(name);
      any = true;
    }
    if (any) chunk(threads, o.bytes);
  }

  void second(std::int64_t now) {
    Second s;
    s.ns = now;
    platform::ProcessActivity activity;
    if (platform::process_activity(activity)) {
      s.cpu_ns = activity.cpu_ns;
      s.faults = activity.faults;
      s.hard_faults = activity.hard_faults;
      s.read_bytes = activity.read_bytes;
    }
    platform::system_cpu_times(s.machine_busy, s.machine_total);
    platform::CpuClock clock;
    if (platform::cpu_clock(clock)) {
      s.mhz = std::uint32_t(clock.mean_mhz);
      s.max_mhz = std::uint32_t(clock.max_mhz);
      s.celsius = float(clock.celsius);
      if (!clock.core_mhz.empty()) {
        core_clocks.put(now);
        core_clocks.put(std::uint16_t(std::min<std::size_t>(clock.core_mhz.size(), 1024)));
        for (std::size_t i = 0; i < clock.core_mhz.size() && i < 1024; ++i)
          core_clocks.put(std::uint16_t(std::min<std::uint32_t>(clock.core_mhz[i], 65535)));
      }
    }
    platform::CommitCharge commit;
    if (platform::commit_charge(commit)) s.private_bytes = commit.process;
    const auto jit = Dynarmic::GetCompileTotals();
    s.jit_blocks = jit.blocks;
    s.jit_ns = jit.ns;
    s.events = head.load(relaxed);
    s.lost = dropped.load(relaxed);
    secs.push_back(s);
  }

  void write_minute(std::int64_t now) {
    flush_names();
    write_threads();
    write_modules();
    Out o;
    o.put(minute_begin);
    o.put(now);
    // Translated code by guest PC where its thread has looked it up (kind 6: a
    // host address in translated code; 0: a guest PC).
    std::map<Key, std::uint64_t> named_places;
    for (const auto& [k, n] : samples) {
      auto key = k;
      if (k.kind == 5) {
        if (const auto it = code.find(k.a); it != code.end() && it->second) key = {k.tid, 0, it->second, k.b};
        else key.kind = 6;
      }
      named_places[key] += n;
    }
    o.put(std::uint32_t(named_places.size()));
    for (const auto& [k, n] : named_places) {
      o.put(k.tid);
      o.put(k.kind);
      o.put(k.a);
      o.put(std::uint32_t(k.b));
      o.put(std::uint32_t(n));
    }
    o.put(std::uint32_t(waits.size()));
    for (const auto& [k, w] : waits) {
      o.put(k.tid);
      o.put(k.kind);
      o.put(k.a);
      o.put(k.b);
      o.put(w.n);
      o.put(w.total);
      o.put(w.max);
      o.put(w.late_total);
      o.put(w.late_max);
      std::int32_t top = 0;
      std::uint32_t most = 0;
      for (const auto& [t, c] : w.wakers)
        if (c > most) top = t, most = c;
      o.put(top);
    }
    o.put(std::uint32_t(hosts.size()));
    for (const auto& [k, h] : hosts) {
      o.put(k.tid);
      o.put(k.kind);
      o.put(std::uint32_t(k.a));
      o.put(h.n);
      o.put(h.total);
      o.put(h.max);
    }
    // Frames whose GPU time is still unknown go with -1.
    for (auto& f : frames)
      if (f.gpu < 0) f.gpu = gpu_frames::gpu_ns_of(f.end);
    o.put(std::uint32_t(frames.size()));
    for (const auto& f : frames) {
      o.put(f.tid);
      o.put(f.end);
      o.put(f.period);
      o.put(f.gpu);
    }
    o.put(std::uint32_t(cpu.size()));
    for (const auto& e : cpu) {
      o.put(e.tid);
      o.put(e.t0);
      o.put(e.x);
    }
    chunk(minute, o.bytes);
    // The scheduler's account: tid, time, CPU ns, run-queue ns, involuntary, voluntary.
    Out sch;
    for (const auto& e : cpu) {
      if (e.aux != 1) continue;
      sch.put(e.tid);
      sch.put(e.t0);
      sch.put(e.x);
      sch.put(e.y);
      sch.put(e.z);
      sch.put(e.w);
    }
    chunk(sched, sch.bytes);
    // Where samples found each thread: minute begin and end, then tid, host CPU, samples.
    if (!placed.empty()) {
      Out pl;
      pl.put(minute_begin);
      pl.put(now);
      for (const auto& [k, n] : placed) {
        pl.put(k.first);
        pl.put(k.second);
        pl.put(n);
      }
      chunk(placement, pl.bytes);
      placed.clear();
    }
    write_names(named_places);
    cpu.clear();
    if (code.size() > 200'000) code.clear();
    samples.clear();
    waits.clear();
    hosts.clear();
    frames.clear();
    write_seconds();
    minute_begin = now;
  }

  void write_seconds() {
    if (secs.empty()) return;
    Out o;
    o.put(std::uint32_t(secs.size()));
    for (const auto& s : secs) o.put(s);
    chunk(seconds, o.bytes);
    secs.clear();
    chunk(cores, core_clocks.bytes);
    core_clocks.bytes.clear();
  }
};

std::mutex writing;  // the writer, and flush from other threads
Writer* writer = nullptr;
std::mutex marks_mutex;
std::vector<std::pair<std::int64_t, std::string>> pending_marks;
std::vector<std::pair<std::int32_t, std::string>> pending_names;
std::atomic<bool> stopping{false};
std::atomic<bool> exiting{false};  // the process is running its exit handlers

std::int64_t now_ns() { return platform::steady_ns(); }


void finish_at_exit() {
  exiting.store(true, relaxed);
  flush();
}

void run() {
  using namespace std::chrono;
  // Registered here, holding nothing, not in start(): the first event can come
  // from another thread while the process exits, holding its own locks (hot_spots'
  // thread registry), and atexit() then waits for the exit lock the exiting
  // thread holds. Here such a wait blocks only this thread until the process ends.
  std::atexit(finish_at_exit);
  std::unique_lock lock(writing);
  auto& w = *writer;
  auto next_second = now_ns() + 1'000'000'000;
  w.minute_begin = now_ns();
  auto next_minute = w.minute_begin + 60'000'000'000;
  w.next_periodic = w.minute_begin + 180'000'000'000;  // the first plain window at three minutes
  while (!stopping.load(relaxed)) {
    lock.unlock();
    std::this_thread::sleep_for(milliseconds(50));
    lock.lock();
    if (stopping.load(relaxed)) break;
    w.drain();
    const auto now = now_ns();
    w.take_stacks();
    {
      std::lock_guard m(marks_mutex);
      if (!pending_marks.empty()) {
        Out o;
        for (auto& [ns, text] : pending_marks) {
          o.put(ns);
          o.text(text);
        }
        w.chunk(marks, o.bytes);
        pending_marks.clear();
      }
    }
    if (now >= w.next_periodic && w.windows + w.pending.size() < kMaxWindows) {
      w.pending.push_back({now - kPeriodicLengthNs, now - kPeriodicLengthNs, now, 2});
      w.next_periodic = now + kPeriodicNs;
    }
    // Windows whose end has passed (and whose events have arrived).
    for (std::size_t i = 0; i < w.pending.size();) {
      if (now > w.pending[i].end + 300'000'000) {
        w.write_window(w.pending[i]);
        w.pending.erase(w.pending.begin() + std::ptrdiff_t(i));
      } else ++i;
    }
    while (!w.recent.empty() && w.recent.front().t0 < now - kKeepNs) w.recent.pop_front();
    if (now >= next_second) {
      next_second += 1'000'000'000;
      if (now > next_second) next_second = now + 1'000'000'000;
      w.second(now);
    }
    if (now >= next_minute) {
      next_minute += 60'000'000'000;
      w.write_minute(now);
      std::fflush(w.file);
    }
  }
}

void start() {
  std::call_once(started, [] {
    if (!flag() || exiting.load(relaxed)) return;
    // Beside the runtime log, one file per session ("runtime-<package>-<time>.vcap"),
    // keeping the newest three of the game's.
    const auto log = std::filesystem::path(log::file());
    const auto stem = log.empty() ? std::string("venture") : log.stem().string();
    const auto dir = log.empty() ? std::filesystem::path(".") : log.parent_path();
    std::vector<std::filesystem::path> old;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
      if (const auto name = entry.path().filename().string(); name.starts_with(stem + "-") && name.ends_with(".vcap"))
        old.push_back(entry.path());
    std::ranges::sort(old);
    for (std::size_t i = 0; i + 2 < old.size(); ++i) std::filesystem::remove(old[i], ec);
    const auto wall = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    const auto path = (dir / std::format("{}-{:%Y%m%d-%H%M%S}.vcap", stem, wall)).string();
    auto* file = std::fopen(path.c_str(), "wb");
    if (!file) {
      log::warn("capture", "Could not open {}", path);
      return;
    }
    ring = new Slot[kRing];
    writer = new Writer;
    writer->file = file;
    Out o;
    const auto text = std::format("format=1\nstart_ns={}\nwall={}\ndisplay=\n", now_ns(),
                                  std::chrono::system_clock::now().time_since_epoch().count());
    o.bytes = text;
    writer->chunk(header, o.bytes);
    log::info("capture", "Session capture: {}", path);
    std::thread(run).detach();
  });
}
}  // namespace

bool enabled() noexcept { return flag(); }

void wait(std::int32_t tid, std::uint8_t kind, std::uint64_t object, std::uint64_t site, std::uint64_t caller, std::int64_t begin_ns,
          std::int64_t end_ns, std::int32_t waker, std::int64_t late_ns) noexcept {
  static const bool waits = [] {
    const auto* e = environment::getenv("VENTURE_CAPTURE_WAITS");
    return !(e && std::string_view(e) == "0");
  }();
  if (!flag() || !waits || end_ns - begin_ns < kMinNs) return;
  start();
  Event e;
  e.type = wait_event;
  e.aux = kind;
  e.tid = tid;
  e.t0 = begin_ns;
  e.t1 = end_ns;
  e.x = object;
  e.y = site;
  e.z = std::uint32_t(waker);
  e.w = late_ns > 0 ? std::uint32_t(std::min<std::int64_t>(late_ns / 1000, 0xffffffff)) : 0;
  e.v = caller;
  put(e);
}

void host_call(std::int32_t tid, std::uint8_t kind, const char* name, std::uint64_t object, std::int64_t begin_ns,
               std::int64_t end_ns) noexcept {
  if (!flag() || end_ns - begin_ns < kMinNs) return;
  start();
  Event e;
  e.type = host_event;
  e.aux = kind;
  e.tid = tid ? tid : -std::int32_t(platform::profile_thread_id());  // a host thread: its OS id, negated
  e.t0 = begin_ns;
  e.t1 = end_ns;
  e.x = object;
  e.y = reinterpret_cast<std::uint64_t>(name);
  put(e);
}

void frame(std::int32_t tid, std::int64_t end_ns, std::int64_t period_ns) noexcept {
  if (!flag()) return;
  start();
  Event e;
  e.type = frame_event;
  e.tid = tid;
  e.t0 = end_ns;
  e.t1 = period_ns;
  put(e);
}

void sample(std::int32_t tid, std::int64_t ns, std::uint8_t kind, std::uint64_t value,
            std::span<const std::uint64_t> stack, int processor) noexcept {
  if (!flag()) return;
  start();
  std::uint32_t id = 0;
  if (!stack.empty()) {
    const auto depth = std::min(stack.size(), kMaxStackDepth);
    std::string key(reinterpret_cast<const char*>(stack.data()), depth * 8);
    try {
      const auto [it, added] = stack_table.ids.try_emplace(key, std::uint32_t(stack_table.ids.size() + 1));
      id = it->second;
      if (added) {
        std::lock_guard lock(stack_table.mutex);
        Out o;
        o.put(id);
        o.put(std::uint8_t(depth));
        o.bytes += key;
        stack_table.queued += o.bytes;
      }
    } catch (...) {
      id = 0;
    }
  }
  Event e;
  e.type = sample_event;
  e.aux = kind;
  e.tid = tid;
  e.t0 = ns;
  e.x = value;
  e.y = id;
  e.z = processor >= 0 && processor < 65535 ? std::uint32_t(processor + 1) : 0;
  put(e);
}

void thread_cpu(std::int32_t tid, std::uint64_t ns, bool sched, std::uint64_t runq_ns, std::uint32_t voluntary,
                std::uint32_t involuntary) noexcept {
  if (!flag()) return;
  start();
  Event e;
  e.type = cpu_event;
  e.aux = sched ? 1 : 0;
  e.tid = tid;
  e.t0 = now_ns();
  e.x = ns;
  e.y = runq_ns;
  e.z = involuntary;
  e.w = voluntary;
  put(e);
}

void code(std::uint64_t host, std::uint64_t pc) noexcept {
  if (!flag() || !ring) return;
  Event e;
  e.type = code_event;
  e.x = host;
  e.y = pc;
  put(e);
}

void mark(std::string_view text) {
  if (!flag()) return;
  start();
  std::lock_guard lock(marks_mutex);
  if (pending_marks.size() < 4096) pending_marks.emplace_back(now_ns(), std::string(text.substr(0, 400)));
}

void flush() noexcept {
  if (!flag() || !writer) return;
  try {
    std::lock_guard lock(writing);
    auto& w = *writer;
    if (!w.file) return;
    w.drain();
    w.take_stacks();
    for (const auto& p : w.pending) w.write_window(p);
    w.pending.clear();
    w.write_minute(now_ns());
    std::fflush(w.file);
  } catch (...) {
  }
}
}  // namespace venture::capture
