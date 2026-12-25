#pragma once
// Multiview resolves that skip views, made explicit (Intel Arc right eye, issues 140 and 209).
//
// A render pass or dynamic rendering with a view mask and color resolve attachments resolves
// every view on most drivers. On some (Intel's Windows driver 101.6314 on Arc and Xe) only
// view 0 is resolved, and layer 1 of the resolve target, the right eye, is never written.
// Clears, plain multiview passes and vkCmdResolveImage over both layers all work there.
//
// Each driver is tested once, when a multiview device is created (a 4x multisampled two-view clear
// resolved in its subpass, then read back), and the result is kept in Venture's cache folder
// until the driver changes. On a driver that skips views, these hooks take the color resolves
// out of multiview subpasses and dynamic rendering, keep the multisampled contents, and
// resolve each view with vkCmdResolveImage when the pass ends. Multisampled color images
// take transfer-source use for that, and array color images transfer-destination use.
// Nothing changes on a driver that resolves every view: proc() then returns no hooks.
//
// Both GPU paths use it: guest Vulkan's layer chain, above foveation, and ANGLE's loader.
#include <span>
#include <string_view>

#include <vulkan/vulkan.h>

namespace venture::gfx::multiview_resolve {
// Only a logical device created with multiview can use nonzero view masks.
bool enabled(const VkDeviceCreateInfo& info);
// After a device is created, before anything else uses its queues: tests the driver (or
// reads the cached result) and, if it skips views, makes the device's passes resolve
// explicitly. `raw` resolves the driver's own functions.
void register_device(VkDevice device, VkPhysicalDevice physical, PFN_vkGetInstanceProcAddr gipa,
                     VkInstance instance, PFN_vkGetDeviceProcAddr raw,
                     const VkDeviceCreateInfo& info);
void release_device(VkDevice device);
// The hooks, once a device that needs them exists; nullptr otherwise.
PFN_vkVoidFunction proc(std::string_view name);
}  // namespace venture::gfx::multiview_resolve
