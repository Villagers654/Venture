// SPDX-License-Identifier: GPL-3.0-or-later
#include <doctest/doctest.h>
#include "cpu/a64_code_read.h"
#include "platform/thread_priority.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>

TEST_CASE("A64 portable instruction reads match guest access and rewrites" * doctest::skip()) {
  using namespace venture;
  auto& space = AddressSpace::get();
  space.initialize(GuestIsa::a64);
  constexpr auto rwx = kProtRead | kProtWrite | kProtExec;
  constexpr auto page = kGuestPageSize;
  constexpr std::size_t words = page / 4;
  const auto base = space.allocate(page * 3, rwx, "[A64 code reads]");
  REQUIRE(base);
  auto* source = g2h<std::uint32_t>(base);
  for (std::size_t i = 0; i < 3 * words; ++i) source[i] = 0x11000000u + static_cast<std::uint32_t>(i);
  constexpr std::array in{0xd53be057u, 0xd503245fu, 0xd4400080u, 0xd50b743fu, 0xd5087631u, 0xd508765eu,
                          0xd5087a5fu, 0xd5087e5eu, 0xd508751fu, 0xd508711fu, 0xd65f03c0u, 0xd40000a1u};
  constexpr std::array out{0xd53be037u, 0xd503201fu, 0xd4200080u, 0u, 0u, 0u,
                           0u, 0u, 0u, 0u, 0xd65f03c0u, 0xd40000a1u};
  std::copy(in.begin(), in.end(), source + words - 5);
  std::array<std::uint32_t, 3 * words + 2> actual{};
  const auto check = [&](std::size_t begin, std::size_t n, bool middle) {
    actual.fill(0xdeadbeefu);
    a64_code::read_words(base + begin * 4, actual.data() + 1, n);
    CHECK(actual[0] == 0xdeadbeefu);
    CHECK(actual[n + 1] == 0xdeadbeefu);
    for (std::size_t i = 0; i < n; ++i) {
      const auto j = begin + i;
      const auto slot = j - (words - 5);
      const auto expected = !middle && j >= words && j < 2 * words ? 0u :
                            slot < out.size() ? out[slot] : source[j];
      REQUIRE(actual[i + 1] == expected);
    }
  };
  for (auto n : {0u, 1u, 2u, 3u, 4u, 5u, 7u, 8u, 15u, 16u, 17u, 31u, 32u, 64u, 255u, 256u}) {
    check(1, n, true);
    check(words - 5, n, true);
    check(words - n, n, true);
  }
  check(0, words * 3, true);
  // An unaligned PC can leave fewer than four bytes at a page boundary.
  // Return fault words without reading or looping on a zero-length prefix.
  for (auto offset : {1u, 2u, 3u}) {
    actual.fill(0xabcdef01u);
    a64_code::read_words(base + page - offset, actual.data() + 1, 4);
    CHECK(actual.front() == 0xabcdef01u);
    CHECK(std::all_of(actual.begin() + 1, actual.begin() + 5, [](auto v) { return v == 0; }));
    CHECK(actual[5] == 0xabcdef01u);
  }
  CHECK(platform::guarded_load_words(base, actual.data(), 0));
  CHECK(platform::guarded_load_words(base + 1, actual.data(), 0));
  CHECK_FALSE(platform::guarded_load_words(base + 1, actual.data(), 1));
  CHECK_FALSE(platform::guarded_load_words(base + page - 4, actual.data(), 2));
  CHECK_FALSE(platform::guarded_load_words(base, actual.data(), SIZE_MAX));
  REQUIRE(space.protect(base + page, page, kProtRead) == 0);
  check(0, words * 3, false);
  REQUIRE(space.protect(base + page, page, rwx) == 0);
  source[2 * words + 1] ^= 0x1000;
  check(0, words * 3, true);
  // Deny host reads while retaining an executable guest mapping.
  REQUIRE(platform::protect(base + page, page, kProtNone));
  CHECK_FALSE(platform::guarded_load_words(base + page, actual.data(), 4));
  check(words - 2, words + 4, false);
  REQUIRE(platform::protect(base + page, page, rwx));
  check(words - 2, words + 4, true);
  space.free(base);
}

TEST_CASE("A64 portable instruction read benchmark" * doctest::skip()) {
  using namespace venture;
  auto& space = AddressSpace::get();
  space.initialize(GuestIsa::a64);
  const auto base = space.allocate(kGuestPageSize * 2, kProtRead | kProtWrite | kProtExec, "[A64 fetch benchmark]");
  REQUIRE(base);
  auto* code = g2h<std::uint32_t>(base);
  std::array<std::uint32_t, 256> output;
  for (bool mixed : {false, true}) {
    for (std::size_t i = 0; i < kGuestPageSize / 2; ++i)
      code[i] = mixed && !(i % 7) ? 0xd503245fu : 0x91000000u + static_cast<std::uint32_t>(i);
    for (unsigned n : {1u, 2u, 4u, 8u, 16u, 32u, 64u, 256u}) {
      const unsigned calls = 1048576 / n;
      const auto fetch = [&](unsigned i) {
        const auto start = (i * 17) & 1023u;
        a64_code::read_words(base + 4 * start, output.data(), n);
        return output[i & (n - 1)];
      };
      std::uint64_t reference = 0;
      for (unsigned i = 0; i < 1024; ++i) {
        const auto offset = ((i * 17) & 1023u) + (i & (n - 1));
        const auto expected = mixed && !(offset % 7) ? 0xd503201fu : code[offset];
        REQUIRE(fetch(i) == expected);
        reference += expected;
      }
      for (unsigned sample = 0; sample < 7; ++sample) {
        std::uint64_t sum = 0;
        const auto start = std::chrono::steady_clock::now();
        const auto begin = platform::thread_cpu_time_ns();
        for (unsigned i = 0; i < calls; ++i) sum += fetch(i);
        const auto end = platform::thread_cpu_time_ns();
        const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
        REQUIRE(sum == reference * (calls / 1024));
        std::printf("A64FETCH %u %u %u %u %.3f %.3f\n", unsigned(mixed), n, sample, calls,
                    elapsed.count() / calls, begin >= 0 && end >= begin ? double(end - begin) / calls : -1.);
      }
    }
  }
  space.free(base);
}
