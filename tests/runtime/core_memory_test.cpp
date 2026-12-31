#include <doctest/doctest.h>
#include "core/address_space.h"
#include "core/error.h"
#include "platform/posix/arm64_memory_fault.h"
#include "platform/memory.h"
#include "platform/guarded_strings.h"
#include "platform/process_info.h"
#include "platform/thread_priority.h"
#include <algorithm>
#include <chrono>
#include <array>
#include <bit>
#include <cstring>
#include <memory>
#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>
#if defined(__linux__)
#include <sys/mman.h>
#include <unistd.h>
#endif
using namespace venture;
TEST_CASE("ARM64 native memory faults require a matching guest access") {
  using platform::detail::arm64_memory_access;
  using Access = platform::detail::Arm64MemoryAccess;
  constexpr std::uintptr_t pc = 0x1000, address = 0x2000;
  CHECK(arm64_memory_access(0, pc, address, false, true) == Access::write);
  CHECK(arm64_memory_access(0, pc, address, true, false) == Access::read);
  CHECK(arm64_memory_access(0, pc, address, true, true) == Access::unrelated);
  CHECK(arm64_memory_access(0, pc, address, false, false) == Access::unrelated);
  CHECK(arm64_memory_access(0, pc, pc, true, false) == Access::unrelated);
  CHECK(arm64_memory_access(0, pc, pc, false, true) == Access::unrelated);
  for (auto ec : {0x24u, 0x25u}) {
    const auto read = ec << 26, write = read | (1u << 6);
    CHECK(arm64_memory_access(read, pc, address, true, true) == Access::read);
    CHECK(arm64_memory_access(write, pc, address, true, true) == Access::write);
    CHECK(arm64_memory_access(read, pc, address, false, true) == Access::unrelated);
    CHECK(arm64_memory_access(write, pc, address, true, false) == Access::unrelated);
  }
  for (auto ec : {0x20u, 0x21u, 0x22u}) {
    CHECK(arm64_memory_access(ec << 26, pc, address, true, false) == Access::unrelated);
    CHECK(arm64_memory_access(ec << 26, pc, address, false, true) == Access::unrelated);
  }
}
TEST_CASE("grow-down VMAs map only requested pages and honor the stack limit") {
  auto& space = AddressSpace::get();
  const auto old_limit = space.stack_limit();
  struct Restore { AddressSpace& s; std::uint64_t n; ~Restore() { s.set_stack_limit(n); } } restore{space, old_limit};
  space.set_stack_limit(3 * kGuestPageSize);
  auto p = space.map(0, kGuestPageSize, kProtRead | kProtWrite,
      kMapPrivate | kMapAnonymous | kMapGrowDown | kMapStack, nullptr, 0, "[grow-down test]");
  REQUIRE(p > 0);
  struct Unmap { AddressSpace& s; GuestAddr p; ~Unmap() {
    MemoryRegion r; if (s.find(p, &r)) s.unmap(r.start, r.size);
  } } unmap{space, GuestAddr(p)};
  MemoryRegion r;
  REQUIRE(space.find(p, &r));
  CHECK(r.size == kGuestPageSize);
  CHECK(r.grow_down);
  CHECK_FALSE(space.is_guest_accessible(p - 1, 1, true));
  *g2h<std::uint64_t>(p) = 47;
  REQUIRE(space.grow_stack(p - 1, kProtWrite));
  CHECK(*g2h<std::uint64_t>(p) == 47);
  CHECK(*g2h<std::uint64_t>(p - kGuestPageSize) == 0);
  REQUIRE(space.grow_stack(p - 2 * kGuestPageSize, kProtRead));
  CHECK_FALSE(space.grow_stack(p - 2 * kGuestPageSize - 1, kProtWrite));
  REQUIRE(space.find(p, &r));
  CHECK(r.start == p - 2 * kGuestPageSize);
  CHECK(r.size == 3 * kGuestPageSize);
  CHECK_FALSE(space.is_guest_accessible(r.start - 1, 1, true));
}

TEST_CASE("grow-down guard gap blocks collision and MAP_STACK alone does not grow") {
  auto& space = AddressSpace::get();
  auto p = space.map(0, kGuestPageSize, kProtRead | kProtWrite,
      kMapPrivate | kMapAnonymous | kMapGrowDown, nullptr, 0, "[guard-gap stack]");
  REQUIRE(p > 0);
  const auto lower = p - kStackGuardGap - 2 * kGuestPageSize;
  REQUIRE(space.map(lower, kGuestPageSize, kProtRead | kProtWrite,
      kMapPrivate | kMapAnonymous | kMapFixedNoReplace, nullptr, 0, "[guard-gap neighbor]") == lower);
  REQUIRE(space.grow_stack(p - kGuestPageSize, kProtWrite)); // exactly the required gap remains
  CHECK_FALSE(space.grow_stack(p - 2 * kGuestPageSize, kProtWrite));
  CHECK(space.unmap(p - kGuestPageSize, 2 * kGuestPageSize) == 0);
  CHECK(space.unmap(lower, kGuestPageSize) == 0);
  auto plain = space.map(0, kGuestPageSize, kProtRead | kProtWrite,
      kMapPrivate | kMapAnonymous | kMapStack, nullptr, 0, "[MAP_STACK only]");
  REQUIRE(plain > 0);
  CHECK_FALSE(space.grow_stack(plain - 1, kProtWrite));
  CHECK(space.unmap(plain, kGuestPageSize) == 0);
  CHECK(space.map(0, kGuestPageSize, kProtRead,
      kMapShared | kMapAnonymous | kMapGrowDown, nullptr, 0, "[shared stack]") == -err::kEINVAL);
}

