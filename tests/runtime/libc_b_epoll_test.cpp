#include "libc_b/test.h"
#include "../async_wait.h"
#include <array>
#include <vector>

using namespace venture;
using namespace venture::hle::libc;
using namespace venture::test::libc_b;

namespace {
constexpr unsigned edge = 0x80000000u, one_shot = 0x40000000u;
struct Event {
  std::uint32_t events, pad;
  std::uint64_t data;
};

int watch(int ep, int fd, unsigned mask, std::uint64_t data = 1, unsigned op = 1) {
  Event event{mask, 0, data};
  return static_cast<int>(call("epoll_ctl", {unsigned(ep), op, unsigned(fd), h2g(&event)}));
}
unsigned next_mask(int ep, std::uint64_t expected = 1) {
  Event event{};
  auto count = call("epoll_wait", {unsigned(ep), h2g(&event), 1, 0});
  if (!count) return 0;
  REQUIRE(count == 1);
  CHECK(event.data == expected);
  return event.events;
}
}  // namespace

TEST_CASE("libc B: an edge delivers the full ready mask once per epoll") {
  Thread thread;
  int pair[2];
  REQUIRE(call("socketpair", {1, 1 | o_nonblock, 0, h2g(pair)}) == 0);
  const int a = static_cast<int>(call("epoll_create1", {0}));
  const int b = static_cast<int>(call("epoll_create1", {0}));
  for (int ep : {a, b}) {
    REQUIRE(watch(ep, pair[0], edge | poll_in | poll_out) == 0);
    CHECK(next_mask(ep) == poll_out);
    CHECK(next_mask(ep) == 0);
  }
  for (int i = 0; i < 2; ++i) {
    REQUIRE(fd_write(pair[1], "xy", 2) == 2);
    for (int ep : {b, a}) {
      PollFd p{ep, poll_in, 0};
      CHECK(fd_poll(&p, 1, 0) == 1);  // Inspecting the epoll must not consume it.
      CHECK(next_mask(ep) == (poll_in | poll_out));
      CHECK(next_mask(ep) == 0);
      CHECK(fd_poll(&p, 1, 0) == 0);
    }
  }
  char byte;
  REQUIRE(fd_read(pair[0], &byte, 1) == 1);
  CHECK(next_mask(a) == 0);
  REQUIRE(watch(a, pair[0], edge | one_shot | poll_in | poll_out, 99, 3) == 0);
  CHECK(next_mask(a, 99) == (poll_in | poll_out));
  REQUIRE(fd_write(pair[1], "z", 1) == 1);
  CHECK(next_mask(a) == 0);
  CHECK(next_mask(b) == (poll_in | poll_out));
  REQUIRE(watch(a, pair[0], poll_in, 17, 3) == 0);
  CHECK(next_mask(a, 17) == poll_in);
  CHECK(next_mask(a, 17) == poll_in);
  for (int fd : {a, b, pair[0], pair[1]}) CHECK(FdTable::get().close(fd) == 0);
}

TEST_CASE("libc B: socketpair edges distinguish EOF from a full hangup") {
  Thread thread;
  int pair[2];
  REQUIRE(call("socketpair", {1, 1 | o_nonblock, 0, h2g(pair)}) == 0);
  const int ep = static_cast<int>(call("epoll_create1", {0}));
  REQUIRE(watch(ep, pair[0], edge | poll_in | poll_out | poll_rdhup) == 0);
  CHECK(next_mask(ep) == poll_out);
  REQUIRE(call("shutdown", {unsigned(pair[1]), 1}) == 0);
  CHECK(next_mask(ep) == (poll_in | poll_out | poll_rdhup));
  CHECK(next_mask(ep) == 0);
  char byte;
  CHECK(fd_read(pair[0], &byte, 1) == 0);
  CHECK(fd_write(pair[0], "a", 1) == 1);
  REQUIRE(fd_read(pair[1], &byte, 1) == 1);
  CHECK(next_mask(ep) == (poll_in | poll_out | poll_rdhup));
  REQUIRE(FdTable::get().close(pair[1]) == 0);
  CHECK(next_mask(ep) == (poll_in | poll_out | poll_rdhup | poll_hup));
  CHECK(next_mask(ep) == 0);
  CHECK(FdTable::get().close(ep) == 0);
  CHECK(FdTable::get().close(pair[0]) == 0);
}

