#include "xr/desktop_mirror.h"
#include "common/log.h"
#include "gfx/gpu_device_internal.h"
#include "gfx/queue_sync.h"
#include "gfx/shared_image.h"
#include "hle/vulkan/internal.h"
#include "xr/display_override.h"
#include "xr/host_xr.h"
#include "xr/mirror_process.h"
#include "xr/system_keyboard.h"
#include "xr/xr_images.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace venture::xr {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

#ifdef _WIN32
constexpr auto handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
#else
constexpr auto handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
#endif
// What the window process copies to its swapchain: sRGB like the headset
// compositor (OpenXR images in sRGB formats are decoded, linear ones taken as
// linear), so the copy there is exact.
constexpr VkFormat target_format = VK_FORMAT_R8G8B8A8_SRGB;
constexpr VkImageUsageFlags target_usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
constexpr std::uint32_t target_count = 2;

// The shared queue's external synchronization (xr/queue.h), with the queue
// fixed when the mirror started rather than read from the session.
class QueueGuard {
  std::shared_ptr<std::recursive_mutex> mutex_;
  std::unique_lock<std::recursive_mutex> lock_;
  XrImages* provider_ = nullptr;
  bool locked_ = true;

 public:
  QueueGuard(VkQueue queue, bool shared) : mutex_(gfx::queue_mutex(queue)), lock_(*mutex_) {
    if (auto* images = xr_images(); shared && images && images->external_queue_active()) {
      provider_ = images;
      locked_ = provider_->lock_external_queue();
    }
  }
  ~QueueGuard() {
    if (provider_ && locked_) provider_->unlock_external_queue();
  }
  explicit operator bool() const { return locked_; }
};

// One exported image the window process shows from.
struct Target {
  // free: the mirror thread may offer it. recording: the render thread blits
  // into it. submitted: the blit is on the GPU. shown: the window process has
  // it until it says it is done.
  enum class State { free, recording, submitted, shown };
  // A target is reused only after its submission fence signals. Its local
  // single-sample resolve image follows that same lifetime.
  VkImage resolve{};
  VkDeviceMemory resolve_memory{};
  VkFormat resolve_format = VK_FORMAT_UNDEFINED;
  VkExtent2D resolve_size{};
  VkImage image{};
  VkDeviceMemory memory{};
  std::intptr_t handle = -1;
  VkCommandBuffer command{};
  VkFence fence{};
  State state = State::free;
};

class Mirror {
 public:
  // A target waits for a frame now, or the mirror has yet to start.
  bool wants() const {
    return dormant_.load(std::memory_order_acquire) ||
           (offerable_.load(std::memory_order_acquire) &&
            Clock::now().time_since_epoch().count() >= next_due_.load(std::memory_order_acquire));
  }
  void capture(const XrGraphicsBindingVulkanKHR& binding, bool shared, const MirrorSource& source);
  void release_device(VkDevice device);