TEST_CASE("guarded stores preserve protections and contain destination faults") {
  auto& space = AddressSpace::get();
  const auto p = space.allocate(8192, kProtRead | kProtWrite, "[guarded store test]");
  REQUIRE(p != 0);
  const std::array<std::uint64_t, 2> value{17, 23};
  REQUIRE(platform::guarded_store(p + 4096 - 8, value.data(), sizeof(value)));
  CHECK(*g2h<std::uint64_t>(p + 4096 - 8) == 17);
  CHECK(*g2h<std::uint64_t>(p + 4096) == 23);
  REQUIRE(space.protect(p + 4096, 4096, kProtRead) == 0);
  CHECK_FALSE(platform::guarded_store(p + 4096, value.data(), sizeof(value)));
  CHECK(*g2h<std::uint64_t>(p + 4096) == 23);
  CHECK_FALSE(platform::guarded_store(p + 4096 - 8, value.data(), sizeof(value)));
  CHECK_FALSE(platform::guarded_store(0, value.data(), sizeof(value)));
  CHECK_FALSE(platform::guarded_store(UINT64_MAX - 7, value.data(), sizeof(value)));
  space.free(p);
  CHECK_FALSE(platform::guarded_store(p, value.data(), sizeof(value)));
}
TEST_CASE("guarded string scans report the first match or terminator on one guest page") {
  auto& space = AddressSpace::get();
  const auto p = space.allocate(3 * kGuestPageSize, kProtRead | kProtWrite, "[guarded string test]");
  REQUIRE(p);
  const auto start = p + kGuestPageSize, end = start + kGuestPageSize;
  REQUIRE(space.protect(p, kGuestPageSize, kProtNone) == 0);
  REQUIRE(space.protect(end, kGuestPageSize, kProtNone) == 0);
  CHECK_FALSE(platform::guarded_string(p, 16, 1).valid);
  CHECK_FALSE(platform::guarded_string(end, 1, 0).valid);
  CHECK_FALSE(platform::guarded_string(UINT64_MAX, 1, 0).valid);
  CHECK_FALSE(platform::guarded_string(end - 1, 2, 0).valid);
  CHECK(platform::guarded_string(end, 0, 0).valid);
  // Include every lane of misaligned vectors, the 64-byte reduction, all
  // scalar tails, and a stop at the last readable byte of the page.
  for (unsigned n = 1; n <= 145; ++n) {
    const auto address = end - n;
    auto* bytes = g2h<unsigned char>(address);
    std::memset(bytes, 0x7f, n);
    const auto miss = platform::guarded_string(address, n, 0xfe);
    REQUIRE((miss.valid && !miss.matched && miss.offset == n));
    for (unsigned i = 0; i < n; ++i) {
      bytes[i] = 0xfe;
      if (i + 1 < n) bytes[i + 1] = 0;
      const auto found = platform::guarded_string(address, n, 0xfe);
      REQUIRE((found.valid && found.matched && found.offset == i));
      bytes[i] = 0;
      if (i + 1 < n) bytes[i + 1] = 0xfe;
      const auto nul = platform::guarded_string(address, n, 0xfe);
      REQUIRE((nul.valid && !nul.matched && nul.offset == i));
      const auto zero = platform::guarded_string(address, n, 0);
      REQUIRE((zero.valid && zero.matched && zero.offset == i));
      bytes[i] = 0x7f;
    }
  }
  std::memset(g2h(start), 0xa5, kGuestPageSize);
  auto full = platform::guarded_string(start, kGuestPageSize, 0);
  CHECK((full.valid && full.offset == kGuestPageSize && !full.matched));
  *g2h<unsigned char>(end - 1) = 0;
  full = platform::guarded_string(start, kGuestPageSize, 0);
  CHECK((full.valid && full.offset == kGuestPageSize - 1 && full.matched));
  space.free(p);
}
TEST_CASE("guarded copies stop at both ends of unaligned guest ranges") {
  auto& space = AddressSpace::get();
  const auto p = space.allocate(3 * kGuestPageSize, kProtRead | kProtWrite, "[guarded read test]");
  REQUIRE(p != 0);
  const auto start = p + kGuestPageSize, end = start + kGuestPageSize;
  for (unsigned i = 0; i < kGuestPageSize; ++i)
    *g2h<unsigned char>(start + i) = static_cast<unsigned char>(i * 17);
  REQUIRE(space.protect(p, kGuestPageSize, kProtNone) == 0);
  REQUIRE(space.protect(end, kGuestPageSize, kProtNone) == 0);
  std::array<unsigned char, 2064> output{};
  for (unsigned n : {1u, 2u, 3u, 4u, 7u, 8u, 9u, 15u, 16u, 17u, 31u, 32u, 33u, 63u, 64u, 65u,
                     79u, 80u, 127u, 128u, 129u, 255u, 511u, 512u, 513u, 1023u, 1024u, 1025u,
                     2047u, 2048u, 2049u}) {
    CAPTURE(n);
    for (auto from : {start, start + 1, end - n}) {
      output.fill(0x5a);
      REQUIRE(platform::read_memory(from, output.data() + 1, n));
      CHECK(std::memcmp(output.data() + 1, g2h(from), n) == 0);
      CHECK(output.front() == 0x5a);
      CHECK(output[n + 1] == 0x5a);
      for (unsigned i = 1; i <= n; ++i) output[i] ^= 0xff;
      const unsigned char before = from == start ? 0 : *g2h<unsigned char>(from - 1);
      const unsigned char after = from + n == end ? 0 : *g2h<unsigned char>(from + n);
      REQUIRE(platform::guarded_store(from, output.data() + 1, n));
      CHECK(std::memcmp(output.data() + 1, g2h(from), n) == 0);
      if (from != start) CHECK(*g2h<unsigned char>(from - 1) == before);
      if (from + n != end) CHECK(*g2h<unsigned char>(from + n) == after);
    }
    CHECK_FALSE(platform::guarded_store(start - 1, output.data(), n));
    CHECK_FALSE(platform::guarded_store(end - n + 1, output.data(), n));
    CHECK_FALSE(platform::read_memory(start - 1, output.data(), n));
    CHECK_FALSE(platform::read_memory(end - n + 1, output.data(), n));
    CHECK_FALSE(platform::read_memory(UINT64_MAX - n + 1, output.data(), n));
  }
  CHECK(platform::read_memory(end, output.data(), 0));
  space.free(p);
}
TEST_CASE("guarded copies to and from host buffers need no address-space query") {
  // Guest string and memory calls copy into host stack buffers, and guest
  // memcpy writes into driver mappings (vkMapMemory). Those addresses must
  // stay below the limit past which every copy first parses the mappings.
  const auto limit = platform::host_user_address_limit();
  CHECK(std::has_single_bit(limit));
  CHECK(limit >= (std::uint64_t{1} << 39));
  std::array<char, 64> local{};
  auto heap = std::make_unique<char[]>(64u << 20);  // large enough to be its own mapping
  CHECK(h2g(local.data()) + local.size() <= limit);
  CHECK(h2g(heap.get()) + (64u << 20) <= limit);
  auto& space = AddressSpace::get();
  const auto p = space.allocate(8192, kProtRead | kProtWrite, "[host copy test]");
  REQUIRE(p != 0);
  std::memcpy(g2h<char>(p), "a guest string longer than eight bytes", 39);
  platform::ProcessActivity before{}, after{};
  const bool counted = platform::process_activity(before) && before.read_bytes;
  platform::NativeMemoryFault fault;
  for (int i = 0; i < 256; ++i) {
    REQUIRE(platform::read_memory(p, local.data(), 39));
    REQUIRE(platform::native_copy(h2g(heap.get()) + 4096 * i, p, 39, fault));
  }
  CHECK(std::memcmp(local.data(), "a guest string", 14) == 0);
  CHECK(std::memcmp(heap.get() + 4096 * 255, "a guest string", 14) == 0);
  // Linux counts the bytes read from files (rchar), /proc/self/maps included:
  // a query per copy would read megabytes here.
  if (counted && platform::process_activity(after)) CHECK(after.read_bytes - before.read_bytes < 64 * 1024);
  space.free(p);
}
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
TEST_CASE("short native memory benchmark" * doctest::skip()) {
  alignas(64) std::array<unsigned char, 4098> src{}, dest{};
  src.fill(0x34);
  const auto d = h2g(dest.data() + 1), s = h2g(src.data() + 1);
  platform::NativeMemoryFault fault{};
  constexpr unsigned iterations = 100000;
  auto sample = [&](const char* name, unsigned n, unsigned char value, auto operation) {
    dest.fill(0xca);
    if (std::strcmp(name, "overlap") == 0) dest.front() = value;
    bool ok = true;
    for (unsigned i = 0; i < 128; ++i) ok &= operation();
    REQUIRE(ok);
    const auto start = std::chrono::steady_clock::now();
    const auto cpu = platform::thread_cpu_time_ns();
    for (unsigned i = 0; i < iterations; ++i) ok &= operation();
    const auto end_cpu = platform::thread_cpu_time_ns();
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    const auto per_call = cpu >= 0 && end_cpu >= cpu ? double(end_cpu - cpu) / iterations : -1.0;
    std::printf("Native %s %u iterations=%u ns_per_call=%.3f cpu_ns_per_call=%.3f\n",
                name, n, iterations, ns / iterations, per_call);
    REQUIRE(ok);
    CHECK(std::all_of(dest.begin() + 1, dest.begin() + 1 + n, [=](auto byte) { return byte == value; }));
    CHECK(dest[n + 1] == 0xca);
  };
  for (unsigned n : {1u, 7u, 16u, 31u, 64u, 96u, 128u, 129u, 192u, 255u, 256u, 257u,
                     384u, 511u, 512u, 513u, 1024u, 4096u}) {
    CAPTURE(n);
    sample("guarded", n, 0x34, [&] { return platform::guarded_store(d, g2h(s), n); });
    sample("copy", n, 0x34, [&] { return platform::native_copy(d, s, n, fault); });
    sample("move", n, 0x34, [&] { return platform::native_move(d, s, n, fault); });
    sample("zero", n, 0, [&] { return platform::native_fill(d, 0, n, fault); });
    sample("fill", n, 0x12, [&] { return platform::native_fill(d, 0x12, n, fault); });
    sample("overlap", n, 0x45, [&] { return platform::native_move(d, d - 1, n, fault); });
  }
}

