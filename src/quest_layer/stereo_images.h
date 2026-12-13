// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <openxr/openxr.h>

namespace venture::quest_layer {
// Without space warp a guest can still allocate auxiliary motion and depth
// attachments at the absent recommendation (0 by 0). The host never consumes
// them. Back those handles with the smallest legal image after the real eye
// target has been allocated. Leave ordinary and malformed requests alone.
inline bool supply_auxiliary_extent(XrSwapchainCreateInfo& info, bool space_warp, bool has_stereo_target) {
  constexpr auto attachments = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  const auto usage = info.usageFlags & attachments;
  if (space_warp || !has_stereo_target || info.type != XR_TYPE_SWAPCHAIN_CREATE_INFO || info.next ||
      info.createFlags || info.width || info.height || info.arraySize != 2 || info.faceCount != 1 ||
      info.mipCount != 1 || info.sampleCount != 1 || !(info.usageFlags & XR_SWAPCHAIN_USAGE_SAMPLED_BIT) ||
      !usage || usage == attachments) return false;
  info.width = info.height = 1;
  return true;
}
}  // namespace venture::quest_layer
