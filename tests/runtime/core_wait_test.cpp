#include <doctest/doctest.h>
#include "core/thread_runtime.h"
#include "core/wait.h"
#include "platform/timed_wait.h"
#include "platform/thread_priority.h"
#include "common/environment.h"
#include "core/error.h"
#include "core/futex_metrics.h"
#include "core/signals.h"
#include "core/hle_runtime.h"
#include "wait_test_support.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <climits>
#include <cstdio>
#include <mutex>
#include <thread>
#include "../async_wait.h"

using namespace venture;
TEST_CASE("core futex registered wake without word change preserves exact count and bitset") {
  alignas(4) std::uint32_t word = 7;
  GuestThread waiting(169);
  constexpr unsigned count = 200;
  std::atomic<unsigned> entered{0}, finished{0};
  std::atomic<int> failure{0};
  std::thread worker([&] {
    for (unsigned i = 1; i <= count; ++i) {
      entered.store(i, std::memory_order_release);
      const auto result = futex_wait(waiting, h2g(&word), 7, monotonic_ns() + 2 * venture::test::hang_timeout_ns, 2);
      if (result) { failure.store(result); break; }
      finished.store(i, std::memory_order_release);
    }
  });
  unsigned wakes = 0;
  for (unsigned i = 1; i <= count; ++i) {
    const auto end = monotonic_ns() + venture::test::hang_timeout_ns;
    while (entered.load(std::memory_order_acquire) < i && !failure.load() && monotonic_ns() < end) test::wait_pause();
    // Exercise near-immediate and delayed notification while the
    // guest word remains unchanged. A bitset mismatch must never satisfy it.
    const auto at = monotonic_ns() + (i % 3 == 0 ? 20'000 : i % 3 == 1 ? 1'000 : 5'000);
    while (monotonic_ns() < at) test::wait_pause();
    CHECK(futex_wake(h2g(&word), 0, 2) == 0);
    CHECK(futex_wake(h2g(&word), 1, 1) == 0);
    int woke = 0;
    while (!woke && !failure.load() && monotonic_ns() < end) { woke = futex_wake(h2g(&word), 1, 2); test::wait_pause(); }
    wakes += woke;
    if (!woke || failure.load()) { waiting.interrupt(); break; }
  }
  worker.join();
  INFO("entered=", entered.load(), " finished=", finished.load(), " wakes=", wakes,
       " wait failure=", failure.load());
  CHECK(failure.load() == 0);
  CHECK(finished.load() == count);
  CHECK(wakes == count);
  CHECK(word == 7);
  CHECK(futex_wake(h2g(&word), 1, 2) == 0);
}
TEST_CASE("core futex wake count preserves other bitsets on the same word") {
  alignas(4) std::uint32_t word = 7;
  GuestThread first(166), second(167), other(168);
  std::array<GuestThread*, 3> guests{&first, &second, &other};
  std::array<std::thread, 3> workers;
  std::array<std::atomic<int>, 3> results;
  for (unsigned i = 0; i < 3; ++i) {
    results[i] = 999;
    workers[i] = std::thread([&, i] {
      results[i] = futex_wait(*guests[i], h2g(&word), 7,
                             monotonic_ns() + 2 * venture::test::hang_timeout_ns, i == 2 ? 2 : 1);
    });
  }
  unsigned woke = 0;
  const auto end = monotonic_ns() + venture::test::hang_timeout_ns;
  CHECK(futex_wake(h2g(&word), 0) == 0);
  CHECK(futex_wake(h2g(&word), 3, 4) == 0);
  while (woke < 2 && monotonic_ns() < end) {
    woke += futex_wake(h2g(&word), 2 - woke, 1);
    std::this_thread::yield();
  }
  CHECK(woke == 2);
  CHECK(results[2] == 999);
  int last = 0;
  while (!last && monotonic_ns() < end) {
    last = futex_wake(h2g(&word), 1, 2);
    std::this_thread::yield();
  }
  CHECK(last == 1);
  INFO("bitset 1 wakes=", woke, " bitset 2 wakes=", last,
       " results=", results[0].load(), ",", results[1].load(), ",", results[2].load());
  for (unsigned i = 0; i < 3; ++i) {
    if (results[i] == 999) guests[i]->interrupt();
    workers[i].join();
    CHECK(results[i] == 0);
  }
}

TEST_CASE("core futex value, timeout, bitset wake and interrupt") {
  alignas(4) std::uint32_t word = 7;
  GuestThread current(60);
  CHECK(futex_wait(current, h2g(&word), 6, -1) == -err::kEAGAIN);
  CHECK(futex_wait(current, h2g(&word), 7, monotonic_ns() + 2'000'000) == -err::kETIMEDOUT);
  CHECK(futex_wait(current, h2g(&word), 7, -1, 0) == -err::kEINVAL);
  CHECK(futex_wait(current, h2g(&word), 7, monotonic_ns() - 1) == -err::kETIMEDOUT);
  CHECK(sleep_until(current, monotonic_ns() - 1) == 0);
  // Sub-millisecond deadlines must not be rounded down to an early timeout.
  for (int i = 0; i < 3; ++i) {
    const auto end = monotonic_ns() + 100'000;
    CHECK(sleep_until(current, end) == 0);
    CHECK(monotonic_ns() >= end);
  }
  // A rounded native timeout must retry the fractional tail, not finish early.
  const auto fractional_end = monotonic_ns() + 3'500'000;
  CHECK(sleep_until(current, fractional_end) == 0);
  CHECK(monotonic_ns() >= fractional_end);
  GuestThread waiting(61);
  std::atomic<bool> entered{false};
  std::atomic<int> result{999};
  std::thread worker([&] {
    entered = true;
    result = futex_wait(waiting, h2g(&word), 7, monotonic_ns() + 2 * venture::test::hang_timeout_ns, 2);
    // A notification must not satisfy the next predicate when the same host
    // thread switches from a long wait to a sub-millisecond timeout.
    const auto end = monotonic_ns() + 100'000;
    CHECK(futex_wait(waiting, h2g(&word), 7, end, 2) == -err::kETIMEDOUT);
    CHECK(monotonic_ns() >= end);
  });
  // Wake retries are the enrollment condition; a pre-call flag is not proof
  // that the worker reached futex_wait on a loaded host.
  CHECK(futex_wake(h2g(&word), 1, 1) == 0);
  int woke = 0;
  auto deadline = monotonic_ns() + venture::test::hang_timeout_ns;
  while (!woke && result == 999 && monotonic_ns() < deadline) { woke = futex_wake(h2g(&word), 1, 2); std::this_thread::yield(); }
  CHECK(woke == 1);
  if (!woke) waiting.interrupt();
  worker.join();
  INFO("worker entered=", entered.load(), " woke=", woke, " result=", result.load());
  CHECK(result == 0);
  std::thread sleeper([&] { result = sleep_until(waiting, monotonic_ns() + 2 * venture::test::hang_timeout_ns); });
  waiting.interrupt(); // Also exercises interrupt-before-enqueue.
  sleeper.join(); CHECK(result == -err::kEINTR);
}

TEST_CASE("Timed waits of a few milliseconds end near their deadline, and a notification ends one at once") {
  // Windows 11 rounds a condition variable's millisecond timeout to the
  // process's 15.6 ms timer tick: a 2 ms wait came back 13 ms late.
  venture::platform::TimedWait wait;
  std::mutex mutex;
  std::unique_lock lock(mutex);
  for (const std::int64_t ms : {2, 5, 10}) {
    std::int64_t worst = 0;
    for (int i = 0; i < 5; ++i) {
      const auto deadline = venture::platform::steady_ns() + ms * 1'000'000;
      int result = 0;
      while ((result = wait.wait_until(lock, deadline)) == 0) {}
      CHECK(result == -venture::err::kETIMEDOUT);
      worst = std::max(worst, venture::platform::steady_ns() - deadline);
    }
    INFO(ms << " ms wait, worst late " << worst / 1e6 << " ms");
    CHECK(worst < 4'000'000);
  }
  bool notified = false;
  std::thread notifier([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    std::lock_guard guard(mutex);
    notified = true;
    wait.notify();
  });
  const auto begin = venture::platform::steady_ns();
  while (!notified) CHECK(wait.wait_until(lock, begin + 5'000'000'000) == 0);
  CHECK(venture::platform::steady_ns() - begin < 1'000'000'000);
  lock.unlock();
  notifier.join();
}

TEST_CASE("core futex sequence notification benchmark preserves the low bits and wraps") {
  // No parked guest is needed to exercise the wake ordering and empty bucket lookup.
  const bool observed = environment::getenv("VENTURE_TRACE_FUTEX") || environment::getenv("VENTURE_PROFILE");
  const unsigned iterations = observed ? 16 : 500000;
  auto sample = [&](const char* name, auto notify) {
    std::uint32_t sequence = UINT32_MAX - 1;
    REQUIRE(notify(sequence) == 0);
    CHECK(sequence == 2);
    int woke = 0;
    const auto start = std::chrono::steady_clock::now();
    const auto cpu = platform::thread_cpu_time_ns();
    for (unsigned i = 0; i != iterations; ++i) woke += notify(sequence);
    const auto end_cpu = platform::thread_cpu_time_ns();
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    const auto per_call = cpu >= 0 && end_cpu >= cpu ? double(end_cpu - cpu) / iterations : -1.0;
    std::printf("Futex %s iterations=%u ns_per_call=%.3f cpu_ns_per_call=%.3f\n", name, iterations, ns / iterations, per_call);
    CHECK(sequence == 2 + iterations * 4);
    CHECK(woke == 0);
  };
  sample("separate", [](std::uint32_t& sequence) {
    std::atomic_ref(sequence).fetch_add(4, std::memory_order_release);
    return futex_wake(h2g(&sequence), 1, sync_census::WakeSource::condition);
  });
  sample("combined", [](std::uint32_t& sequence) {
    return futex_advance_and_wake(sequence, 4, 1, sync_census::WakeSource::condition);
  });
}

TEST_CASE("core futex sequence notification races enrollment without losing wakes") {
  GuestThread waiting(170);
  std::uint32_t word = 2;
  constexpr unsigned rounds = 256;
  std::barrier phase(2);
  std::array<int, rounds> results{}, wakes{};
  std::jthread worker([&] {
    for (unsigned i = 0; i < rounds; ++i) {
      phase.arrive_and_wait();
      if (i % 3 == 1) std::this_thread::yield();
      results[i] = futex_wait(waiting, h2g(&word), 2 + 4 * i, monotonic_ns() + test::hang_timeout_ns);
      phase.arrive_and_wait();
    }
  });
  for (unsigned i = 0; i < rounds; ++i) {
    phase.arrive_and_wait();
    if (i % 3 == 2) std::this_thread::yield();
    wakes[i] = futex_advance_and_wake(word, 4, 1, sync_census::WakeSource::condition);
    phase.arrive_and_wait();
  }
  worker.join();
  CHECK(word == 2 + 4 * rounds);
  for (unsigned i = 0; i < rounds; ++i) {
    CAPTURE(i);
    CHECK((results[i] == 0 || results[i] == -err::kEAGAIN));
    CHECK(wakes[i] == (results[i] == 0 ? 1 : 0));
  }
}

TEST_CASE("core futex sequence wake respects the quota before a broadcast") {
  std::uint32_t word = 7;
  CHECK(futex_advance_and_wake(word, 1, -1, sync_census::WakeSource::rwlock) == -err::kEINVAL);
  REQUIRE(word == 7);
  std::array<int, 4> results{};
  std::array<std::jthread, 4> workers;
  for (unsigned i = 0; i < workers.size(); ++i) workers[i] = std::jthread([&, i] {
    GuestThread waiting(171 + i);
    results[i] = futex_wait(waiting, h2g(&word), 7, monotonic_ns() + test::hang_timeout_ns, 1u << i);
  });
  auto waiting = [&] {
    auto snapshot = futex_wait_snapshot();
    return std::count_if(snapshot.begin(), snapshot.end(), [&](const auto& w) { return w.address == h2g(&word) && !w.woken; });
  };
  CHECK(test::wait_until([&] { return waiting() == 4; }));
  CHECK(futex_wake(h2g(&word), 1, 16) == 0);
  const auto& census = sync_census::wakes[static_cast<unsigned>(sync_census::WakeSource::rwlock)];
  const auto calls = census.calls.load(), threads = census.threads.load(), empty = census.empty.load();
  CHECK(futex_advance_and_wake(word, 1, 1, sync_census::WakeSource::rwlock) == 1);
  CHECK(waiting() == 3);
  CHECK(futex_advance_and_wake(word, 1, INT_MAX, sync_census::WakeSource::rwlock) == 3);
  for (auto& worker : workers) worker.join();
  for (int result : results) CHECK(result == 0);
  CHECK(word == 9);
  if (sync_census::enabled) {
    CHECK(census.calls.load() == calls + 2);
    CHECK(census.threads.load() == threads + 4);
    CHECK(census.empty.load() == empty);
  }
}