TEST_CASE("short checked copies, moves and fills stop at the guest page boundary") {
  auto& space = AddressSpace::get();
  const auto p = space.allocate(2 * kGuestPageSize, kProtRead | kProtWrite, "[checked copies]");
  REQUIRE(p);
  const auto guard = p + kGuestPageSize;
  REQUIRE(space.protect(guard, kGuestPageSize, kProtNone) == 0);
  std::array<unsigned char, 1024> src{}, dest{};
  for (unsigned i = 0; i < src.size(); ++i) src[i] = static_cast<unsigned char>(i + 1);
  platform::NativeMemoryFault fault{};
  for (auto n : {1u, 2u, 3u, 4u, 7u, 8u, 15u, 16u, 31u, 32u, 63u, 64u, 65u, 127u, 128u,
                 129u, 191u, 192u, 193u, 255u, 256u, 257u, 511u, 512u, 513u}) {
    CAPTURE(n);
    const auto start = guard - n;
    REQUIRE(platform::native_copy(start, h2g(src.data()), n, fault));
    REQUIRE(platform::native_move(h2g(dest.data()), start, n, fault));
    CHECK(std::memcmp(src.data(), dest.data(), n) == 0);
    REQUIRE(platform::native_fill(start, 0x100, n, fault));
    for (unsigned i = 0; i < n; ++i) CHECK(g2h<unsigned char>(start)[i] == 0);
    REQUIRE_FALSE(platform::native_copy(h2g(dest.data()), start + 1, n, fault));
    CHECK(fault.address == guard);
    CHECK_FALSE(fault.write);
    CHECK_FALSE(fault.bus);
    REQUIRE_FALSE(platform::native_move(start + 1, h2g(src.data()), n, fault));
    CHECK(fault.address == guard);
    CHECK(fault.write);
    CHECK_FALSE(fault.bus);
    for (int value : {0, 0x123}) {
      REQUIRE_FALSE(platform::native_fill(start + 1, value, n, fault));
      CHECK(fault.address == guard);
      CHECK(fault.write);
      CHECK_FALSE(fault.bus);
    }
  }
  REQUIRE_FALSE(platform::native_move(guard - 16, guard - 8, 16, fault));
  CHECK(fault.address == guard);
  CHECK_FALSE(fault.write);
  REQUIRE_FALSE(platform::native_move(guard - 8, guard - 16, 16, fault));
  CHECK(fault.address == guard);
  CHECK(fault.write);
  REQUIRE_FALSE(platform::native_copy(p, UINT64_MAX - 3, 8, fault));
  CHECK(fault.address == UINT64_MAX - 3);
  CHECK_FALSE(fault.write);
  REQUIRE_FALSE(platform::native_fill(UINT64_MAX - 3, 0x12, 8, fault));
  CHECK(fault.address == UINT64_MAX - 3);
  CHECK(fault.write);
  REQUIRE(platform::native_copy(guard, guard, 0, fault));
  REQUIRE(platform::native_move(guard, guard, 0, fault));
  REQUIRE(platform::native_fill(guard, 0, 0, fault));
  space.free(p);
}

