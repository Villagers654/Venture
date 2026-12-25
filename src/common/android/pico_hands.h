// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>

namespace venture::pico_hands {
inline constexpr auto provider = "XR_EXT_hand_tracking";
inline constexpr auto aim = "XR_FB_hand_tracking_aim";
inline constexpr auto mesh = "XR_FB_hand_tracking_mesh";
inline constexpr auto capsules = "XR_FB_hand_tracking_capsules";
struct Extension {
  const char* name;
  unsigned version;
};
inline constexpr std::array extensions{Extension{aim, 2}, Extension{mesh, 3}, Extension{capsules, 3}};

template <typename Has>
bool supported(Has has) {
  return has("XR_BD_controller_interaction") && has(provider);
}
}  // namespace venture::pico_hands
