// SPDX-License-Identifier: GPL-3.0-or-later
#include <doctest/doctest.h>

#include "common/environment.h"
#include "core/address_space.h"
#include "cpu/cpu.h"
#include "cpu/portable_cache.h"
#include "cpu/pretranslate.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string_view>

using namespace venture;

namespace {
std::int64_t process_time() {
#ifdef CLOCK_PROCESS_CPUTIME_ID
  timespec t{};
  if (!clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t))
    return std::int64_t(t.tv_sec) * 1'000'000'000 + t.tv_nsec;
#endif
  return -1;
}
} // namespace

// Each scenario has its own cache directory. Repeated reports model
// several JITs reaching the same block before the worker catches up.
TEST_CASE("background translation visits each reached block and its successor once") {
  constexpr unsigned count = 4096;
  const auto* scenario = environment::getenv("VENTURE_TEST_QUEUE");
  REQUIRE(scenario);
  const std::string_view test{scenario};
  if (test == "empty" || test == "cancelled") {
    bool cancelled = test == "cancelled";
    const auto stop = [](void* context) { return *static_cast<bool*>(context); };
    pretranslate::PrepareResult result;
    REQUIRE(pretranslate::prepare(stop, &cancelled, 0, result));
    CHECK(result.complete == !cancelled);
    CHECK_FALSE(result.limited);
    CHECK(result.explored == 0);
    CHECK(result.translated == 0);
    CHECK(result.failed == 0);
    return;
  }
  const bool deep = test == "deep" || test == "seed_deep";
  const unsigned visits = test == "once" || deep ? 1 : 4;
  auto& space = AddressSpace::get();
  const auto slot = space.library_slot("libpretranslate-queue.so", count * 16, kGuestPageSize);
  const auto pc = space.allocate_preferred(slot, count * 16, kProtRead | kProtWrite, "[pretranslate queue]");
  REQUIRE(pc);
  auto* words = g2h<std::uint32_t>(pc);
  for (unsigned i = 0; i < count; ++i) {
    words[2 * i] = 0xd2800000 | (i << 5); // mov x0,#i
    words[2 * i + 1] = 0x14000000 | (2 * count - 1); // b to matching successor
    words[2 * (count + i)] = 0x91000400; // add x0,x0,#1
    // In the deep walk each successor branches back to the next pair.
    // A single report must traverse every priority and saturate at 63.
    words[2 * (count + i) + 1] = deep && i + 1 < count
                                      ? 0x14000000 | ((1u - 2 * count) & 0x03ffffff)
                                      : 0xd65f03c0; // ret
  }
  REQUIRE(space.protect(pc, count * 16, kProtRead | kProtExec) == 0);
  auto* cache = PortableBlockCache::get();
  REQUIRE(cache);
  REQUIRE(cache->accepting());
  if (test == "seed" || test == "seed_deep") {
    // A separate process translates without starting the exploration
    // workers. The cached pass must still discover all successors.
    auto worker = cpu_backend().create_cpu();
    for (unsigned i = 0; i < 2 * count; ++i)
      REQUIRE(worker->pretranslate(pc + i * 8));
    cache->flush();
    space.free(pc);
    return;
  }
  const auto cpu = process_time();
  using Clock = std::chrono::steady_clock;
  auto start = Clock::now();
  for (unsigned pass = 0; pass < visits; ++pass)
    for (unsigned i = 0; i < (deep ? 1 : count); ++i)
      pretranslate::reached(pc + i * 8);
  pretranslate::flush_reached();
  pretranslate::PrepareResult result;
  const auto timeout = [](void* context) { return Clock::now() - *static_cast<Clock::time_point*>(context) > std::chrono::seconds(30); };
  REQUIRE(pretranslate::prepare(timeout, &start, 0, result));
  const auto end = process_time();
  const std::chrono::duration<double, std::milli> wall = Clock::now() - start;
  std::printf("PTQUEUE visits=%u blocks=%u compiled=%llu explored=%llu cpu_ms=%.3f wall_ms=%.3f\n",
              visits, 2 * count, static_cast<unsigned long long>(result.translated), static_cast<unsigned long long>(result.explored),
              cpu >= 0 && end >= cpu ? (end - cpu) / 1e6 : -1.0, wall.count());
  REQUIRE(result.complete);
  REQUIRE_FALSE(result.limited);
  REQUIRE(result.failed == 0);
  if (test == "cached" || deep) REQUIRE(result.translated == 0);
  REQUIRE(result.explored == 2 * count);
  for (unsigned i = 0; i < 2 * count; ++i)
    REQUIRE(cache->contains(pc + i * 8));
  space.free(pc);
}
