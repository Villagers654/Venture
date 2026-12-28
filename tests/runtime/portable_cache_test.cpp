// The JIT block cache (cpu/portable_cache.cpp) under concurrent stores, lookups and
// flushes beside its background writer. ctest runs this with VENTURE_JIT_PTC_DIR set
// to an empty directory, so the first batch also builds the file's dictionary.
#include <doctest/doctest.h>
#include "common/environment.h"
#include "cpu/portable_cache.h"
#include "cpu/cache_backlog.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <latch>
#include <string_view>
#include <thread>
#include <vector>

using namespace venture;
namespace {
// Far from any guest address, so nothing else in the process stores these.
constexpr std::uint64_t kBase = 0x5a00000000000000ull;
// A block's bytes: a size and content that depend only on its descriptor.
std::vector<std::uint8_t> block(std::uint64_t descriptor) {
  std::uint64_t x = descriptor * 0x9e3779b97f4a7c15ull;
  std::vector<std::uint8_t> bytes(64 + std::size_t(x % 1500));
  for (auto& b : bytes) {
    x ^= x >> 29;
    x *= 0xbf58476d1ce4e5b9ull;
    // Mostly repeated bytes, so records compress like real blocks.
    b = std::uint8_t((x >> 61) ? 0x90 : x >> 40);
  }
  return bytes;
}
bool same(std::pair<const std::uint8_t*, std::size_t> found, const std::vector<std::uint8_t>& expected) {
  return found.second == expected.size() && std::equal(expected.begin(), expected.end(), found.first);
}
}  // namespace

TEST_CASE("stores, lookups and flushes from many threads beside the background writer keep every block intact") {
  REQUIRE(environment::getenv("VENTURE_JIT_PTC_DIR"));
  auto* cache = PortableBlockCache::get();
  REQUIRE(cache);
  REQUIRE(cache->accepting());
  constexpr unsigned kStorers = 6, kFlushers = 3, kReaders = 4, kPerStorer = 6000;
  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> wrong{0}, found{0};
  std::vector<std::thread> threads;
  for (unsigned t = 0; t < kStorers; ++t)
    threads.emplace_back([&, t] {
      // Overlapping ranges: the same block is stored again while an earlier copy is being written.
      for (unsigned i = 0; i < kPerStorer; ++i) {
        const auto descriptor = kBase + (t / 2) * kPerStorer + i;
        const auto bytes = block(descriptor);
        cache->store(descriptor, bytes.data(), bytes.size());
      }
    });
  for (unsigned t = 0; t < kFlushers; ++t)
    threads.emplace_back([&] {
      while (!stop.load()) cache->flush();
    });
  for (unsigned t = 0; t < kReaders; ++t)
    threads.emplace_back([&, t] {
      std::vector<std::uint8_t> copied, buffer;
      for (std::uint64_t n = t; !stop.load(); n = n * 6364136223846793005ull + 1442695040888963407ull) {
        const auto descriptor = kBase + (n >> 33) % ((kStorers / 2) * kPerStorer);
        const auto expected = block(descriptor);
        if (const auto hit = cache->find(descriptor, buffer); hit.first) {
          found.fetch_add(1);
          if (!same(hit, expected)) wrong.fetch_add(1);
        }
        if (cache->copy(descriptor, copied) && copied != expected) wrong.fetch_add(1);
        (void)cache->contains(descriptor);
      }
    });
  for (unsigned t = 0; t < kStorers; ++t) threads[t].join();
  // Lookups and flushes go on a little after the last store.
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  stop = true;
  for (unsigned t = kStorers; t < threads.size(); ++t) threads[t].join();
  cache->flush();
  CHECK(wrong.load() == 0);
  CHECK(found.load() > 0);
  // The unwritten-bytes count (it bounds the writer's backlog) returns to zero, replaced copies included.
  CHECK(cache->unwritten_bytes() == 0);
  // Every block is in the file now, and reads back as stored.
  unsigned missing = 0, differ = 0;
  std::vector<std::uint8_t> buffer;
  for (std::uint64_t i = 0; i < (kStorers / 2) * kPerStorer; ++i) {
    const auto descriptor = kBase + i;
    const auto hit = cache->find(descriptor, buffer);
    if (!hit.first) ++missing;
    else if (!same(hit, block(descriptor))) ++differ;
  }
  CHECK(missing == 0);
  CHECK(differ == 0);
}

