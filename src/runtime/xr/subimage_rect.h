// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <openxr/openxr.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>

namespace venture::xr {
// Unreal can round a crop past the right/bottom edge. Unity can center a
// wider eye on a smaller image with a negative offset. Intersect all four
// edges using wide arithmetic. Leave empty and disjoint rectangles for the
// runtime to diagnose, and keep valid submissions on the no-copy path.
inline std::optional<XrRect2Di> clipped_subimage(XrRect2Di r, std::uint32_t width, std::uint32_t height) {
  if (r.extent.width <= 0 || r.extent.height <= 0) return {};
  const auto x0 = std::max(r.offset.x, 0), y0 = std::max(r.offset.y, 0);
  const auto x1 = std::min<std::int64_t>(std::int64_t(r.offset.x) + r.extent.width, width);
  const auto y1 = std::min<std::int64_t>(std::int64_t(r.offset.y) + r.extent.height, height);
  if (x1 <= x0 || y1 <= y0 || (x0 == r.offset.x && y0 == r.offset.y && x1 - x0 == r.extent.width &&
                               y1 - y0 == r.extent.height)) return {};
  return XrRect2Di{{x0, y0}, {std::int32_t(x1 - x0), std::int32_t(y1 - y0)}};
}

// A perspective projection is linear in tangent space. Keep the rays
// through the retained pixels in place when clipping an oversized eye.
// Only call with a nonempty intersection and a mutable stereo frustum.
inline XrFovf clipped_fov(XrFovf fov, XrRect2Di original, XrRect2Di clipped, bool up_at_low_row) {
  const auto trim = [](float& low, float& high, std::int64_t start, std::int64_t size,
                       std::int64_t kept, std::int64_t length) {
    if ((start == kept && size == length) || size <= 0 || length <= 0 || kept < start ||
        kept + length > start + size || !(std::abs(low) < std::numbers::pi / 2) ||
        !(std::abs(high) < std::numbers::pi / 2)) return;
    const auto a = std::tan(double(low)), b = std::tan(double(high));
    const auto angle = [&](std::int64_t pos) {
      return float(std::atan(std::lerp(a, b, double(pos - start) / double(size))));
    };
    const float first = kept == start ? low : angle(kept);
    const float last = kept + length == start + size ? high : angle(kept + length);
    if (first != last) {
      low = first;
      high = last;
    }
  };
  trim(fov.angleLeft, fov.angleRight, original.offset.x, original.extent.width, clipped.offset.x, clipped.extent.width);
  trim(up_at_low_row ? fov.angleUp : fov.angleDown, up_at_low_row ? fov.angleDown : fov.angleUp,
       original.offset.y, original.extent.height, clipped.offset.y, clipped.extent.height);
  return fov;
}
}  // namespace venture::xr
