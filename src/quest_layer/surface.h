// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <openxr/openxr.h>

#ifdef XR_USE_PLATFORM_ANDROID
#include <openxr/openxr_platform.h>
#endif

namespace venture::quest_layer {
#ifdef XR_USE_PLATFORM_ANDROID
using SurfaceHandle = jobject;
using SurfaceHints = XrAndroidSurfaceSwapchainCreateInfoFB;
using CreateSurface = PFN_xrCreateSwapchainAndroidSurfaceKHR;
inline constexpr auto queue_flags = XR_ANDROID_SURFACE_SWAPCHAIN_SYNCHRONOUS_BIT_FB |
                                    XR_ANDROID_SURFACE_SWAPCHAIN_USE_TIMESTAMPS_BIT_FB;
#else
// The desktop test runtime passes an opaque token in place of a Java Surface.
using SurfaceHandle = void*;
struct SurfaceHints {
  XrStructureType type;
  const void* next;
  XrFlags64 createFlags;
};
using CreateSurface = XrResult(XRAPI_PTR*)(XrSession, const XrSwapchainCreateInfo*, XrSwapchain*, SurfaceHandle*);
inline constexpr XrFlags64 queue_flags = 3;
#endif
}  // namespace venture::quest_layer