TEST_CASE("portable readers see the latest replacement while the writer flushes it") {
  auto* cache = PortableBlockCache::get();
  REQUIRE(cache);
  constexpr std::uint64_t descriptor = 0x6300000000000000ull;
  std::array<std::vector<std::uint8_t>, 65> versions;
  for (unsigned i = 0; i < versions.size(); ++i) versions[i] = block(descriptor + i);
  cache->store(descriptor, versions[0].data(), versions[0].size());
  cache->flush();
  std::vector<std::uint8_t> retained;
  const auto old = cache->find(descriptor, retained);
  REQUIRE(same(old, versions[0]));

  // Coordinate versions, but let reads and the transition from pending
  // to in-flight to written race. No reader may return the prior version.
  std::array<std::thread, 3> readers;
  std::barrier gate(readers.size() + 1);
  std::atomic<unsigned> wrong{0};
  for (auto& reader : readers) {
    reader = std::thread([&] {
      std::vector<std::uint8_t> buffer, copied;
      for (unsigned i = 1; i < versions.size(); ++i) {
        gate.arrive_and_wait();
        for (unsigned j = 0; j < 12; ++j) {
          if (!cache->contains(descriptor) || !same(cache->find(descriptor, buffer), versions[i]) ||
              !cache->copy(descriptor, copied) || copied != versions[i])
            ++wrong;
        }
        gate.arrive_and_wait();
      }
    });
  }
  for (unsigned i = 1; i < versions.size(); ++i) {
    cache->store(descriptor, versions[i].data(), versions[i].size());
    gate.arrive_and_wait();
    cache->flush();
    gate.arrive_and_wait();
  }
  for (auto& reader : readers) reader.join();
  CHECK(wrong.load() == 0);
  CHECK(same(old, versions[0]));
}

TEST_CASE("portable lookups retain private results across repeated prefix and direct decodes") {
  auto* cache = PortableBlockCache::get();
  REQUIRE(cache);
  constexpr std::uint64_t first = 0x6100000000000000ull;
  constexpr std::array<std::size_t, 5> sizes{1, 512, 16383, 16384, 16385};
  std::array<std::vector<std::uint8_t>, sizes.size()> expected;
  for (unsigned i = 0; i < sizes.size(); ++i) {
    auto& bytes = expected[i];
    bytes = block(first + i);
    bytes.resize(sizes[i], std::uint8_t(17 + i));
    cache->store(first + i, bytes.data(), bytes.size());
  }
  cache->flush();
  // Another caller (including a concurrent pretranslator) must not be
  // able to change the last result retained by a guest CPU.
  std::vector<std::uint8_t> retained;
  const auto previous = cache->find(first + 3, retained);
  REQUIRE(same(previous, expected[3]));
  std::atomic<unsigned> failures{0};
  std::array<std::thread, 6> readers;
  for (unsigned i = 0; i < readers.size(); ++i) {
    readers[i] = std::thread([&, i] {
      std::vector<std::uint8_t> buffer, copy;
      for (unsigned j = 0; j < 1000; ++j) {
        const auto k = (i + j) % sizes.size();
        if (!same(cache->find(first + k, buffer), expected[k]) ||
            !cache->copy(first + k, copy) || copy != expected[k])
          ++failures;
      }
    });
  }
  for (auto& reader : readers) reader.join();
  CHECK(failures.load() == 0);
  CHECK(same(previous, expected[3]));
}

// Guest code runs during host-thread exit: an adopted thread's guest TLS destructors run from a
// thread_local destructor, after the thread_locals constructed later on that thread are gone. A
// translation then looks its block up here; when find decoded into a thread_local buffer of its
// own, that buffer was already freed and the decode wrote 1 MiB into freed heap memory.
namespace {
constexpr std::uint64_t kExit = 0x5c00000000000000ull;
constexpr std::size_t kExitSizes[2] = {std::size_t(1) << 20, (std::size_t(1) << 20) + 4096};
std::vector<std::uint8_t> large_block(std::uint64_t descriptor) {
  auto bytes = block(descriptor);
  bytes.resize(kExitSizes[descriptor - kExit], 0x90);
  return bytes;
}
struct LookupAtExit {
  PortableBlockCache* cache = nullptr;
  bool* intact = nullptr;
  std::vector<std::uint8_t> buffer;
  ~LookupAtExit() {
    if (cache) *intact = same(cache->find(kExit + 1, buffer), large_block(kExit + 1));
  }
};
}  // namespace

