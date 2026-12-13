// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Shared by VrApi, the PC runtime and the native Android OpenXR layer.
#include "common/library/display.h"
#include <openxr/openxr.h>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace venture::xr {
struct DisplayOverride {
  // Per-eye size; zero keeps the host's recommendation.
  std::uint32_t width = 0, height = 0;
  // Fraction of the host's recommended pixel count; zero keeps it.
  double pixel_scale = 0;
  // Frame rate in hertz; zero keeps the host's.
  float rate = 0;
  bool resizes() const { return (width && height) || pixel_scale > 0; }
};
namespace size_detail {
template <class T>
bool parse_number(std::string_view text, T& out) {
  const auto* end = text.data() + text.size();
  auto [ptr, ec] = std::from_chars(text.data(), end, out);
  return ec == std::errc{} && ptr == end;
}
constexpr std::uint32_t kMinSide = library::min_custom_side, kMaxSide = library::max_custom_side;
// The launcher offers 50-200%; a little beyond still makes sense, far beyond is a typo.
constexpr double kMinPercent = 10, kMaxPercent = 400;
constexpr float kMinRate = library::min_custom_rate, kMaxRate = library::max_custom_rate;
} // namespace

inline DisplayOverride parse_display_override(std::string_view resolution, std::string_view rate) {
  using namespace size_detail;
  DisplayOverride o;
  if (resolution.ends_with('%')) {
    double percent = 0;
    if (parse_number(resolution.substr(0, resolution.size() - 1), percent) && percent >= kMinPercent &&
        percent <= kMaxPercent)
      o.pixel_scale = percent / 100;
  } else if (const auto x = resolution.find('x'); x != std::string_view::npos) {
    std::uint32_t w = 0, h = 0;
    if (parse_number(resolution.substr(0, x), w) && parse_number(resolution.substr(x + 1), h) && w >= kMinSide &&
        h >= kMinSide && w <= kMaxSide && h <= kMaxSide) {
      o.width = w;
      o.height = h;
    }
  }
  float hz = 0;
  if (rate != "runtime" && parse_number(rate, hz) && std::isfinite(hz) && hz >= kMinRate && hz <= kMaxRate) o.rate = hz;
  return o;
}

inline XrExtent2Di override_view_size(const DisplayOverride& o, const XrViewConfigurationView& host) {
  double w = host.recommendedImageRectWidth, h = host.recommendedImageRectHeight;
  if (o.width && o.height) {
    w = o.width;
    h = o.height;
  } else if (o.pixel_scale > 0) {
    const double k = std::sqrt(o.pixel_scale);
    w *= k;
    h *= k;
  }
  // The launcher shows the same size for a percent (library/display.h).
  const auto [width, height] = library::fit_eye_size(w, h, int(host.maxImageRectWidth), int(host.maxImageRectHeight));
  return {width, height};
}

}  // namespace venture::xr
