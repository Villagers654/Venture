#pragma once
#include "xr/api.h"

namespace venture::xr {
// Each image set retains the OpenXR binding and its original loader for
// its whole lifetime. Resolve frequently used commands once on that
// instance, leaving creation and destruction procedures on demand.
struct ImageCommands {
  XrGraphicsBindingVulkanKHR binding;
  const PFN_vkGetInstanceProcAddr get;

  ImageCommands(const XrGraphicsBindingVulkanKHR &binding, PFN_vkGetInstanceProcAddr get)
      : binding(binding), get(get) {}
  template <class T> T fn(const char *name) const {
    return reinterpret_cast<T>(get(binding.instance, name));
  }

  const PFN_vkResetCommandBuffer vkResetCommandBuffer =
      fn<PFN_vkResetCommandBuffer>("vkResetCommandBuffer");
  const PFN_vkBeginCommandBuffer vkBeginCommandBuffer =
      fn<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer");
  const PFN_vkEndCommandBuffer vkEndCommandBuffer = fn<PFN_vkEndCommandBuffer>("vkEndCommandBuffer");
  const PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier =
      fn<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
  const PFN_vkCmdCopyImage vkCmdCopyImage = fn<PFN_vkCmdCopyImage>("vkCmdCopyImage");
  const PFN_vkResetFences vkResetFences = fn<PFN_vkResetFences>("vkResetFences");
  const PFN_vkQueueSubmit vkQueueSubmit = fn<PFN_vkQueueSubmit>("vkQueueSubmit");
  const PFN_vkWaitForFences vkWaitForFences = fn<PFN_vkWaitForFences>("vkWaitForFences");
  const PFN_vkCmdResetQueryPool vkCmdResetQueryPool = fn<PFN_vkCmdResetQueryPool>("vkCmdResetQueryPool");
  const PFN_vkCmdWriteTimestamp vkCmdWriteTimestamp = fn<PFN_vkCmdWriteTimestamp>("vkCmdWriteTimestamp");
  const PFN_vkGetQueryPoolResults vkGetQueryPoolResults =
      fn<PFN_vkGetQueryPoolResults>("vkGetQueryPoolResults");
};

// Entry points shared by color conversion and composition layers.
struct ImageDrawCommands : ImageCommands {
  using ImageCommands::ImageCommands;

  const PFN_vkCmdBeginRenderPass vkCmdBeginRenderPass =
      fn<PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass");
  const PFN_vkCmdBindPipeline vkCmdBindPipeline = fn<PFN_vkCmdBindPipeline>("vkCmdBindPipeline");
  const PFN_vkCmdBindDescriptorSets vkCmdBindDescriptorSets =
      fn<PFN_vkCmdBindDescriptorSets>("vkCmdBindDescriptorSets");
  const PFN_vkCmdPushConstants vkCmdPushConstants = fn<PFN_vkCmdPushConstants>("vkCmdPushConstants");
  const PFN_vkCmdSetViewport vkCmdSetViewport = fn<PFN_vkCmdSetViewport>("vkCmdSetViewport");
  const PFN_vkCmdSetScissor vkCmdSetScissor = fn<PFN_vkCmdSetScissor>("vkCmdSetScissor");
  const PFN_vkCmdDraw vkCmdDraw = fn<PFN_vkCmdDraw>("vkCmdDraw");
  const PFN_vkCmdEndRenderPass vkCmdEndRenderPass = fn<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass");
};
} // namespace venture::xr
