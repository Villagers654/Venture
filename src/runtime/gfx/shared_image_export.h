// Dedicated targets shared by the video converter and the GLES window
// producer. Keep the exporter alive as long as a consumer holds the picture.
#pragma once

#include <vulkan/vulkan.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#else
#include <unistd.h>
#endif

#include "gfx/shared_image.h"

namespace venture::gfx {

struct SharedImageDevice {
  VkDevice device = VK_NULL_HANDLE;
  VkPhysicalDeviceMemoryProperties memory{};
  std::array<std::uint8_t, 16> device_uuid{}, driver_uuid{};
  bool exportable = false;
#ifdef _WIN32
  PFN_vkGetMemoryWin32HandleKHR export_handle = nullptr;
#else
  PFN_vkGetMemoryFdKHR export_handle = nullptr;
#endif
  PFN_vkCreateImage vkCreateImage = nullptr;
  PFN_vkDestroyImage vkDestroyImage = nullptr;
  PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements = nullptr;
  PFN_vkAllocateMemory vkAllocateMemory = nullptr;
  PFN_vkFreeMemory vkFreeMemory = nullptr;
  PFN_vkBindImageMemory vkBindImageMemory = nullptr;

  bool load_image_functions(PFN_vkGetDeviceProcAddr get, bool enabled) {
    vkCreateImage = reinterpret_cast<PFN_vkCreateImage>(get(device, "vkCreateImage"));
    vkDestroyImage = reinterpret_cast<PFN_vkDestroyImage>(get(device, "vkDestroyImage"));
    vkGetImageMemoryRequirements = reinterpret_cast<PFN_vkGetImageMemoryRequirements>(get(device, "vkGetImageMemoryRequirements"));
    vkAllocateMemory = reinterpret_cast<PFN_vkAllocateMemory>(get(device, "vkAllocateMemory"));
    vkFreeMemory = reinterpret_cast<PFN_vkFreeMemory>(get(device, "vkFreeMemory"));
    vkBindImageMemory = reinterpret_cast<PFN_vkBindImageMemory>(get(device, "vkBindImageMemory"));
    if (enabled) {
#ifdef _WIN32
      export_handle = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(get(device, "vkGetMemoryWin32HandleKHR"));
#else
      export_handle = reinterpret_cast<PFN_vkGetMemoryFdKHR>(get(device, "vkGetMemoryFdKHR"));
#endif
    }
    exportable = export_handle != nullptr;
    return vkCreateImage && vkDestroyImage && vkGetImageMemoryRequirements &&
           vkAllocateMemory && vkFreeMemory && vkBindImageMemory;
  }
  std::uint32_t memory_type(std::uint32_t bits, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags preferred = 0) const {
    std::uint32_t found = UINT32_MAX;
    for (std::uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
      auto flags = memory.memoryTypes[i].propertyFlags;
      if (!(bits & (1u << i)) || (flags & wanted) != wanted) continue;
      if ((flags & preferred) == preferred) return i;
      if (found == UINT32_MAX) found = i;
    }
    return found;
  }
};

// One color target or video plane, exportable when the device allows it.
template<class Device = SharedImageDevice>
struct SharedImageTarget {
  std::shared_ptr<Device> context;
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  SharedImage shared;
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
  SharedImageTarget() = default;
  SharedImageTarget(const SharedImageTarget&) = delete;
  SharedImageTarget& operator=(const SharedImageTarget&) = delete;
  ~SharedImageTarget() {
    if (!context) return;
    auto& c = *context;
    if (image) c.vkDestroyImage(c.device, image, nullptr);
    if (memory) c.vkFreeMemory(c.device, memory, nullptr);
#ifdef _WIN32
    if (shared.handle != -1 && shared.handle) CloseHandle(reinterpret_cast<HANDLE>(shared.handle));
#else
    if (shared.handle >= 0) ::close(int(shared.handle));
#endif
  }
  bool allocate(std::uint32_t width, std::uint32_t height, VkImageUsageFlags usage, bool exported,
                VkFormat format = VK_FORMAT_R8G8B8A8_UNORM) {
#ifdef _WIN32
    constexpr auto handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
#else
    constexpr auto handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
#endif
    if (exported && !context->exportable) return false;
    auto& c = *context;
    external.handleTypes = handle_type;
    info.pNext = exported ? &external : nullptr;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {width, height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (c.vkCreateImage(c.device, &info, nullptr, &image) != VK_SUCCESS) return false;
    VkMemoryRequirements requirements{};
    c.vkGetImageMemoryRequirements(c.device, image, &requirements);
    auto type = c.memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type == UINT32_MAX) return false;
    VkExportMemoryAllocateInfo export_info{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, nullptr,
                                           VkExternalMemoryHandleTypeFlags(handle_type)};
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
                                            exported ? &export_info : nullptr, image, VK_NULL_HANDLE};
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated, requirements.size, type};
    if (c.vkAllocateMemory(c.device, &allocate, nullptr, &memory) != VK_SUCCESS) return false;
    if (c.vkBindImageMemory(c.device, image, memory, 0) != VK_SUCCESS) return false;
    shared.id = next_shared_image_id.fetch_add(1);
    shared.width = width;
    shared.height = height;
    shared.format = info.format;
    shared.usage = info.usage;
    shared.handle_type = handle_type;
    shared.allocation_size = requirements.size;
    shared.memory_type = type;
    shared.device_uuid = c.device_uuid;
    shared.driver_uuid = c.driver_uuid;
    if (exported) {
#ifdef _WIN32
      VkMemoryGetWin32HandleInfoKHR get{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR, nullptr, memory, handle_type};
      HANDLE handle{};
      if (c.export_handle(c.device, &get, &handle) != VK_SUCCESS || !handle) return false;
      shared.handle = reinterpret_cast<std::intptr_t>(handle);
#else
      VkMemoryGetFdInfoKHR get{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, nullptr, memory, handle_type};
      int fd = -1;
      if (c.export_handle(c.device, &get, &fd) != VK_SUCCESS || fd < 0) return false;
      shared.handle = fd;
#endif
    }
    return true;
  }
};

}  // namespace venture::gfx
