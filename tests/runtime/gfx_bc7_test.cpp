#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cfenv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <vector>

#include "gfx/texture_decode.h"

namespace {
using namespace venture;

// With alpha constrained to 0 and 255, each group has just one legal
// selector. Compute the endpoint nearest to its mean using integer
// quotients and even ties, independently of the encoder's float fit.
unsigned channel(unsigned sum, unsigned count, unsigned p) {
  if (sum <= count * p) return 0;
  const unsigned n = sum - count * p;
  const unsigned q = n / (2 * count), r = n % (2 * count);
  return std::min(127u, q + (r > count || (r == count && (q & 1))));
}

TEST_CASE("BC7 vector cutouts agree with scalar edge replication at every alpha") {
  // A 9-pixel stride gives two unaligned full blocks and one partial
  // block. An explicit fourth row and the implicit edge must agree.
  constexpr unsigned w = 9, layers = 12 * 256, stride = w * 4;
  std::vector<std::uint8_t> src(stride * 3 * layers), padded(stride * 4 * layers);
  for (unsigned layer = 0; layer < layers; ++layer) {
    auto* p = src.data() + layer * stride * 3;
    for (unsigned y = 0; y < 3; ++y) {
      for (unsigned x = 0; x < w; ++x) {
        auto* pixel = p + y * stride + x * 4;
        for (unsigned c = 0; c < 3; ++c)
          pixel[c] = std::uint8_t(x * 53 + y * 79 + c * 37 + layer);
        const bool probe = 4 * y + (x & 3) == layer / 256;
        pixel[3] = std::uint8_t(probe ? layer % 256 : ((x + y + x / 4) & 1) * 255);
      }
    }
    auto* q = padded.data() + layer * stride * 4;
    std::copy_n(p, stride * 3, q);
    std::copy_n(p + stride * 2, stride, q + stride * 3);
  }
  CHECK(gfx::encode_bc7(w, 4, layers, padded) == gfx::encode_bc7(w, 3, layers, src));
}

TEST_CASE("BC7 cutout endpoint and anchor bits for every mixed alpha mask") {
  constexpr unsigned layers = 65534;
  std::vector<std::uint8_t> rgba(layers * 64), expected(layers * 16);
  std::uint32_t seed = 71;
  for (unsigned mask = 1; mask <= layers; ++mask) {
    unsigned counts[2]{}, sums[2][4]{};
    for (unsigned i = 0; i < 16; ++i) {
      const unsigned opaque = (mask >> i) & 1;
      auto* pixel = rgba.data() + (mask - 1) * 64 + i * 4;
      ++counts[opaque];
      for (unsigned c = 0; c < 4; ++c) {
        seed = seed * 1664525u + 1013904223u;
        pixel[c] = std::uint8_t(c == 3 ? opaque * 255 : seed >> 24);
        sums[opaque][c] += pixel[c];
      }
    }
    unsigned bit = (mask - 1) * 128;
    const auto put = [&](unsigned value, unsigned width) {
      for (unsigned i = 0; i < width; ++i, ++bit)
        expected[bit / 8] |= std::uint8_t(((value >> i) & 1) << (bit % 8));
    };
    const unsigned anchor = mask & 1;
    put(64, 7);
    for (unsigned c = 0; c < 4; ++c)
      for (unsigned p : {anchor, 1 - anchor})
        put(channel(sums[p][c], counts[p], p), 7);
    put(anchor, 1);
    put(1 - anchor, 1);
    put(0, 3);
    for (unsigned i = 1; i < 16; ++i)
      put(((mask >> i) & 1) == anchor ? 0 : 15, 4);
  }
  const auto encoded = gfx::encode_bc7(4, 4, layers, rgba);
  REQUIRE(encoded.size() == expected.size());
  for (unsigned mask = 1; mask <= layers; ++mask) {
    CAPTURE(mask);
    const auto offset = (mask - 1) * 16;
    REQUIRE(std::equal(expected.begin() + offset, expected.begin() + offset + 16, encoded.begin() + offset));
  }
}

// Read the final mode-6 endpoints and selectors. Exhaustively score every
// palette entry with the right alpha, including ties and reversed anchors.
TEST_CASE("BC7 exact alpha uses the first best matching palette entry") {
  constexpr unsigned layers = 4096;
  std::vector<std::uint8_t> rgba(layers * 64);
  std::uint32_t seed = 24;
  for (unsigned n = 0; n < layers; ++n) {
    for (unsigned i = 0; i < 16; ++i) {
      auto* p = rgba.data() + 64 * n + 4 * i;
      for (unsigned c = 0; c < 4; ++c) {
        seed = seed * 1664525u + 1013904223u;
        p[c] = std::uint8_t(seed >> 24);
      }
      const unsigned a = n % 3 == 2 ? p[3] : 1 + (p[3] % (1 + n % 36));
      p[3] = std::uint8_t(i % 3 ? a : 0);
      if (n % 3 == 1) p[3] = 255 - p[3];
      if (n % 3 == 2 && i % 4 == 1) p[3] = 255;
    }
  }
  auto encoded = gfx::encode_bc7(4, 4, layers, rgba);
  REQUIRE(encoded.size() == layers * 16);
  constexpr unsigned weights[]{0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
  unsigned coverage[2][2]{};
  for (unsigned n = 0; n < layers; ++n) {
    unsigned bit = n * 128;
    const auto get = [&](unsigned width) {
      unsigned v = 0;
      for (unsigned i = 0; i < width; ++i, ++bit)
        v |= ((encoded[bit / 8] >> (bit % 8)) & 1u) << i;
      return v;
    };
    CAPTURE(n);
    REQUIRE(get(7) == 64);
    std::array<unsigned, 4> ends[2];
    for (int c = 0; c < 4; ++c)
      for (auto& e : ends) e[c] = get(7) * 2;
    for (auto& e : ends) {
      const auto p = get(1);
      for (auto& c : e) c += p;
    }
    if (ends[0][3] == ends[1][3]) continue;
    const bool flipped = ends[0][3] > ends[1][3];
    if (flipped) std::swap(ends[0], ends[1]);
    for (unsigned i = 0; i < 16; ++i) {
      unsigned index = get(i ? 4 : 3);
      if (flipped) index = 15 - index;
      const auto* p = rgba.data() + n * 64 + i * 4;
      if (p[3] != 0 && p[3] != 255) continue;
      unsigned count = 0, best = 16, error = 1u << 24;
      for (unsigned k = 0; k < 16; ++k) {
        const auto interpolate = [&](unsigned c) {
          return int((ends[0][c] * (64 - weights[k]) + ends[1][c] * weights[k] + 32) >> 6);
        };
        if (interpolate(3) != p[3]) continue;
        ++count;
        unsigned sum = 0;
        for (unsigned c = 0; c < 3; ++c) {
          const int d = interpolate(c) - p[c];
          sum += unsigned(d * d);
        }
        if (sum < error) {
          best = k;
          error = sum;
        }
      }
      REQUIRE(index == best);
      ++coverage[p[3] == 255][count > 1];
    }
  }
  for (const auto& row : coverage) {
    REQUIRE(row[0] > 0);
    REQUIRE(row[1] > 0);
  }
}

// ASTC LDR void extents with arbitrary low bytes, including values which
// would yield the wrong result if rounded to the nearest UNORM8 instead.
void fill_solid(std::uint8_t* block, unsigned i) {
  block[0] = 0xfc;
  block[1] = 0xfd;
  std::fill_n(block + 2, 6, 0xff);
  for (unsigned c = 0; c < 4; ++c) {
    const unsigned v = i * (2 * c + 1) + 517 * c;
    block[8 + 2 * c] = std::uint8_t(v);
    block[9 + 2 * c] = std::uint8_t(v >> 8);
  }
}

TEST_CASE("BC7 constant ASTC conversion covers every UNORM16 input") {
  constexpr unsigned side = 1024;
  std::vector<std::uint8_t> packed(side * side), expected(packed.size()), rgba(packed.size() * 4);
  for (unsigned i = 0; i < 65536; ++i) {
    auto* src = packed.data() + 16 * i;
    fill_solid(src, i);
    const unsigned p = src[15] & 1;
    std::uint64_t word = 64 | (std::uint64_t(p) << 63);
    for (unsigned c = 0; c < 4; ++c) {
      const unsigned value = src[9 + 2 * c];
      const auto q = std::uint64_t(channel(value, 1, p));
      word |= q << (7 + 14 * c);
      word |= q << (14 + 14 * c);
      for (unsigned y = 0; y < 4; ++y) {
        const unsigned pixel = (4 * (i / 256) + y) * side + 4 * (i % 256);
        for (unsigned x = 0; x < 4; ++x) rgba[4 * (pixel + x) + c] = std::uint8_t(value);
      }
    }
    for (unsigned j = 0; j < 8; ++j) expected[16 * i + j] = std::uint8_t(word >> (8 * j));
    expected[16 * i + 8] = std::uint8_t(p);
  }
  CHECK(gfx::encode_bc7(side, side, 1, rgba) == expected);
  for (const auto format : {0x93B0u, 0x93D0u}) {
    CHECK(gfx::decode_astc(format, side, side, 1, packed) == rgba);
    CHECK(gfx::transcode_astc_bc7(format, side, side, 1, packed) == expected);
  }
}

// One partition, direct luminance endpoints 0 and 255, a 4x4 grid
// of two-bit weights increasing from left to right.
constexpr std::array<std::uint8_t, 16> ramp{
    0x42, 0, 0, 0xfe, 1, 0, 0, 0, 0, 0, 0, 0, 0x27, 0x27, 0x27, 0x27};

TEST_CASE("BC7 constant and mixed ASTC blocks preserve edges and slice order") {
  const auto gradient = gfx::decode_astc(0x93B0, 4, 4, 1, ramp);
  REQUIRE(gradient[0] == 0);
  REQUIRE(gradient[12] == 255);
  constexpr unsigned w = 37, h = 23, layers = 3;
  for (const auto base : {0x93B0u, 0x93D0u}) {
    for (unsigned f = base; f < base + 14; ++f) {
      CAPTURE(f);
      gfx::AstcFormat fmt{};
      REQUIRE(gfx::astc_format(f, fmt));
      const unsigned cols = (w + fmt.block_width - 1) / fmt.block_width;
      const unsigned rows = (h + fmt.block_height - 1) / fmt.block_height;
      std::vector<std::uint8_t> packed(gfx::astc_size(f, w, h, layers));
      for (unsigned i = 0; i < packed.size() / 16; ++i) fill_solid(packed.data() + i * 16, i * 971);
      std::vector<std::uint8_t> rgba(w * h * layers * 4);
      for (unsigned z = 0; z < layers; ++z)
        for (unsigned y = 0; y < h; ++y)
          for (unsigned x = 0; x < w; ++x) {
            const auto block = (z * rows + y / fmt.block_height) * cols + x / fmt.block_width;
            const auto pixel = (z * h + y) * w + x;
            for (unsigned c = 0; c < 4; ++c) rgba[4 * pixel + c] = packed[16 * block + 9 + 2 * c];
          }
      CHECK(gfx::decode_astc(f, w, h, layers, packed) == rgba);
      CHECK(gfx::transcode_astc_bc7(f, w, h, layers, packed) == gfx::encode_bc7(w, h, layers, rgba));
      // Mix genuine gradients with solids. Put an invalid extent into
      // the final block so a prefix match alone cannot select a fast path.
      std::copy(ramp.begin(), ramp.end(), packed.begin() + 16 * cols * rows);
      packed[packed.size() - 9] = 0;
      const auto decoded = gfx::decode_astc(f, w, h, layers, packed);
      CHECK(decoded != rgba);
      CHECK(gfx::transcode_astc_bc7(f, w, h, layers, packed) == gfx::encode_bc7(w, h, layers, decoded));
    }
  }
}

TEST_CASE("BC7 mixed ASTC gathers cross layer and batch boundaries") {
  // The first 8192 blocks are uniform. The next batch straddles
  // two layer boundaries. The last layer ends inside a short batch.
  constexpr unsigned w = 516, h = 132, layers = 5;
  const unsigned cols = w / 4, count = cols * (h / 4) * layers;
  for (const auto f : {0x93B0u, 0x93D0u}) {
    const auto gradient = gfx::decode_astc(f, 4, 4, 1, ramp);
    const std::array<std::uint8_t, 16> invalid{};
    const auto error = gfx::decode_astc(f, 4, 4, 1, invalid);
    std::vector<std::uint8_t> packed(count * 16), rgba(count * 64);
    for (unsigned i = 0; i < count; ++i) {
      auto* block = packed.data() + i * 16;
      const bool detail = i >= 8192 && (i % 3 == 0 || i == 8192 || i == 16383 || i == count - 1);
      const bool bad = i == 16383;
      if (detail) {
        const auto& src = bad ? invalid : ramp;
        std::copy(src.begin(), src.end(), block);
      } else {
        fill_solid(block, i * 991);
      }
      for (unsigned y = 0; y < 4; ++y) {
        auto* row = rgba.data() + ((i / cols * 4 + y) * w + i % cols * 4) * 4;
        for (unsigned j = 0; j < 16; ++j)
          row[j] = detail ? (bad ? error : gradient)[16 * y + j] : block[9 + 2 * (j % 4)];
      }
    }
    CHECK(gfx::decode_astc(f, w, h, layers, packed) == rgba);
    CHECK(gfx::transcode_astc_bc7(f, w, h, layers, packed) == gfx::encode_bc7(w, h, layers, rgba));
  }
}

TEST_CASE("BC7 solid endpoint rounding agrees with padded blocks") {
  const int previous = std::fegetround();
  REQUIRE(previous != -1);
  const auto check = [](int mode) {
    if (std::fesetround(mode)) return false;
    std::array<std::uint8_t, 16> packed{};
    std::array<std::uint8_t, 64> rgba{};
    for (unsigned i = 0; i < 256; ++i) {
      fill_solid(packed.data(), i * 257);
      for (unsigned j = 0; j < rgba.size(); ++j) rgba[j] = packed[9 + 2 * (j % 4)];
      const auto reference = gfx::encode_bc7(1, 1, 1, std::span(rgba).first(4));
      if (gfx::encode_bc7(4, 4, 1, rgba) != reference ||
          gfx::transcode_astc_bc7(0x93B0, 4, 4, 1, packed) != reference)
        return false;
    }
    return true;
  };
  for (int mode : {FE_TONEAREST, FE_DOWNWARD, FE_TOWARDZERO, FE_UPWARD}) {
    const bool matched = check(mode);
    REQUIRE(std::fesetround(previous) == 0);
    CHECK(matched);
  }
}

TEST_CASE("BC7 ASTC conversion benchmark" * doctest::skip()) {
  struct Case {
    const char* name;
    unsigned format;
    unsigned side;
    unsigned period;
  };
  constexpr Case cases[]{
      {"solid4", 0x93B0, 512, 0}, {"solid8", 0x93D7, 512, 0},
      {"solid6", 0x93B4, 96, 0}, {"sparse", 0x93B0, 256, 32},
      {"mixed", 0x93D0, 128, 2}, {"dense", 0x93B0, 128, 1},
      {"mixed48", 0x93B0, 48, 2}, {"mixed64", 0x93B0, 64, 2},
      {"mixed68", 0x93B0, 68, 2}, {"mixed88", 0x93B0, 88, 2},
      {"mixed92", 0x93B0, 92, 2}, {"mixed256", 0x93B0, 256, 2},
      {"sparse68", 0x93B0, 68, 8}, {"sparse128", 0x93B0, 128, 8},
      {"sparse512", 0x93B0, 512, 8}, {"sparse32", 0x93B0, 32, 8}};
  for (auto [name, format, side, period] : cases) {
    std::vector<std::uint8_t> packed(gfx::astc_size(format, side, side, 1));
    const auto blocks = packed.size() / 16;
    for (unsigned i = 0; i < blocks; ++i) {
      if (period && (i + 1) % period == 0)
        std::copy(ramp.begin(), ramp.end(), packed.begin() + i * 16);
      else
        fill_solid(packed.data() + i * 16, i * 997);
    }
    const auto pixels = gfx::decode_astc(format, side, side, 1, packed);
    const auto compressed = gfx::encode_bc7(side, side, 1, pixels);
    for (bool bc7 : {false, true}) {
      const auto& reference = bc7 ? compressed : pixels;
      const auto run = [&] {
        return bc7 ? gfx::transcode_astc_bc7(format, side, side, 1, packed)
                   : gfx::decode_astc(format, side, side, 1, packed);
      };
      REQUIRE(run() == reference);
      std::array<double, 7> samples{};
      for (auto& ns : samples) {
        const auto start = std::chrono::steady_clock::now();
        const auto output = run();
        ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / blocks;
        REQUIRE(output == reference);
      }
      std::sort(samples.begin(), samples.end());
      std::uint32_t checksum = 0;
      for (auto x : reference) checksum = checksum * 31 + x;
      std::printf("ASTC case=%s_%s ns=%.3f blocks=%zu checksum=%u\n",
                  name, bc7 ? "bc7" : "rgba", samples[3], blocks, checksum);
    }
  }
}

TEST_CASE("BC7 block encoding benchmark" * doctest::skip()) {
  constexpr unsigned side = 256, blocks = side * side / 16;
  std::vector<std::uint8_t> rgba(side * side * 4);
  for (std::string_view kind : {"flat", "cutout", "isolated", "opaque", "soft", "random", "edge", "light", "dark"}) {
    std::uint32_t seed = 39;
    for (unsigned i = 0; i < side * side; ++i) {
      auto* p = rgba.data() + i * 4;
      for (unsigned c = 0; c < 4; ++c) {
        seed = seed * 1664525u + 1013904223u;
        p[c] = std::uint8_t(kind == "flat" ? 58 * c : seed >> 24);
      }
      if (kind == "cutout") p[3] = p[3] & 128 ? 255 : 0;
      if (kind == "isolated") p[3] = ((i % 4) | ((i / side) % 4)) ? 0 : 255;
      if (kind == "opaque") p[3] = 255;
      if (kind == "edge") p[3] = i % 4 ? 255 : std::uint8_t(p[3] >> 1);
      if (kind == "light") p[3] = i % 4 ? 255 : std::uint8_t(248 + (p[3] & 7));
      if (kind == "dark") p[3] = i % 4 ? 0 : std::uint8_t(p[3] & 7);
      if (kind == "soft") p[3] = p[3] < 64 ? 0 : p[3] >= 192 ? 255 : p[3];
    }
    const auto expected = gfx::encode_bc7(side, side, 1, rgba);
    REQUIRE(expected.size() == blocks * 16);
    std::array<double, 7> samples{};
    for (auto& ns : samples) {
      const auto start = std::chrono::steady_clock::now();
      auto output = gfx::encode_bc7(side, side, 1, rgba);
      ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / blocks;
      REQUIRE(output == expected);
    }
    std::sort(samples.begin(), samples.end());
    std::uint32_t checksum = 0;
    for (auto x : expected) checksum = checksum * 31 + x;
    std::printf("BC7 case=%s ns=%.3f blocks=%u checksum=%u\n", kind.data(), samples[3], blocks, checksum);
  }
}
}  // namespace
