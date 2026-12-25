// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <openxr/openxr.h>

#include <array>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace venture::quest_layer::hands {
// The EXT hand interaction profile is optional. Never take over an
// application's existing hand bindings or create a second input loop.
class Actions {
public:
  static std::shared_ptr<Actions> prepare(XrInstance instance, PFN_xrGetInstanceProcAddr next);
  XrResult attach(XrSession session, const XrSessionActionSetsAttachInfo* info);
  XrResult sync(XrSession session, const XrActionsSyncInfo* info);
  struct Sample {
    std::optional<XrPosef> ray;
    std::optional<float> pinch;
  };
  Sample sample(XrSession session, bool left, const XrHandJointsLocateInfoEXT& info);
  void forget(XrSession session);

private:
  bool bind();
  std::once_flag first_attach_;
  bool bound_ = false;
  XrInstance instance_{};
  PFN_xrGetInstanceProcAddr next_{};
  PFN_xrAttachSessionActionSets attach_{};
  PFN_xrSyncActions sync_{};
  PFN_xrCreateActionSpace space_{};
  PFN_xrLocateSpace locate_{};
  PFN_xrGetActionStateFloat strength_{};
  PFN_xrGetActionStatePose pose_{};
  XrActionSet set_{};
  XrAction aim_{}, pinch_{};
  std::array<XrPath, 2> users_{};
  struct Session {
    std::array<XrSpace, 2> rays{};
    bool synced = false;
  };
  std::mutex mutex_;
  std::unordered_map<XrSession, Session> sessions_;
};
}  // namespace venture::quest_layer::hands