TEST_CASE("libc B: draining a stream after shutdown does not repeat EOF") {
  Thread thread;
  int pair[2];
  REQUIRE(call("socketpair", {1, 1 | o_nonblock, 0, h2g(pair)}) == 0);
  const int ep = static_cast<int>(call("epoll_create1", {0}));
  REQUIRE(watch(ep, pair[0], edge | poll_in | poll_out | poll_rdhup) == 0);
  CHECK(next_mask(ep) == poll_out);
  REQUIRE(fd_write(pair[1], "x", 1) == 1);
  CHECK(next_mask(ep) == (poll_in | poll_out));
  REQUIRE(call("shutdown", {unsigned(pair[1]), 2}) == 0);
  CHECK(next_mask(ep) == (poll_in | poll_out | poll_rdhup | poll_hup));
  char byte;
  REQUIRE(fd_read(pair[0], &byte, 1) == 1);
  CHECK(byte == 'x');
  CHECK(next_mask(ep) == 0);
  CHECK(fd_read(pair[0], &byte, 1) == 0);
  CHECK(next_mask(ep) == 0);
  REQUIRE(FdTable::get().close(pair[1]) == 0);
  CHECK(next_mask(ep) == (poll_in | poll_out | poll_rdhup | poll_hup));
  CHECK(next_mask(ep) == 0);
  for (int fd : {ep, pair[0]}) CHECK(FdTable::get().close(fd) == 0);
}

TEST_CASE("libc B: local read shutdown preserves queued bytes until EOF") {
  Thread thread;
  for (unsigned how : {0u, 2u}) {
    CAPTURE(how);
    int pair[2];
    REQUIRE(call("socketpair", {1, 1 | o_nonblock, 0, h2g(pair)}) == 0);
    const int ep = static_cast<int>(call("epoll_create1", {0}));
    REQUIRE(watch(ep, pair[0], edge | poll_in | poll_rdhup) == 0);
    REQUIRE(fd_write(pair[1], "abc", 3) == 3);
    CHECK(next_mask(ep) == poll_in);
    REQUIRE(call("shutdown", {unsigned(pair[0]), how}) == 0);
    CHECK(next_mask(ep) == (poll_in | poll_rdhup | (how == 2 ? poll_hup : 0)));
    std::array<char, 3> bytes{};
    CHECK(FdTable::get().file(pair[0])->available() == 3);
    CHECK(call("recv", {unsigned(pair[0]), h2g(bytes.data()), bytes.size(), 2}) == 3);
    CHECK(std::memcmp(bytes.data(), "abc", 3) == 0);
    CHECK(FdTable::get().file(pair[0])->available() == 3);
    CHECK(fd_read(pair[0], bytes.data(), 1) == 1);
    CHECK(bytes[0] == 'a');
    CHECK(FdTable::get().file(pair[0])->available() == 2);
    CHECK(fd_read(pair[0], bytes.data(), bytes.size()) == 2);
    CHECK(std::memcmp(bytes.data(), "bc", 2) == 0);
    CHECK(FdTable::get().file(pair[0])->available() == 0);
    CHECK(fd_read(pair[0], bytes.data(), 1) == 0);
    CHECK(next_mask(ep) == 0);
    for (int fd : {ep, pair[0], pair[1]}) CHECK(FdTable::get().close(fd) == 0);
  }
}

