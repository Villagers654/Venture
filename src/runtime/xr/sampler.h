#pragma once
#include "xr/api.h"
#include "common/log.h"
#include "xr/sampler_types.h"

namespace venture::xr {
inline XrResult update_host_sampler(XrSwapchain chain, const XrSwapchainStateSamplerVulkanFB& s) {
  const auto& extensions = host_xr().enabled_extensions;
  if (!extensions.contains("XR_FB_swapchain_update_state") ||
      !extensions.contains("XR_FB_swapchain_update_state_vulkan")) {
    static std::once_flag warning;
    std::call_once(warning, [] {
      log::warn("xr", "Host compositor uses its own filtering; swapchain sampler hints are retained");
    });
    return XR_SUCCESS;
  }
  return host_call<PFN_xrUpdateSwapchainFB, "xrUpdateSwapchainFB">(chain,
      reinterpret_cast<const XrSwapchainStateBaseHeaderFB*>(&s));
}
} // namespace venture::xr
