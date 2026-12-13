#include "xr/display_override.h"
#include "common/environment.h"
#include "common/library/display.h"
#include "common/log.h"
#include "xr/eye_scale.h"
#include "xr/host_xr.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <mutex>
#include <tuple>
#include <string>

namespace venture::xr {
DisplayOverride display_override() {
  const char* resolution = environment::getenv("VENTURE_RESOLUTION");
  const char* rate = environment::getenv("VENTURE_FRAME_RATE");
  auto o = parse_display_override(resolution ? resolution : "", rate ? rate : "");
  // Report each distinct setting once, including one that was not understood.
  static std::mutex mutex;
  static std::string reported;
  const std::string key = std::string(resolution ? resolution : "") + "|" + (rate ? rate : "");
  std::lock_guard lock(mutex);
  if (key != reported) {
    reported = key;
    const bool resolution_set = resolution && *resolution && std::string_view(resolution) != "runtime";
    const bool rate_set = rate && *rate && std::string_view(rate) != "runtime";
    if (resolution_set && !o.resizes())
      log::warn("xr", "Resolution setting '{}' not understood; using the host runtime's size", resolution);
    if (rate_set && !o.rate)
      log::warn("xr", "Frame rate setting '{}' not understood; using the host runtime's rate", rate);
    if (o.resizes() || o.rate)
      log::info("xr", "Display override: resolution {}, frame rate {}", resolution_set ? resolution : "runtime",
                rate_set ? rate : "runtime");
  }
  return o;
}

void apply_display_override(XrViewConfigurationView* views, std::uint32_t count) {
  if (!views || !count) return;
  const auto o = display_override();
  for (std::uint32_t i = 0; i < count; ++i) {
    if (o.resizes()) {
      const auto size = override_view_size(o, views[i]);
      views[i].recommendedImageRectWidth = std::uint32_t(size.width);
      views[i].recommendedImageRectHeight = std::uint32_t(size.height);
    }
    // The recommended size (the target) already includes the host's
    // supersampling, so it is also the most a game is offered: engines clamp
    // their own resolution scale to the maximum (OpenXR allows a maximum equal
    // to the recommendation). A game known to multiply the size it is told is
    // told the target divided by its multiplier (eye_scale.h); the maximum
    // stays the target.
    const std::uint32_t target_width = views[i].recommendedImageRectWidth;
    const std::uint32_t target_height = views[i].recommendedImageRectHeight;
    if (!target_width || !target_height) continue;
    views[i].maxImageRectWidth = target_width;
    views[i].maxImageRectHeight = target_height;
    if (const double k = eye_scale::compensation(); k > 1) {
      const auto side = [&](std::uint32_t v) {
        return std::max(std::min(v, size_detail::kMinSide), std::uint32_t(std::lround(v / k)));
      };
      views[i].recommendedImageRectWidth = side(target_width);
      views[i].recommendedImageRectHeight = side(target_height);
    }
  }
}

ReportedEye reported_eye() {
  XrViewConfigurationView views[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
  std::uint32_t count = 0;
  if (!host_xr().instance ||
      XR_FAILED(::xrEnumerateViewConfigurationViews(host_xr().instance, host_xr().system,
                                                    XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &count, views)) ||
      !count)
    return {};
  apply_display_override(views, count);
  ReportedEye eye;
  for (std::uint32_t i = 0; i < count; ++i) {
    eye.told.width = std::max(eye.told.width, views[i].recommendedImageRectWidth);
    eye.told.height = std::max(eye.told.height, views[i].recommendedImageRectHeight);
    eye.target.width = std::max(eye.target.width, views[i].maxImageRectWidth);
    eye.target.height = std::max(eye.target.height, views[i].maxImageRectHeight);
  }
  return eye;
}

VkExtent2D android_display_size(VkExtent2D eye) {
  if (!eye.width || !eye.height) return {1920, 1080};
  // Panels 5/4 of the eye on each side, rounded up to even pixels.
  const auto panel = [](std::uint32_t side) { return (side * 5 / 4 + 1) & ~1u; };
  return {2 * panel(eye.width), panel(eye.height)};
}

std::optional<float> supported_override_rate(float rate, const float* rates, std::uint32_t count) {
  if (!(rate > 0) || !rates) return std::nullopt;
  for (std::uint32_t i = 0; i < count; ++i)
    if (std::abs(rates[i] - rate) < 0.5f) return rates[i];
  return std::nullopt;
}
MirrorMode parse_mirror_mode(std::string_view value) {
  if (value == "cropped") return MirrorMode::cropped;
  if (value == "full") return MirrorMode::full;
  return MirrorMode::off;
}
MirrorMode mirror_mode() {
  static const MirrorMode mode = [] {
    const char* value = venture::environment::getenv("VENTURE_MIRROR");
    return parse_mirror_mode(value ? value : "");
  }();
  return mode;
}
std::uint32_t parse_mirror_eye(std::string_view value) { return value == "right" ? 1 : 0; }
std::uint32_t mirror_eye() {
  static const std::uint32_t eye = [] {
    const char* value = venture::environment::getenv("VENTURE_MIRROR_EYE");
    return parse_mirror_eye(value ? value : "");
  }();
  return eye;
}
bool mirror_fullscreen() {
  static const bool on = [] {
    const char* value = venture::environment::getenv("VENTURE_MIRROR_FULLSCREEN");
    return value && std::string_view(value) == "on";
  }();
  return on;
}
} // namespace venture::xr
