#include "cpu/pretranslate.h"
#include "cpu/pretranslate_progress.h"
#include "cpu/block_list.h"
#include "platform/cpu_affinity.h"
#include "cpu/cpu.h"
#include "cpu/portable_cache.h"
#include "cpu/jit_backend.h"
#include "common/environment.h"
#include "common/log.h"
#include "core/address_space.h"
#include "core/elf.h"
#include "core/linker.h"
#include "core/memory_pressure.h"
#include "core/process.h"
#include "core/wait.h"
#include "platform/memory.h"
#include "platform/thread_priority.h"
#include <algorithm>
#include <array>
#include <utility>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>
#include <boost/unordered/unordered_flat_set.hpp>
#include <boost/unordered/unordered_flat_map.hpp>

namespace venture::pretranslate {
namespace {
constexpr std::uint64_t kPcMask = 0x00ffffffffffffffull;
using Item = detail::BlockQueue::Item;
// Successors this many links from executed code come before the function
// entries near executed code; deeper ones after them. Entries far from any
// executed code come last.
constexpr unsigned kNearRootLevel = 6, kFarRootLevel = detail::BlockQueue::kLastLevel;
constexpr unsigned kWindowShift = 16;  // "near": the same 64 KiB of code
constexpr std::size_t kReachedLimit = 1 << 20;
// The shortest time between two explored marks in the cache file.
constexpr std::int64_t kMarkInterval = 5'000'000'000;

struct State {
  PortableBlockCache* cache = nullptr;
  // Guest threads append to their shard (uncontended in practice); workers take them all.
  struct Shard {
    std::mutex mutex;
    std::vector<std::uint64_t> reached;
  };
  std::array<Shard, 64> shards;
  std::atomic<unsigned> next_shard{0};
  std::atomic<bool> reached_any{false};
  // Workers only.
  std::mutex mutex;
  std::condition_variable wake;
  // Standalone preparation waits on the same state as the worker queue.
  std::condition_variable prepared;
  bool preparing = false, scanner_failed = false;
  std::uint64_t limit = 0;
  detail::BlockQueue queue;
  boost::unordered_flat_map<std::uint64_t, detail::BlockProgress> progress;
  bool done(std::uint64_t d) const {
    const auto it = progress.find(d);
    return it != progress.end() && it->second.done();
  }
  std::vector<std::uint64_t> reports;  // reusable staging for one producer shard
  boost::unordered_flat_set<std::uint64_t> windows;  // pc >> kWindowShift of executed code
  boost::unordered_flat_set<std::uint64_t> images;   // load biases scanned
  std::vector<std::uint64_t> roots;                  // sorted function entries
  boost::unordered_flat_set<std::uint64_t> roots_queued;
  std::unordered_map<std::uint64_t, std::uint64_t> modes;  // descriptor mode bits -> count
  std::uint64_t mode = 0;
  std::int64_t scanned_ns = 0, marked_ns = 0;
  std::uint64_t marked_done = 0;  // unique blocks at the last explored mark
  std::array<std::thread, 16> workers;
  std::atomic<bool> stopping{false};
  bool paused = false;
  bool scanned = false;  // at least one full image scan
  std::atomic<unsigned> busy{0}, waiting{0};
  // Workers publish counts with their completed block, under mutex.
  struct Stats {
    std::uint64_t translated = 0, failed = 0, explored = 0, translate_ns = 0, writer_wait_ns = 0;
  } stats;