TEST_CASE("short checked moves preserve bytes through the overlap and fill cutoffs") {
  std::array<unsigned char, 544> expected{}, actual{};
  platform::NativeMemoryFault fault{};
  for (unsigned n = 0; n <= 513; ++n) {
    CAPTURE(n);
    for (unsigned i = 0; i < expected.size(); ++i) expected[i] = static_cast<unsigned char>(i * 7 + n);
    actual = expected;
    for (unsigned d : {11u, 3u}) {
      const auto s = d == 3 ? 11 : 3;
      std::memmove(expected.data() + d, expected.data() + s, n);
      REQUIRE(platform::native_move(h2g(actual.data() + d), h2g(actual.data() + s), n, fault));
      CHECK(actual == expected);
    }
    std::memset(expected.data() + 1, 0x9b, n);
    REQUIRE(platform::native_fill(h2g(actual.data() + 1), 0x19b, n, fault));
    CHECK(actual == expected);
  }
}

TEST_CASE("short checked copies report file backing errors from the faulting thread") {
  // Mapping an empty file succeeds on Linux. Each access beyond EOF raises
  // SIGBUS, including a store through the guarded zero-fill path.
  std::unique_ptr<std::FILE, decltype(&std::fclose)> file(std::tmpfile(), std::fclose);
  REQUIRE(file);
  void* page = mmap(nullptr, kGuestPageSize, PROT_READ | PROT_WRITE, MAP_SHARED, fileno(file.get()), 0);
  REQUIRE(page != MAP_FAILED);
  std::atomic<unsigned> failures{};
  std::array<std::jthread, 4> workers;
  for (unsigned i = 0; i < workers.size(); ++i) workers[i] = std::jthread([&, i] {
    const auto bad = h2g(page) + 128 * i;
    std::array<unsigned char, 32> local{};
    platform::NativeMemoryFault fault{};
    for (unsigned pass = 0; pass < 32; ++pass) {
      if (platform::native_copy(h2g(local.data()), bad, 16, fault) ||
          !fault.bus || fault.write || fault.address != bad) ++failures;
      if (platform::native_fill(bad, 0, 16, fault) ||
          !fault.bus || !fault.write || fault.address != bad) ++failures;
      if (platform::guarded_store(bad, local.data(), local.size())) ++failures;
      if (platform::read_memory(bad, local.data(), local.size())) ++failures;
      if (!platform::native_fill(h2g(local.data()), 0, 16, fault)) ++failures;
    }
  });
  for (auto& worker : workers) worker.join();
  CHECK(failures == 0);
  CHECK(munmap(page, kGuestPageSize) == 0);
}

