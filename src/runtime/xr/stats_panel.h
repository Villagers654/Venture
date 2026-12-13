// SPDX-License-Identifier: GPL-3.0-or-later
// CPU rasterizer shared by the desktop runtime and the Android OpenXR layer.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace venture::xr::stats_overlay {
inline constexpr std::uint32_t panel_width = 960, panel_height = 80;
// Negative or zero: unknown, shown as a dash.
struct Snapshot {
  double headset_hz = -1, game_fps = -1, worst_ms = -1;
  std::uint32_t eye_width = 0, eye_height = 0;
  double cpu_percent = -1;   // of all logical processors
  double gpu_percent = -1;   // the busiest GPU engine
  double ram_gib = -1;       // process commit on desktop, resident memory on Android
  double vram_gib = -1;      // device-local memory the process uses
  double vram_percent = -1;  // of the driver's budget
  double p95_ms = -1;        // frame intervals on hosts without GPU counters
};
// Premultiplied 0xAARRGGBB, row 0 at the top. `headset` and `game` are rate
// histories, oldest first.
std::vector<std::uint32_t> paint(const Snapshot &, std::span<const float> headset, std::span<const float> game);
// A notice's picture.
std::vector<std::uint32_t> paint_notice(std::string_view title, std::string_view detail);
// A frame of `layers` layers has room for the overlay under the host's limit
// (0: unknown, assumed to have room).
constexpr bool fits(std::size_t layers, std::uint32_t limit) { return !limit || layers < limit; }
}  // namespace venture::xr::stats_overlay
