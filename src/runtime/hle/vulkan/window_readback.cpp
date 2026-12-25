#include "window_readback.h"
#include "internal.h"
#include "android/native_window.h"
#include "gfx/mapped_readback.h"
#include "gfx/shared_image.h"
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>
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

namespace venture::vulkan {
bool window_readback_format(VkFormat format) {
  return format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_R8G8B8A8_SRGB ||
         format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB;
}
namespace {
template<class F> F device_vk(VkDevice device, const char* name) {
  return reinterpret_cast<F>(raw_device_proc(device, name));
}

// GPU frames for consumers that import shared images (gfx/shared_image.h): the
// presented image is copied on the GPU into an exported RGBA8 image, and no
// pixels pass through system memory. Each device keeps a few such images; one
// stays with the window's latest frame and one may be in the consumer's copy.
#ifdef _WIN32
constexpr auto export_handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
#else
constexpr auto export_handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
#endif
constexpr std::size_t max_exports = 4;

struct Export {
  VkDevice device{};
  std::uint32_t family = 0;
  VkImage image{};
  VkDeviceMemory memory{};
  VkCommandPool pool{};
  VkCommandBuffer command{};
  VkFence fence{};
  gfx::SharedImage shared;
  std::shared_ptr<const void> allocation;  // shared.allocation expires with it
  bool busy = false;                       // recording, or referenced by a consumer
  void destroy() {
    allocation.reset();
#ifdef _WIN32
    if (shared.handle != -1 && shared.handle) CloseHandle(reinterpret_cast<HANDLE>(shared.handle));
#else
    if (shared.handle >= 0) ::close(int(shared.handle));
#endif
    shared.handle = -1;
    if (!device) return;
    if (fence) device_vk<PFN_vkDestroyFence>(device, "vkDestroyFence")(device, fence, nullptr);
    if (pool) device_vk<PFN_vkDestroyCommandPool>(device, "vkDestroyCommandPool")(device, pool, nullptr);
    if (image) device_vk<PFN_vkDestroyImage>(device, "vkDestroyImage")(device, image, nullptr);
    if (memory) device_vk<PFN_vkFreeMemory>(device, "vkFreeMemory")(device, memory, nullptr);
    fence = {}; pool = {}; command = {}; image = {}; memory = {};
    device = {};
  }
  bool create(VkDevice owner, std::uint32_t queue_family, VkExtent2D extent,
              const std::array<std::uint8_t, 16>& device_uuid, const std::array<std::uint8_t, 16>& driver_uuid);
};

struct DeviceExports {
  bool unusable = false;
  std::vector<std::shared_ptr<Export>> slots;
};
// Never destroyed: a window may drop its last frame during process exit.
std::mutex& exports_mutex = *new std::mutex;
std::unordered_map<VkDevice, DeviceExports>& exports = *new std::unordered_map<VkDevice, DeviceExports>;

bool Export::create(VkDevice owner, std::uint32_t queue_family, VkExtent2D extent,
                    const std::array<std::uint8_t, 16>& device_uuid, const std::array<std::uint8_t, 16>& driver_uuid) {
  device = owner;
  family = queue_family;
  VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, nullptr,
                                           VkExternalMemoryHandleTypeFlags(export_handle_type)};
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &external};
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = VK_FORMAT_R8G8B8A8_UNORM;
  info.extent = {extent.width, extent.height, 1};
  info.mipLevels = info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (device_vk<PFN_vkCreateImage>(device, "vkCreateImage")(device, &info, nullptr, &image) != VK_SUCCESS) return false;
  VkMemoryRequirements requirements{};
  device_vk<PFN_vkGetImageMemoryRequirements>(device, "vkGetImageMemoryRequirements")(device, image, &requirements);
  auto physical = device_physical(device);
  VkPhysicalDeviceMemoryProperties properties{};
  reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
      raw_physical_proc(physical, "vkGetPhysicalDeviceMemoryProperties"))(physical, &properties);
  std::uint32_t type = properties.memoryTypeCount;
  for (std::uint32_t i = 0; i < properties.memoryTypeCount && type == properties.memoryTypeCount; ++i)
    if ((requirements.memoryTypeBits & (1u << i)) &&
        (properties.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
      type = i;
  if (type == properties.memoryTypeCount) return false;
  VkExportMemoryAllocateInfo export_info{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, nullptr,
                                         VkExternalMemoryHandleTypeFlags(export_handle_type)};
  VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &export_info, image,
                                          VK_NULL_HANDLE};
  VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated, requirements.size, type};
  if (device_vk<PFN_vkAllocateMemory>(device, "vkAllocateMemory")(device, &allocate, nullptr, &memory) != VK_SUCCESS)
    return false;
  if (device_vk<PFN_vkBindImageMemory>(device, "vkBindImageMemory")(device, image, memory, 0) != VK_SUCCESS)
    return false;
