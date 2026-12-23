#pragma once

#include <cstddef>
#include <cstdint>

namespace venture::android {
// Desktop Layoutlib's RenderSessionImpl reads the ImageReader plane as
// TYPE_INT_ARGB_PRE. Those native words (also used by its Skia bitmaps)
// are BGRA bytes on little-endian hosts. Keep the premultiplication when
// copying to an RGBA consumer, and leave the borrowed plane untouched.
inline void copy_panel_rgba(std::uint8_t* dst, const std::uint8_t* src, std::size_t width,
                            std::size_t height, std::size_t stride) {
  for (std::size_t y = 0; y < height; ++y) {
    const auto* row = src + y * stride;
    for (std::size_t x = 0; x < width; ++x) {
      dst[0] = row[4 * x + 2];
      dst[1] = row[4 * x + 1];
      dst[2] = row[4 * x];
      dst[3] = row[4 * x + 3];
      dst += 4;
    }
  }
}
}  // namespace venture::android