  // Caller holds mutex. Each busy worker reserves one possible success.
  // A failed inspection frees its slot so the worker can try another block.
  bool limited() const { return limit && stats.explored >= limit; }
  bool can_claim() const {
    if (!limit) return true;
    return stats.explored < limit && busy.load() < limit - stats.explored;
  }
  bool drained() const { return scanned && queue.empty() && !busy.load() && !reached_any.load(std::memory_order_relaxed); }
};

State& state() {
  static auto* value = new State;  // terminal exit cannot join the workers
  return *value;
}

bool enabled() {
  static const bool value = [] {
    const auto* e = environment::getenv("VENTURE_JIT_AOT");
    if (e && std::string_view(e) == "0") return false;
    if (process_config().isa() != GuestIsa::a64) return false;
    // It explores the blocks it stores through their portable form.
    if (!VENTURE_JIT_PORTABLE_BLOCKS) return false;
    auto* cache = PortableBlockCache::get();
    if (!cache || !cache->accepting()) return false;
    state().cache = cache;
    return true;
  }();
  return value;
}

thread_local bool worker_thread = false;

// Caller holds the mutex.
void push(State& s, Item item, unsigned level) {
  if (!item.root && (s.cache->explored(item.value) || !s.progress.try_emplace(item.value).second)) return;
  s.queue.push(item, level);
}

// Caller holds the mutex: queue the entries in a window that just became near executed code.
void queue_window_roots(State& s, std::uint64_t window) {
  const auto begin = std::lower_bound(s.roots.begin(), s.roots.end(), window << kWindowShift);
  const auto end = std::lower_bound(begin, s.roots.end(), (window + 1) << kWindowShift);
  for (auto it = begin; it != end; ++it)
    if (s.roots_queued.insert(*it).second) push(s, {*it, true}, kNearRootLevel);
}

// A DWARF exception-header pointer (DW_EH_PE_*) at p, guest address `at`; false for
// encodings unwind tables do not use for code addresses.
bool read_encoded(const std::uint8_t*& p, const std::uint8_t* end, std::uint8_t encoding, GuestAddr at, GuestAddr base, std::uint64_t& value) {
  const auto fixed = [&](auto type) {
    using T = decltype(type);
    if (end - p < std::ptrdiff_t(sizeof(T))) return false;
    T x;
    std::memcpy(&x, p, sizeof(T));
    p += sizeof(T);
    value = std::uint64_t(x);  // signed types sign-extend
    return true;
  };
  const auto leb = [&](bool sign) {
    std::uint64_t v = 0;
    unsigned shift = 0;
    for (;;) {
      if (p == end || shift >= 64) return false;
      const std::uint8_t b = *p++;
      v |= std::uint64_t(b & 0x7f) << shift;
      shift += 7;
      if (!(b & 0x80)) {
        if (sign && shift < 64 && (b & 0x40)) v |= ~std::uint64_t(0) << shift;
        value = v;
        return true;
      }
    }
  };
  bool ok;
  switch (encoding & 0x0f) {
    case 0x00: case 0x04: ok = fixed(std::uint64_t{}); break;
    case 0x01: ok = leb(false); break;
    case 0x02: ok = fixed(std::uint16_t{}); break;
    case 0x03: ok = fixed(std::uint32_t{}); break;
    case 0x09: ok = leb(true); break;
    case 0x0a: ok = fixed(std::int16_t{}); break;
    case 0x0b: ok = fixed(std::int32_t{}); break;
    case 0x0c: ok = fixed(std::int64_t{}); break;
    default: return false;
  }
  if (!ok || (encoding & 0x80)) return false;
  switch (encoding & 0x70) {
    case 0x00: return true;
    case 0x10: value += at; return true;
    case 0x30: value += base; return true;
    default: return false;
  }
}

std::uint64_t read_uleb(const std::uint8_t*& p, const std::uint8_t* end) {
  std::uint64_t value = 0;
  read_encoded(p, end, 0x01, 0, 0, value);
  return value;
}

struct Segments {
  std::vector<std::pair<GuestAddr, GuestAddr>> code, all;  // [begin, end)
  bool code_at(GuestAddr pc) const {
    return std::any_of(code.begin(), code.end(), [&](const auto& r) { return pc >= r.first && pc < r.second; });
  }
};

// Every FDE's initial location in .eh_frame [begin, end), for an .eh_frame_hdr without
// its search table: one per function with unwind information.
void read_eh_frame(GuestAddr begin, GuestAddr end, const Segments& segments, std::vector<std::uint64_t>& out) {
  std::vector<std::uint8_t> data(std::min<std::uint64_t>(end - begin, 256ull << 20));
  if (data.empty() || !platform::read_memory(begin, data.data(), data.size())) return;
  boost::unordered_flat_map<std::size_t, std::uint8_t> encodings;  // CIE offset -> FDE pointer encoding
  std::size_t at = 0;
  while (data.size() - at >= 8) {
    std::uint32_t length, id;
    std::memcpy(&length, data.data() + at, 4);
    // The terminator, 64-bit DWARF (not in Android unwind tables) or the segment's end.
    if (length == 0 || length == 0xffffffffu || length > data.size() - at - 4) break;
    const std::size_t record = at, body = at + 4;
    at = body + length;
    if (length < 4) continue;
    std::memcpy(&id, data.data() + body, 4);
    const std::uint8_t* p = data.data() + body + 4;
    const std::uint8_t* stop = data.data() + at;
    if (id == 0) {
      // CIE: version, augmentation, alignment factors, return register, augmentation data.
      if (p == stop) continue;
      const std::uint8_t version = *p++;
      const auto* augmentation = p;
      while (p < stop && *p) ++p;
      if (p == stop) continue;
      const std::string_view aug(reinterpret_cast<const char*>(augmentation), std::size_t(p - augmentation));
      ++p;
      if (aug.find("eh") != std::string_view::npos) p += std::min<std::ptrdiff_t>(8, stop - p);
      std::uint64_t ignored;
      read_uleb(p, stop);
      read_encoded(p, stop, 0x09, 0, 0, ignored);
      if (version == 1) p += p < stop ? 1 : 0;
      else read_uleb(p, stop);
      std::uint8_t encoding = 0x00;
      bool known = aug.empty();
      if (!aug.empty() && aug[0] == 'z') {
        known = true;
        const std::uint64_t size = read_uleb(p, stop);
        if (size > std::uint64_t(stop - p)) continue;
        const std::uint8_t* aug_end = p + size;
        for (const char c : aug.substr(1)) {
          if (c == 'R' && p < aug_end) {
            encoding = *p++;
          } else if (c == 'P' && p < aug_end) {
            const std::uint8_t personality = *p++;
            known = read_encoded(p, aug_end, personality & 0x7f, 0, 0, ignored);
          } else if (c == 'L' && p < aug_end) {
            ++p;
          } else if (c != 'S' && c != 'B' && c != 'G') {
            known = false;
          }
          if (!known) break;
        }
      }
      if (known) encodings.insert_or_assign(record, encoding);
    } else if (id <= body) {
      // FDE: the CIE pointer counts back from its own field.
      const auto cie = encodings.find(body - id);
      std::uint64_t pc;
      if (cie != encodings.end() && read_encoded(p, stop, cie->second, begin + GuestAddr(p - data.data()), 0, pc) && !(pc & 3) &&
          segments.code_at(pc))
        out.push_back(pc);
    }
  }
}

// The function entries in an image's unwind information: .eh_frame_hdr's sorted
// table, or .eh_frame itself when the header has none. Returns why there are none, for the log.
const char* read_function_entries(GuestAddr hdr, std::uint64_t size, const Segments& segments, std::vector<std::uint64_t>& out) {
  std::uint8_t head[12]{};
  const auto head_size = std::min<std::uint64_t>(size, sizeof(head));
  if (size < 8 || !platform::read_memory(hdr, head, head_size)) return "unreadable header";
  if (head[0] != 1) return "unknown header version";
  // version 1; eh_frame_ptr pcrel|sdata4; fde_count udata4; table datarel|sdata4 (what lld and ld.bfd write).
  if (size >= 12 && head[1] == 0x1b && head[2] == 0x03 && head[3] == 0x3b) {
    std::uint32_t count;
    std::memcpy(&count, head + 8, 4);
    if (count > (size - 12) / 8) return "count beyond the header";
    std::vector<std::int32_t> table(std::size_t(count) * 2);
    if (!table.empty() && !platform::read_memory(hdr + 12, table.data(), table.size() * 4)) return "unreadable table";
    for (std::size_t i = 0; i < table.size(); i += 2) {
      const std::uint64_t pc = hdr + std::int64_t(table[i]);
      if (!(pc & 3) && segments.code_at(pc)) out.push_back(pc);
    }
    return count ? nullptr : "empty table";
  }
  const std::uint8_t* p = head + 4;
  std::uint64_t eh_frame;
  if (!read_encoded(p, head + head_size, head[1], hdr + 4, hdr, eh_frame)) return "unknown eh_frame_ptr encoding";
  for (const auto& [first, last] : segments.all) {
    if (eh_frame < first || eh_frame >= last) continue;
    const auto before = out.size();
    read_eh_frame(eh_frame, last, segments, out);
    return out.size() > before ? nullptr : "no FDEs in .eh_frame";
  }
  return ".eh_frame outside the image";
}

// Worker: adds the function entries of images loaded since the last scan.
bool scan_images(State& s) {
  struct Found {
    std::uint64_t bias;
    std::vector<std::pair<GuestAddr, std::uint64_t>> headers;  // PT_GNU_EH_FRAME
    Segments segments;
  };
  std::vector<Found> found;
  {
    std::lock_guard lock(s.mutex);
    if (s.stopping) return false;
  }
  if (!Linker::get().try_for_each_image([&](const Library& lib) {
    const auto* image = dynamic_cast<const elf::Image*>(&lib);
    if (!image || image->isa() != GuestIsa::a64 || image->source_file().empty() || !image->relocated) return;
    auto& f = found.emplace_back();
    f.bias = image->load_bias;
    for (const auto& ph : image->headers) {
      const GuestAddr address = image->load_bias + ph.vaddr;
      if (ph.type == 0x6474e550) f.headers.emplace_back(address, ph.memsz);
      if (ph.type == 1 && ph.memsz) {
        f.segments.all.emplace_back(address, address + ph.memsz);
        if (ph.flags & 1) f.segments.code.emplace_back(address, address + ph.memsz);  // PF_X
      }
    }
  })) return false;
  for (const auto& [bias, headers, segments] : found) {
    if (s.stopping || memory_pressure::level() != memory_pressure::Level::normal) return false;
    {
      std::lock_guard lock(s.mutex);
      if (s.images.contains(bias)) continue;
    }
    std::vector<std::uint64_t> entries;
    const char* missing = headers.empty() ? "no PT_GNU_EH_FRAME" : nullptr;
    for (const auto& [hdr, size] : headers)
      if (const char* why = read_function_entries(hdr, size, segments, entries)) missing = why;
    if (s.stopping) return false;
    std::sort(entries.begin(), entries.end());
    entries.erase(std::unique(entries.begin(), entries.end()), entries.end());
    std::uint64_t code_bytes = 0;
    for (const auto& [first, last] : segments.code) code_bytes += last - first;
    if (!entries.empty()) log::info("jit", "Background translation: {} function entries in the image at {:#x}", entries.size(), bias);
    else if (code_bytes >= 1024 * 1024)
      log::info("jit", "Background translation: no function entries in the image at {:#x} ({} MB of code): {}", bias, code_bytes >> 20, missing ? missing : "?");
    std::lock_guard lock(s.mutex);
    if (!s.images.insert(bias).second) continue;
    std::vector<std::uint64_t> merged;
    merged.reserve(s.roots.size() + entries.size());
    std::merge(s.roots.begin(), s.roots.end(), entries.begin(), entries.end(), std::back_inserter(merged));
    s.roots = std::move(merged);
    for (const auto pc : entries) {
      if (s.stopping.load(std::memory_order_relaxed)) return false;
      if (s.windows.contains(pc >> kWindowShift)) {
        if (s.roots_queued.insert(pc).second) push(s, {pc, true}, kNearRootLevel);
      } else {
        push(s, {pc, true}, kFarRootLevel);
      }
    }
  }
  return true;
}

// Worker, mutex held: moves descriptors guest threads reached into level 0.
void take_reached(State& s) {
  s.reached_any.store(false, std::memory_order_relaxed);
  for (auto& x : s.shards) {
    {
      std::lock_guard lock(x.mutex);
      if (x.reached.empty()) continue;
      s.reports.swap(x.reached);
    }
    for (const auto d : s.reports) {
      if (s.stopping.load(std::memory_order_relaxed)) return;
      // Repeated reaches still count towards the preferred mode for roots.
      const auto mode = d & ~kPcMask;
      const auto count = ++s.modes[mode];
      if (mode != s.mode && count > s.modes[s.mode]) s.mode = mode;
      const auto window = (d & kPcMask) >> kWindowShift;
      if (s.windows.insert(window).second) queue_window_roots(s, window);
      if (s.cache->explored(d) || !s.progress[d].reach()) continue;
      s.queue.push({d, false}, 0);
    }
    s.reports.clear();
  }
}

void work(unsigned index) {
#if VENTURE_JIT_PORTABLE_BLOCKS
  worker_thread = true;
  platform::lower_background_thread_priority();
  auto& s = state();
  if (s.stopping) return;
  std::unique_ptr<Cpu> cpu;
  try { cpu = cpu_backend().create_cpu(); } catch (const std::exception& e) {
    if (index == 0) {
      std::lock_guard lock(s.mutex);
      s.scanner_failed = true;
      s.prepared.notify_one();
    }
    log::warn("jit", "Background translation worker unavailable: {}", e.what());
    return;
  }
  std::vector<std::uint8_t> bytes;
  jit_backend::portable::PortableBlockView block;
  struct Translation {
    bool attempted = false, ok = false;
    std::uint64_t ns = 0;
  };
  const auto read_block = [&](std::uint64_t descriptor, Translation& translation) {
    using CopyResult = PortableBlockCache::CopyResult;
    const auto result = s.cache->try_copy(descriptor, bytes);
    if (result == CopyResult::invalid) return false;
    if (result == CopyResult::missing) {
      if (!s.cache->accepting() || !AddressSpace::get().is_guest_executable(descriptor & kPcMask)) return false;
      const auto begin = monotonic_ns();
      const bool ok = cpu->pretranslate(descriptor);
      translation = {true, ok, std::uint64_t(monotonic_ns() - begin)};
      if (!ok || !s.cache->copy(descriptor, bytes)) return false;
    }
    return jit_backend::portable::DeserializePortableBlock(bytes, block);
  };
  auto reported = monotonic_ns();
  std::int64_t now = 0;
  // Publish the completed block and claim the next one in a single
  // critical section. Reading or translating a block holds no queue lock.
  std::unique_lock lock(s.mutex);
  for (;;) {
    for (;;) {
      if (s.stopping) return;
      if (s.preparing && (s.limited() || s.drained())) {
        s.prepared.notify_one();
        return;
      }
      // Leave reached blocks in their bounded shards. Expanding them into queues or
      // scanning a large image can consume memory even before the first translation.
      if (memory_pressure::level() != memory_pressure::Level::normal) {
        if (index == 0 && !std::exchange(s.paused, true)) log::info("jit", "Background translation paused: memory pressure");
        s.waiting.fetch_add(1);
        s.wake.wait_for(lock, std::chrono::seconds(1));
        s.waiting.fetch_sub(1);
        continue;
      }
      if (index == 0 && std::exchange(s.paused, false)) log::info("jit", "Background translation resumed");
      if (s.reached_any.load(std::memory_order_relaxed)) {
        take_reached(s);
        if (s.stopping) return;
        if (s.preparing && s.queue.empty()) continue;
      }
      if (index == 0) now = monotonic_ns();
      if (index == 0 && now - s.scanned_ns > 2'000'000'000) {
        s.scanned_ns = now;
        lock.unlock();
        const bool complete = scan_images(s);
        lock.lock();
        if (complete) s.scanned = true;
        // Other workers may have gone to sleep during the scan.
        if (!s.queue.empty() && s.waiting.load(std::memory_order_relaxed)) s.wake.notify_all();
        continue;
      }
      // The cache writer is behind (a first launch translates faster than it writes): wait
      // for it below half the unwritten limit rather than have records dropped or held.
      if (!s.queue.empty() && s.cache->unwritten_bytes() > PortableBlockCache::kUnwrittenLimit / 2) {
        lock.unlock();
        const auto start = monotonic_ns();
        s.cache->wait_for_writer();
        const auto elapsed = monotonic_ns() - start;
        lock.lock();
        s.stats.writer_wait_ns += elapsed;
        continue;
      }
      if (!s.queue.empty() && s.can_claim()) break;
      // With no work left, all completed blocks have had their links explored.
      // Recorded in the cache file, so later runs skip reading those blocks again (an
      // unchanged run would otherwise walk the whole file to find the few new blocks).
      if (!s.preparing && index == 0 && s.stats.explored != s.marked_done &&
          !s.busy.load() && !s.reached_any.load(std::memory_order_relaxed) && now - s.marked_ns > kMarkInterval) {
        s.marked_ns = now;
        s.marked_done = s.stats.explored;
        s.cache->flush();  // the last translations' records come before the mark
        s.cache->mark_explored([&](std::uint64_t d) { return s.done(d); });
        continue;
      }
      s.waiting.fetch_add(1);
      s.wake.wait_for(lock, std::chrono::milliseconds(200));
      s.waiting.fetch_sub(1);
    }
    auto [item, level] = s.queue.pop();
    if (item.root) {
      item.value = (item.value & kPcMask) | s.mode;
      if (s.cache->explored(item.value)) continue;
      const auto [pos, fresh] = s.progress.try_emplace(item.value);
      if (!fresh) continue;
      pos->second.claim(false);
    } else if (!s.progress.at(item.value).claim(level == 0)) {
      continue;  // stale entry for a promoted successor
    }
    s.busy.fetch_add(1);
    lock.unlock();
    const auto descriptor = item.value;
    Translation translation;
    const bool ready = read_block(descriptor, translation);
    lock.lock();
    s.busy.fetch_sub(1);
    if (translation.attempted) {
      s.stats.translate_ns += translation.ns;
      ++(translation.ok ? s.stats.translated : s.stats.failed);
    }
    using Result = detail::BlockProgress::Result;
    const auto result = s.progress.at(descriptor).finish(ready);
    if (result == Result::failed) continue;
    if (result == Result::retry) {
      s.queue.push({descriptor, false}, 0);
      continue;
    }
    if (result == Result::promote) level = 0;
    ++s.stats.explored;
    for (const auto& link : block.links) push(s, {link.target, false}, level + 1);
    if (index == 0 && now - reported > 10'000'000'000) {
      reported = now;
      const auto stats = s.stats;
      const auto queued = s.queue.size();
      // Exploration state held in memory (flat containers: bucket_count is their slot count).
      const auto state_bytes = s.progress.bucket_count() * sizeof(decltype(s.progress)::value_type) +
                               (s.windows.bucket_count() + s.roots_queued.bucket_count() + s.reports.capacity() + s.roots.capacity()) * 8 +
                               queued * sizeof(Item);
      lock.unlock();
      log::info("jit", "Background translation: {} translated ({} ms), {} failed, {} explored, {} queued, state {} MiB, {} ms waiting for the cache writer",
                stats.translated, stats.translate_ns / 1'000'000, stats.failed, stats.explored, queued,
                state_bytes >> 20, stats.writer_wait_ns / 1'000'000);
      lock.lock();
    }
  }
#else
  (void)index;
#endif
}

void start() {
  // A third of the logical processors, at most 8: at background priority they take idle time, and a first
  // launch's blocks are ready sooner (8 instead of 2 on 24 threads: guest translations after the first eye
  // fell from 56k to 7.7k in Batman, hitch excess in North Star from 4.6 s to 2.0 s). Each costs a code cache.
  unsigned workers = std::clamp(platform::usable_cpu_count() / 3, 1u, 8u);
  auto& s = state();
  if (const auto* e = environment::getenv("VENTURE_JIT_AOT_WORKERS")) workers = unsigned(std::clamp(std::atoi(e), 1, int(s.workers.size())));
  for (unsigned i = 0; i < workers; ++i) {
    if (s.stopping) return;
    // call_once can retry after a partial failure to create the threads.
    if (!s.workers[i].joinable()) s.workers[i] = std::thread(work, i);
  }
  log::info("jit", "Background translation: {} workers", workers);
}
std::once_flag workers_started;
} // namespace

namespace {
// A guest thread's reached blocks, handed to the workers 64 at a time (or when it waits):
// one shard lock per batch instead of one per installed block.
struct Pending {
  std::array<std::uint64_t, 64> items;
  unsigned count = 0;
};
thread_local Pending pending;

void hand_over() noexcept {
  auto& s = state();
  const auto count = std::exchange(pending.count, 0u);
  // The last CPU can retire after shutdown. Do not start workers for its final batch.
  if (s.stopping) return;
  thread_local auto& shard = s.shards[s.next_shard.fetch_add(1, std::memory_order_relaxed) % s.shards.size()];
  try {
    std::call_once(workers_started, start);
    {
      std::lock_guard lock(shard.mutex);
      const auto room = kReachedLimit / s.shards.size() - std::min(shard.reached.size(), kReachedLimit / s.shards.size());
      shard.reached.insert(shard.reached.end(), pending.items.begin(), pending.items.begin() + std::min<std::size_t>(count, room));
    }
    // Read first: an unconditional exchange would keep the flag's cache line moving between cores.
    if (!s.reached_any.load(std::memory_order_relaxed) && !s.reached_any.exchange(true, std::memory_order_relaxed) &&
        s.waiting.load(std::memory_order_relaxed))
      s.wake.notify_one();
  } catch (...) {}
}
} // namespace

void reached(std::uint64_t descriptor) noexcept {
  if (worker_thread || !enabled()) return;
  pending.items[pending.count++] = descriptor;
  if (pending.count == pending.items.size()) hand_over();
}

bool has_pending_reached() noexcept {
  return pending.count != 0;
}

void flush_reached() noexcept {
  if (pending.count) hand_over();
}

std::vector<std::uint64_t> detail::function_entries(std::uint64_t hdr, std::uint64_t size, const std::vector<std::pair<std::uint64_t, std::uint64_t>>& code,
                                                    const std::vector<std::pair<std::uint64_t, std::uint64_t>>& segments) {
  std::vector<std::uint64_t> out;
  read_function_entries(hdr, size, Segments{code, segments}, out);
  return out;
}

void finish() noexcept {
  auto& s = state();
  s.stopping.store(true);
  // Synchronize with an in-flight start, or prevent one if we never needed a worker.
  std::call_once(workers_started, [] {});
  {
    // Do not lose the wake between a worker checking stopping and going to sleep.
    std::lock_guard lock(s.mutex);
    s.wake.notify_all();
  }
  // The busy count excludes startup, image scans and CPU teardown.
  for (auto& worker : s.workers) if (worker.joinable()) worker.join();
}

void stop() noexcept {
  // No lock: exit may run while another thread holds one (the logger's, with a worker waiting on it).
  auto& s = state();
  s.stopping.store(true);
  s.wake.notify_all();
  // A block takes well under a millisecond; a stuck worker never delays exit for long.
  for (int i = 0; i < 100 && s.busy.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
}

bool refresh(bool (*stop_requested)(void*), void* context, std::uint64_t block_limit, RefreshResult& result) noexcept {
  try {
    if (!enabled() || !JitBlockList::enabled()) return false;
    const auto cancelled = [&] { return stop_requested(context); };
    constexpr std::uint64_t budget = 128 * 1024;
    const auto hints = JitBlockList::refresh_hints(block_limit ? std::min(block_limit, budget) : budget, cancelled);
    result.hints = hints.size();
    auto* cache = state().cache;
    // One idle-priority JIT, created only on the first miss. Suppress the
    // normal callback which would start whole-image exploration workers.
    struct Restore { bool previous; ~Restore() { worker_thread = previous; } } restore{std::exchange(worker_thread, true)};
    std::unique_ptr<Cpu> cpu;
    for (const auto descriptor : hints) {
      if (cancelled() || !cache->accepting()) break;
      if (cache->contains(descriptor)) {
        ++result.cached;
        continue;
      }
      while (!cancelled() && cache->accepting()) {
        if (memory_pressure::level() != memory_pressure::Level::normal)
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        else if (cache->unwritten_bytes() > PortableBlockCache::kUnwrittenLimit / 2)
          cache->wait_for_writer();
        else
          break;
      }
      if (cancelled() || !cache->accepting()) break;
      if (!cpu) cpu = cpu_backend().create_cpu();
      if (AddressSpace::get().is_guest_executable(descriptor & kPcMask) && cpu->pretranslate(descriptor))
        ++result.translated;
      else
        ++result.failed;
    }
    cache->flush();
    return !cancelled() && cache->accepting();
  } catch (const std::exception& e) {
    log::warn("jit", "Refreshing translated code failed: {}", e.what());
    return false;
  }
}

bool prepare(bool (*stop_requested)(void*), void* context, std::uint64_t block_limit, PrepareResult& result) noexcept {
  try {
    if (!enabled()) return false;
    auto& s = state();
    {
      std::lock_guard lock(s.mutex);
      s.preparing = true;
      s.limit = block_limit;
    }
    std::call_once(workers_started, start);
    // Worker 0 scans the loaded images. Wait for the final worker to
    // finish, with a bounded check for the external stop request. Never
    // invoke the caller's cancellation callback under the worker lock.
    bool complete = false, limited = false;
    while (!stop_requested(context)) {
      std::unique_lock lock(s.mutex);
      if (!s.prepared.wait_for(lock, std::chrono::milliseconds(100), [&] {
            return s.stopping || s.scanner_failed || s.limited() || s.drained();
          })) continue;
      if (s.stopping || s.scanner_failed) break;
      limited = s.limited();
      complete = !limited;
      break;
    }
    finish();
    {
      std::lock_guard lock(s.mutex);
      s.cache->flush();
      // Only a finished pass may mark blocks explored: a stopped one still has successors queued.
      if (complete) s.cache->mark_explored([&](std::uint64_t d) { return s.done(d); });
    }
    result = {s.stats.translated, s.stats.failed, s.stats.explored, complete || limited, limited};
    return true;
  } catch (const std::exception& e) {
    finish();
    log::warn("jit", "Translation before the first launch failed: {}", e.what());
    return false;
  }
}
} // namespace venture::pretranslate
