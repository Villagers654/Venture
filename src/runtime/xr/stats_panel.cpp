// SPDX-License-Identifier: GPL-3.0-or-later
#include "xr/stats_panel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>
#include <utility>

namespace venture::xr::stats_overlay {
namespace {
// ---- The picture ----
// Premultiplied 0xAARRGGBB.
constexpr std::uint32_t kLabel = 0xffd8d8d8u, kValue = 0xff58d8ffu, kGreen = 0xff58ee8au, kAmber = 0xffffbf3fu,
                        kRed = 0xffff5757u, kViolet = 0xffc07affu, kBand = 0xf2303030u, kRule = 0xff4a9effu,
                        kSeparator = 0xff5c5c5cu, kGrid = 0xff4a4a4au;
constexpr int kBandTop = 6, kBandBottom = 74;
constexpr int kSeparators[] = {140, 262, 386, 540, 680, 816};
constexpr int kGraphLeft = 274, kGraphRight = 374, kGraphTop = 18, kGraphBottom = 62;

// A 5x7 font, one byte per row, bit 4 the leftmost column.
const std::uint8_t *glyph(char c) {
  static constexpr std::uint8_t digits[10][7] = {
      {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
      {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}, {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},
      {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
      {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
      {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}};
  static constexpr std::uint8_t letters[26][7] = {
      {0x0E, 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11}, {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E},
      {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C},
      {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10},
      {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}, {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11},
      {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C},
      {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F},
      {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, {0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11},
      {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10},
      {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11},
      {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}, {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04},
      {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04},
      {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}, {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11},
      {0x11, 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}};
  static constexpr std::uint8_t dot[7] = {0, 0, 0, 0, 0, 0x0C, 0x0C}, slash[7] = {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10},
                                percent[7] = {0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03}, dash[7] = {0, 0, 0, 0x1F, 0, 0, 0},
                                x[7] = {0, 0, 0x11, 0x0A, 0x04, 0x0A, 0x11}, z[7] = {0, 0, 0x1F, 0x02, 0x04, 0x08, 0x1F},
                                m[7] = {0, 0, 0x1A, 0x15, 0x15, 0x11, 0x11}, s[7] = {0, 0, 0x0E, 0x10, 0x0E, 0x01, 0x1E};
  if (c >= '0' && c <= '9') return digits[c - '0'];
  if (c >= 'A' && c <= 'Z') return letters[c - 'A'];
  switch (c) {
    case '.': return dot;
    case '/': return slash;
    case '%': return percent;
    case '-': return dash;
    case 'x': return x;
    case 'z': return z;
    case 'm': return m;
    case 's': return s;
    default: return nullptr;  // a space
  }
}
struct Canvas {
  std::vector<std::uint32_t> pixels = std::vector<std::uint32_t>(std::size_t(panel_width) * panel_height, 0);
  void fill(int x0, int y0, int x1, int y1, std::uint32_t color) {
    for (int y = std::max(y0, 0); y < std::min(y1, int(panel_height)); ++y)
      for (int x = std::max(x0, 0); x < std::min(x1, int(panel_width)); ++x)
        pixels[std::size_t(y) * panel_width + std::size_t(x)] = color;
  }
  // `scale` pixels per font pixel, 6 * scale per character.
  void text(int x, int y, int scale, std::string_view s, std::uint32_t color) {
    for (const char c : s) {
      if (const auto *rows = glyph(c))
        for (int row = 0; row < 7; ++row)
          for (int column = 0; column < 5; ++column)
            if (rows[row] & (0x10 >> column))
              fill(x + column * scale, y + row * scale, x + (column + 1) * scale, y + (row + 1) * scale, color);
      x += 6 * scale;
    }
  }
  void line(int x0, int y0, int x1, int y1, std::uint32_t color) {
    const int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    for (int e = dx + dy;;) {
      fill(x0, y0, x0 + 1, y0 + 1, color);
      if (x0 == x1 && y0 == y1) break;
      const int e2 = 2 * e;
      if (e2 >= dy) e += dy, x0 += sx;
      if (e2 <= dx) e += dx, y0 += sy;
    }
  }
};
std::string number(double value, const char *format_1, const char *suffix = "") {
  if (!(value > 0) || !std::isfinite(value)) return "-";
  return std::vformat(format_1, std::make_format_args(value)) + suffix;
}
std::uint32_t load_color(double percent) {
  return !(percent >= 0) ? kLabel : percent < 75 ? kGreen : percent < 90 ? kAmber : kRed;
}
void graph(Canvas &c, std::span<const float> series, float top, std::uint32_t color) {
  if (series.size() < 2) return;
  const auto y = [&](float v) {
    return kGraphBottom - int(std::lround(std::clamp(v / top, 0.f, 1.f) * float(kGraphBottom - kGraphTop)));
  };
  const auto x = [&](std::size_t i) {
    return kGraphLeft + int(i * std::size_t(kGraphRight - kGraphLeft) / (series.size() - 1));
  };
  for (std::size_t i = 1; i < series.size(); ++i) c.line(x(i - 1), y(series[i - 1]), x(i), y(series[i]), color);
}
}  // namespace

std::vector<std::uint32_t> paint_notice(std::string_view title, std::string_view text) {
  Canvas c;
  c.fill(0, kBandTop, int(panel_width), kBandBottom, kBand);
  c.fill(0, kBandTop, int(panel_width), kBandTop + 2, kAmber);
  c.fill(0, kBandBottom - 2, int(panel_width), kBandBottom, kAmber);
  const auto upper = [](std::string_view s) {
    std::string out(s);
    for (auto &ch : out)
      if (ch >= 'a' && ch <= 'z') ch = char(ch - 'a' + 'A');
    return out;
  };
  // Centred: 6 pixels a character at scale 1.
  const auto centred = [&](int y, int scale, std::string_view s, std::uint32_t color) {
    const auto line = upper(s);
    const int width = int(line.size()) * 6 * scale - scale;
    c.text(std::max(0, (int(panel_width) - width) / 2), y, scale, line, color);
  };
  centred(16, 3, title, kAmber);
  centred(48, 2, text, kLabel);
  return std::move(c.pixels);
}

std::vector<std::uint32_t> paint(const Snapshot &s, std::span<const float> headset, std::span<const float> game) {
  Canvas c;
  c.fill(0, kBandTop, int(panel_width), kBandBottom, kBand);
  c.fill(0, kBandTop, int(panel_width), kBandTop + 2, kRule);
  c.fill(0, kBandBottom - 2, int(panel_width), kBandBottom, kRule);
  for (const int x : kSeparators) c.fill(x, kBandTop + 10, x + 1, kBandBottom - 10, kSeparator);
  const double hz = s.headset_hz > 0 ? s.headset_hz : 0;
  c.text(16, 16, 2, "HEADSET", kLabel);
  c.text(16, 36, 3, number(s.headset_hz, "{:.0f}", " Hz"), kValue);
  c.text(152, 16, 2, "GAME", kLabel);
  const auto fps_color = !(s.game_fps > 0) ? kLabel
                         : !(hz > 0)       ? kValue
                         : s.game_fps >= hz * 0.95 ? kGreen
                         : s.game_fps >= hz * 0.75 ? kAmber
                                                   : kRed;
  c.text(152, 36, 3, number(s.game_fps, "{:.1f}"), fps_color);
  // Headset (green) and game (violet) rates, up to a little above the headset's.
  const float top = float(std::max(hz, 60.0) * 1.1);
  c.line(kGraphLeft, kGraphBottom, kGraphRight, kGraphBottom, kGrid);
  graph(c, headset, top, kGreen);
  graph(c, game, top, kViolet);
  // The longest interval between the game's frames: a stutter shows here even
  // when the average rate looks fine.
  c.text(398, 16, 2, "WORST", kLabel);
  const double period_ms = hz > 0 ? 1000 / hz : 0;
  const auto worst_color = !(s.worst_ms > 0) || !(period_ms > 0) ? kValue
                           : s.worst_ms <= period_ms * 1.5       ? kGreen
                           : s.worst_ms <= period_ms * 3         ? kAmber
                                                                 : kRed;
  c.text(398, 36, 3, number(s.worst_ms, s.worst_ms >= 100 ? "{:.0f}" : "{:.1f}", " ms"), worst_color);
  c.text(552, 16, 2, "EYE", kLabel);
  c.text(552, 42, 2, s.eye_width && s.eye_height ? std::format("{}x{}", s.eye_width, s.eye_height) : "-", kValue);
  const auto percent = [](const char *name, double value) {
    return value >= 0 ? std::format("{} {:.0f}%", name, value) : std::format("{} -", name);
  };
  const auto gib = [](const char *name, double value) {
    if (!(value > 0)) return std::format("{} -", name);
    return value < 10 ? std::format("{} {:.1f}G", name, value) : std::format("{} {:.0f}G", name, value);
  };
  c.text(692, 20, 2, percent("CPU", s.cpu_percent), load_color(s.cpu_percent));
  c.text(692, 46, 2, gib("RAM", s.ram_gib), kLabel);
  if (s.p95_ms > 0) {
    c.text(828, 16, 2, "P95", kLabel);
    c.text(828, 42, 2, number(s.p95_ms, s.p95_ms >= 100 ? "{:.0f}" : "{:.1f}", " ms"), kValue);
  } else {
    c.text(828, 20, 2, percent("GPU", s.gpu_percent), load_color(s.gpu_percent));
    c.text(828, 46, 2, gib("VRAM", s.vram_gib), load_color(s.vram_percent));
  }
  return std::move(c.pixels);
}
}  // namespace venture::xr::stats_overlay
