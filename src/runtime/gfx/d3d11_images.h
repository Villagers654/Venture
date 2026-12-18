// D3D11VA and the renderer need to agree on a shareable RGBA texture.
// Probe the physical device once. The actual importing device checks the
// handle and allocation requirements when it first sees an allocation.
#pragma once

#include "gfx/shared_image.h"
#include <cstring>
#include <vulkan/vulkan.h>

namespace venture::gfx {
inline void probe_d3d11_images(HostGpu& host, const VkPhysicalDeviceIDProperties& id,
                               PFN_vkGetInstanceProcAddr resolve, VkInstance instance, VkPhysicalDevice device) {
  if (!id.deviceLUIDValid) return;
  std::memcpy(host.luid.data(), id.deviceLUID, VK_LUID_SIZE);
  auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
      resolve(instance, "vkGetPhysicalDeviceImageFormatProperties2"));
  if (!query) return;
  auto extent = [&](VkExternalMemoryHandleTypeFlagBits type) -> HostGpu::Extent {
    VkPhysicalDeviceExternalImageFormatInfo external{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, nullptr, type};
    VkPhysicalDeviceImageFormatInfo2 format{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
        &external, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VkExternalImageFormatProperties properties{VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 supported{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &properties};
    if (query(device, &format, &supported) != VK_SUCCESS ||
        !(properties.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT))
      return {};
    const auto size = supported.imageFormatProperties.maxExtent;
    return {size.width, size.height};
  };
  host.d3d11_kmt = extent(VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT);
  host.d3d11_nt = extent(VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT);
  auto memory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
      resolve(instance, "vkGetPhysicalDeviceMemoryProperties"));
  if (!memory) return;
  VkPhysicalDeviceMemoryProperties properties{};
  memory(device, &properties);
  for (std::uint32_t i = 0; i < properties.memoryTypeCount; ++i)
    if (properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
      host.local_memory |= 1u << i;
}
}  // namespace venture::gfx
