#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <latch>
#include <string_view>
#include <thread>
#include <vector>

#include "core/address_space.h"
#include "core/guest_heap.h"
#include "core/error.h"
#include "hle/libc/libc_a.h"
#include "libc_a_test_support.h"
using namespace venture;

// North Star (Unity 2022, Linux): Unity's allocator fell back to libc free with
// 0x20000000000, the first page of the guest arena, and mimalloc faulted in the
// host reading a segment header there. free, realloc and malloc_usable_size of
// memory no guest heap allocation owns leave that memory alone and return.
TEST_CASE("libc A free, realloc and malloc_usable_size skip memory no heap allocation owns") {
  test::LibcFixture f;
  // A segment-aligned page of bytes that are no mimalloc metadata, as the
  // guest arena's first page is not; mimalloc would chase them as pointers.
  constexpr std::uint64_t segment = 64ull << 20, page = 4096;
  const auto base = AddressSpace::get().allocate(segment, kProtRead | kProtWrite, "[anon:not a heap]", segment);
  REQUIRE(base);
  struct Release {
    GuestAddr p;
    ~Release() { AddressSpace::get().free(p); }
  } release{base};
  std::memset(g2h(base), 0xa5, page);
  for (const auto foreign : {base, base + 0x100}) {
    CHECK_FALSE(guest_heap::owns(g2h(foreign)));
    f.invoke("free", {foreign});
    CHECK(f.invoke("malloc_usable_size", {foreign}) == 0);
    *f.thread.errno_location() = 0;
    CHECK(f.invoke("realloc", {foreign, 64}) == 0);
    CHECK(*f.thread.errno_location() == err::kENOMEM);
  }
  const auto* bytes = g2h<unsigned char>(base);
  CHECK(std::all_of(bytes, bytes + page, [](unsigned char b) { return b == 0xa5; }));
  // Heap blocks are unaffected.
  const auto block = f.invoke("malloc", {48});
  REQUIRE(block);
  CHECK(guest_heap::owns(g2h(block)));
  CHECK(f.invoke("malloc_usable_size", {block}) >= 48);
  const auto grown = f.invoke("realloc", {block, 4096});
  REQUIRE(grown);
  CHECK(f.invoke("malloc_usable_size", {grown}) >= 4096);
  f.invoke("free", {grown});
}
// Aim XR (Unity 2019, OPS.Obfuscator): the IL2CPP metadata loader frees the
// std::string holding the metadata file's name, allocates and frees again,
// then opens the freed name. Bionic's allocators leave a freed small block's
// bytes alone until it is reused; mimalloc wrote its free-list link over the
// name's first word, so the loader opened a wrong path and no assembly loaded.
TEST_CASE("libc A free leaves a small block's bytes intact through later allocations and frees") {
  test::LibcFixture f;
  constexpr std::string_view name = "mono/2.0/DefaultWsdlHelpGenerator.aspx";
  const auto block = f.invoke("malloc", {name.size() + 1});
  REQUIRE(block);
  std::memcpy(g2h<char>(block), name.data(), name.size() + 1);
  f.invoke("free", {block});
  const auto big = f.invoke("malloc", {20000});
  REQUIRE(big);
  f.invoke("free", {big});
  const auto next = f.invoke("malloc", {name.size() + 1});
  REQUIRE(next);
  CHECK(next != block);
  CHECK(std::string_view(g2h<char>(block)) == name);
  f.invoke("free", {next});
  // Later frees release it; the heap keeps serving and freeing blocks.
  for (int i = 0; i < 64; ++i) {
    const auto p = f.invoke("malloc", {48});
    REQUIRE(p);
    f.invoke("free", {p});
  }
}

TEST_CASE("libc A per-thread byte accounting reports exact mallinfo across live and exited threads") {
  test::LibcFixture f;
  auto mallinfo_bytes = [&] {
    alignas(8) std::array<std::uint64_t, 10> out{};
    f.cpu.set_x(8, h2g(out.data()));
    f.invoke("mallinfo2");
    CHECK(out[0] == out[7]);
    return out[0];
  };
  const auto baseline = mallinfo_bytes();
  std::vector<void*> kept(4, nullptr);
  std::latch allocated(4);
  std::latch release(1);
  std::vector<std::thread> workers;
  for (std::size_t i = 0; i < kept.size(); ++i)
    workers.emplace_back([&, i] {
      void* temp = hle::libc::allocate(256);
      REQUIRE(temp);
      hle::libc::deallocate(temp);
      kept[i] = hle::libc::allocate(4096 + i * 64);
      REQUIRE(kept[i]);
      allocated.count_down();
      release.wait();
    });
  allocated.wait();
  std::uint64_t expected_delta = 0;
  for (void* p : kept) expected_delta += hle::libc::usable_size(p);
  CHECK(mallinfo_bytes() == baseline + expected_delta);
  release.count_down();
  for (auto& w : workers) w.join();
  CHECK(mallinfo_bytes() == baseline + expected_delta);
  for (void* p : kept) hle::libc::deallocate(p);
  CHECK(mallinfo_bytes() == baseline);
}