#ifdef _WIN32
  auto get_handle = device_vk<PFN_vkGetMemoryWin32HandleKHR>(device, "vkGetMemoryWin32HandleKHR");
  VkMemoryGetWin32HandleInfoKHR get{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR, nullptr, memory,
                                    export_handle_type};
  HANDLE handle{};
  if (!get_handle || get_handle(device, &get, &handle) != VK_SUCCESS || !handle) return false;
  shared.handle = reinterpret_cast<std::intptr_t>(handle);
#else
  auto get_fd = device_vk<PFN_vkGetMemoryFdKHR>(device, "vkGetMemoryFdKHR");
  VkMemoryGetFdInfoKHR get{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, nullptr, memory, export_handle_type};
  int fd = -1;
  if (!get_fd || get_fd(device, &get, &fd) != VK_SUCCESS || fd < 0) return false;
  shared.handle = fd;
#endif
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pi.queueFamilyIndex = family;
  if (device_vk<PFN_vkCreateCommandPool>(device, "vkCreateCommandPool")(device, &pi, nullptr, &pool) != VK_SUCCESS)
    return false;
  VkCommandBufferAllocateInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                 VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
  if (device_vk<PFN_vkAllocateCommandBuffers>(device, "vkAllocateCommandBuffers")(device, &ci, &command) != VK_SUCCESS)
    return false;
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  if (device_vk<PFN_vkCreateFence>(device, "vkCreateFence")(device, &fi, nullptr, &fence) != VK_SUCCESS) return false;
  shared.id = gfx::next_shared_image_id.fetch_add(1);
  shared.width = extent.width;
  shared.height = extent.height;
  shared.format = info.format;
  shared.usage = info.usage;
  shared.handle_type = export_handle_type;
  shared.allocation_size = requirements.size;
  shared.memory_type = type;
  shared.device_uuid = device_uuid;
  shared.driver_uuid = driver_uuid;
  allocation = std::make_shared<int>(0);
  shared.allocation = allocation;
  return true;
}

// A free export of this size for the device, or nullptr (then pixels go
// through system memory). Free exports of another size are dropped.
std::shared_ptr<Export> acquire_export(VkDevice device, std::uint32_t family, VkExtent2D extent) {
  std::lock_guard lock(exports_mutex);
  auto& state = exports[device];
  if (state.unusable) return nullptr;
  std::erase_if(state.slots, [&](const std::shared_ptr<Export>& slot) {
    if (slot->busy || (slot->shared.width == extent.width && slot->shared.height == extent.height &&
                       slot->family == family)) return false;
    slot->destroy();
    return true;
  });
  for (auto& slot : state.slots)
    if (!slot->busy) {
      slot->busy = true;
      return slot;
    }
  if (state.slots.size() >= max_exports) return nullptr;
  VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
  VkPhysicalDeviceProperties2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
  auto physical = device_physical(device);
  auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
      raw_physical_proc(physical, "vkGetPhysicalDeviceProperties2"));
  auto slot = std::make_shared<Export>();
  std::array<std::uint8_t, 16> device_uuid{}, driver_uuid{};
  if (properties) {
    properties(physical, &query);
    std::memcpy(device_uuid.data(), id.deviceUUID, VK_UUID_SIZE);
    std::memcpy(driver_uuid.data(), id.driverUUID, VK_UUID_SIZE);
  }
  if (!properties || !slot->create(device, family, extent, device_uuid, driver_uuid)) {
    slot->destroy();
    state.unusable = true;  // this device cannot export; stop trying
    return nullptr;
  }
  slot->busy = true;
  state.slots.push_back(slot);
  return slot;
}
void release_export(const std::shared_ptr<Export>& slot) {
  std::lock_guard lock(exports_mutex);
  slot->busy = false;
}