 private:
  template <class T> T fn(const char* name) const { return reinterpret_cast<T>(get_(binding_.instance, name)); }
  template <class T> T device_fn(const char* name) const {
    return reinterpret_cast<T>(fn<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr")(binding_.device, name));
  }
  bool capable(const XrGraphicsBindingVulkanKHR& binding) const;
  bool blittable(VkFormat format, bool destination, bool& linear);
  bool record(Target& target, VkExtent2D extent, const MirrorSource& source);
  bool create_targets(VkExtent2D extent);
  bool ensure_resolve(Target& target, const MirrorSource& source);
  void free_resolve(Target& target);
  void destroy_targets();
  std::uint32_t memory_type(std::uint32_t bits) const;
  bool device_uuid(std::uint8_t* out) const;
  // Under mutex_: whether the render thread may take a target.
  void update_offer() {
    bool free = false;
    for (std::uint32_t i = 0; i < target_total_; ++i) free = free || targets_[i].state == Target::State::free;
    offerable_ = visible_ && !resizing_ && free;
  }
  void run();
  struct Cost;
  void log_costs(const Cost& capture, std::uint64_t shown);

  std::mutex mutex_;
  std::condition_variable changed_;
  std::atomic<bool> dormant_{true}, offerable_{false}, failed_{false};
  // Clock::rep of the time the next frame is due (desktop refresh pacing).
  std::atomic<Clock::rep> next_due_{0};
  bool started_ = false, stop_ = false, user_closed_ = false, finished_ = false;
  std::thread thread_;
  // Fixed while the mirror runs.
  XrGraphicsBindingVulkanKHR binding_{};
  bool shared_ = false;
  VkQueue queue_{};
  PFN_vkGetInstanceProcAddr get_{};
  MirrorMode mode_ = MirrorMode::off;
  // Under mutex_. The mirror thread creates and destroys targets only while
  // every one is free; the render thread uses one while it is recording.
  std::array<Target, target_count> targets_{};
  std::uint32_t target_total_ = 0, generation_ = 0;
  VkExtent2D extent_{};
  VkCommandPool pool_{};
  bool visible_ = true, resizing_ = false;
  Clock::duration period_ = std::chrono::duration_cast<Clock::duration>(1s / 60.0);
  // Render thread: blit support of formats seen, by format.
  std::vector<std::pair<VkFormat, int>> formats_;
  // Time the render thread spends per mirrored frame, for the log.
  struct Cost {
    std::uint64_t count = 0;
    Clock::duration total{}, max{};
    void add(Clock::duration d) {
      ++count;
      total += d;
      max = std::max(max, d);
    }
  } capture_cost_;
};

Mirror& mirror() {
  // Process lifetime: the runtime ends with _Exit/TerminateProcess, and a
  // device's release hook stops the thread before Vulkan teardown.
  static Mirror* instance = [] {
    vulkan::add_device_release_hook([](VkDevice device) { mirror().release_device(device); });
    return new Mirror;
  }();
  return *instance;
}

bool Mirror::capable(const XrGraphicsBindingVulkanKHR& binding) const {
  return gfx::shared_image_device(binding.device);
}

void Mirror::capture(const XrGraphicsBindingVulkanKHR& binding, bool shared, const MirrorSource& source) {
  if (!wants()) return;
  Target* target = nullptr;
  VkExtent2D extent;
  {
    std::lock_guard lock(mutex_);
    if (user_closed_ || failed_) return;
    if (!started_) {
      dormant_ = false;
      binding_ = binding;
      if (!capable(binding)) {
        failed_ = true;
        log::warn("mirror", "Desktop mirror unavailable: the graphics device cannot share images");
        return;
      }
      started_ = true;
      stop_ = false;
      finished_ = false;
      shared_ = shared;
      mode_ = mirror_mode();
      get_ = gfx::gpu_device().get_instance_proc_addr;
      fn<PFN_vkGetDeviceQueue>("vkGetDeviceQueue")(binding.device, binding.queueFamilyIndex, binding.queueIndex, &queue_);
      next_due_ = 0;
      thread_ = std::thread([this] { run(); });
      return;
    }
    if (!offerable_ || binding.device != binding_.device) return;
    for (std::uint32_t i = 0; i < target_total_ && !target; ++i)
      if (targets_[i].state == Target::State::free) target = &targets_[i];
    if (!target) {
      offerable_ = false;
      return;
    }
    target->state = Target::State::recording;
    extent = extent_;
    // One frame per desktop refresh on average: the next is due a period
    // after this one was, so a 90 Hz game shows two frames in three on a
    // 60 Hz desktop. Behind by more than a period, the count restarts.
    const auto now = Clock::now().time_since_epoch().count(), period = period_.count();
    const auto due = next_due_.load();
    next_due_ = now - due > period ? now + period : due + period;
    update_offer();
  }
  const auto start = Clock::now();
  const bool submitted = record(*target, extent, source);
  const auto spent = Clock::now() - start;
  {
    std::lock_guard lock(mutex_);
    capture_cost_.add(spent);
    target->state = submitted ? Target::State::submitted : Target::State::free;
    update_offer();
  }
  changed_.notify_all();
}

bool Mirror::blittable(VkFormat format, bool destination, bool& linear) {
  auto it = std::ranges::find(formats_, format, &std::pair<VkFormat, int>::first);
  if (it == formats_.end()) {
    VkFormatProperties properties{};
    fn<PFN_vkGetPhysicalDeviceFormatProperties>("vkGetPhysicalDeviceFormatProperties")(binding_.physicalDevice, format,
                                                                                        &properties);
    const auto features = properties.optimalTilingFeatures;
    formats_.push_back({format, int((features & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ? 1 : 0) |
                                    int((features & VK_FORMAT_FEATURE_BLIT_DST_BIT) ? 2 : 0) |
                                    int((features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? 4 : 0)});
    it = formats_.end() - 1;
  }
  linear = it->second & 4;
  return it->second & (destination ? 2 : 1);
}

// Integer boxes for the blit: the source region and where it lands.
struct Box {
  std::int32_t x0, y0, x1, y1;
};
void regions(MirrorMode mode, const MirrorSource& s, VkExtent2D window, Box& from, Box& to) {
  const double rw = std::max(1, s.rect.extent.width), rh = std::max(1, s.rect.extent.height);
  const double ww = window.width, wh = window.height;
  double x0 = 0, y0 = 0, w = rw, h = rh;
  to = {0, 0, std::int32_t(window.width), std::int32_t(window.height)};
  if (mode == MirrorMode::full) {
    // The whole eye, letterboxed.
    const double scale = std::min(ww / rw, wh / rh);
    const auto dw = std::int32_t(std::lround(rw * scale)), dh = std::int32_t(std::lround(rh * scale));
    to.x0 = (std::int32_t(window.width) - dw) / 2;
    to.y0 = (std::int32_t(window.height) - dh) / 2;
    to.x1 = to.x0 + dw;
    to.y1 = to.y0 + dh;
  } else {
    // Unreal's spectator default: the eye's flat middle (80% of its width,
    // 60% of its height, leaving out the lens-masked rim) cropped to fill the
    // window, here centred on the optical axis.
    w = rw * 0.8;
    h = rh * 0.6;
    if (w / h > ww / wh) w = h * ww / wh;
    else h = w * wh / ww;
    x0 = std::clamp(s.axis_x * rw - w / 2, 0.0, rw - w);
    y0 = std::clamp(s.axis_y * rh - h / 2, 0.0, rh - h);
  }
  from = {s.rect.offset.x + std::int32_t(std::lround(x0)), s.rect.offset.y + std::int32_t(std::lround(y0)),
          s.rect.offset.x + std::int32_t(std::lround(x0 + w)), s.rect.offset.y + std::int32_t(std::lround(y0 + h))};
  from.x1 = std::max(from.x1, from.x0 + 1);
  from.y1 = std::max(from.y1, from.y0 + 1);
}

void Mirror::free_resolve(Target& t) {
  if (t.resolve) fn<PFN_vkDestroyImage>("vkDestroyImage")(binding_.device, t.resolve, nullptr);
  if (t.resolve_memory) fn<PFN_vkFreeMemory>("vkFreeMemory")(binding_.device, t.resolve_memory, nullptr);
  t.resolve = {};
  t.resolve_memory = {};
}

bool Mirror::ensure_resolve(Target& t, const MirrorSource& source) {
  const auto size = source.rect.extent;
  if (size.width <= 0 || size.height <= 0) return false;
  const VkExtent2D extent{std::uint32_t(size.width), std::uint32_t(size.height)};
  if (t.resolve && t.resolve_format == source.format && t.resolve_size.width >= extent.width &&
      t.resolve_size.height >= extent.height) return true;
  free_resolve(t);
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = source.format;
  info.extent = {extent.width, extent.height, 1};
  info.mipLevels = info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  VkImage image{};
  if (fn<PFN_vkCreateImage>("vkCreateImage")(binding_.device, &info, nullptr, &image) != VK_SUCCESS) return false;
  t.resolve = image;
  VkMemoryRequirements requirements{};
  fn<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(binding_.device, image, &requirements);
  const auto type = memory_type(requirements.memoryTypeBits);
  VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, requirements.size, type};
  VkDeviceMemory memory{};
  if (type == UINT32_MAX ||
      fn<PFN_vkAllocateMemory>("vkAllocateMemory")(binding_.device, &allocate, nullptr, &memory) != VK_SUCCESS) {
    free_resolve(t);
    return false;
  }
  t.resolve_memory = memory;
  if (fn<PFN_vkBindImageMemory>("vkBindImageMemory")(binding_.device, image, memory, 0) != VK_SUCCESS) {
    free_resolve(t);
    return false;
  }
  t.resolve_format = source.format;
  t.resolve_size = extent;
  return true;
}

bool Mirror::record(Target& target, VkExtent2D extent, const MirrorSource& source) {
  bool source_linear = false;
  if (!blittable(source.format, false, source_linear)) {
    static std::atomic_bool reported{false};
    if (!reported.exchange(true)) log::warn("mirror", "Desktop mirror cannot blit from format {}", int(source.format));
    return false;
  }
  if (source.samples > 1 && !ensure_resolve(target, source)) {
    static std::atomic_bool reported{false};
    if (!reported.exchange(true)) log::warn("mirror", "Cannot allocate a desktop mirror resolve image");
    return false;
  }
  if (fn<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(target.command, 0) != VK_SUCCESS) return false;
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (fn<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(target.command, &begin) != VK_SUCCESS) return false;
  const auto barrier = fn<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
  auto transition = [&](VkImage image, std::uint32_t layer, VkImageLayout before, VkImageLayout after,
                        VkAccessFlags src_access, VkAccessFlags dst_access, VkPipelineStageFlags src_stage,
                        VkPipelineStageFlags dst_stage, std::uint32_t dst_family = VK_QUEUE_FAMILY_IGNORED) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    b.oldLayout = before;
    b.newLayout = after;
    b.srcQueueFamilyIndex = dst_family == VK_QUEUE_FAMILY_IGNORED ? VK_QUEUE_FAMILY_IGNORED : binding_.queueFamilyIndex;
    b.dstQueueFamilyIndex = dst_family;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, layer, 1};
    barrier(target.command, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
  };
  // The eye image was just written by the presentation copy or conversion.
  transition(source.image, source.layer, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
             VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
             VK_PIPELINE_STAGE_TRANSFER_BIT);
  // Every pixel is written below, so the window process's last copy need not
  // be acquired back: its contents are discarded.
  transition(target.image, 0, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
             VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  Box from{}, to{};
  auto eye = source;
  if (source.samples > 1) {
    // Blits require single-sample images. Resolve just this eye, including
    // the selected array slice or offset within a side-by-side swapchain.
    transition(target.resolve, 0, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
               VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageResolve region{};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, source.layer, 1};
    region.srcOffset = {source.rect.offset.x, source.rect.offset.y, 0};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {std::uint32_t(source.rect.extent.width), std::uint32_t(source.rect.extent.height), 1};
    fn<PFN_vkCmdResolveImage>("vkCmdResolveImage")(target.command, source.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                  target.resolve, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    transition(target.resolve, 0, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT);
    eye.image = target.resolve;
    eye.rect.offset = {};
    eye.layer = 0;
  }
  regions(mode_, eye, extent, from, to);
  if (to.x0 > 0 || to.y0 > 0 || to.x1 < std::int32_t(extent.width) || to.y1 < std::int32_t(extent.height)) {
    const VkClearColorValue black{};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    fn<PFN_vkCmdClearColorImage>("vkCmdClearColorImage")(target.command, target.image,
                                                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
    transition(target.image, 0, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT);
  }
  if (to.x1 > to.x0 && to.y1 > to.y0) {
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, eye.layer, 1};
    blit.srcOffsets[0] = {from.x0, from.y0, 0};
    blit.srcOffsets[1] = {from.x1, from.y1, 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[0] = {to.x0, to.y0, 0};
    blit.dstOffsets[1] = {to.x1, to.y1, 1};
    fn<PFN_vkCmdBlitImage>("vkCmdBlitImage")(target.command, eye.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                             target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                                             source_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
  }
  // Back to the layout OpenXR requires at release.
  transition(source.image, source.layer, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
             VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  // Released to the window process's device (gfx/shared_image.h).
  transition(target.image, 0, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
             VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
             VK_QUEUE_FAMILY_EXTERNAL);
  if (fn<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(target.command) != VK_SUCCESS) return false;
  if (fn<PFN_vkResetFences>("vkResetFences")(binding_.device, 1, &target.fence) != VK_SUCCESS) return false;
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &target.command;
  QueueGuard queue(queue_, shared_);
  if (!queue) return false;
  if (const auto r = fn<PFN_vkQueueSubmit>("vkQueueSubmit")(queue_, 1, &submit, target.fence); r != VK_SUCCESS) {
    log::warn("mirror", "Desktop mirror submission failed: {}", int(r));
    return false;
  }
  return true;
}

std::uint32_t Mirror::memory_type(std::uint32_t bits) const {
  VkPhysicalDeviceMemoryProperties memory{};
  fn<PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties")(binding_.physicalDevice, &memory);
  std::uint32_t any = UINT32_MAX;
  for (std::uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
    if (!(bits & (1u << i))) continue;
    if (memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) return i;
    if (any == UINT32_MAX) any = i;
  }
  return any;
}

bool Mirror::device_uuid(std::uint8_t* out) const {
  auto properties2 = fn<PFN_vkGetPhysicalDeviceProperties2>("vkGetPhysicalDeviceProperties2");
  if (!properties2) properties2 = fn<PFN_vkGetPhysicalDeviceProperties2KHR>("vkGetPhysicalDeviceProperties2KHR");
  if (properties2) {
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    properties2(binding_.physicalDevice, &p);
    std::memcpy(out, id.deviceUUID, VK_UUID_SIZE);
    return true;
  }
  if (const auto gpu = gfx::host_gpu()) {
    std::memcpy(out, gpu->device_uuid.data(), VK_UUID_SIZE);
    return true;
  }
  return false;
}

// Mirror thread, with every target free.
bool Mirror::create_targets(VkExtent2D extent) {
  if (!pool_) {
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = binding_.queueFamilyIndex;
    if (fn<PFN_vkCreateCommandPool>("vkCreateCommandPool")(binding_.device, &pool, nullptr, &pool_) != VK_SUCCESS)
      return false;
  }
  bool dst_linear = false;
  if (!blittable(target_format, true, dst_linear)) {
    log::warn("mirror", "Desktop mirror unavailable: the GPU cannot blit to RGBA8 sRGB");
    return false;
  }
#ifdef _WIN32
  const auto export_handle = device_fn<PFN_vkGetMemoryWin32HandleKHR>("vkGetMemoryWin32HandleKHR");
#else
  const auto export_handle = device_fn<PFN_vkGetMemoryFdKHR>("vkGetMemoryFdKHR");
#endif
  if (!export_handle) return false;
  for (std::uint32_t i = 0; i < target_count; ++i) {
    auto& t = targets_[i];
    VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, nullptr,
                                             VkExternalMemoryHandleTypeFlags(handle_type)};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &external};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = target_format;
    info.extent = {extent.width, extent.height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = target_usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    target_total_ = i + 1;
    if (fn<PFN_vkCreateImage>("vkCreateImage")(binding_.device, &info, nullptr, &t.image) != VK_SUCCESS) return false;
    VkMemoryRequirements requirements{};
    fn<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(binding_.device, t.image, &requirements);
    const auto type = memory_type(requirements.memoryTypeBits);
    if (type == UINT32_MAX) return false;
    VkExportMemoryAllocateInfo export_info{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, nullptr,
                                           VkExternalMemoryHandleTypeFlags(handle_type)};
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &export_info, t.image,
                                            VK_NULL_HANDLE};
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated, requirements.size, type};
    if (fn<PFN_vkAllocateMemory>("vkAllocateMemory")(binding_.device, &allocate, nullptr, &t.memory) != VK_SUCCESS ||
        fn<PFN_vkBindImageMemory>("vkBindImageMemory")(binding_.device, t.image, t.memory, 0) != VK_SUCCESS)
      return false;
#ifdef _WIN32
    VkMemoryGetWin32HandleInfoKHR get{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR, nullptr, t.memory, handle_type};
    HANDLE handle{};
    if (export_handle(binding_.device, &get, &handle) != VK_SUCCESS || !handle) return false;
    t.handle = reinterpret_cast<std::intptr_t>(handle);
#else
    VkMemoryGetFdInfoKHR get{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, nullptr, t.memory, handle_type};
    int fd = -1;
    if (export_handle(binding_.device, &get, &fd) != VK_SUCCESS || fd < 0) return false;
    t.handle = fd;
#endif
    VkCommandBufferAllocateInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    command.commandPool = pool_;
    command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command.commandBufferCount = 1;
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (fn<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(binding_.device, &command, &t.command) !=
            VK_SUCCESS ||
        fn<PFN_vkCreateFence>("vkCreateFence")(binding_.device, &fence, nullptr, &t.fence) != VK_SUCCESS)
      return false;
    t.state = Target::State::free;
  }
  extent_ = extent;
  return true;
}

// Mirror thread, with no target recording.
void Mirror::destroy_targets() {
  for (std::uint32_t i = 0; i < target_total_; ++i) {
    auto& t = targets_[i];
    if (t.fence) {
      if (t.state == Target::State::submitted)
        fn<PFN_vkWaitForFences>("vkWaitForFences")(binding_.device, 1, &t.fence, VK_TRUE, UINT64_MAX);
      fn<PFN_vkDestroyFence>("vkDestroyFence")(binding_.device, t.fence, nullptr);
    }
    if (t.command) fn<PFN_vkFreeCommandBuffers>("vkFreeCommandBuffers")(binding_.device, pool_, 1, &t.command);
    if (t.image) fn<PFN_vkDestroyImage>("vkDestroyImage")(binding_.device, t.image, nullptr);
    if (t.memory) fn<PFN_vkFreeMemory>("vkFreeMemory")(binding_.device, t.memory, nullptr);
    free_resolve(t);
    close_mirror_handle(t.handle);
    t = {};
  }
  target_total_ = 0;
  extent_ = {};
}

void Mirror::log_costs(const Cost& capture, std::uint64_t shown) {
  auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
  log::info("mirror", "Desktop mirror showed {} frames; render thread avg {:.3f} max {:.3f} ms", shown,
            ms(capture.total) / double(std::max<std::uint64_t>(capture.count, 1)), ms(capture.max));
}

void Mirror::run() {
  std::string error;
  std::shared_ptr<MirrorChannel> channel = MirrorChannel::start(error);
  // Messages from this run's window process, under mutex_.
  struct Inbox {
    std::deque<MirrorMessage> messages;
    bool closed = false;
  };
  auto inbox = std::make_shared<Inbox>();
  if (!channel) {
    log::warn("mirror", "Desktop mirror unavailable: its window process did not start: {}", error);
  } else {
    log::info("mirror", "Desktop mirror window process started");
    // Waits on the channel and wakes this thread. It ends when the window
    // process does (the channel's shutdown ensures that).
    std::thread([this, channel, inbox] {
      MirrorMessage message;
      for (;;) {
        const bool got = channel->receive_blocking(message) == 1;
        {
          std::lock_guard lock(mutex_);
          if (got) inbox->messages.push_back(std::move(message));
          else inbox->closed = true;
        }
        changed_.notify_all();
        if (!got) return;
      }
    }).detach();
  }
  bool fatal = !channel, closed = false, ended = false;
  if (channel) {
    std::string config(sizeof(MirrorConfig), '\0');
    MirrorConfig c{};
    c.fullscreen = mirror_fullscreen();
    fatal = !device_uuid(c.device_uuid);
    std::memcpy(config.data(), &c, sizeof c);
    config += application_name();
    fatal = fatal || !channel->send(MirrorMessageType::config,
                                    std::span(reinterpret_cast<const std::uint8_t*>(config.data()), config.size()));
  }
  VkExtent2D wanted{};
  bool typing = false;
  std::uint64_t shown = 0;
  std::deque<MirrorMessage> messages;
  std::vector<std::uint32_t> submitted;
  while (!fatal && !closed && !ended) {
    {
      std::unique_lock lock(mutex_);
      auto pending = [&] {
        for (std::uint32_t i = 0; i < target_total_; ++i)
          if (targets_[i].state == Target::State::submitted) return true;
        return false;
      };
      // Woken by the window process, the render thread's submissions and
      // stopping; the timeout only notices the system keyboard.
      changed_.wait_for(lock, 100ms, [&] { return stop_ || inbox->closed || !inbox->messages.empty() || pending(); });
      if (stop_) break;
      messages.swap(inbox->messages);
      ended = inbox->closed && messages.empty();
      submitted.clear();
      for (std::uint32_t i = 0; i < target_total_; ++i)
        if (targets_[i].state == Target::State::submitted) submitted.push_back(i);
    }
    for (auto& message : messages) {
      switch (message.type) {
        case MirrorMessageType::size: {
          MirrorSize size{};
          if (!message.read(size)) break;
          wanted = {size.width, size.height};
          std::lock_guard lock(mutex_);
          if (size.refresh_millihertz > 1000)
            period_ = std::chrono::duration_cast<Clock::duration>(1s * (1000.0 / size.refresh_millihertz));
          break;
        }
        case MirrorMessageType::visible: {
          std::uint32_t on = 1;
          message.read(on);
          std::lock_guard lock(mutex_);
          visible_ = on;
          update_offer();
          break;
        }
        case MirrorMessageType::freed: {
          MirrorFrame frame{};
          if (!message.read(frame)) break;
          std::lock_guard lock(mutex_);
          if (frame.generation == generation_ && frame.index < target_total_ &&
              targets_[frame.index].state == Target::State::shown)
            targets_[frame.index].state = Target::State::free;
          update_offer();
          break;
        }
        case MirrorMessageType::key: {
          std::int32_t code = 0;
          if (message.read(code)) keyboard::type_key(code);
          break;
        }
        case MirrorMessageType::text:
          keyboard::type_text(std::string_view(reinterpret_cast<const char*>(message.data.data()), message.data.size()));
          break;
        case MirrorMessageType::closed: closed = true; break;
        case MirrorMessageType::log: {
          std::uint32_t level = 0;
          if (!message.read(level)) break;
          const std::string_view text(reinterpret_cast<const char*>(message.data.data()) + sizeof level,
                                      message.data.size() - sizeof level);
          if (level) log::warn("mirror", "{}", text);
          else log::info("mirror", "{}", text);
          break;
        }
        default: break;
      }
      for (auto h : message.handles) close_mirror_handle(h);
    }
    messages.clear();
    if (closed || ended) break;
    // While the system keyboard is open the PC keyboard types into the game's
    // field through the mirror window (SDL's text input: layouts, dead keys
    // and IMEs), and Backspace, Enter and Escape act as the keyboard's Delete,
    // action and close keys.
    if (const bool open = keyboard::shown(); open != typing) [[unlikely]] {
      typing = open;
      channel->send(MirrorMessageType::typing, std::uint32_t(open));
    }
    // Finished blits go to the window process.
    for (const auto i : submitted) {
      if (fn<PFN_vkWaitForFences>("vkWaitForFences")(binding_.device, 1, &targets_[i].fence, VK_TRUE, 20'000'000) !=
          VK_SUCCESS)
        continue;
      std::uint32_t generation;
      {
        std::lock_guard lock(mutex_);
        targets_[i].state = Target::State::shown;
        generation = generation_;
      }
      if (!channel->send(MirrorMessageType::frame, MirrorFrame{generation, i})) {
        ended = true;
        break;
      }
      if (++shown == 1800) {  // about 30 s in
        Cost capture;
        {
          std::lock_guard lock(mutex_);
          capture = capture_cost_;
        }
        log_costs(capture, shown);
      }
    }
    if (ended) break;
    // New images for a new window size, once the window process returned the old ones.
    MirrorImages images{};
    std::array<std::intptr_t, target_count> handles{};
    {
      std::lock_guard lock(mutex_);
      resizing_ = wanted.width && (wanted.width != extent_.width || wanted.height != extent_.height);
      bool all_free = true;
      for (std::uint32_t i = 0; i < target_total_; ++i) all_free = all_free && targets_[i].state == Target::State::free;
      if (resizing_ && all_free) {
        destroy_targets();
        if (!create_targets(wanted)) {
          log::warn("mirror", "Desktop mirror unavailable: its {}x{} shared images failed", wanted.width, wanted.height);
          destroy_targets();
          fatal = true;
          break;
        }
        ++generation_;
        resizing_ = false;
        images.generation = generation_;
        images.count = target_total_;
        images.width = extent_.width;
        images.height = extent_.height;
        images.format = target_format;
        images.usage = target_usage;
        images.handle_type = handle_type;
        device_uuid(images.device_uuid);
        for (std::uint32_t i = 0; i < target_total_; ++i) {
          VkMemoryRequirements requirements{};
          fn<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(binding_.device, targets_[i].image,
                                                                              &requirements);
          images.allocation_size[i] = requirements.size;
          images.memory_type[i] = memory_type(requirements.memoryTypeBits);
          handles[i] = targets_[i].handle;
        }
      }
      update_offer();
    }
    if (images.count && !channel->send(MirrorMessageType::images, images, std::span(handles.data(), images.count)))
      ended = true;
  }
  // Ends the window process (and with it the reader thread).
  if (channel) channel->shutdown();
  if (ended && channel) {
    if (const auto code = channel->exit_code(); code)
      log::warn("mirror", "Desktop mirror window process ended (exit code {:#x}); the game keeps running",
                unsigned(*code));
    else
      log::warn("mirror", "Desktop mirror window process ended; the game keeps running");
  }
  channel.reset();
  std::unique_lock lock(mutex_);
  offerable_ = false;
  // A frame the render thread is recording finishes first.
  changed_.wait(lock, [&] {
    return std::ranges::none_of(targets_, [](const Target& t) { return t.state == Target::State::recording; });
  });
  destroy_targets();
  if (pool_) fn<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(binding_.device, pool_, nullptr);
  pool_ = {};
  visible_ = true;
  resizing_ = false;
  finished_ = true;
  changed_.notify_all();
  if (shown) log_costs(capture_cost_, shown);
  if (closed) {
    user_closed_ = true;
    log::info("mirror", "Desktop mirror closed");
  } else if (!stop_) {
    failed_ = true;
  }
}

void Mirror::release_device(VkDevice device) {
  {
    std::lock_guard lock(mutex_);
    if (device != binding_.device) return;
    if (!started_) {
      // A game can replace its initial device with a shareable one.
      binding_ = {};
      failed_ = false;
      dormant_ = !user_closed_;
      return;
    }
    stop_ = true;
  }
  changed_.notify_all();
  std::unique_lock lock(mutex_);
  // Bounded: a driver call that never returns must not hang the device's
  // teardown (or the game's quit) with it.
  if (changed_.wait_for(lock, 2s, [&] { return finished_; })) {
    lock.unlock();
    if (thread_.joinable()) thread_.join();
    lock.lock();
    failed_ = false;
  } else {
    log::warn("mirror", "Desktop mirror thread did not stop; leaving it");
    thread_.detach();
    failed_ = true;
  }
  started_ = false;
  stop_ = false;
  dormant_ = !user_closed_ && !failed_;
  binding_ = {};
  queue_ = {};
  generation_ = 0;
  formats_.clear();
}
} // namespace

void mirror_axis(const XrFovf& fov, float& x, float& y) {
  const float l = std::tan(fov.angleLeft), r = std::tan(fov.angleRight);
  const float u = std::tan(fov.angleUp), d = std::tan(fov.angleDown);
  x = r - l > 1e-6f ? std::clamp(-l / (r - l), 0.f, 1.f) : 0.5f;
  y = u - d > 1e-6f ? std::clamp(u / (u - d), 0.f, 1.f) : 0.5f;
}
bool mirror_ready() { return mirror_mode() != MirrorMode::off && mirror().wants(); }
void mirror_capture(const XrGraphicsBindingVulkanKHR& binding, bool shared_queue, const MirrorSource& source) {
  if (mirror_mode() == MirrorMode::off || !source.image) return;
  mirror().capture(binding, shared_queue, source);
}
} // namespace venture::xr
