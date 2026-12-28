#include "hle/libc/vfs.h"
#include <doctest/doctest.h>
#include <array>
#include <climits>

using namespace venture;
using namespace venture::hle::libc;

TEST_CASE("libc B: descriptor sets find the first available slot and merge sparse ranges") {
  DescriptorSet a, b;
  CHECK(a.next(0) == DescriptorSet::limit);
  auto all = DescriptorSet::full();
  for (int fd = 0; fd < DescriptorSet::limit; ++fd) {
    REQUIRE(all.next(0) == fd);
    all.reset(fd);
  }
  CHECK(all.next(0) == DescriptorSet::limit);
  std::array ids{0, 1, 31, 63, 64, 65, 128, 4095, 4096, 16384, 32767};
  for (int fd : ids) (fd % 2 ? a : b).set(fd);
  b.set(1);
  a.merge(b);
  CHECK(b.next(0) == DescriptorSet::limit);
  for (int fd : ids) {
    CHECK(a.test(fd));
    CHECK(a.next(0) == fd);
    CHECK(a.next(fd) == fd);
    a.reset(fd);
  }
  CHECK(a.next(0) == DescriptorSet::limit);
  CHECK(a.next(DescriptorSet::limit) == DescriptorSet::limit);
}

TEST_CASE("libc B: descriptor pages honor minimums and reuse the lowest hole") {
  FdTable table;
  auto file = std::make_shared<File>();
  constexpr int end = DescriptorSet::limit;
  CHECK(table.insert(file, -1) == -err::einval);
  CHECK(table.insert(file, end) == -err::einval);
  CHECK(table.close(-1) == -err::ebadf);
  CHECK(table.file(INT_MAX) == nullptr);
  CHECK(table.duplicate(end, 0, false) == -err::ebadf);
  for (int i = 3; i < end; ++i) REQUIRE(table.insert(file, i) == i);
  CHECK(table.insert(file) == -err::emfile);
  CHECK(table.duplicate(3, 4, false) == -err::emfile);
  CHECK(table.duplicate(3, end, false) == -err::einval);
  CHECK(table.duplicate(3, 0, false, end) == -err::ebadf);
  for (int fd : {end - 1, 4096, 4095, 64, 63, 7}) REQUIRE(table.close(fd) == 0);
  CHECK(table.insert(file, 4097) == end - 1);
  CHECK(table.duplicate(3, 64, true) == 64);
  CHECK(table.insert(file, 8) == 63);
  CHECK(table.insert(file) == 7);
  CHECK(table.insert(file, 65) == 4095);
  CHECK(table.insert(file) == 4096);
  CHECK(table.insert(file) == -err::emfile);
  CHECK(table.get_fd_flags(64) == 1);
  CHECK(table.get_fd_flags(63) == 0);
  for (int fd = 4096; fd < 4160; ++fd) REQUIRE(table.close(fd) == 0);
  CHECK(table.file(4096) == nullptr);
  CHECK(table.close(4096) == -err::ebadf);
  CHECK(table.insert(file) == 4096);
  CHECK(table.file(4096) == file);
}

TEST_CASE("libc B: duplicate replacement keeps shared values and retires the old close signal") {
  FdTable table;
  auto a = std::make_shared<File>();
  auto b = std::make_shared<File>();
  a->path = "a";
  b->path = "b";
  const int src = table.insert(a, 63, true);
  const int dst = table.insert(b, 32767);
  REQUIRE(src == 63);
  REQUIRE(dst == 32767);
  ReadinessWaitSet wait;
  REQUIRE(table.watch(dst, poll_in, wait) == 0);
  auto before = wait.sequence();
  CHECK(table.duplicate(dst, 0, true, dst) == dst);
  CHECK(table.get_fd_flags(dst) == 0);
  CHECK(wait.sequence() == before);
  CHECK(table.duplicate(src, 0, false, dst) == dst);
  CHECK(wait.sequence() != before);
  CHECK(table.file(dst) == a);
  CHECK(table.get_fd_flags(src) == 1);
  CHECK(table.get_fd_flags(dst) == 0);
  CHECK(table.set_fd_flags(dst, 3) == 0);
  CHECK(table.get_fd_flags(dst) == 1);
  REQUIRE(table.close(src) == 0);
  CHECK(table.file(dst) == a);
  CHECK(table.get_fd_flags(src) == -err::ebadf);
  REQUIRE(table.insert(b, 63) == src);
  CHECK(table.get_fd_flags(src) == 0);
  auto paths = table.paths();
  REQUIRE(paths.size() == 5);
  CHECK(paths[3].first == src);
  CHECK(paths[3].second == "b");
  CHECK(paths[4].first == dst);
  CHECK(paths[4].second == "a");
  CHECK(table.close(dst) == 0);
  CHECK(table.duplicate(src, 0, true, dst) == dst);
  CHECK(table.file(dst) == b);
}

TEST_CASE("libc B: closing a page and reusing its storage drops old subscriptions") {
  FdTable table;
  auto file = std::make_shared<File>();
  ReadinessWaitSet old;
  ReadinessWaitSet current;
  REQUIRE(table.insert(file, 127, true) == 127);
  REQUIRE(table.watch(127, poll_in, old) == 0);
  const auto before = old.sequence();
  REQUIRE(table.close(127) == 0);
  CHECK(old.sequence() != before);
  const auto retired = old.sequence();
  REQUIRE(table.insert(file, 32767, false) == 32767);
  CHECK(table.get_fd_flags(32767) == 0);
  CHECK(table.get_fd_flags(127) == -err::ebadf);
  REQUIRE(table.watch(32767, poll_in, current) == 0);
  const auto live = current.sequence();
  REQUIRE(table.close(32767) == 0);
  CHECK(current.sequence() != live);
  CHECK(old.sequence() == retired);
}
