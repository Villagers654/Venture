#include <doctest/doctest.h>
#include "core/address_space.h"
#include "core/hle_runtime.h"
#include "libc_a_test_support.h"
#include "memory_imports.h"
#include "platform/thread_priority.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>

using namespace venture;

namespace {
struct TransferSpace {
  GuestAddr base = AddressSpace::get().allocate(16384, kProtRead | kProtWrite, "[memory transfers]");
  ~TransferSpace() { if (base) AddressSpace::get().free(base); }
};
} // namespace

TEST_CASE("A64 memory transfers preserve results and overlap at guest routine cutoffs") {
  test::LibcFixture fixture;
  TransferSpace space;
  const auto p = space.base;
  REQUIRE(p);
  auto* bytes = g2h<unsigned char>(p);
  std::array<unsigned char, 1024> expected;
  constexpr unsigned dst = 3, src = 555;
  for (unsigned n : {0u, 1u, 31u, 32u, 33u, 95u, 96u, 97u, 127u, 128u, 129u, 255u}) {
    CAPTURE(n);
    for (unsigned i = 0; i < expected.size(); ++i) expected[i] = static_cast<unsigned char>(i * 13);
    std::memcpy(bytes, expected.data(), expected.size());
    CHECK(fixture.invoke("memcpy", {p + dst, p + src, n}) == p + dst);
    std::memcpy(expected.data() + dst, expected.data() + src, n);
    CHECK(std::equal(expected.begin(), expected.end(), bytes));
    CHECK(fixture.invoke("memcmp", {p + dst, p + src, n}) == 0);
    if (n) {
      bytes[dst + n - 1] = expected[dst + n - 1] = 0x80;
      bytes[src + n - 1] = expected[src + n - 1] = 0x7f;
      CHECK(static_cast<std::int32_t>(fixture.invoke("memcmp", {p + dst, p + src, n})) > 0);
      CHECK(static_cast<std::int32_t>(fixture.invoke("memcmp", {p + src, p + dst, n})) < 0);
    }
    for (unsigned d : {dst + 5, dst}) {
      const auto s = d == dst ? dst + 5 : dst;
      CHECK(fixture.invoke("memmove", {p + d, p + s, n}) == p + d);
      std::memmove(expected.data() + d, expected.data() + s, n);
      CHECK(std::equal(expected.begin(), expected.end(), bytes));
    }
    CHECK(fixture.invoke("memset", {p + dst, 0x153, n}) == p + dst);
    std::memset(expected.data() + dst, 0x53, n);
    CHECK(std::equal(expected.begin(), expected.end(), bytes));
  }
}

TEST_CASE("A64 string benchmark through guest imports" * doctest::skip()) {
  test::LibcFixture fixture;
  TransferSpace space;
  REQUIRE(space.base);
  test::memory_imports::benchmark_strings<std::uint64_t>(fixture.thread, space.base,
      [&](const char* name) { return fixture.data(name); });
}

TEST_CASE("A64 memory benchmark through guest imports" * doctest::skip()) {
  test::LibcFixture fixture;
  const auto& loop = test::memory_imports::loop64;
  const auto code = hle::code_stub(loop, "memory transfer benchmark");
  TransferSpace space;
  const auto p = space.base;
  REQUIRE(p);
  auto* args = g2h<std::uint64_t>(p);
  auto* src = g2h<unsigned char>(p + 1024);
  auto* dest = g2h<unsigned char>(p + 8192);
  std::memset(src, 0x34, 4096);
  constexpr unsigned iterations = 100000;
  auto sample = [&](const char* name, unsigned size) {
    const auto fn = fixture.data(name);
    REQUIRE(fn);
    const bool fill = std::strcmp(name, "memset") == 0;
    const bool comparing = std::strcmp(name, "memcmp") == 0;
    std::memset(dest - 1, 0xca, size + 2);
    if (comparing) std::memcpy(dest, src, size);
    args[0] = h2g(dest); args[1] = fill ? 0x12 : h2g(src); args[2] = size;
    const auto returned = comparing ? 0 : args[0];
    REQUIRE(fixture.thread.call(code, {p, fn, 128}) == returned);
    const auto start = std::chrono::steady_clock::now();
    const auto cpu = platform::thread_cpu_time_ns();
    const auto result = fixture.thread.call(code, {p, fn, iterations});
    const auto end_cpu = platform::thread_cpu_time_ns();
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    const auto per_call = cpu >= 0 && end_cpu >= cpu ? double(end_cpu - cpu) / iterations : -1.0;
    std::printf("A64 %s %u iterations=%u ns_per_call=%.3f cpu_ns_per_call=%.3f\n", name, size, iterations, ns / iterations, per_call);
    CHECK(result == returned);
    CHECK(std::all_of(dest, dest + size, [=](auto x) { return x == (fill ? 0x12 : 0x34); }));
    CHECK(dest[-1] == 0xca);
    CHECK(dest[size] == 0xca);
  };
  for (unsigned n : {32u, 96u, 128u, 129u, 256u, 4096u})
    for (const char* op : {"memcpy", "memmove", "memset", "memcmp"}) sample(op, n);
}
