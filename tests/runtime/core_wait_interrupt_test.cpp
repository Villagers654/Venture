#include <doctest/doctest.h>
#include "core/error.h"
#include "core/thread_runtime.h"
#include "core/wait.h"
#include "platform/thread_priority.h"
#include "../async_wait.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

using namespace venture;

namespace {
bool registered(const GuestThread& guest, GuestAddr address) {
  const auto waiters = futex_wait_snapshot();
  return std::any_of(waiters.begin(), waiters.end(), [&](const auto& w) {
    return w.tid == guest.tid() && w.address == address && !w.woken;
  });
}
}

TEST_CASE("core wait interrupt targets one guest across shared futex words and sleep") {
  GuestThread waiting(170), other(171);
  std::array<std::uint32_t, 2> words{};
  const auto shared = h2g(&words[0]);
  const auto deadline = monotonic_ns() + 2 * test::hang_timeout_ns;
  std::atomic<int> unaffected{999};
  std::thread first([&] { unaffected = futex_wait(other, shared, 0, deadline, 2); });
  CHECK(test::wait_until([&] { return registered(other, shared); }));
  auto check_lookup = [&](unsigned expected_buckets) {
    if (!sync_census::enabled) return;
    const auto& visits = sync_census::metrics[sync_census::interrupt_buckets];
    const auto before = visits.load();
    interrupt_waits(waiting); // A notification alone must not complete the wait.
    CHECK(visits.load() - before == expected_buckets);
  };
  for (const auto address : {shared, h2g(&words[1]), GuestAddr{0}, shared}) {
    int result{};
    std::thread second([&] {
      result = address ? futex_wait(waiting, address, 0, -1, 1) : sleep_until(waiting, deadline);
    });
    CHECK(test::wait_until([&] { return registered(waiting, address); }));
    check_lookup(1);
    CHECK(futex_wake(shared, 1, 4) == 0);
    waiting.interrupt();
    second.join();
    CHECK(result == -err::kEINTR);
    CHECK_FALSE(registered(waiting, address));
    check_lookup(0);
    CHECK(registered(other, shared));
    CHECK(unaffected.load() == 999);
  }
  const auto woken = futex_wake(shared, 1, 2);
  if (woken != 1) other.interrupt();
  first.join();
  CHECK(woken == 1);
  CHECK(unaffected.load() == 0);
}

TEST_CASE("core wait interrupt during registration survives failed and timed waits") {
  GuestThread waiting(172);
  std::array<std::uint32_t, 2> words{};
  for (unsigned i = 0; i < 64; ++i) {
    const auto address = h2g(&words[i & 1]);
    REQUIRE(futex_wait(waiting, address, 1, -1) == -err::kEAGAIN);
    REQUIRE(futex_wait(waiting, address, 0, monotonic_ns() - 1) == -err::kETIMEDOUT);
    if (i % 4 == 0) waiting.interrupt();
    int result{};
    std::thread worker([&] {
      result = futex_wait(waiting, address, 0, monotonic_ns() + test::hang_timeout_ns);
    });
    if (i % 4 != 0) {
      if (i % 2) std::this_thread::yield();
      waiting.interrupt();
    }
    worker.join();
    REQUIRE(result == -err::kEINTR);
    CHECK(futex_wake(address, 1) == 0);
  }
}

TEST_CASE("core wait interrupt benchmark" * doctest::skip()) {
  GuestThread runnable(3000);
  auto measure = [](const char* name, unsigned parked, unsigned count, auto operation) {
    const auto cpu = platform::thread_cpu_cycles();
    const auto start = monotonic_ns();
    for (unsigned i = 0; i < count; ++i) operation();
    const auto elapsed = monotonic_ns() - start;
    const auto end_cpu = platform::thread_cpu_cycles();
    const auto scale = platform::thread_cycles_per_ns();
    std::printf("Futex %s parked %u iterations=%u ns_per_call=%.3f cpu_ns_per_call=%.3f\n",
        name, parked, count, double(elapsed) / count,
        cpu >= 0 && end_cpu >= cpu && scale > 0 ? (end_cpu - cpu) / scale / count : -1.);
  };
  // Reproduce the runnable-thread lookup with unrelated, page-spaced waiters.
  // Check registration and cleanup outside the measured interval.
  for (unsigned parked : {0u, 64u}) {
    constexpr unsigned stride = kGuestPageSize / sizeof(std::uint32_t);
    std::vector<std::uint32_t> words((parked + 1) * stride);
    std::vector<std::unique_ptr<GuestThread>> guests;
    std::vector<std::thread> workers;
    std::atomic<unsigned> succeeded{};
    for (unsigned i = 0; i < parked; ++i) {
      auto* guest = guests.emplace_back(std::make_unique<GuestThread>(2000 + i)).get();
      workers.emplace_back([&, i, guest] {
        if (!futex_wait(*guest, h2g(&words[i * stride]), 0, -1)) ++succeeded;
      });
    }
    if (parked) {
      CHECK(test::wait_until([&] {
        const auto waiters = futex_wait_snapshot();
        return std::count_if(waiters.begin(), waiters.end(), [&](const auto& w) {
          return w.address >= h2g(words.data()) && w.address < h2g(&words[parked * stride]);
        }) == parked;
      }));
    }
    const auto address = h2g(&words[parked * stride]);
    unsigned unexpected = 0;
    measure("lookup", parked, 100'000, [&] { interrupt_waits(runnable); });
    measure("interrupt", parked, 100'000, [&] { runnable.interrupt(); });
    runnable.interrupted.store(false);
    measure("wake", parked, 500'000, [&] { unexpected += futex_wake(address, 1) != 0; });
    measure("changed", parked, 200'000, [&] {
      unexpected += futex_wait(runnable, address, 1, -1) != -err::kEAGAIN;
    });
    unsigned woke = 0;
    for (unsigned i = 0; i < parked; ++i) {
      std::atomic_ref(words[i * stride]).store(1);
      woke += futex_wake(h2g(&words[i * stride]), 1);
    }
    for (auto& worker : workers) worker.join();
    CHECK(unexpected == 0);
    CHECK(woke == parked);
    CHECK(succeeded.load() == parked);
  }
  // Include a successful wait path, where publishing and clearing the
  // interrupted thread's location could add cost to an ordinary handoff.
  std::uint32_t word = 0;
  const auto address = h2g(&word);
  std::atomic<bool> done{};
  unsigned wakes = 0, failures = 0;
  std::thread waker([&] {
    while (!done.load()) {
      wakes += futex_wake(address, 1);
      std::this_thread::yield();
    }
  });
  constexpr unsigned iterations = 2'000;
  measure("handoff", 0, iterations, [&] {
    failures += futex_wait(runnable, address, 0, -1) != 0;
  });
  done.store(true);
  waker.join();
  CHECK(wakes == iterations);
  CHECK(failures == 0);
}
