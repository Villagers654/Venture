#pragma once
#include <atomic>
#include <optional>
#include <span>
#include <thread>

namespace venture::xr {
// Right PS VR2 Sense (054c:0e46). The Options bit is bit 9 of the button
// field at byte 8 on USB, byte 9 on Bluetooth. Ignore other report formats.
inline std::optional<bool> sense_options_button(std::span<const unsigned char> report) {
  if (report.size() == 78 && report[0] == 0x31) return (report[10] & 2) != 0;
  if (report.size() == 64 && report[0] == 0x01) return (report[9] & 2) != 0;
  return {};
}

// SteamVR's Touch profile has no right menu path and legacy OpenVR state
// can stay up even while Options is down. Keep device discovery and reads
// off the frame thread. Never send output or change the driver's report mode.
class SenseOptions {
 public:
  SenseOptions();
  std::optional<bool> button() const {
    const int value = state_.load();
    if (value < 0) return {};
    return value != 0;
  }
 private:
  std::atomic<int> state_{-1};
  std::jthread reader_;
};
}  // namespace venture::xr