TEST_CASE("libc B: write edges wait for a full pipe or a completed stream send") {
  Thread thread;
  for (bool stream : {false, true}) {
    CAPTURE(stream);
    int pair[2];
    if (stream) REQUIRE(call("socketpair", {1, 1 | o_nonblock, 0, h2g(pair)}) == 0);
    else REQUIRE(call("pipe2", {h2g(pair), o_nonblock}) == 0);
    const int ep = static_cast<int>(call("epoll_create1", {0}));
    REQUIRE(watch(ep, pair[1], edge | poll_out) == 0);
    CHECK(next_mask(ep) == poll_out);
    REQUIRE(fd_write(pair[1], "ab", 2) == 2);
    REQUIRE(fd_write(pair[1], "cd", 2) == 2);
    if (stream) {
      std::array<char, 4> peek{};
      REQUIRE(call("recv", {unsigned(pair[0]), h2g(peek.data()), peek.size(), 2}) == 4);
      CHECK(std::memcmp(peek.data(), "abcd", 4) == 0);
      CHECK(next_mask(ep) == 0);
    }
    char byte;
    for (int i = 0; i < 4; ++i) {
      REQUIRE(fd_read(pair[0], &byte, 1) == 1);
      CHECK(byte == 'a' + i);
      CHECK(next_mask(ep) == (stream && i % 2 ? poll_out : 0));
    }
    std::vector<char> block(65536, 'x');
    REQUIRE(fd_write(pair[1], block.data(), block.size()) == 65536);
    CHECK(next_mask(ep) == 0);
    REQUIRE(fd_read(pair[0], block.data(), 1) == 1);
    if (stream) {
      CHECK(next_mask(ep) == poll_out);
      CHECK(next_mask(ep) == 0);
      REQUIRE(fd_write(pair[1], "ab", 2) == 1);
      REQUIRE(fd_read(pair[0], block.data(), block.size()) == 65536);
      CHECK(block.back() == 'a');
    } else {
      CHECK(next_mask(ep) == 0);
      CHECK(fd_write(pair[1], "ab", 2) == -err::eagain);
      REQUIRE(fd_read(pair[0], block.data(), 4094) == 4094);
      CHECK(next_mask(ep) == 0);
      REQUIRE(fd_read(pair[0], block.data(), 1) == 1);
      CHECK(next_mask(ep) == poll_out);
      CHECK(next_mask(ep) == 0);
    }
    for (int fd : {ep, pair[0], pair[1]}) CHECK(FdTable::get().close(fd) == 0);
  }
}

TEST_CASE("libc B: eventfd edges distinguish the wakeup from the returned mask") {
  Thread thread;
  const int ep = static_cast<int>(call("epoll_create1", {0}));
  const int fd = static_cast<int>(call("eventfd", {0, o_nonblock}));
  REQUIRE(watch(ep, fd, edge | poll_in | poll_out) == 0);
  CHECK(next_mask(ep) == poll_out);
  std::uint64_t value = 0;
  REQUIRE(fd_write(fd, &value, 8) == 8);
  CHECK(next_mask(ep) == poll_out);
  CHECK(next_mask(ep) == 0);
  value = UINT64_MAX - 1;
  REQUIRE(fd_write(fd, &value, 8) == 8);
  CHECK(next_mask(ep) == poll_in);
  REQUIRE(fd_read(fd, &value, 8) == 8);
  CHECK(value == UINT64_MAX - 1);
  CHECK(next_mask(ep) == poll_out);
  CHECK(next_mask(ep) == 0);
  CHECK(FdTable::get().close(fd) == 0);
  CHECK(FdTable::get().close(ep) == 0);
}

TEST_CASE("libc B: epoll rotates when the last counter expires and the set grows again") {
  Thread thread;
  const int ep = static_cast<int>(call("epoll_create1", {0}));
  const int first = static_cast<int>(call("eventfd", {0, o_nonblock}));
  const int second = static_cast<int>(call("eventfd", {0, o_nonblock}));
  REQUIRE(watch(ep, first, poll_out, 1) == 0);
  CHECK(next_mask(ep, 1) == poll_out);
  CHECK(next_mask(ep, 1) == poll_out);
  REQUIRE(watch(ep, second, poll_out, 2) == 0);
  CHECK(next_mask(ep, 2) == poll_out);
  REQUIRE(FdTable::get().close(second) == 0);
  CHECK(next_mask(ep, 1) == poll_out);
  CHECK(next_mask(ep, 1) == poll_out);
  REQUIRE(FdTable::get().close(first) == 0);
  CHECK(next_mask(ep) == 0);
  const int last = static_cast<int>(call("eventfd", {1, o_nonblock}));
  REQUIRE(watch(ep, last, poll_in | edge | one_shot, 3) == 0);
  CHECK(next_mask(ep, 3) == poll_in);
  CHECK(next_mask(ep) == 0);
  CHECK(FdTable::get().close(last) == 0);
  CHECK(next_mask(ep) == 0);
  CHECK(FdTable::get().close(ep) == 0);
}

