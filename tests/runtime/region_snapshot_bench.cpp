#include <doctest/doctest.h>
#include "core/region_snapshot.h"
#include "platform/thread_priority.h"
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <map>
#include <thread>
#include <vector>

namespace {
using namespace venture;
using Clock = std::chrono::steady_clock;
using Regions = std::map<GuestAddr, MemoryRegion>;
constexpr GuestAddr page = kGuestPageSize;
constexpr unsigned count = 1024;

void report(const char* mode, unsigned readers, unsigned sample, unsigned operations, double wall, double cpu,
            std::size_t retired = 0) {
  std::printf("REGION %s%u %u %u %.3f %.3f %zu\n", mode, readers, sample, operations, wall / operations,
              cpu < 0 ? -1 : cpu / operations, retired);
}

void reads(RegionSnapshot& snapshot, unsigned readers, bool scatter, unsigned sample) {
  constexpr unsigned iterations = 131072;
  std::array<std::int64_t, 4> cpu{};
  std::array<unsigned, 4> allowed{};
  std::barrier<> ready(readers + 1);
  std::vector<std::thread> workers;
  for (unsigned t = 0; t < readers; ++t) {
    workers.emplace_back([&, t] {
      std::uint32_t state = 113 + t;
      unsigned found = 0;
      ready.arrive_and_wait();
      const auto begin = platform::thread_cpu_time_ns();
      for (unsigned i = 0; i < iterations; ++i) {
        // Sequential instruction reads, or mapped and unmapped addresses
        // scattered over the same layout.
        state = state * 1664525 + 1013904223;
        const GuestAddr p = scatter ? (state >> 21) * page : ((i / 256 + 17 * t) % count) * 2 * page + (i % 256) * 4;
        found += snapshot.permitted(p, 4, kProtExec);
      }
      const auto end = platform::thread_cpu_time_ns();
      cpu[t] = begin < 0 || end < begin ? -1 : end - begin;
      allowed[t] = found;
    });
  }
  const auto start = Clock::now();
  ready.arrive_and_wait();
  for (auto& w : workers) w.join();
  const std::chrono::duration<double, std::nano> elapsed = Clock::now() - start;
  double total = 0;
  for (unsigned t = 0; t < readers; ++t) {
    std::uint32_t state = 113 + t;
    unsigned expected = 0;
    for (unsigned i = 0; i < iterations; ++i) {
      state = state * 1664525 + 1013904223;
      expected += !scatter || !(state & (1u << 21));
    }
    REQUIRE(allowed[t] == expected);
    total = total < 0 || cpu[t] < 0 ? -1 : total + cpu[t];
  }
  report(scatter ? "scatter" : "fetch", readers, sample, iterations * readers, elapsed.count(), total);
}

void publish(RegionSnapshot& snapshot, Regions& regions, unsigned readers, unsigned sample) {
  std::atomic<bool> done{};
  std::atomic<unsigned> wrong{};
  std::barrier<> ready(readers + 1);
  std::vector<std::thread> workers;
  for (unsigned i = 0; i < readers; ++i)
    workers.emplace_back([&, i] {
      ready.arrive_and_wait();
      do {
        if (!snapshot.permitted(2 * i * page, 4, kProtExec) || snapshot.permitted((2 * i + 1) * page, 4, kProtRead))
          ++wrong;
      } while (!done.load(std::memory_order_relaxed));
    });
  const unsigned iterations = readers ? 128 : 2048;
  std::size_t peak = 0;
  ready.arrive_and_wait();
  const auto start = Clock::now();
  const auto cpu = platform::thread_cpu_time_ns();
  for (unsigned i = 0; i < iterations; ++i) {
    const auto p = (32 + (i % 128)) * 2 * page;
    regions.at(p).prot ^= kProtExec;
    snapshot.publish(regions, p, p + page);
    peak = std::max(peak, snapshot.retired());
  }
  const auto end = platform::thread_cpu_time_ns();
  const std::chrono::duration<double, std::nano> elapsed = Clock::now() - start;
  done.store(true, std::memory_order_relaxed);
  for (auto& w : workers) w.join();
  REQUIRE(wrong.load() == 0);
  report("publish", readers, sample, iterations, elapsed.count(), cpu < 0 || end < cpu ? -1 : end - cpu, peak);
}
}  // namespace

TEST_CASE("Region snapshot permission and publication costs" * doctest::skip()) {
  Regions regions;
  for (unsigned i = 0; i < count; ++i) {
    const auto p = 2 * i * page;
    regions.emplace(p, MemoryRegion{p, page, kProtRead | kProtExec, "", 0});
  }
  RegionSnapshot snapshot;
  snapshot.publish(regions);
  for (unsigned sample = 0; sample < 5; ++sample)
    for (unsigned readers : {1u, 4u}) {
      reads(snapshot, readers, false, sample);
      reads(snapshot, readers, true, sample);
    }
  for (unsigned sample = 0; sample < 5; ++sample)
    for (unsigned readers : {0u, 2u})
      publish(snapshot, regions, readers, sample);
}