TEST_CASE("native memory restores the per-thread fault handler after each CRT call") {
  auto& space = AddressSpace::get();
  const auto p = space.allocate(2 * kGuestPageSize, kProtRead | kProtWrite, "[native memory scopes]");
  REQUIRE(p != 0);
  const auto blocked = p + kGuestPageSize;
  REQUIRE(space.protect(blocked, kGuestPageSize, kProtNone) == 0);
  using Op = platform::NativeMemoryOp;
  for (unsigned pass = 0; pass < 2; ++pass) {
    for (auto op : {Op::copy, Op::move, Op::fill, Op::compare, Op::find}) {
      const auto write = op == Op::fill;
      platform::NativeMemoryFault fault{};
      std::uint64_t result{};
      REQUIRE_FALSE(platform::native_memory(op, write ? blocked : p, write ? 0 : blocked, 64, 42, result, fault));
      CHECK(fault.address >= blocked);
      CHECK(fault.address < blocked + 64);
      CHECK(fault.write == write);
      CHECK_FALSE(fault.bus);
      REQUIRE(platform::native_fill(p, 42, 64, fault));
      REQUIRE(platform::native_memory(Op::find, 0, p, 64, 42, result, fault));
      CHECK(result == p);
    }
  }
  space.free(p);
}
TEST_CASE("native memory recovers blocked CRT writes from guest and host buffers") {
  auto& space = AddressSpace::get();
  const auto p = space.allocate(2 * kGuestPageSize, kProtRead | kProtWrite, "[native blocked writes]");
  REQUIRE(p != 0);
  const auto blocked = p + kGuestPageSize;
  REQUIRE(space.protect(blocked, kGuestPageSize, kProtRead) == 0);
  std::array<unsigned char, 65> buffer{};
  using Op = platform::NativeMemoryOp;
  for (auto op : {Op::copy, Op::move}) {
    for (bool guest : {true, false}) {
      platform::NativeMemoryFault fault{};
      std::uint64_t result{};
      REQUIRE_FALSE(platform::native_memory(op, blocked, guest ? p : h2g(buffer.data()),
          buffer.size(), 0, result, fault, guest));
      CHECK(fault.address >= blocked);
      CHECK(fault.address < blocked + buffer.size());
      CHECK(fault.write);
      CHECK_FALSE(fault.bus);
    }
  }
  space.free(p);
}
#endif
TEST_CASE("core memory 4 KiB splits, protections and fixed replacement") {
  auto& space = AddressSpace::get();
  auto p = space.allocate(4 * 4096, kProtRead | kProtWrite, "[map test]");
  REQUIRE(p != 0);
  *g2h<std::uint32_t>(p) = 42;
  *g2h<std::uint32_t>(p + 2 * 4096) = 99;
  CHECK(space.protect(p + 4096, 4096, kProtRead) == 0);
  std::uint32_t value = 7;
  CHECK_FALSE(platform::write_memory(p + 4096, &value, 4));
  CHECK(space.unmap(p + 4096, 4096) == 0);
  MemoryRegion region;
  CHECK_FALSE(space.find(p + 4096, &region));
  CHECK(space.find(p + 8192, &region));
  CHECK(space.map(p + 8192, 4096, kProtRead | kProtWrite, kMapFixedNoReplace | kMapPrivate | kMapAnonymous, nullptr, 0, "[replace]") == -err::kEEXIST);
  CHECK(space.map(p + 4096, 8192, kProtRead | kProtWrite, kMapFixed | kMapPrivate | kMapAnonymous, nullptr, 0, "[replace]") == static_cast<std::int64_t>(p + 4096));
  CHECK(*g2h<std::uint32_t>(p) == 42);
  CHECK(*g2h<std::uint32_t>(p + 8192) == 0);
  CHECK(space.protect(p + 1, 4096, kProtRead) == -err::kEINVAL);
  CHECK(space.unmap(p + 1, 4096) == -err::kEINVAL);
  space.free(p);
  CHECK_FALSE(space.find(p, &region));
}
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
TEST_CASE("Linux host permission queries follow live protections and holes") {
  const auto page = std::size_t(sysconf(_SC_PAGESIZE));
  auto* base = static_cast<unsigned char*>(mmap(nullptr, page * 4, PROT_READ | PROT_WRITE,
                                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  REQUIRE(base != MAP_FAILED);
  const auto address = h2g(base);
  CHECK(platform::memory_accessible(address, page * 4, true));
  CHECK(platform::memory_accessible(UINT64_MAX, 0, false));
  CHECK_FALSE(platform::memory_accessible(UINT64_MAX - 1, 4, false));
  for (int i = 0; i < 8; ++i) {
    REQUIRE(mprotect(base + page, page, PROT_READ) == 0);
    CHECK(platform::memory_accessible(address, 4 * page, false));
    CHECK(platform::memory_accessible(address, page, true));
    CHECK_FALSE(platform::memory_accessible(address + page - 1, 2, true));
    CHECK_FALSE(platform::memory_accessible(address, 4 * page, true));
    REQUIRE(mprotect(base + page, page, PROT_NONE) == 0);
    CHECK_FALSE(platform::memory_accessible(address + page - 1, 2, false));
    CHECK_FALSE(platform::memory_accessible(address + page, page, true));
    CHECK(platform::memory_accessible(address + 2 * page, 1, true));
    REQUIRE(mprotect(base + page, page, PROT_READ | PROT_WRITE) == 0);
    CHECK(platform::memory_accessible(address + page - 1, 2, true));
  }
  REQUIRE(munmap(base + page, page) == 0);
  CHECK_FALSE(platform::memory_accessible(address, page * 4, false));
  CHECK_FALSE(platform::memory_accessible(address + page, 1, false));
  CHECK(platform::memory_accessible(address + 2 * page, 2 * page, true));
  CHECK(munmap(base, page) == 0);
  CHECK(munmap(base + 2 * page, page * 2) == 0);
}
TEST_CASE("Linux host permission benchmark" * doctest::skip()) {
  const auto page = std::size_t(sysconf(_SC_PAGESIZE));
  constexpr unsigned count = 64;
  auto* base = static_cast<unsigned char*>(mmap(nullptr, page * count, PROT_READ | PROT_WRITE,
                                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  REQUIRE(base != MAP_FAILED);
  for (unsigned i = 1; i < count; i += 2) REQUIRE(mprotect(base + i * page, page, PROT_READ) == 0);
  std::uint32_t stack = 0;
  auto sample = [](const char* kind, GuestAddr p, std::size_t size, bool write, bool expected) {
    constexpr unsigned iterations = 512;
    unsigned accepted = 0;
    const auto before = platform::thread_cpu_time_ns();
    const auto start = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < iterations; ++i) accepted += platform::memory_accessible(p, size, write);
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    const auto after = platform::thread_cpu_time_ns();
    CHECK(accepted == (expected ? iterations : 0));
    std::printf("VMA %s count=%u wall_ns=%.2f cpu_ns=%.2f\n", kind, iterations, ns / iterations,
                before >= 0 && after >= before ? double(after - before) / iterations : -1.0);
  };
  sample("stack", h2g(&stack), sizeof(stack), true, true);
  sample("word", h2g(base), 4, true, true);
  sample("protected", h2g(base + page), 4, true, false);
  sample("boundary", h2g(base + page - 1), 2, false, true);
  sample("range", h2g(base), page * count, false, true);
  CHECK(munmap(base, page * count) == 0);
}
TEST_CASE("Linux guest writes respect the exact range and recover from protected pages") {
  auto& space = AddressSpace::get();
  const auto p = space.allocate(2 * kGuestPageSize, kProtRead | kProtWrite, "[write test]");
  REQUIRE(p != 0);
  const auto end = p + kGuestPageSize;
  std::array<unsigned char, 257> data{};
  for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<unsigned char>(i + 7);
  REQUIRE(space.protect(end, kGuestPageSize, kProtRead) == 0);
  CHECK(platform::write_memory(end, nullptr, 0));
  CHECK_FALSE(platform::write_memory(end, data.data(), 1));
  CHECK_FALSE(platform::write_memory(end - 8, data.data(), 9));
  CHECK(*g2h<unsigned char>(end) == 0);
  CHECK_FALSE(platform::write_memory(~GuestAddr{0} - 1, data.data(), 3));
  REQUIRE(space.protect(end, kGuestPageSize, 0) == 0);
  CHECK_FALSE(platform::write_memory(p, g2h(end), 1));
  CHECK_FALSE(platform::write_memory(end - 3, data.data(), 4));
  for (std::size_t n = 1; n <= data.size(); ++n) {
    *g2h<unsigned char>(end - n - 1) = 0xcd;
    REQUIRE(platform::write_memory(end - n, data.data(), n));
    CHECK(std::memcmp(g2h(end - n), data.data(), n) == 0);
    CHECK(*g2h<unsigned char>(end - n - 1) == 0xcd);
  }
  space.free(p);
}
#endif
TEST_CASE("core memory republishes executable and access state for the changed span only") {
  auto& space = AddressSpace::get();
  auto p = space.allocate(4 * 4096, kProtRead | kProtWrite, "[exec test]");
  REQUIRE(p != 0);
  CHECK_FALSE(space.is_guest_executable(p + 4096));
  CHECK(space.protect(p + 4096, 2 * 4096, kProtRead | kProtExec) == 0);
  CHECK_FALSE(space.is_guest_executable(p));
  CHECK(space.is_guest_executable(p + 4096));
  CHECK(space.is_guest_executable(p + 3 * 4096 - 1));
  CHECK_FALSE(space.is_guest_executable(p + 3 * 4096));
  CHECK(space.is_guest_accessible(p, 4096, true));
  CHECK_FALSE(space.is_guest_accessible(p + 4096, 1, true));
  CHECK(space.is_guest_accessible(p + 3 * 4096, 4096, true));
  CHECK(space.protect(p + 2 * 4096, 4096, kProtRead | kProtWrite) == 0);
  CHECK(space.is_guest_executable(p + 4096));
  CHECK_FALSE(space.is_guest_executable(p + 2 * 4096));
  CHECK(space.is_guest_accessible(p + 2 * 4096, 4096, true));
  CHECK(space.unmap(p + 4096, 4096) == 0);
  CHECK_FALSE(space.is_guest_executable(p + 4096));
  CHECK_FALSE(space.is_guest_accessible(p + 4096, 1, false));
  CHECK(space.is_guest_accessible(p, 4096, true));
  CHECK(space.map(p + 4096, 4096, kProtRead | kProtExec, kMapFixed | kMapPrivate | kMapAnonymous, nullptr, 0, "[exec test]") == static_cast<std::int64_t>(p + 4096));
  CHECK(space.is_guest_executable(p + 4096));
  space.free(p);
  CHECK_FALSE(space.is_guest_executable(p + 4096));
  CHECK_FALSE(space.is_guest_accessible(p, 4 * 4096, false));
}
TEST_CASE("core memory file private mapping and unsupported shared backing") {
  AddressSpace::FileReader reader = [](std::uint64_t offset, void* out, std::uint64_t n) {
    auto* p = static_cast<unsigned char*>(out);
    for (std::uint64_t i = 0; i < n; ++i) p[i] = static_cast<unsigned char>((offset + i) % 251);
    return true;
  };
  auto& space = AddressSpace::get();
  auto result = space.map(0, 8192, kProtRead, kMapPrivate, &reader, 4096, "file-test");
  REQUIRE(result > 0);
  auto p = static_cast<GuestAddr>(result);
  CHECK(*g2h<unsigned char>(p + 4097) == (8193 % 251));
  CHECK(space.map(0, 4096, kProtRead, kMapShared, &reader, 0, "shared-test") == -err::kEOPNOTSUPP);
  CHECK(space.unmap(p, 8192) == 0);
}
TEST_CASE("core memory madvise DONTNEED zeroes the range and keeps protections") {
  auto& space = AddressSpace::get();
  constexpr std::uint64_t page = kGuestPageSize;
  auto p = space.allocate(4 * page, kProtRead | kProtWrite, "[advise test]");
  REQUIRE(p != 0);
  std::memset(g2h(p), 0xa5, 4 * page);
  REQUIRE(space.protect(p + 2 * page, page, kProtRead) == 0);
  REQUIRE(space.advise(p + page, 2 * page, 4) == 0);
  CHECK(*g2h<unsigned char>(p) == 0xa5);
  CHECK(*g2h<unsigned char>(p + 3 * page) == 0xa5);
  for (std::uint64_t i = page; i < 3 * page; i += 509) CHECK(*g2h<unsigned char>(p + i) == 0);
  CHECK(*g2h<unsigned char>(p + 3 * page - 1) == 0);
  CHECK(space.is_guest_accessible(p + page, page, true));
  CHECK(space.is_guest_accessible(p + 2 * page, page, false));
  CHECK_FALSE(space.is_guest_accessible(p + 2 * page, page, true));
  MemoryRegion r;
  REQUIRE(space.find(p + 2 * page, &r));
  CHECK(r.prot == kProtRead);
  space.free(p);
}
#ifndef _WIN32  // Windows decommits and recommits the range, so an access can fail in between.
TEST_CASE("core memory madvise DONTNEED never blocks a concurrent access") {
  // The old decommit+commit path mprotects every region PROT_NONE between two
  // host calls; a thread touching the range in that window faults. One
  // madvise(MADV_DONTNEED) never removes protections, so a concurrent access
  // reads the old bytes or faults in a zero page and never fails. The advised
  // range is partial (both neighbours stay outside it) and holds a read-only page.
  auto& space = AddressSpace::get();
  constexpr std::uint64_t page = kGuestPageSize;
  const auto p = space.allocate(4 * page, kProtRead | kProtWrite, "[advise race test]");
  REQUIRE(p != 0);
  std::memset(g2h(p), 0xa5, 4 * page);
  REQUIRE(space.protect(p + 2 * page, page, kProtRead) == 0);
  std::atomic<bool> stop{false};
  std::atomic<bool> started{false};
  std::atomic<unsigned> failed{0};
  std::thread hammer([&] {
    std::array<unsigned char, 8> buf{};
    const std::uint64_t value = 0x11;
    while (!stop.load(std::memory_order_relaxed)) {
      if (!platform::read_memory(p + page, buf.data(), buf.size())) failed.fetch_add(1, std::memory_order_relaxed);
      if (!platform::write_memory(p + page, &value, sizeof(value))) failed.fetch_add(1, std::memory_order_relaxed);
      if (!platform::read_memory(p + 2 * page, buf.data(), buf.size())) failed.fetch_add(1, std::memory_order_relaxed);
      if (!platform::read_memory(p, buf.data(), buf.size())) failed.fetch_add(1, std::memory_order_relaxed);
      if (!platform::read_memory(p + 3 * page, buf.data(), buf.size())) failed.fetch_add(1, std::memory_order_relaxed);
      started.store(true, std::memory_order_release);
    }
  });
  while (!started.load(std::memory_order_acquire)) std::this_thread::yield();
  std::int64_t rc = 0;
  for (unsigned i = 0; i < 200 && rc == 0; ++i) rc = space.advise(p + page, 2 * page, 4);
  stop.store(true, std::memory_order_relaxed);
  hammer.join();
  REQUIRE(rc == 0);
  CHECK(failed.load(std::memory_order_relaxed) == 0);
  REQUIRE(space.advise(p + page, 2 * page, 4) == 0);
  CHECK(*g2h<unsigned char>(p) == 0xa5);
  CHECK(*g2h<unsigned char>(p + 3 * page) == 0xa5);
  CHECK(*g2h<unsigned char>(p + page) == 0);
  CHECK(*g2h<unsigned char>(p + 2 * page) == 0);
  CHECK(space.is_guest_accessible(p + page, page, true));
  CHECK_FALSE(space.is_guest_accessible(p + 2 * page, page, true));
  space.free(p);
}

TEST_CASE("core memory madvise DONTNEED never blocks a concurrent access to a file mapping") {
  // Private file mappings are host-anonymous pages filled once at map time, so
  // DONTNEED zero-fills them in every variant; what must not appear is a
  // protection window for a thread touching the range meanwhile.
  unsigned reads = 0;
  const AddressSpace::FileReader reader = [&reads](std::uint64_t offset, void* out, std::uint64_t n) {
    ++reads;
    auto* bytes = static_cast<unsigned char*>(out);
    for (std::uint64_t i = 0; i < n; ++i) bytes[i] = static_cast<unsigned char>((offset + i) % 251);
    return true;
  };
  auto& space = AddressSpace::get();
  constexpr std::uint64_t page = kGuestPageSize;
  const auto mapped = space.map(0, 4 * page, kProtRead | kProtWrite, kMapPrivate, &reader, 0, "[advise file race]");
  REQUIRE(mapped > 0);
  const auto p = static_cast<GuestAddr>(mapped);
  REQUIRE(reads == 1);
  std::atomic<bool> stop{false};
  std::atomic<bool> started{false};
  std::atomic<unsigned> failed{0};
  std::thread hammer([&] {
    std::array<unsigned char, 8> buf{};
    const std::uint64_t value = 0x11;
    while (!stop.load(std::memory_order_relaxed)) {
      if (!platform::read_memory(p, buf.data(), buf.size())) failed.fetch_add(1, std::memory_order_relaxed);
      if (!platform::write_memory(p, &value, sizeof(value))) failed.fetch_add(1, std::memory_order_relaxed);
      started.store(true, std::memory_order_release);
    }
  });
  while (!started.load(std::memory_order_acquire)) std::this_thread::yield();
  std::int64_t rc = 0;
  for (unsigned i = 0; i < 200 && rc == 0; ++i) rc = space.advise(p, 4 * page, 4);
  stop.store(true, std::memory_order_relaxed);
  hammer.join();
  REQUIRE(rc == 0);
  CHECK(failed.load(std::memory_order_relaxed) == 0);
  REQUIRE(space.advise(p, 4 * page, 4) == 0);
  CHECK(*g2h<unsigned char>(p) == 0);
  CHECK(reads == 1);
  CHECK(space.is_guest_accessible(p, 4 * page, true));
  CHECK(space.unmap(p, 4 * page) == 0);
}
#endif
TEST_CASE("core memory madvise DONTNEED zeroes ranges above the in-place limit") {
  auto& space = AddressSpace::get();
  constexpr std::uint64_t bytes = (2ull << 20) + kGuestPageSize;
  auto p = space.allocate(bytes, kProtRead | kProtWrite, "[advise large test]");
  REQUIRE(p != 0);
  std::memset(g2h(p), 0x5a, bytes);
  REQUIRE(space.advise(p, bytes, 4) == 0);
  for (std::uint64_t i = 0; i < bytes; i += 4093) CHECK(*g2h<unsigned char>(p + i) == 0);
  CHECK(*g2h<unsigned char>(p + bytes - 1) == 0);
  CHECK(space.is_guest_accessible(p, bytes, true));
  space.free(p);
}
TEST_CASE("core memory madvise DONTNEED zeroes a small range without blocking concurrent access") {
  // Under the in-place limit a read-write range is memset instead of
  // decommitted: no protection window and no unmap for a thread touching it.
  auto& space = AddressSpace::get();
  constexpr std::uint64_t page = kGuestPageSize;
  const std::uint64_t bytes = 64 * page;  // 256 KiB, under the 1 MiB default limit
  const auto p = space.allocate(bytes, kProtRead | kProtWrite, "[advise zero race]");
  REQUIRE(p != 0);
  std::memset(g2h(p), 0xa5, bytes);
  std::atomic<bool> stop{false};
  std::atomic<bool> started{false};
  std::atomic<unsigned> failed{0};
  std::thread hammer([&] {
    std::array<unsigned char, 8> buf{};
    const std::uint64_t value = 0x11;
    while (!stop.load(std::memory_order_relaxed)) {
      if (!platform::read_memory(p, buf.data(), buf.size())) failed.fetch_add(1, std::memory_order_relaxed);
      if (!platform::write_memory(p + bytes - page, &value, sizeof(value))) failed.fetch_add(1, std::memory_order_relaxed);
      started.store(true, std::memory_order_release);
    }
  });
  while (!started.load(std::memory_order_acquire)) std::this_thread::yield();
  std::int64_t rc = 0;
  for (unsigned i = 0; i < 200 && rc == 0; ++i) rc = space.advise(p, bytes, 4);
  stop.store(true, std::memory_order_relaxed);
  hammer.join();
  REQUIRE(rc == 0);
  CHECK(failed.load(std::memory_order_relaxed) == 0);
  REQUIRE(space.advise(p, bytes, 4) == 0);
  for (std::uint64_t i = 0; i < bytes; i += 4093) CHECK(*g2h<unsigned char>(p + i) == 0);
  CHECK(space.is_guest_accessible(p, bytes, true));
  space.free(p);
}
#if defined(__linux__)
TEST_CASE("core memory madvise DONTNEED keeps a small read-write range resident") {
  // Zeroing in place leaves the pages resident; decommit+commit zapped them, so
  // every re-touch faulted. mincore observes the difference directly.
  auto& space = AddressSpace::get();
  constexpr std::uint64_t page = kGuestPageSize;
  const std::uint64_t bytes = 4 * page;
  const auto p = space.allocate(bytes, kProtRead | kProtWrite, "[advise residency]");
  REQUIRE(p != 0);
  std::memset(g2h(p), 0xa5, bytes);
  std::vector<unsigned char> residency(bytes / page);
  REQUIRE(mincore(g2h(p), bytes, residency.data()) == 0);
  for (const auto byte : residency) REQUIRE((byte & 1) != 0);
  REQUIRE(space.advise(p, bytes, 4) == 0);
  std::fill(residency.begin(), residency.end(), 0);
  REQUIRE(mincore(g2h(p), bytes, residency.data()) == 0);
  for (const auto byte : residency) CHECK((byte & 1) != 0);
  for (std::uint64_t i = 0; i < bytes; i += 509) CHECK(*g2h<unsigned char>(p + i) == 0);
  space.free(p);
}
#endif
#if defined(__linux__)
TEST_CASE("core memory madvise DONTNEED treats a negative in-place limit as off") {
  // Runs under the ctest entry that sets VENTURE_MADV_ZERO_LIMIT=-1 (tests/CMakeLists.txt).
  // A negative value must not wrap around to "zero everything" (strtoull): it means off,
  // so the range takes the decommit path and its pages do not stay resident.
  const auto* limit = std::getenv("VENTURE_MADV_ZERO_LIMIT");
  if (!limit || *limit != '-') return;  // nothing to check without that entry's environment
  auto& space = AddressSpace::get();
  constexpr std::uint64_t page = kGuestPageSize;
  const std::uint64_t bytes = 4 * page;
  const auto p = space.allocate(bytes, kProtRead | kProtWrite, "[advise negative limit]");
  REQUIRE(p != 0);
  std::memset(g2h(p), 0xa5, bytes);
  REQUIRE(space.advise(p, bytes, 4) == 0);
  std::vector<unsigned char> residency(bytes / page);
  REQUIRE(mincore(g2h(p), bytes, residency.data()) == 0);
  for (const auto byte : residency) CHECK((byte & 1) == 0);
  for (std::uint64_t i = 0; i < bytes; i += 509) CHECK(*g2h<unsigned char>(p + i) == 0);
  space.free(p);
}
#endif

#if defined(__linux__)
TEST_CASE("core memory madvise DONTNEED refuses a shared file view") {
  // The shared-view check runs before any discarding or zeroing, so a coherent
  // OS-backed view is never replaced with zero-filled anonymous pages.
  std::FILE* file = std::tmpfile();
  REQUIRE(file != nullptr);
  REQUIRE(ftruncate(fileno(file), 2 * kGuestPageSize) == 0);
  auto& space = AddressSpace::get();
  const auto mapped = space.map_shared_file(fileno(file), 2 * kGuestPageSize, kProtRead | kProtWrite,
                                            kMapShared, 0, "[advise shared test]");
  REQUIRE(mapped > 0);
  const auto p = static_cast<GuestAddr>(mapped);
  *g2h<unsigned char>(p) = 0x5a;
  *g2h<unsigned char>(p + kGuestPageSize) = 0x6b;
  CHECK(space.advise(p, 2 * kGuestPageSize, 4) == -err::kEOPNOTSUPP);
  CHECK(*g2h<unsigned char>(p) == 0x5a);
  CHECK(*g2h<unsigned char>(p + kGuestPageSize) == 0x6b);
  CHECK(space.unmap(p, 2 * kGuestPageSize) == 0);
  std::fclose(file);
}
#endif
TEST_CASE("core memory supports 2 GiB reservations without truncation") {
  auto& space = AddressSpace::get();
  constexpr std::uint64_t bytes = 2ull * 1024 * 1024 * 1024;
  auto p = space.allocate(bytes, kProtNone, "[2 GiB]");
  REQUIRE(p != 0);
  MemoryRegion region;
  REQUIRE(space.find(p + bytes - 1, &region));
  CHECK(region.size == bytes);
  CHECK(space.protect(p, 4096, kProtRead | kProtWrite) == 0);
  CHECK(space.protect(p + bytes - 4096, 4096, kProtRead | kProtWrite) == 0);
  *g2h<std::uint64_t>(p) = 0x1234;
  *g2h<std::uint64_t>(p + bytes - 8) = 0xabcd;
  CHECK(*g2h<std::uint64_t>(p) == 0x1234);
  CHECK(*g2h<std::uint64_t>(p + bytes - 8) == 0xabcd);
  space.free(p);
}
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
// Linux backs an anonymous mapping as it is touched, so games map more than RAM
// plus swap (DOWNSHOT asked for 48 GiB read-write). Windows refuses to commit
// such a range whole; its pages are committed on first touch instead, from
// guest code, host code and the checked accessors alike.
TEST_CASE("core memory commits an anonymous mapping larger than the commit limit as it is touched") {
  // A job commit limit stands in for a full system commit limit (a system-managed
  // page file would grow instead); it is lifted again at the end.
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  REQUIRE(job);
  PROCESS_MEMORY_COUNTERS_EX counters{};
  REQUIRE(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                               sizeof(counters)));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
  limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
  limit.ProcessMemoryLimit = counters.PrivateUsage + (2ull << 30);
  REQUIRE(SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit)));
  REQUIRE(AssignProcessToJobObject(job, GetCurrentProcess()));
  struct Lift { HANDLE job; ~Lift() {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION none{};
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &none, sizeof(none));
    CloseHandle(job);
  } } lift{job};
  auto& space = AddressSpace::get();
  const std::uint64_t size = 8ull << 30;
  auto mapped = space.map(0, size, kProtRead | kProtWrite, kMapPrivate | kMapAnonymous, nullptr, 0, "[overcommit]");
  REQUIRE(mapped > 0);
  const auto p = static_cast<GuestAddr>(mapped);
  // Plain host access commits the touched chunk only.
  *g2h<std::uint64_t>(p) = 0x1234;
  *g2h<std::uint64_t>(p + size / 2) = 0x5678;
  *g2h<std::uint64_t>(p + size - 8) = 0x9abc;
  CHECK(*g2h<std::uint64_t>(p) == 0x1234);
  CHECK(*g2h<std::uint64_t>(p + size / 2) == 0x5678);
  CHECK(*g2h<std::uint64_t>(p + size - 8) == 0x9abc);
  CHECK(*g2h<std::uint64_t>(p + (1ull << 30)) == 0);
  auto committed = platform::committed_bytes(p, size);
  REQUIRE(committed);
  CHECK(*committed < (64ull << 20));
  // The checked accessors see untouched pages as the mapping's.
  const GuestAddr untouched = p + (3ull << 30);
  std::uint64_t value = 1;
  CHECK(platform::memory_accessible(untouched, 8, true));
  CHECK(platform::read_memory(untouched + (1 << 20), &value, 8));
  CHECK(value == 0);
  value = 0x77;
  CHECK(platform::write_memory(untouched + (2 << 20), &value, 8));
  CHECK(*g2h<std::uint64_t>(untouched + (2 << 20)) == 0x77);
  // A protection change reaches untouched pages too.
  const GuestAddr readonly = p + (5ull << 30), none = p + (6ull << 30);
  CHECK(space.protect(readonly, 1 << 20, kProtRead) == 0);
  CHECK(space.protect(none, 1 << 20, kProtNone) == 0);
  CHECK(platform::read_memory(readonly, &value, 8));
  CHECK(value == 0);
  CHECK_FALSE(platform::write_memory(readonly, &value, 8));
  CHECK_FALSE(platform::guarded_store(readonly + 4096, &value, 8));
  CHECK_FALSE(platform::read_memory(none, &value, 8));
  CHECK(space.protect(none, 1 << 20, kProtRead | kProtWrite) == 0);
  *g2h<std::uint64_t>(none) = 0x42;
  CHECK(*g2h<std::uint64_t>(none) == 0x42);
  // MADV_DONTNEED leaves zero pages behind, still committed on touch.
  CHECK(space.advise(p, 1 << 20, 4) == 0);
  CHECK(*g2h<std::uint64_t>(p) == 0);
  *g2h<std::uint64_t>(p) = 5;
  CHECK(*g2h<std::uint64_t>(p) == 5);
  CHECK(space.unmap(p, size) == 0);
  // The range is ordinary again: a small mapping there commits at once.
  REQUIRE(space.map(p, 1 << 20, kProtRead, kMapPrivate | kMapAnonymous | kMapFixedNoReplace, nullptr, 0,
                    "[after overcommit]") == static_cast<std::int64_t>(p));
  CHECK_FALSE(platform::write_memory(p, &value, 8));
  committed = platform::committed_bytes(p, 1 << 20);
  REQUIRE(committed);
  CHECK(*committed == (1u << 20));
  CHECK(space.unmap(p, 1 << 20) == 0);
}
#endif