TEST_CASE("a lookup from a thread_local destructor during thread exit decodes intact blocks") {
  auto* cache = PortableBlockCache::get();
  REQUIRE(cache);
  for (const std::uint64_t d : {kExit, kExit + 1}) {
    const auto bytes = large_block(d);
    cache->store(d, bytes.data(), bytes.size());
  }
  cache->flush();
  bool early = false, intact = false;
  std::thread([&] {
    // Constructed before the thread's first lookup, so destroyed after anything that lookup creates.
    thread_local LookupAtExit at_exit;
    at_exit.cache = cache;
    at_exit.intact = &intact;
    std::vector<std::uint8_t> buffer;
    early = same(cache->find(kExit, buffer), large_block(kExit));
  }).join();
  CHECK(early);
  CHECK(intact);
}

// Explored marks across runs: ctest runs these three in order, each in its own process
// on the same directory (the cache opens its file once per process).
namespace {
constexpr std::uint64_t kMarked = 0x5b00000000000000ull;
constexpr unsigned kFirst = 100, kLater = 10;
void store_range(PortableBlockCache* cache, std::uint64_t from, std::uint64_t to) {
  for (auto d = from; d < to; ++d) {
    const auto bytes = block(d);
    cache->store(d, bytes.data(), bytes.size());
  }
  cache->flush();
}
unsigned intact(PortableBlockCache* cache, std::uint64_t from, std::uint64_t to) {
  unsigned n = 0;
  std::vector<std::uint8_t> buffer;
  for (auto d = from; d < to; ++d) n += same(cache->find(d, buffer), block(d));
  return n;
}
}  // namespace

TEST_CASE("explored marks 1: a mark covers the explored records written before it" * doctest::skip()) {
  auto* cache = PortableBlockCache::get();
  REQUIRE(cache);
  store_range(cache, kMarked, kMarked + kFirst);
  // Odd records are not explored yet: the mark lists them.
  CHECK(cache->mark_explored([](std::uint64_t d) { return d % 2 == 0; }));
  store_range(cache, kMarked + kFirst, kMarked + kFirst + kLater);
  // Nothing newly explored: no mark.
  CHECK_FALSE(cache->mark_explored([](std::uint64_t) { return false; }));
  // Only an earlier run's marks count.
  for (auto d = kMarked; d < kMarked + kFirst + kLater; ++d) CHECK_FALSE(cache->explored(d));
  CHECK(intact(cache, kMarked, kMarked + kFirst + kLater) == kFirst + kLater);
}

TEST_CASE("explored marks 2: the next run skips covered records and marks the rest" * doctest::skip()) {
  auto* cache = PortableBlockCache::get();
  REQUIRE(cache);
  unsigned even = 0, odd = 0, later = 0;
  for (auto d = kMarked; d < kMarked + kFirst; ++d) (d % 2 ? odd : even) += cache->explored(d);
  for (auto d = kMarked + kFirst; d < kMarked + kFirst + kLater; ++d) later += cache->explored(d);
  CHECK(even == kFirst / 2);
  CHECK(odd == 0);
  CHECK(later == 0);
  // The marks sit between records without hiding any.
  CHECK(intact(cache, kMarked, kMarked + kFirst + kLater) == kFirst + kLater);
  // The rest is explored now, and one more record written after this run's mark stays out.
  std::vector<std::uint64_t> asked;
  CHECK(cache->mark_explored([&](std::uint64_t d) { asked.push_back(d); return true; }));
  // Only what no mark covered yet is asked about: the odd ones and the later ones.
  CHECK(asked.size() == kFirst / 2 + kLater);
  store_range(cache, kMarked + kFirst + kLater, kMarked + kFirst + kLater + 1);
}

TEST_CASE("explored marks 3: the last mark counts" * doctest::skip()) {
  auto* cache = PortableBlockCache::get();
  REQUIRE(cache);
  unsigned explored = 0;
  for (auto d = kMarked; d < kMarked + kFirst + kLater; ++d) explored += cache->explored(d);
  CHECK(explored == kFirst + kLater);
  CHECK_FALSE(cache->explored(kMarked + kFirst + kLater));
  CHECK(intact(cache, kMarked, kMarked + kFirst + kLater + 1) == kFirst + kLater + 1);
}

