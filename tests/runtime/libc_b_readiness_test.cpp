#include "libc_b/test.h"
#include "core/thread_runtime.h"
#include "platform/profile.h"
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <latch>
#include <thread>
#include <vector>

#include "../async_wait.h"

using namespace venture;
using namespace venture::hle::libc;
using namespace venture::test::libc_b;
namespace {
bool parked(std::int32_t tid, const std::atomic<bool>& done) {
  const auto end = monotonic_ns() + test::hang_timeout_ns;
  while (!done.load() && monotonic_ns() < end) {
    for (const auto& wait : futex_wait_snapshot()) if (wait.tid == tid && !wait.woken) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}
struct Event { std::uint32_t events, pad; std::uint64_t data; };
}
TEST_CASE("libc B: readiness combines repeated subscriptions and clears both small and large sets") {
  std::array<ReadinessSource, 9> sources;
  ReadinessWaitSet wait;
  for (auto count : {1u, 4u, 9u, 2u}) {
    CAPTURE(count);
    for (unsigned i = 0; i < count; ++i) wait.add(sources[i], poll_in);
    for (unsigned i = 0; i < count; ++i) {
      auto& source = sources[i];
      auto before = wait.sequence();
      source.notify(poll_out);
      CHECK(wait.sequence() == before);
      wait.add(source, poll_out);
      wait.add(source, poll_in);
      source.notify(poll_in | poll_out);
      CHECK(wait.sequence() == before + 1);
      source.notify(poll_out);
      CHECK(wait.sequence() == before + 2);
      source.notify(poll_hup);
      CHECK(wait.sequence() == before + 3);
    }
    wait.clear();
    auto before = wait.sequence();
    for (auto& source : sources) {
      CHECK(source.interests() == 0);
      source.notify(poll_in | poll_out | poll_hup);
    }
    CHECK(wait.sequence() == before);
  }
}
TEST_CASE("libc B: readiness writes wake parked eventfd pipe and socketpair pollers") {
  Thread parent;
  for (unsigned kind = 0; kind < 3; ++kind) {
    int fds[2];
    if (kind == 0) fds[0] = fds[1] = static_cast<int>(call("eventfd", {0, o_nonblock}));
    else if (kind == 1) REQUIRE(call("pipe2", {h2g(fds), o_nonblock}) == 0);
    else REQUIRE(call("socketpair", {1, 1 | o_nonblock, 0, h2g(fds)}) == 0);
    REQUIRE(fds[0] >= 0);
    std::atomic<bool> done = false;
    std::atomic<int> tid = 0;
    int result = -1;
    PollFd poll{fds[0], poll_in, 0};
    std::thread worker([&] {
      Thread thread(1300 + kind);
      tid = thread.thread.tid();
      result = fd_poll(&poll, 1, 30'000);
      done = true;
    });
    while (!tid.load()) std::this_thread::yield();
    CHECK(parked(tid, done));
    std::uint64_t value = 1;
    CHECK(fd_write(fds[1], &value, kind ? 1 : 8) == (kind ? 1 : 8));
    worker.join();
    CHECK(result == 1);
    CHECK(poll.revents == poll_in);
    CHECK(fd_read(fds[0], &value, kind ? 1 : 8) == (kind ? 1 : 8));
    CHECK(FdTable::get().close(fds[0]) == 0);
    if (fds[1] != fds[0]) CHECK(FdTable::get().close(fds[1]) == 0);
  }
}
TEST_CASE("libc B: readiness reports a single complete event for a duplex close") {
  Thread parent;
  struct Case {
    int pair[2]{};
    unsigned ep{};
    bool shutdown{};
    int result{};
  };
  std::array<Case, 64> cases{};
  unsigned index = 0;
  for (auto& c : cases) {
    c.shutdown = index++ % 2 != 0;
    REQUIRE(call("socketpair", {1, 1 | o_nonblock, 0, h2g(c.pair)}) == 0);
    c.ep = static_cast<unsigned>(call("epoll_create1", {0}));
    Event event{0x80000000u | poll_in | poll_rdhup, 0, 17};
    REQUIRE(call("epoll_ctl", {c.ep, 1, unsigned(c.pair[0]), h2g(&event)}) == 0);
    CHECK(call("epoll_wait", {c.ep, h2g(&event), 1, 0}) == 0);
  }
  std::barrier start(2);
  std::thread closer([&] {
    Thread thread(1311);
    for (auto& c : cases) {
      start.arrive_and_wait();
      c.result = c.shutdown ? static_cast<int>(call("shutdown", {unsigned(c.pair[1]), 2}))
                            : FdTable::get().close(c.pair[1]);
    }
  });
  for (auto& c : cases) {
    Event out{};
    start.arrive_and_wait();
    CHECK(call("epoll_wait", {c.ep, h2g(&out), 1, test::hang_timeout_ms}) == 1);
    CHECK(out.events == (poll_in | poll_rdhup | poll_hup));
    CHECK(out.data == 17);
  }
  closer.join();
  for (const auto& c : cases) {
    CHECK(c.result == 0);
    Event out{};
    CHECK(call("epoll_wait", {c.ep, h2g(&out), 1, 0}) == 0);
    CHECK(FdTable::get().close(c.ep) == 0);
    CHECK(FdTable::get().close(c.pair[0]) == 0);
    if (c.shutdown) CHECK(FdTable::get().close(c.pair[1]) == 0);
  }
}
TEST_CASE("libc B: readiness descriptor close wakes poll despite a retained open-file object") {
  Thread parent;
  const auto fd = static_cast<int>(call("eventfd", {0, o_nonblock}));
  REQUIRE(fd >= 0);
  auto retained = FdTable::get().file(fd);
  std::atomic<int> tid = 0;
  std::atomic<bool> done = false;
  PollFd poll{fd, poll_in, 0};
  int result = -1;
  std::thread worker([&] {
    Thread thread(1303); tid = thread.thread.tid();
    result = fd_poll(&poll, 1, 30'000); done = true;
  });
  while (!tid.load()) std::this_thread::yield();
  CHECK(parked(tid, done));
  CHECK(FdTable::get().close(fd) == 0);
  worker.join();
  CHECK(retained != nullptr);
  CHECK(result == 1);
  CHECK(poll.revents == poll_nval);
}
TEST_CASE("libc B: readiness epoll one-shot dispatches once and MOD wakes the next waiter") {
  Thread parent;
  int fds[2]; REQUIRE(call("pipe2", {h2g(fds), o_nonblock}) == 0);
  const auto ep = static_cast<unsigned>(call("epoll_create1", {0}));
  Event event{1 | 0x40000000u, 0, 0x1234};
  REQUIRE(call("epoll_ctl", {ep, 1, unsigned(fds[0]), h2g(&event)}) == 0);
  std::array<std::atomic<int>, 2> tids{}, results;
  std::array<std::atomic<bool>, 2> done{};
  std::array<Event, 2> output{};
  std::array<std::thread, 2> workers;
  for (unsigned i = 0; i < 2; ++i) {
    results[i] = 999;
    workers[i] = std::thread([&, i] {
      Thread thread(1306 + i); tids[i] = thread.thread.tid();
      results[i] = static_cast<int>(call("epoll_wait", {ep, h2g(&output[i]), 1, test::hang_timeout_ms}));
      done[i] = true;
    });
  }
  for (unsigned i = 0; i < 2; ++i) {
    while (!tids[i].load()) std::this_thread::yield();
    CHECK(parked(tids[i], done[i]));
  }
  CHECK(fd_write(fds[1], "x", 1) == 1);
  const auto end = monotonic_ns() + test::hang_timeout_ns;
  while (!done[0] && !done[1] && monotonic_ns() < end) std::this_thread::yield();
  CHECK(unsigned(done[0]) + unsigned(done[1]) == 1);
  // Data remains unread: MOD alone must rearm the one-shot and wake its waiter.
  CHECK(call("epoll_ctl", {ep, 3, unsigned(fds[0]), h2g(&event)}) == 0);
  for (auto& worker : workers) worker.join();
  for (unsigned i = 0; i < 2; ++i) { CHECK(results[i] == 1); CHECK(output[i].data == 0x1234); }
  CHECK(FdTable::get().close(ep) == 0);
  CHECK(FdTable::get().close(fds[0]) == 0); CHECK(FdTable::get().close(fds[1]) == 0);
}
TEST_CASE("libc B: readiness reuses edge subscriptions across waits and replaces them on control changes") {
  Thread parent;
  int pair[2];
  REQUIRE(call("socketpair", {1, 1 | o_nonblock, 0, h2g(pair)}) == 0);
  const auto ep = static_cast<unsigned>(call("epoll_create1", {0}));
  const auto fd = static_cast<unsigned>(pair[0]);
  const auto idle = static_cast<unsigned>(call("eventfd", {0, o_nonblock}));
  Event background{0x80000000u | poll_in, 0, 7};
  REQUIRE(call("epoll_ctl", {ep, 1, idle, h2g(&background)}) == 0);
  Event event{0x80000000u | poll_in | poll_out, 0, 15}, initial{};
  REQUIRE(call("epoll_ctl", {ep, 1, fd, h2g(&event)}) == 0);
  REQUIRE(call("epoll_wait", {ep, h2g(&initial), 1, 0}) == 1);
  CHECK(initial.events == poll_out);
  auto expect_wake = [&](auto action, unsigned mask, std::uint64_t data) {
    std::atomic<int> tid = 0;
    std::atomic<bool> done = false;
    Event out{};
    int result = -1;
    std::thread waiter([&] {
      Thread thread(1310);
      tid = thread.thread.tid();
      result = static_cast<int>(call("epoll_wait", {ep, h2g(&out), 1, test::hang_timeout_ms}));
      done = true;
    });
    while (!tid.load()) std::this_thread::yield();
    CHECK(parked(tid, done));
    action();
    waiter.join();
    CHECK(result == 1);
    CHECK(out.events == mask);
    CHECK(out.data == data);
    CHECK(call("epoll_wait", {ep, h2g(&out), 1, 0}) == 0);
  };
  // Leave the first byte unread. Both sends must wake the waiter.
  for (int i = 0; i < 2; ++i)
    expect_wake([&] { CHECK(fd_write(pair[1], "x", 1) == 1); }, poll_in | poll_out, 15);
  expect_wake([&] {
    event = {0xc0000000u | poll_in, 0, 21};
    CHECK(call("epoll_ctl", {ep, 3, fd, h2g(&event)}) == 0);
  }, poll_in, 21);
  expect_wake([&] {
    CHECK(call("epoll_ctl", {ep, 2, fd, 0}) == 0);
    event = {0x80000000u | poll_rdhup, 0, 42};
    CHECK(call("epoll_ctl", {ep, 1, fd, h2g(&event)}) == 0);
    CHECK(call("shutdown", {unsigned(pair[1]), 1}) == 0);
  }, poll_rdhup, 42);
  expect_wake([&] { CHECK(FdTable::get().close(pair[1]) == 0); }, poll_rdhup | poll_hup, 42);
  CHECK(FdTable::get().close(idle) == 0);
  CHECK(FdTable::get().close(pair[0]) == 0);
  CHECK(FdTable::get().close(ep) == 0);
}
TEST_CASE("libc B: indexed epoll wakes an idle waiter, then rearms from a second thread") {
  Thread parent;
  const auto ep = static_cast<unsigned>(call("epoll_create1", {0}));
  std::array<unsigned, 96> fds{};
  for (unsigned i = 0; i < fds.size(); ++i) {
    fds[i] = static_cast<unsigned>(call("eventfd", {0, o_nonblock}));
    Event event{poll_in | 0xc0000000u, 0, i};
    REQUIRE(call("epoll_ctl", {ep, 1, fds[i], h2g(&event)}) == 0);
  }
  Event result{};
  for (int i = 0; i < 8; ++i) REQUIRE(call("epoll_wait", {ep, h2g(&result), 1, 0}) == 0);
  for (unsigned i = 0; i < 3; ++i) {
    std::atomic<int> tid = 0;
    std::atomic<bool> done = false;
    int count = -1;
    std::thread worker([&] {
      Thread thread(1400 + i);
      tid = thread.thread.tid();
      count = static_cast<int>(call("epoll_wait", {ep, h2g(&result), 1, test::hang_timeout_ms}));
      done = true;
    });
    while (!tid.load()) std::this_thread::yield();
    CHECK(parked(tid, done));
    std::uint64_t value = 1;
    if (i == 1) {
      Event event{poll_in | 0xc0000000u, 0, 300};
      CHECK(call("epoll_ctl", {ep, 3, fds[75], h2g(&event)}) == 0);
    } else {
      CHECK(fd_write(fds[i == 0 ? 75 : 2], &value, 8) == 8);
    }
    worker.join();
    CHECK(count == 1);
    CHECK(result.events == poll_in);
    CHECK(result.data == (i == 0 ? 75 : i == 1 ? 300 : 2));
  }
  for (int fd : fds) CHECK(FdTable::get().close(fd) == 0);
  CHECK(FdTable::get().close(ep) == 0);
}
#ifdef __linux__
// A pending host signal fails a zero-timeout host poll with EINTR. select() on
// an idle socket must still report it not ready: AC Nexus' Wwise audio thread
// select()s its idle blocking listener every frame, and a POLLERR there sent it
// into an accept() that never returned while the sampling profiler ran.
TEST_CASE("libc B: readiness of an idle host socket ignores host signals") {
  Thread thread;
  if (!platform::profile_supported()) return;
  const auto fd = static_cast<int>(call("socket", {2, 1, 0}));
  REQUIRE(fd >= 0);
  struct Address {
    std::uint16_t family, port;
    std::uint32_t ip;
    std::uint8_t zero[8];
  } address{2, 0, 0x0100007f, {}};
  REQUIRE(call("bind", {unsigned(fd), h2g(&address), 16}) == 0);
  REQUIRE(call("listen", {unsigned(fd), 1}) == 0);
  const auto target = platform::profile_current_thread();
  std::atomic<bool> stop = false;
  std::atomic<unsigned> samples = 0;
  std::thread sampler([&] {
    while (!stop.load()) {
      platform::ProfileSample sample;
      if (platform::profile_sample(target, nullptr, nullptr, sample)) ++samples;
    }
  });
  unsigned ready = 0;
  for (unsigned i = 0; i < 20'000 && samples.load() < 2'000; ++i) {
    std::array<std::uint64_t, 16> set{};
    set[fd / 64] = 1ull << (fd % 64);
    Timeval timeout{};
    ready += call("select", {unsigned(fd + 1), h2g(set.data()), 0, 0, h2g(&timeout)}) != 0;
  }
  stop = true;
  sampler.join();
  CHECK(samples.load() > 0);
  CHECK(ready == 0);
  CHECK(FdTable::get().close(fd) == 0);
}
#endif
