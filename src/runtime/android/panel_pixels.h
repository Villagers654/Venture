#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace venture::android {
// A packed ARGB word and a little-endian RGBA pixel differ only in R and B.
inline std::uint32_t swap_red_blue(std::uint32_t p) {
  return (p & 0xff00ff00u) | ((p & 0xffu) << 16) | ((p >> 16) & 0xffu);
}

// Desktop Layoutlib's RenderSessionImpl reads the ImageReader plane as
// TYPE_INT_ARGB_PRE. Those native words (also used by its Skia bitmaps)
// are BGRA bytes on little-endian hosts. Keep the premultiplication when
// copying to an RGBA consumer, and leave the borrowed plane untouched.
inline void copy_panel_rgba(std::uint8_t* dst, const std::uint8_t* src, std::size_t width,
                            std::size_t height, std::size_t stride) {
  for (std::size_t y = 0; y < height; ++y) {
    const auto* row = src + y * stride;
    for (std::size_t x = 0; x < width; ++x) {
      // The source may be a byte buffer with an unaligned row stride.
      std::uint32_t word;
      std::memcpy(&word, row + 4 * x, sizeof(word));
      word = swap_red_blue(word);
      std::memcpy(dst, &word, sizeof(word));
      dst += sizeof(word);
    }
  }
}
}  // namespace venture::android