TEST_CASE("libc B: adding a timer to a quiet local epoll restores deadline checks") {
  Thread thread;
  const auto ep = static_cast<int>(call("epoll_create1", {0}));
  const auto a = static_cast<int>(call("eventfd", {0, o_nonblock}));
  const auto b = static_cast<int>(call("eventfd", {0, o_nonblock}));
  REQUIRE(watch(ep, a, edge | poll_in, 1) == 0);
  REQUIRE(watch(ep, b, edge | poll_in, 2) == 0);
  Event out{};
  REQUIRE(call("epoll_wait", {unsigned(ep), h2g(&out), 1, 1}) == 0);
  const auto timer = static_cast<int>(call("timerfd_create", {1, o_nonblock}));
  REQUIRE(watch(ep, timer, edge | poll_in, 3) == 0);
  Timespec arm[2] = {{0, 0}, {0, 3'000'000}};
  std::uint64_t count = 0;
  for (int i = 0; i < 2; ++i) {
    REQUIRE(call("timerfd_settime", {unsigned(timer), 0, h2g(arm), 0}) == 0);
    REQUIRE(call("epoll_wait", {unsigned(ep), h2g(&out), 1, test::hang_timeout_ms}) == 1);
    CHECK(out.data == 3);
    CHECK(out.events == poll_in);
    CHECK(next_mask(ep) == 0);
    REQUIRE(fd_read(timer, &count, 8) == 8);
    CHECK(count == 1);
  }
  REQUIRE(call("epoll_ctl", {unsigned(ep), 2, unsigned(timer), 0}) == 0);
  REQUIRE(call("epoll_wait", {unsigned(ep), h2g(&out), 1, 1}) == 0);
  REQUIRE(fd_write(b, &count, 8) == 8);
  CHECK(next_mask(ep, 2) == poll_in);
  CHECK(next_mask(ep) == 0);
  for (int fd : {timer, a, b, ep}) CHECK(FdTable::get().close(fd) == 0);
}

TEST_CASE("libc B: epoll preserves undelivered edges and skips expired watches on wrap") {
  Thread thread;
  const int ep = static_cast<int>(call("epoll_create1", {0}));
  std::array<int, 67> fds{};
  for (unsigned i = 0; i < fds.size(); ++i) {
    fds[i] = static_cast<int>(call("eventfd", {0, o_nonblock}));
    REQUIRE(watch(ep, fds[i], edge | poll_in | poll_out, i) == 0);
  }
  std::array<Event, 64> out{};
  REQUIRE(call("epoll_wait", {unsigned(ep), h2g(out.data()), out.size(), 0}) == 64);
  for (unsigned i = 0; i < out.size(); ++i) {
    CHECK(out[i].data == i);
    CHECK(out[i].events == poll_out);
  }
  REQUIRE(FdTable::get().close(fds[64]) == 0);
  std::uint64_t value = 1;
  REQUIRE(fd_write(fds[0], &value, 8) == 8);
  REQUIRE(fd_write(fds[66], &value, 8) == 8);
  CHECK(next_mask(ep, 65) == poll_out);
  CHECK(next_mask(ep, 66) == (poll_in | poll_out));
  CHECK(next_mask(ep, 0) == (poll_in | poll_out));
  CHECK(next_mask(ep) == 0);
  REQUIRE(fd_read(fds[0], &value, 8) == 8);
  CHECK(next_mask(ep, 0) == poll_out);
  CHECK(next_mask(ep) == 0);
  for (unsigned i = 0; i < fds.size(); ++i)
    if (i != 64) CHECK(FdTable::get().close(fds[i]) == 0);
  CHECK(FdTable::get().close(ep) == 0);
}