// Copies (or for BGRA, blits) the presented image into the export and hands it
// over in GENERAL, released to VK_QUEUE_FAMILY_EXTERNAL, as SharedImage asks.
VkResult record_export(Export& slot, VkImage image, VkFormat format, VkExtent2D extent) {
  auto command = slot.command;
  auto result = device_vk<PFN_vkResetCommandBuffer>(slot.device, "vkResetCommandBuffer")(command, 0);
  if (result != VK_SUCCESS) return result;
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  result = device_vk<PFN_vkBeginCommandBuffer>(slot.device, "vkBeginCommandBuffer")(command, &begin);
  if (result != VK_SUCCESS) return result;
  auto barrier = device_vk<PFN_vkCmdPipelineBarrier>(slot.device, "vkCmdPipelineBarrier");
  VkImageMemoryBarrier to[2]{{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}, {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}};
  to[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
  to[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  to[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
  to[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  to[0].srcQueueFamilyIndex = to[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  to[0].image = image;
  to[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  to[1] = to[0];
  to[1].srcAccessMask = 0;
  to[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  to[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;  // overwritten whole
  to[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  to[1].image = slot.image;
  barrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, to);
  if (format == VK_FORMAT_B8G8R8A8_UNORM) {
    VkImageBlit blit{};
    blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = blit.dstOffsets[1] = {std::int32_t(extent.width), std::int32_t(extent.height), 1};
    device_vk<PFN_vkCmdBlitImage>(slot.device, "vkCmdBlitImage")(command, image,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slot.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
        VK_FILTER_NEAREST);
  } else {
    // RGBA8 UNORM or sRGB: the encoded bytes, as the system-memory path keeps them.
    VkImageCopy copy{};
    copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.extent = {extent.width, extent.height, 1};
    device_vk<PFN_vkCmdCopyImage>(slot.device, "vkCmdCopyImage")(command, image,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slot.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
  }
  VkImageMemoryBarrier back[2]{to[0], to[1]};
  back[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  back[0].dstAccessMask = 0;
  back[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  back[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
  back[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  back[1].dstAccessMask = 0;
  back[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  back[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
  back[1].srcQueueFamilyIndex = slot.family;
  back[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
  barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 2,
          back);
  return device_vk<PFN_vkEndCommandBuffer>(slot.device, "vkEndCommandBuffer")(command);
}

// SharedImage frames for this window, or VK_INCOMPLETE when the system-memory
// path must publish instead (nothing was submitted).
VkResult publish_shared(VkDevice device, VkQueue queue, std::uint32_t family, VkImage image, VkFormat format,
                        VkExtent2D extent, android::NativeWindow* window, std::span<const VkSemaphore> waits) {
  if (format == VK_FORMAT_B8G8R8A8_SRGB || !android::window_shared_image_consumer(window) ||
      !gfx::shared_image_device(device))
    return VK_INCOMPLETE;
  auto slot = acquire_export(device, family, extent);
  if (!slot) return VK_INCOMPLETE;
  struct Held {  // returns the export to the device's pool unless a consumer took it
    std::shared_ptr<Export> slot;
    ~Held() { if (slot) release_export(slot); }
  } held{slot};
  std::vector<VkPipelineStageFlags> stages(waits.size(), VK_PIPELINE_STAGE_TRANSFER_BIT);
  std::shared_ptr<const gfx::SharedImage> shared;
  try {
    shared = std::shared_ptr<const gfx::SharedImage>(&slot->shared, [slot](const gfx::SharedImage*) {
      release_export(slot);
    });
  } catch (const std::bad_alloc&) { return VK_INCOMPLETE; }
  held.slot = nullptr;  // the reference above releases it now
  auto result = record_export(*slot, image, format, extent);
  if (result == VK_SUCCESS) result = device_vk<PFN_vkResetFences>(device, "vkResetFences")(device, 1, &slot->fence);
  if (result != VK_SUCCESS) return VK_INCOMPLETE;
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.waitSemaphoreCount = static_cast<std::uint32_t>(waits.size());
  submit.pWaitSemaphores = waits.data();
  submit.pWaitDstStageMask = stages.data();
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &slot->command;
  result = device_vk<PFN_vkQueueSubmit>(device, "vkQueueSubmit")(queue, 1, &submit, slot->fence);
  if (result != VK_SUCCESS) return result;
  sync_fd_submitted(queue, 1, &submit);  // the guest's present waits, executed here
  // SharedImage contents are complete when handed over.
  result = device_vk<PFN_vkWaitForFences>(device, "vkWaitForFences")(device, 1, &slot->fence, VK_TRUE, UINT64_MAX);
  if (result != VK_SUCCESS) return result;
  auto published = android::publish_window_image(window, std::move(shared), std::int32_t(extent.width),
                                                 std::int32_t(extent.height), std::numeric_limits<std::int64_t>::min());
  return published == 0 ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
}

struct Readback {
  VkDevice device;
  VkCommandPool pool{};
  VkBuffer buffer{};
  VkDeviceMemory memory{};
  VkFence fence{};
  void* mapped = nullptr;
  template<class F> F vk(const char* name) { return device_vk<F>(device, name); }
  ~Readback() {
    if (mapped) vk<PFN_vkUnmapMemory>("vkUnmapMemory")(device, memory);
    if (fence) vk<PFN_vkDestroyFence>("vkDestroyFence")(device, fence, nullptr);
    if (pool) vk<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(device, pool, nullptr);
    if (buffer) vk<PFN_vkDestroyBuffer>("vkDestroyBuffer")(device, buffer, nullptr);
    if (memory) vk<PFN_vkFreeMemory>("vkFreeMemory")(device, memory, nullptr);
  }
};
}
void release_window_exports(VkDevice device) {
  std::lock_guard lock(exports_mutex);
  auto found = exports.find(device);
  if (found == exports.end()) return;
  // Consumers holding a frame keep its description; their imports expire.
  for (auto& slot : found->second.slots) slot->destroy();
  exports.erase(found);
}
VkResult publish_window_image(VkDevice device, VkQueue queue, std::uint32_t family,
    VkImage image, VkFormat format, VkExtent2D extent, android::NativeWindow* window,
    std::span<const VkSemaphore> waits) {
  if (!window_readback_format(format)) return VK_ERROR_FORMAT_NOT_SUPPORTED;
  auto size = std::uint64_t(extent.width) * extent.height * 4;
  if (!size || size > INT32_MAX) return VK_ERROR_OUT_OF_HOST_MEMORY;
  if (auto shared = publish_shared(device, queue, family, image, format, extent, window, waits);
      shared != VK_INCOMPLETE)
    return shared;
  // Allocate host bookkeeping before submitting; allocation failure must not
  // abandon an in-flight command using stack-owned Vulkan resources.
  std::vector<VkPipelineStageFlags> stages(waits.size(), VK_PIPELINE_STAGE_TRANSFER_BIT);
  std::vector<std::uint8_t> rgba(size);
  Readback readback{device};
  auto physical = device_physical(device);
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = size; bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  auto result = readback.vk<PFN_vkCreateBuffer>("vkCreateBuffer")(device, &bi, nullptr, &readback.buffer);
  if (result != VK_SUCCESS) return result;
  VkMemoryRequirements requirements{};
  readback.vk<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(device, readback.buffer, &requirements);
  VkPhysicalDeviceMemoryProperties properties{};
  reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(raw_physical_proc(physical, "vkGetPhysicalDeviceMemoryProperties"))(
      physical, &properties);
  // CPU reads of uncached (write-combined) memory are many times slower.
  std::uint32_t type = properties.memoryTypeCount;
  for (std::uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
    const auto flags = properties.memoryTypes[i].propertyFlags;
    if (!(requirements.memoryTypeBits & (1u << i)) || !(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) continue;
    if (type == properties.memoryTypeCount) type = i;
    if (flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) { type = i; break; }
  }
  if (type == properties.memoryTypeCount) return VK_ERROR_OUT_OF_HOST_MEMORY;
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, requirements.size, type};
  result = readback.vk<PFN_vkAllocateMemory>("vkAllocateMemory")(device, &ai, nullptr, &readback.memory);
  if (result != VK_SUCCESS) return result;
  result = readback.vk<PFN_vkBindBufferMemory>("vkBindBufferMemory")(device, readback.buffer, readback.memory, 0);
  if (result != VK_SUCCESS) return result;
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pi.queueFamilyIndex = family;
  result = readback.vk<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device, &pi, nullptr, &readback.pool);
  if (result != VK_SUCCESS) return result;
  VkCommandBufferAllocateInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, readback.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
  VkCommandBuffer command{};
  result = readback.vk<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device, &ci, &command);
  if (result != VK_SUCCESS) return result;
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  result = readback.vk<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(command, &begin);
  if (result != VK_SUCCESS) return result;
  VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL; barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image; barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  auto barriers = readback.vk<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
  barriers(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
  VkBufferImageCopy copy{}; copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; copy.imageExtent = {extent.width, extent.height, 1};
  readback.vk<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &copy);
  barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; barrier.dstAccessMask = 0;
  barriers(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
  VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
  host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
  host.srcQueueFamilyIndex = host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; host.buffer = readback.buffer; host.size = VK_WHOLE_SIZE;
  barriers(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &host, 0, nullptr);
  result = readback.vk<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(command);
  if (result != VK_SUCCESS) return result;
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  result = readback.vk<PFN_vkCreateFence>("vkCreateFence")(device, &fi, nullptr, &readback.fence);
  if (result != VK_SUCCESS) return result;
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.waitSemaphoreCount = static_cast<std::uint32_t>(waits.size()); submit.pWaitSemaphores = waits.data(); submit.pWaitDstStageMask = stages.data();
  submit.commandBufferCount = 1; submit.pCommandBuffers = &command;
  result = readback.vk<PFN_vkQueueSubmit>("vkQueueSubmit")(queue, 1, &submit, readback.fence);
  if (result != VK_SUCCESS) return result;
  sync_fd_submitted(queue, 1, &submit);  // the guest's present waits, executed here
  result = readback.vk<PFN_vkWaitForFences>("vkWaitForFences")(device, 1, &readback.fence, VK_TRUE, UINT64_MAX);
  if (result != VK_SUCCESS) return result;
  result = readback.vk<PFN_vkMapMemory>("vkMapMemory")(device, readback.memory, 0, VK_WHOLE_SIZE, 0, &readback.mapped);
  if (result != VK_SUCCESS) return result;
  const auto flags = properties.memoryTypes[type].propertyFlags;
  if (!(flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, readback.memory, 0, VK_WHOLE_SIZE};
    result = readback.vk<PFN_vkInvalidateMappedMemoryRanges>("vkInvalidateMappedMemoryRanges")(device, 1, &range);
    if (result != VK_SUCCESS) return result;
  }
  gfx::copy_mapped_readback(rgba.data(), readback.mapped, size, flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
  if (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB)
    for (std::size_t i = 0; i < size; i += 4) std::swap(rgba[i], rgba[i+2]);
  return android::publish_window_rgba(window, std::move(rgba), std::int32_t(extent.width), std::int32_t(extent.height),
                                      std::numeric_limits<std::int64_t>::min()) == 0
      ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
}
}
