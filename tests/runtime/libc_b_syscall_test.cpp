#include "libc_b/test.h"
#include "core/syscall.h"
#include "syscall_imports.h"

using namespace venture;
using namespace venture::test::libc_b;

TEST_CASE("A64 syscall imports preserve errno and futex semantics") {
  Thread owner;
  std::uint64_t data[16]{};
  test::syscall_imports::check(owner.thread, library(), h2g(data), false);
  auto& cpu = owner.thread.cpu();
  owner.thread.set_errno(123);
  cpu.set_x(8, 113); cpu.set_x(0, 1); cpu.set_x(1, h2g(data));
  linux_syscall(owner.thread);
  CHECK(cpu.x(0) == 0);
  CHECK(data[1] < 1'000'000'000u);
  CHECK(*owner.thread.errno_location() == 123);
  cpu.set_x(8, 114); cpu.set_x(0, UINT32_MAX); cpu.set_x(1, h2g(data));
  linux_syscall(owner.thread);
  CHECK(static_cast<std::int64_t>(cpu.x(0)) == -err::kEINVAL);
  CHECK(*owner.thread.errno_location() == 123);
}

TEST_CASE("A64 libc query benchmark" * doctest::skip()) {
  Thread owner;
  std::uint64_t data[16]{};
  test::syscall_imports::benchmark(owner.thread, library(), h2g(data), false, true);
}

TEST_CASE("A64 syscall import benchmark" * doctest::skip()) {
  Thread owner;
  std::uint64_t data[16]{};
  test::syscall_imports::benchmark(owner.thread, library(), h2g(data), false);
}