TEST_CASE("libc B: indexed epoll samples changed counters and retains ready levels") {
  Thread thread;
  struct Counted final : File {
    bool active = false;
    int samples = 0;
    bool epoll_supported() const override { return true; }
    bool tracks_all_edges() const override { return true; }
    bool readiness_notifications() const override { return true; }
    short ready(short events) override {
      ++samples;
      return active ? events & poll_in : 0;
    }
    void raise() {
      active = true;
      ++read_epoch;
      readiness.notify(poll_in);
    }
  };
  const int ep = static_cast<int>(call("epoll_create1", {0}));
  auto& table = FdTable::get();
  std::array<int, 130> fds{};
  std::array<std::shared_ptr<Counted>, 130> files;
  for (unsigned i = 0; i < files.size(); ++i) {
    files[i] = std::make_shared<Counted>();
    fds[i] = table.insert(files[i], i == 129 ? 30000 : 0);
    REQUIRE(fds[i] >= 0);
    REQUIRE(watch(ep, fds[i], poll_in, i) == 0);
  }
  for (int i = 0; i < 8; ++i) REQUIRE(next_mask(ep) == 0);
  for (auto& file : files) file->samples = 0;
  files[129]->raise();
  files[2]->raise();
  files[64]->raise();
  PollFd p{ep, poll_in, 0};
  CHECK(fd_poll(&p, 1, 0) == 1);
  CHECK(fd_poll(&p, 1, 0) == 1);
  for (int i = 0; i < 2; ++i) {
    CHECK(next_mask(ep, 2) == poll_in);
    CHECK(next_mask(ep, 64) == poll_in);
    CHECK(next_mask(ep, 129) == poll_in);
  }
  for (auto i : {2, 64, 129}) files[i]->active = false;
  CHECK(next_mask(ep) == 0);
  CHECK(fd_poll(&p, 1, 0) == 0);
  for (unsigned i = 0; i < files.size(); ++i)
    if (i != 2 && i != 64 && i != 129) CHECK(files[i]->samples == 0);
  for (int fd : fds) CHECK(table.close(fd) == 0);
  CHECK(table.close(ep) == 0);
}

TEST_CASE("libc B: indexed epoll keeps two open files on a reused number distinct") {
  Thread thread;
  auto& table = FdTable::get();
  const int ep = static_cast<int>(call("epoll_create1", {0}));
  std::array<int, 96> fds{};
  for (unsigned i = 0; i < fds.size(); ++i) {
    fds[i] = static_cast<int>(call("eventfd", {0, o_nonblock}));
    REQUIRE(watch(ep, fds[i], poll_in | edge, i) == 0);
  }
  for (int i = 0; i < 6; ++i) REQUIRE(next_mask(ep) == 0);
  int fd = fds[21];
  int old = table.duplicate(fd, 0, false);
  REQUIRE(old >= 0);
  REQUIRE(table.close(fd) == 0);
  int fresh = static_cast<int>(call("eventfd", {0, o_nonblock}));
  REQUIRE(fresh >= 0);
  if (fresh != fd) {
    REQUIRE(table.duplicate(fresh, 0, false, fd) == fd);
    REQUIRE(table.close(fresh) == 0);
  }
  REQUIRE(watch(ep, fd, poll_in | edge | one_shot, 121) == 0);
  std::uint64_t value = 1;
  REQUIRE(fd_write(old, &value, 8) == 8);
  CHECK(next_mask(ep, 21) == poll_in);
  REQUIRE(fd_write(fd, &value, 8) == 8);
  CHECK(next_mask(ep, 121) == poll_in);
  CHECK(next_mask(ep) == 0);
  REQUIRE(fd_write(old, &value, 8) == 8);
  CHECK(next_mask(ep, 21) == poll_in);
  REQUIRE(watch(ep, fd, poll_in | edge, 321, 3) == 0);
  CHECK(next_mask(ep, 321) == poll_in);
  REQUIRE(table.close(old) == 0);
  CHECK(next_mask(ep) == 0);
  REQUIRE(fd_write(fd, &value, 8) == 8);
  CHECK(next_mask(ep, 321) == poll_in);
  REQUIRE(call("epoll_ctl", {unsigned(ep), 2, unsigned(fd), 0}) == 0);
  CHECK(next_mask(ep) == 0);
  for (int entry : fds) CHECK(table.close(entry) == 0);
  CHECK(table.close(ep) == 0);
}

