// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string_view>

namespace venture::quest_layer {
// The game can stop inside any of these calls after creating an instance.
// Share a fixed list with the launcher so reports never copy game text.
inline constexpr std::string_view kStartupCalls[]{
    "xrGetSystem", "xrGetSystemProperties", "xrEnumerateViewConfigurationViews",
    "xrGetOpenGLESGraphicsRequirementsKHR", "xrGetVulkanGraphicsRequirementsKHR",
    "xrGetVulkanGraphicsRequirements2KHR", "xrGetVulkanInstanceExtensionsKHR",
    "xrGetVulkanDeviceExtensionsKHR", "xrCreateVulkanInstanceKHR",
    "xrGetVulkanGraphicsDeviceKHR", "xrGetVulkanGraphicsDevice2KHR",
    "xrCreateVulkanDeviceKHR", "xrCreateSession", "xrBeginSession", "xrCreateReferenceSpace",
    "xrAttachSessionActionSets", "xrEnumerateSwapchainFormats", "xrCreateSwapchain",
    "xrEnumerateSwapchainImages", "xrWaitFrame", "xrBeginFrame", "xrLocateViews",
    "xrSyncActions", "xrAcquireSwapchainImage", "xrWaitSwapchainImage",
    "xrReleaseSwapchainImage", "xrEndFrame"};
}  // namespace venture::quest_layer
