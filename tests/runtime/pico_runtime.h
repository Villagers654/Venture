// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "quest_layer/anchors.h"
#include "quest_layer/layer.h"

#include <cstdint>
#include <functional>

namespace pico_test {
inline const auto instance = reinterpret_cast<XrInstance>(std::uintptr_t{11});
inline const auto session = reinterpret_cast<XrSession>(std::uintptr_t{22});
inline const auto provider = reinterpret_cast<XrSenseDataProviderBD>(std::uintptr_t{33});
inline const auto tracker = reinterpret_cast<XrHandTrackerEXT>(std::uintptr_t{93});
inline const auto game_set = reinterpret_cast<XrActionSet>(std::uintptr_t{95});
inline const auto origin = reinterpret_cast<XrSpace>(std::uintptr_t{98});

// Fresh state for each test. Use the real layer's negotiation and dispatch
// entry points with a small runtime that accepts only native extensions.
struct Host {
  const char* runtime_name = "Pico XRRuntime()";
  XrResult style_result = XR_ERROR_FEATURE_UNSUPPORTED;
  unsigned styles{}, native_updates{}, native_reads{};
  XrResult update_result = XR_SUCCESS;
  bool mutable_fov = false;
  bool surface = false, native_hints = false;
  bool partial_graphics = false;
  bool ultra = false, request_eye_foveation = true, saw_eye_foveation = false;
  XrResult system_result = XR_SUCCESS;
  unsigned surface_calls{};
  const void* surface_next{};
  XrResult surface_result = XR_SUCCESS;
  bool hands = false, native_aim = false, tracked = true;
  bool interaction = false, game_interaction = false;
  bool reject_profile = false, reject_attach = false, reject_sync = false;
  bool deny_attach = false;
  unsigned suggestions{}, failed_sets{}, reads{};
  float pinch = 0.5f;
  XrResult hand_result = XR_SUCCESS;
  const void* velocity_tail{};
  std::function<void(const XrFrameEndInfo&)> inspect;
  XrResult allowed = XR_SUCCESS, query_result = XR_SUCCESS;
  XrSenseDataProviderStateBD state = XR_SENSE_DATA_PROVIDER_STATE_INITIALIZED_BD;
  unsigned starts{}, queries{}, captures{}, cancels{}, releases{}, stops{}, destroys{}, polls{};
  std::uintptr_t space = 100;
  bool missing_ceiling = false;
  bool mesh = false, invalid_index = false, stop_fails = false;
  bool polygon_only = false, rectangle_only = false;
  bool pico_room = false, invalid_polygon = false;
  unsigned submissions{};
  unsigned empty_snapshots{};
  const XrFrameEndInfo* original{};
  bool expect_original{};
  const void* tail{};
};
extern Host host;
extern const venture::quest_layer::anchors::Runtime runtime;
std::function<PFN_xrVoidFunction(const char*)> start_layer(XrInstance& xr);
}  // namespace pico_test
