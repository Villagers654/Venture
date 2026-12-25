// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <openxr/openxr.h>
#include <memory>

namespace venture::quest_layer::hands {
// Keep the runtime's real trackers. The only derived outputs are the
// geometry and gestures the client explicitly enabled and the host lacks.
struct Runtime {
  bool aim = false, mesh = false, capsules = false;
  PFN_xrCreateHandTrackerEXT create = nullptr;
  PFN_xrDestroyHandTrackerEXT destroy = nullptr;
  PFN_xrLocateHandJointsEXT locate = nullptr;
  std::shared_ptr<class Actions> actions;
  bool active() const { return aim || mesh || capsules; }
};

XrResult create(const Runtime& runtime, XrSession session, const XrHandTrackerCreateInfoEXT* info, XrHandTrackerEXT* out);
XRAPI_ATTR XrResult XRAPI_CALL destroy(XrHandTrackerEXT tracker);
XRAPI_ATTR XrResult XRAPI_CALL locate(XrHandTrackerEXT tracker, const XrHandJointsLocateInfoEXT* info,
                                      XrHandJointLocationsEXT* joints);
XRAPI_ATTR XrResult XRAPI_CALL mesh(XrHandTrackerEXT tracker, XrHandTrackingMeshFB* out);
void forget(XrSession session);
}  // namespace venture::quest_layer::hands