TEST_CASE("cache writer handoff" * doctest::skip()) {
  using Clock = std::chrono::steady_clock;
  using Backlog = venture::detail::CacheBacklog;
  Backlog backlog;
  CHECK(backlog.wait_for_room());
  // Concurrent stores cross the writer threshold, including a replacement.
  backlog.replace(0, Backlog::kBatch - 4);
  std::barrier start(5);
  std::array<std::thread, 4> threads;
  for (auto& t : threads) t = std::thread([&] {
    start.arrive_and_wait();
    backlog.replace(1, 2);
  });
  start.arrive_and_wait();
  backlog.wait_for_batch();
  for (auto& t : threads) t.join();
  REQUIRE(backlog.bytes() == Backlog::kBatch);
  backlog.wait_for_batch();  // already ready
  backlog.replace(0, Backlog::kResume - Backlog::kBatch + 1);
  CHECK_FALSE(backlog.wait_for_room());  // no drain, return to check cancellation
  backlog.replace(2, 1);
  CHECK(backlog.wait_for_room());
  REQUIRE(backlog.bytes() == Backlog::kResume);

  // Simulate different batch completion times within a polling interval.
  // Measure from drain to last worker awake, excluding simulated I/O.
  constexpr unsigned rounds = 15;
  std::array<Clock::time_point, 4> resumed;
  std::array<double, rounds> delay;
  for (unsigned i = 0; i < threads.size(); ++i) threads[i] = std::thread([&, i] {
    for (unsigned j = 0; j < rounds; ++j) {
      start.arrive_and_wait();
      while (backlog.bytes() > Backlog::kResume) backlog.wait_for_room();
      resumed[i] = Clock::now();
      start.arrive_and_wait();
    }
  });
  for (unsigned j = 0; j < rounds; ++j) {
    backlog.replace(0, 1);
    start.arrive_and_wait();
    std::this_thread::sleep_for(std::chrono::milliseconds(1 + (j % 5) * 2));
    const auto drained = Clock::now();
    backlog.replace(1, 0);
    start.arrive_and_wait();
    delay[j] = std::chrono::duration<double, std::micro>(*std::max_element(resumed.begin(), resumed.end()) - drained).count();
    CHECK(backlog.bytes() == Backlog::kResume);
  }
  for (auto& t : threads) t.join();
  backlog.replace(Backlog::kResume, 0);
  CHECK(backlog.bytes() == 0);
  std::sort(delay.begin(), delay.end());
  std::printf("cache-handoff workers=%zu rounds=%u median_us=%.3f max_us=%.3f\n", threads.size(), rounds, delay[rounds / 2], delay.back());
}

// Each reader walks a different permutation of the same guest PCs. Measure
// hits separately from nearby misses, both before and after reopening the file.
template<class F>
static void lookup_benchmark(const char* state, const char* op, unsigned count, F check) {
  using Clock = std::chrono::steady_clock;
  for (const unsigned workers : {1u, 2u, 4u}) {
    std::latch ready(workers), start(1);
    std::array<unsigned, 4> passed{};
    std::array<std::jthread, 4> threads;
    try {
      for (unsigned i = 0; i < workers; ++i) {
        threads[i] = std::jthread([&, i] {
          std::vector<std::uint8_t> out;
          check(i, out);
          ready.count_down();
          start.wait();
          unsigned valid = 0;
          for (unsigned j = 0; j < count; ++j) {
            const unsigned index = (j * 40503u + i * 1049u) & (count - 1);
            valid += check(index, out);
          }
          passed[i] = valid;
        });
      }
    } catch (...) {
      start.count_down();
      throw;
    }
    ready.wait();
    const auto t = Clock::now();
    start.count_down();
    for (unsigned i = 0; i < workers; ++i) threads[i].join();
    const auto ns = std::chrono::duration<double, std::nano>(Clock::now() - t).count();
    for (unsigned i = 0; i < workers; ++i) REQUIRE(passed[i] == count);
    std::printf("lookup case=%s_%s%u queries=%u ns=%.3f\n", state, op, workers,
                workers * count, ns / (workers * count));
  }
}

