// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <charconv>
#include <string_view>

namespace venture {
struct DynamicResolution {
  static constexpr int lowest = 50, highest = 95, step = 5;
  int minimum = 80;  // Percentage of each eye dimension, not of the pixel count.
  unsigned samples = 24;
  bool operator==(const DynamicResolution&) const = default;

  static constexpr bool valid_minimum(int percent) {
    return percent >= lowest && percent <= highest && percent % step == 0;
  }

  const char* speed() const { return samples == 12 ? "fast" : samples == 48 ? "slow" : "normal"; }
  void set_speed(std::string_view speed) {
    samples = speed == "fast" ? 12 : speed == "slow" ? 48 : 24;
  }

  static DynamicResolution parse(const char* floor, const char* response) {
    DynamicResolution result;
    if (floor) {
      int percent{};
      const auto end = floor + std::string_view(floor).size();
      auto [ptr, error] = std::from_chars(floor, end, percent);
      if (error == std::errc{} && ptr == end && valid_minimum(percent)) result.minimum = percent;
    }
    if (response) result.set_speed(response);
    return result;
  }
};
}  // namespace venture
