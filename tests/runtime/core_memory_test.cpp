#include <doctest/doctest.h>
#include "core/address_space.h"
#include "core/error.h"
#include "platform/memory.h"
#include "platform/process_info.h"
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
