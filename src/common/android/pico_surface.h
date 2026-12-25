// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace venture::pico_surface {
inline constexpr auto extension = "XR_FB_android_surface_swapchain_create";
inline constexpr auto provider = "XR_KHR_android_surface_swapchain";
inline constexpr unsigned version = 1;

// The Spatial SDK requests queue hints in addition to the Android Surface.
// Offer them only on PICO with a real Surface provider. Keep a runtime's
// own implementation if it supplies both.
template <typename Has>
bool supported(Has has) {
  return has("XR_BD_controller_interaction") && has(provider) && !has(extension);
}
}  // namespace venture::pico_surface
