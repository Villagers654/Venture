// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <openxr/openxr.h>
#include <memory>

namespace venture::quest_layer {
// Per-session performance panel. Calls the next layer directly, so its
// swapchain, space and frames never enter the game's timing or mapping paths.
class AndroidOverlay {
 public:
  AndroidOverlay(XrInstance instance, PFN_xrGetInstanceProcAddr next, XrSession session,
                 const XrSessionCreateInfo& info) noexcept;
  ~AndroidOverlay();
  const XrFrameEndInfo* append(const XrFrameEndInfo* info, float hz) noexcept;

 private:
  struct Panel;
  std::unique_ptr<Panel> panel_;
};
}  // namespace venture::quest_layer