TEST_CASE("libc B: indexed epoll still honors timer deadlines and shrinks to one edge") {
  Thread thread;
  auto& table = FdTable::get();
  const int ep = static_cast<int>(call("epoll_create1", {0}));
  std::array<int, 72> fds{};
  for (unsigned i = 0; i < fds.size(); ++i) {
    fds[i] = static_cast<int>(call("eventfd", {0, o_nonblock}));
    REQUIRE(watch(ep, fds[i], poll_in | edge, i) == 0);
  }
  for (int i = 0; i < 8; ++i) REQUIRE(next_mask(ep) == 0);
  int timer = static_cast<int>(call("timerfd_create", {1, o_nonblock}));
  REQUIRE(watch(ep, timer, poll_in | edge, 400) == 0);
  Timespec arm[2] = {{0, 0}, {0, 2'000'000}};
  REQUIRE(call("timerfd_settime", {unsigned(timer), 0, h2g(arm), 0}) == 0);
  Event out{};
  REQUIRE(call("epoll_wait", {unsigned(ep), h2g(&out), 1, test::hang_timeout_ms}) == 1);
  CHECK(out.data == 400);
  REQUIRE(table.close(timer) == 0);
  for (unsigned i = 1; i < fds.size(); ++i) REQUIRE(table.close(fds[i]) == 0);
  CHECK(next_mask(ep) == 0);
  CHECK(next_mask(ep) == 0);
  std::uint64_t value = 1;
  REQUIRE(fd_write(fds[0], &value, 8) == 8);
  CHECK(next_mask(ep, 0) == poll_in);
  CHECK(next_mask(ep) == 0);
  CHECK(table.close(fds[0]) == 0);
  CHECK(table.close(ep) == 0);
}

TEST_CASE("libc B: indexed epoll preserves high watches across shrink, rebuild and busy scans") {
  Thread thread;
  const int ep = static_cast<int>(call("epoll_create1", {0}));
  auto& table = FdTable::get();
  std::array<int, 129> fds{};
  for (unsigned i = 0; i < fds.size(); ++i) {
    fds[i] = static_cast<int>(call("eventfd", {0, o_nonblock}));
    REQUIRE(watch(ep, fds[i], poll_in, i) == 0);
  }
  for (int i = 0; i < 12; ++i) REQUIRE(next_mask(ep) == 0);
  for (unsigned i = 0; i < fds.size() - 1; ++i)
    REQUIRE(call("epoll_ctl", {unsigned(ep), 2, unsigned(fds[i]), 0}) == 0);
  REQUIRE(next_mask(ep) == 0);
  for (unsigned i = 0; i < fds.size() - 1; ++i) REQUIRE(watch(ep, fds[i], poll_in, i) == 0);
  for (int i = 0; i < 3; ++i) REQUIRE(next_mask(ep) == 0);
  std::uint64_t one = 1, read = 0;
  REQUIRE(fd_write(fds.back(), &one, 8) == 8);
  CHECK(next_mask(ep, 128) == poll_in);
  for (unsigned i = 0; i < fds.size() - 1; ++i) REQUIRE(fd_write(fds[i], &one, 8) == 8);
  std::array<Event, 129> out{};
  for (int round = 0; round < 8; ++round) {
    REQUIRE(call("epoll_wait", {unsigned(ep), h2g(out.data()), out.size(), 0}) == 129);
    for (unsigned i = 0; i < out.size(); ++i) CHECK(out[i].data == i);
  }
  for (int fd : fds) REQUIRE(fd_read(fd, &read, 8) == 8);
  CHECK(next_mask(ep) == 0);
  CHECK(next_mask(ep) == 0);
  REQUIRE(fd_write(fds[64], &one, 8) == 8);
  CHECK(next_mask(ep, 64) == poll_in);
  for (int fd : fds) CHECK(table.close(fd) == 0);
  CHECK(table.close(ep) == 0);
}