// Separate processes write and reopen one game cache. Look up a sparse
// working set first, then every block in a deterministic permutation.
TEST_CASE("portable index replay" * doctest::skip()) {
  using Clock = std::chrono::steady_clock;
  const auto* phase = environment::getenv("VENTURE_TEST_INDEX_PHASE");
  REQUIRE(phase);
  REQUIRE(environment::getenv("VENTURE_JIT_PTC_DIR"));
  const auto* large = environment::getenv("VENTURE_TEST_LARGE_INDEX");
  const unsigned count = large && std::string_view(large) == "1" ? 524288 : 65536;
  constexpr unsigned sample_count = 1024;
  constexpr std::uint64_t first = 0x6200000000000000ull;
  std::array<std::vector<std::uint8_t>, sample_count> samples;
  for (unsigned i = 0; i < sample_count; ++i) samples[i] = block(first + i);
  const auto started = Clock::now();
  auto* cache = PortableBlockCache::get();
  const auto opened = Clock::now();
  REQUIRE(cache);
  const auto elapsed = [](auto a, auto b) { return std::chrono::duration<double, std::micro>(b - a).count(); };
  const std::string_view mode{phase};
  if (mode == "lookup" || mode == "reopen") {
    REQUIRE(cache->accepting());
    const auto pc = [](unsigned i) { return first + 32ull * i + (std::uint64_t(i & 3) << 56); };
    const auto misses = [&](const char* state) {
      lookup_benchmark(state, "absent", count, [&](unsigned i, auto&) {
        return !cache->contains(pc(i) + 4);
      });
      lookup_benchmark(state, "missing", count, [&](unsigned i, auto& out) {
        return cache->try_copy(pc(i) + 4, out) == PortableBlockCache::CopyResult::missing;
      });
      lookup_benchmark(state, "miss", count, [&](unsigned i, auto& out) {
        const auto [bytes, size] = cache->find(pc(i) + 4, out);
        return !bytes && size == 0;
      });
    };
    if (mode == "lookup") {
      misses("empty");
      // A pretranslator probes for the block, stores a translation on a
      // miss and immediately copies it to inspect the successor PCs.
      std::vector<std::uint8_t> out;
      unsigned checked = 0;
      const auto begin = Clock::now();
      for (unsigned i = 0; i < count; ++i) {
        const auto& bytes = samples[i % sample_count];
        const bool missing = cache->try_copy(pc(i), out) == PortableBlockCache::CopyResult::missing;
        cache->store(pc(i), bytes.data(), bytes.size());
        checked += missing && cache->copy(pc(i), out) && out == bytes;
        if ((i + 1) % 16384 == 0) cache->flush();
      }
      cache->flush();
      const auto end = Clock::now();
      REQUIRE(checked == count);
      REQUIRE(cache->unwritten_bytes() == 0);
      std::printf("lookup case=populate1 queries=%u ns=%.3f\n", count, elapsed(begin, end) * 1000 / count);
    }
    const auto* state = mode == "lookup" ? "written" : "reopen";
    misses(state);
    lookup_benchmark(state, "present", count, [&](unsigned i, auto&) {
      return cache->contains(pc(i));
    });
    lookup_benchmark(state, "hit", count, [&](unsigned i, auto& out) {
      return same(cache->find(pc(i), out), samples[i % sample_count]);
    });
    if (mode == "reopen") {
      // Replace startup entries and add new entries, including key zero.
      // On the second round every key already has a written copy. A
      // membership hit must never stand in for looking up the newest bytes.
      constexpr unsigned keys = 4096;
      const auto key = [&](unsigned i) { return i % 2 ? pc(i) : std::uint64_t(i) << 12; };
      REQUIRE_FALSE(cache->contains(0));
      for (unsigned round = 1; round <= 2; ++round) {
        const auto valid = [&](unsigned i, auto& out) {
          return cache->contains(key(i)) && !cache->contains(key(i) + 4) &&
                 same(cache->find(key(i), out), samples[(i + round) % sample_count]);
        };
        std::array<unsigned, 4> passed{};
        std::array<std::jthread, 4> producers;
        for (unsigned t = 0; t < producers.size(); ++t) {
          producers[t] = std::jthread([&, t] {
            std::vector<std::uint8_t> out;
            for (unsigned i = t; i < keys; i += producers.size()) {
              const auto& bytes = samples[(i + round) % sample_count];
              cache->store(key(i), bytes.data(), bytes.size());
              passed[t] += valid(i, out);
            }
          });
        }
        for (auto& producer : producers) producer.join();
        for (auto n : passed) REQUIRE(n == keys / producers.size());
        cache->flush();
        std::vector<std::uint8_t> out;
        for (unsigned i = 0; i < keys; ++i) REQUIRE(valid(i, out));
      }
    }
    return;
  }
  if (mode == "pressure" || mode == "drained") {
    // Four producers submit about 150 MiB through the real writer, observing
    // the same high water mark as pretranslation. Reopen every record.
    constexpr unsigned records = 196608;
    if (mode == "drained") {
      std::vector<std::uint8_t> out;
      unsigned hits = 0;
      for (unsigned i = 0; i < records; ++i)
        hits += cache->copy(first + i, out) && out == samples[i % sample_count];
      REQUIRE(hits == records);
      return;
    }
    REQUIRE(cache->accepting());
    std::array<unsigned, 4> waits{};
    std::array<std::thread, 4> producers;
    const auto start = Clock::now();
    for (unsigned t = 0; t < producers.size(); ++t)
      producers[t] = std::thread([&, t] {
        for (unsigned i = t; i < records; i += producers.size()) {
          while (cache->unwritten_bytes() > PortableBlockCache::kUnwrittenLimit / 2 && cache->accepting()) {
            ++waits[t];
            cache->wait_for_writer();
          }
          const auto& b = samples[i % sample_count];
          cache->store(first + i, b.data(), b.size());
        }
      });
    for (auto& t : producers) t.join();
    const auto stored = Clock::now();
    cache->flush();
    const auto end = Clock::now();
    REQUIRE(cache->accepting());
    REQUIRE(cache->unwritten_bytes() == 0);
    unsigned count_waits = 0;
    for (auto n : waits) count_waits += n;
    std::printf("cache-pressure workers=4 waits=%u store_ms=%.3f total_ms=%.3f\n",
                count_waits, elapsed(start, stored) / 1000, elapsed(start, end) / 1000);
    return;
  }
  if (mode == "writer" || mode == "written") {
    REQUIRE(cache->accepting());
    // Stay below the background writer's 32 MiB wake threshold for
    // each round. A timer or a slow runner may still flush early.
    constexpr unsigned records = 16384;
    for (unsigned workers : {1u, 4u}) {
      const auto key = first + workers * records;
      std::vector<std::uint8_t> buffer;
      const auto lookup = [&] {
        unsigned hits = 0;
        for (unsigned j = 0; j < records; ++j) {
          const unsigned i = (j * 197) % records;
          const auto& b = samples[(i + (i % 8 ? 0 : 5)) % sample_count];
          hits += cache->copy(key + i, buffer) && buffer == b;
        }
        return hits;
      };
      if (mode == "written") {
        REQUIRE(lookup() == records);
        continue;
      }
      const auto store = [&](unsigned worker) {
        for (unsigned i = worker; i < records; i += workers) {
          const auto& b = samples[i % sample_count];
          cache->store(key + i, b.data(), b.size());
        }
      };
      const auto begin = Clock::now();
      if (workers == 1) {
        store(0);
      } else {
        std::array<std::thread, 4> producers;
        for (unsigned i = 0; i < workers; ++i) producers[i] = std::thread(store, i);
        for (auto& t : producers) t.join();
      }
      const auto stored = Clock::now();
      // Replace a subset with both larger and smaller payloads.
      for (unsigned i = 0; i < records; i += 8) {
        const auto& b = samples[(i + 5) % sample_count];
        cache->store(key + i, b.data(), b.size());
      }
      const auto replaced = Clock::now();
      const unsigned pending = lookup();
      const auto copied = Clock::now();
      cache->flush();
      const auto flushed = Clock::now();
      const unsigned written = lookup();
      const auto read = Clock::now();
      REQUIRE(pending == records);
      REQUIRE(written == records);
      REQUIRE(cache->unwritten_bytes() == 0);
      const auto ns = [&](auto a, auto b) { return elapsed(a, b) * 1000 / records; };
      std::printf("PTWRITE case=workers%u records=%u store=%.2f replace=%.2f copy=%.2f flush=%.2f total=%.2f read=%.2f\n",
                  workers, records, ns(begin, stored), ns(stored, replaced) * 8, ns(replaced, copied),
                  ns(copied, flushed), ns(begin, flushed), ns(flushed, read));
    }

    // Two maximum-size records in odd shards exceed the helper's
    // worst-case space per record. Neither may be dropped or truncated.
    constexpr std::uint64_t huge = 0x6300000000000000ull;
    std::vector<std::uint8_t> payload(4u << 20), buffer;
    if (mode == "writer") {
      for (unsigned i = 0; i < 2; ++i) {
        payload.front() = std::uint8_t(i + 1);
        payload.back() = std::uint8_t(253 - i);
        cache->store(huge + i, payload.data(), payload.size());
      }
      cache->flush();
    }
    for (unsigned i = 0; i < 2; ++i) {
      payload.front() = std::uint8_t(i + 1);
      payload.back() = std::uint8_t(253 - i);
      REQUIRE(cache->copy(huge + i, buffer));
      REQUIRE(buffer == payload);
    }
    REQUIRE(cache->unwritten_bytes() == 0);
    return;
  }
  if (mode == "write") {
    REQUIRE(cache->accepting());
    const auto begin = Clock::now();
    for (unsigned i = 0; i < count; ++i) {
      const auto& b = samples[i % sample_count];
      cache->store(first + i, b.data(), b.size());
      if ((i + 1) % 16384 == 0) cache->flush();
    }
    REQUIRE(cache->mark_explored([](auto) { return true; }));
    // A duplicate after the exploration mark must replace just this entry.
    cache->store(first, samples[1].data(), samples[1].size());
    cache->flush();
    std::printf("index write_us=%.2f\n", elapsed(begin, Clock::now()));
    REQUIRE(cache->unwritten_bytes() == 0);
    return;
  }
  std::vector<std::uint8_t> buffer;
  const auto replay = [&](unsigned n) {
    unsigned hits = 0;
    for (unsigned i = 0; i < n; ++i) {
      const auto index = i * 197 % count;
      const auto& expected = samples[index == 0 ? 1 : index % sample_count];
      hits += same(cache->find(first + index, buffer), expected);
    }
    return hits;
  };
  if (mode == "read") {
    const auto sparse = replay(sample_count);
    const auto touched = Clock::now();
    const auto hits = replay(count);
    const auto done = Clock::now();
    REQUIRE(sparse == sample_count);
    REQUIRE(hits == count);
    CHECK_FALSE(cache->explored(first));
    CHECK(cache->explored(first + 1));
    CHECK(cache->try_copy(first + count, buffer) == PortableBlockCache::CopyResult::missing);
    CHECK(cache->try_copy(first, buffer) == PortableBlockCache::CopyResult::copied);
    CHECK(buffer == samples[1]);
    unsigned copies = 0;
    const auto begin = Clock::now();
    for (unsigned i = 0; i < count; ++i) {
      const auto index = i * 197 % count;
      const auto& expected = samples[index == 0 ? 1 : index % sample_count];
      copies += cache->try_copy(first + index, buffer) == PortableBlockCache::CopyResult::copied && buffer == expected;
    }
    const auto copied = Clock::now();
    REQUIRE(copies == count);
    std::printf("PTPROBE case=warm entries=%u ns=%.2f\n", count, elapsed(begin, copied) * 1000 / count);
    std::printf("index entries=%u open_us=%.2f sparse_us=%.2f replay_us=%.2f\n",
                count, elapsed(started, opened), elapsed(opened, touched), elapsed(touched, done));
    return;
  }
  REQUIRE((mode == "torn" || mode == "damaged"));
  // The last group holds only the replacement. A partial group cannot
  // supersede the older complete block, and an intact neighbor stays usable.
  CHECK(same(cache->find(first + 1, buffer), samples[1]));
  if (mode == "torn") {
    CHECK(cache->explored(first));
    CHECK(same(cache->find(first, buffer), samples[0]));
    cache->store(first, samples[1].data(), samples[1].size());
    cache->flush();
  } else {
    CHECK_FALSE(cache->find(first, buffer).first);
    CHECK(cache->contains(first));
    CHECK(cache->try_copy(first, buffer) == PortableBlockCache::CopyResult::invalid);
    CHECK_FALSE(cache->copy(first, buffer));
  }
}
