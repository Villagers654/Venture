#include "gfx/mapped_readback.h"

#include <doctest/doctest.h>
#include <array>
#include <cstring>
#include <thread>

using venture::gfx::copy_mapped_readback;

TEST_CASE("mapped readback: cached and uncached copies match memcpy including tails and padding") {
  using Buffer = std::array<unsigned char, 4352>;
  alignas(64) Buffer source{};
  alignas(64) Buffer result{};
  Buffer expected{};
  for (std::size_t i = 0; i < source.size(); ++i)
    source[i] = static_cast<unsigned char>(i * 43 + i / 251);

  for (bool cached : {false, true}) {
    for (auto src : {0, 1, 16, 63, 64}) {
      for (auto dst : {0, 1, 15, 31, 64}) {
        for (auto size : {0, 1, 15, 16, 63, 64, 65, 255, 256, 257, 271, 319, 320, 4095, 4096, 4099}) {
          INFO("cached=" << cached << ", source=" << src << ", destination=" << dst << ", size=" << size);
          expected.fill(0xcd);
          result.fill(0xcd);
          std::memcpy(expected.data() + dst, source.data() + src, size);
          copy_mapped_readback(result.data() + dst, source.data() + src, size, cached);
          CHECK(result == expected);
        }
      }
    }
  }
}

TEST_CASE("mapped readback: reusing a buffer observes each completed write") {
  alignas(64) std::array<unsigned char, 16384> source{};
  std::array<unsigned char, 16384> result{};
  for (int frame = 0; frame < 4; ++frame) {
    std::thread producer([&] {
      for (std::size_t i = 0; i < source.size(); ++i)
        source[i] = static_cast<unsigned char>(i ^ (frame + 1));
    });
    producer.join();
    copy_mapped_readback(result.data(), source.data(), result.size(), false);
    CHECK(result == source);
  }
}
