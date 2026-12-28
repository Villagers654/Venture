#include <doctest/doctest.h>
#include "cpu/jit_cpu_slots.h"
#include "../async_wait.h"
#include <array>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
using namespace venture;

TEST_CASE("invalidation waits for a running CPU after releasing the slot lock") {
  struct Worker {
    std::shared_ptr<InvalidationGate> gate = std::make_shared<InvalidationGate>();
    std::atomic<bool> halted = false;
    std::pair<std::shared_ptr<InvalidationGate>, std::uint64_t> queue_invalidation(GuestAddr p, std::uint64_t n) {
      auto epoch = gate->queue(p, n, [&] { halted.store(true); });
      if (!epoch) return {};
      return {gate, epoch};
    }
  } first, active;
  JitCpuSlots<Worker> cpus(2);
  CHECK(cpus.next() == 0);
  CHECK(cpus.insert(0, &first) == 1);
  CHECK(cpus.next() == 1);
  CHECK(cpus.insert(1, &active) == 2);
  CHECK(cpus.next() == cpus.size());
  first.gate->retire(1ull << 32);
  active.gate->enter([](auto, auto) { FAIL("unexpected edit"); });
  std::mutex mutex;
  std::atomic<bool> done = false;
  std::thread invalidator([&] {
    cpus.invalidate(mutex, 42, 8, InvalidationCause::other);
    done.store(true);
  });
  CHECK(test::wait_until([&] { return active.halted.load(); }));
  CHECK_FALSE(first.halted.load());
  if (test::wait_until([&] { return mutex.try_lock(); })) {
    std::lock_guard lock(mutex, std::adopt_lock);
    CHECK_FALSE(done.load());
    cpus.erase(0);
    CHECK(cpus.next() == 0);
  } else {
    FAIL_CHECK("invalidation held the slot lock while waiting");
  }
  active.gate->leave();
  invalidator.join();
  CHECK(done.load());
  first.gate->adopt();
  for (auto* cpu : {&first, &active}) {
    unsigned applied = 0;
    cpu->gate->enter([&](auto p, auto n) {
      CHECK(p == 42);
      CHECK(n == 8);
      ++applied;
    });
    cpu->gate->leave();
    CHECK(applied == 1);
  }
}

TEST_CASE("invalidation gate keeps idle edits and finishes an aborted entry") {
  InvalidationGate gate;
  bool halted = false;
  gate.retire(1ull << 32);
  for (unsigned i = 0; i < 257; ++i)
    CHECK(gate.queue(0x1000 + i * 8, 4, [&] { halted = true; }) == 0);
  CHECK_FALSE(halted);
  std::thread next([&] {
    gate.adopt();
    CHECK_THROWS_AS(gate.enter([](auto, auto) { throw std::bad_alloc(); }), std::bad_alloc);
    CHECK(gate.queue(42, 1, [&] { halted = true; }) == 0);
    unsigned applied = 0;
    gate.enter([&](auto p, auto n) {
      CHECK(p == (applied ? 42 : 0));
      CHECK(n == (applied ? 1 : 1ull << 32));
      ++applied;
    });
    CHECK(applied == 2);
    gate.leave();
  });
  next.join();
  CHECK(halted);
}

TEST_CASE("invalidation gate coalesces overlapping and adjacent idle edits without widening gaps") {
  constexpr auto span = 1ull << 56;
  InvalidationGate gate;
  gate.retire(span);
  bool halted = false;
  auto edit = [&](std::uint64_t p, std::uint64_t n) {
    CHECK(gate.queue(p, n, [&] { halted = true; }) == 0);
  };
  for (unsigned i = 0; i < 512; ++i) edit(0x1000 + i * 4, 4);
  edit(0xff0, 32);
  edit(0xff0, 1);
  edit(0x1200, 0x700);
  edit(span - 1, 1);
  edit(span - 32, 31);
  gate.adopt();
  gate.retire(span); // No guest entry between owners.
  edit(span - 4, 4);
  CHECK_FALSE(halted);
  gate.adopt();
  std::vector<std::pair<std::uint64_t, std::uint64_t>> applied;
  gate.enter([&](auto p, auto n) { applied.emplace_back(p, n); });
  gate.leave();
  REQUIRE(applied.size() == 2);
  CHECK(applied[0].first == 0xff0);
  CHECK(applied[0].second == 0x910);
  CHECK(applied[1].first == span - 32);
  CHECK(applied[1].second == 32);
}

TEST_CASE("invalidation gate never lets a run start with a completed invalidation unapplied") {
  // Each invalidator queues increasing ids and records how many have
  // completed. Every run checks that it applied at least that many: a run
  // that began after wait() returned must have seen the range.
  constexpr int threads = 4, per_thread = 3000;
  InvalidationGate gate;
  std::array<std::atomic<int>, threads> completed{};
  std::array<int, threads> applied{};
  std::atomic<bool> halt = false;
  std::atomic<int> finished = 0;
  bool ok = true;
  std::vector<std::thread> invalidators;
  // The owner thread is the one that constructed the gate; run it here.
  for (int t = 0; t < threads; ++t) {
    invalidators.emplace_back([&, t] {
      for (int i = 0; i < per_thread; ++i) {
        gate.wait(gate.queue(t, i, [&] { halt.store(true); }));
        completed[t].store(i + 1);
      }
      finished.fetch_add(1);
    });
  }
  while (finished.load() < threads) {
    std::array<int, threads> done{};
    for (int t = 0; t < threads; ++t) done[t] = completed[t].load();
    gate.enter([&](std::uint64_t t, std::uint64_t i) {
      ok &= applied[t] == static_cast<int>(i);
      applied[t] = static_cast<int>(i) + 1;
    });
    for (int t = 0; t < threads; ++t) ok &= applied[t] >= done[t];
    // "Execute" until halted, as Dynarmic checks its halt flag between blocks.
    for (int spin = 0; spin < 1000 && !halt.exchange(false); ++spin) std::this_thread::yield();
    gate.leave();
  }
  for (auto& thread : invalidators) thread.join();
  gate.enter([&](std::uint64_t t, std::uint64_t i) { applied[t] = static_cast<int>(i) + 1; });
  gate.leave();
  CHECK(ok);
  for (int t = 0; t < threads; ++t) CHECK(applied[t] == per_thread);
}

TEST_CASE("a parked run does not hold up invalidation and applies it at its next entry") {
  // The owner blocks in a host call inside its run; an invalidator must not
  // wait for it to wake, and the range is applied when the run ends and the
  // next one begins.
  InvalidationGate gate;
  bool halted = false;
  std::vector<std::uint64_t> applied;
  gate.enter([&](std::uint64_t p, std::uint64_t) { applied.push_back(p); });
  gate.park();
  std::atomic<bool> done = false;
  std::thread invalidator([&] {
    gate.wait(gate.queue(7, 1, [&] { halted = true; }));
    done.store(true);
  });
  invalidator.join();  // returns while the owner is still parked
  CHECK(done.load());
  CHECK(halted);
  gate.unpark();
  CHECK(applied.empty());  // not applied inside the run that was halted
  gate.leave();
  gate.enter([&](std::uint64_t p, std::uint64_t) { applied.push_back(p); });
  gate.leave();
  CHECK(applied == std::vector<std::uint64_t>{7});

  // A range queued after unpark waits for the run to end again.
  gate.enter([](std::uint64_t, std::uint64_t) {});
  gate.park();
  gate.unpark();
  const auto epoch = gate.queue(8, 1, [] {});
  CHECK(epoch != 0);
  std::thread waiter([&] { gate.wait(epoch); });
  gate.leave();
  waiter.join();
}
