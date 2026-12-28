// The desktop mirror's window process (xr/mirror_process.h). It owns the
// window, its own Vulkan instance and device on the game's GPU, and the
// swapchain; the game's process blits each mirrored frame into exported images
// this process imports and copies to the window. Programs that hook window
// presentation (overlays, capture tools) then present in this process only,
// never on the game's device or in the game's process.
#include "gfx/shared_image.h"
#include "xr/mirror_process.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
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
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cstring>
#include <format>
#include <string>
#include <vector>

namespace venture::xr {
namespace {
using namespace std::chrono_literals;

struct Imported {
  VkImage image{};
  VkDeviceMemory memory{};
};

class Window {
 public:
  explicit Window(MirrorChannel& channel) : channel_(channel) {}
  ~Window() { close(); }
  int run();

 private:
  template <class T> T fn(const char* name) const { return reinterpret_cast<T>(get_(instance_, name)); }
  void log(bool warning, std::string_view text) {
    std::string bytes(sizeof(std::uint32_t), '\0');
    const std::uint32_t level = warning ? 1 : 0;
    std::memcpy(bytes.data(), &level, sizeof level);
    bytes += text;
    channel_.send(MirrorMessageType::log, std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
  }
  bool open(const MirrorConfig& config, const std::string& title);
  bool create_device(const std::uint8_t* uuid);
  bool create_swapchain();
  void import(const MirrorMessage& message);
  void drop_images();
  bool show(const MirrorFrame& frame);
  void pump();
  void close();

  MirrorChannel& channel_;
  SDL_Window* window_{};
  bool video_ = false;
  PFN_vkGetInstanceProcAddr get_{};
  VkInstance instance_{};
  VkSurfaceKHR surface_{};
  VkPhysicalDevice physical_{};
  VkDevice device_{};
  std::uint32_t family_ = 0;
  VkQueue queue_{};
  VkCommandPool pool_{};
  VkCommandBuffer command_{};
  VkFence fence_{};
  VkSemaphore acquired_{};
  std::vector<VkSemaphore> rendered_;
  VkSwapchainKHR swapchain_{};
  std::vector<VkImage> images_;
  VkFormat format_ = VK_FORMAT_UNDEFINED;
  VkExtent2D extent_{};
  bool linear_ = false;
  MirrorImages shared_{};
  std::vector<Imported> imported_;
  std::array<std::uint8_t, 16> uuid_{};
  bool have_device_ = false;
  bool hidden_ = false, resize_ = true, closed_ = false, typing_ = false;
  bool reported_visible_ = true;
};

bool Window::open(const MirrorConfig& config, const std::string& title) {
  // No signal handlers (the game's process ending ends this one), no system
  // timer change and no focus taken from the launcher or the game.
  SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
  SDL_SetHint(SDL_HINT_TIMER_RESOLUTION, "0");
  SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
  SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
#if !defined(_WIN32) && !defined(__ANDROID__)
  // Wayland by name: SDL also has X11 (only the launcher's window uses it, in
  // gamescope) and would pick it on compositors without wp_fifo_manager_v1.
  SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland");
#endif
  if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
    log(true, std::format("Desktop mirror unavailable: {}", SDL_GetError()));
    return false;
  }
  video_ = true;
  window_ = SDL_CreateWindow(title.c_str(), 1280, 720,
                             SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN |
                                 SDL_WINDOW_VULKAN);
  if (!window_) {
    log(true, std::format("Desktop mirror window failed: {}", SDL_GetError()));
    return false;
  }
#ifndef _WIN32
  // SDL has no libdecor here (cmake/Dependencies.cmake), so compositors
  // without server-side decorations (GNOME) leave the window unframed. The
  // mirror takes no pointer input: dragging it moves the window, its borders
  // resize it, and the compositor's close shortcut closes it.
  SDL_SetWindowHitTest(
      window_,
      [](SDL_Window* window, const SDL_Point* point, void*) {
        int w = 0, h = 0;
        SDL_GetWindowSize(window, &w, &h);
        constexpr int edge = 8;
        const bool left = point->x < edge, right = point->x >= w - edge;
        const bool top = point->y < edge, bottom = point->y >= h - edge;
        if (top && left) return SDL_HITTEST_RESIZE_TOPLEFT;
        if (top && right) return SDL_HITTEST_RESIZE_TOPRIGHT;
        if (bottom && left) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
        if (bottom && right) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
        if (top) return SDL_HITTEST_RESIZE_TOP;
        if (bottom) return SDL_HITTEST_RESIZE_BOTTOM;
        if (left) return SDL_HITTEST_RESIZE_LEFT;
        if (right) return SDL_HITTEST_RESIZE_RIGHT;
        return SDL_HITTEST_DRAGGABLE;
      },
      nullptr);
#endif
  get_ = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
  if (!get_) {
    log(true, std::format("Desktop mirror unavailable: no Vulkan loader ({})", SDL_GetError()));
    return false;
  }
  Uint32 count = 0;
  const char* const* sdl_extensions = SDL_Vulkan_GetInstanceExtensions(&count);
  std::vector<const char*> extensions(sdl_extensions, sdl_extensions + count);
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "Venture desktop mirror";
  app.pEngineName = "Venture";
  app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  info.pApplicationInfo = &app;
  info.enabledExtensionCount = std::uint32_t(extensions.size());
  info.ppEnabledExtensionNames = extensions.data();
  if (const auto r = reinterpret_cast<PFN_vkCreateInstance>(get_(nullptr, "vkCreateInstance"))(&info, nullptr, &instance_);
      r != VK_SUCCESS) {
    log(true, std::format("Desktop mirror Vulkan instance failed: {}", int(r)));
    return false;
  }
  if (!SDL_Vulkan_CreateSurface(window_, instance_, nullptr, &surface_)) {
    log(true, std::format("Desktop mirror surface failed: {}", SDL_GetError()));
    return false;
  }
  if (config.fullscreen) SDL_SetWindowFullscreen(window_, true);
  return true;
}

// On the game's GPU, which the exported images live on.
bool Window::create_device(const std::uint8_t* uuid) {
  std::uint32_t count = 0;
  const auto enumerate = fn<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices");
  enumerate(instance_, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  enumerate(instance_, &count, devices.data());
  const auto properties2 = fn<PFN_vkGetPhysicalDeviceProperties2>("vkGetPhysicalDeviceProperties2");
  for (auto device : devices) {
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    properties2(device, &p);
    if (std::memcmp(id.deviceUUID, uuid, VK_UUID_SIZE) == 0) physical_ = device;
  }
  if (!physical_) {
    log(true, "Desktop mirror unavailable: the game's GPU is not among this process's Vulkan devices");
    return false;
  }
  const auto families_of = fn<PFN_vkGetPhysicalDeviceQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties");
  families_of(physical_, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  families_of(physical_, &count, families.data());
  const auto supports = fn<PFN_vkGetPhysicalDeviceSurfaceSupportKHR>("vkGetPhysicalDeviceSurfaceSupportKHR");
  bool found = false;
  for (std::uint32_t f = 0; f < count && !found; ++f) {
    VkBool32 present = VK_FALSE;
    supports(physical_, f, surface_, &present);
    if ((families[f].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
      family_ = f;
      found = true;
    }
  }
  if (!found) {
    log(true, "Desktop mirror unavailable: no queue presents to the desktop");
    return false;
  }
  const float priority = 0.0f;
  VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  queue.queueFamilyIndex = family_;
  queue.queueCount = 1;
  queue.pQueuePriorities = &priority;
  const char* extensions[] = {"VK_KHR_swapchain", gfx::shared_image_extension};
  VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  info.queueCreateInfoCount = 1;
  info.pQueueCreateInfos = &queue;
  info.enabledExtensionCount = 2;
  info.ppEnabledExtensionNames = extensions;
  if (const auto r = fn<PFN_vkCreateDevice>("vkCreateDevice")(physical_, &info, nullptr, &device_); r != VK_SUCCESS) {
    log(true, std::format("Desktop mirror Vulkan device failed: {}", int(r)));
    return false;
  }
  fn<PFN_vkGetDeviceQueue>("vkGetDeviceQueue")(device_, family_, 0, &queue_);
  VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pool.queueFamilyIndex = family_;
  VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  allocate.commandBufferCount = 1;
  // Signalled: waits before the first copy return at once.
  VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
  VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  if (fn<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device_, &pool, nullptr, &pool_) != VK_SUCCESS) return false;
  allocate.commandPool = pool_;
  if (fn<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device_, &allocate, &command_) != VK_SUCCESS ||
      fn<PFN_vkCreateFence>("vkCreateFence")(device_, &fence, nullptr, &fence_) != VK_SUCCESS ||
      fn<PFN_vkCreateSemaphore>("vkCreateSemaphore")(device_, &semaphore, nullptr, &acquired_) != VK_SUCCESS)
    return false;
  std::memcpy(uuid_.data(), uuid, uuid_.size());
  have_device_ = true;
  return true;
}

// With nothing in flight: the old swapchain retires into the new one.
bool Window::create_swapchain() {
  VkSurfaceCapabilitiesKHR caps{};
  if (fn<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>("vkGetPhysicalDeviceSurfaceCapabilitiesKHR")(physical_, surface_,
                                                                                                   &caps) != VK_SUCCESS)
    return false;
  VkExtent2D extent = caps.currentExtent;
  if (extent.width == 0xffffffffu) {
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    extent = {std::clamp(std::uint32_t(std::max(w, 0)), caps.minImageExtent.width, caps.maxImageExtent.width),
              std::clamp(std::uint32_t(std::max(h, 0)), caps.minImageExtent.height, caps.maxImageExtent.height)};
  }
  if (!extent.width || !extent.height) return false;  // minimized
  if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
    log(true, "Desktop mirror unavailable: the desktop surface takes no transfers");
    closed_ = true;
    return false;
  }
  std::uint32_t count = 0;
  const auto formats_of = fn<PFN_vkGetPhysicalDeviceSurfaceFormatsKHR>("vkGetPhysicalDeviceSurfaceFormatsKHR");
  formats_of(physical_, surface_, &count, nullptr);
  std::vector<VkSurfaceFormatKHR> formats(count);
  formats_of(physical_, surface_, &count, formats.data());
  formats.resize(count);
  if (formats.empty()) return false;
  // sRGB like the shared images (and the headset compositor): the copy is
  // exact, and a linear desktop format would still be encoded correctly.
  auto chosen = formats.front();
  for (auto wanted : {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_A8B8G8R8_SRGB_PACK32})
    if (auto it = std::ranges::find_if(formats, [&](const auto& f) {
          return f.format == wanted && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        });
        it != formats.end()) {
      chosen = *it;
      break;
    }
  const auto modes_of = fn<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>("vkGetPhysicalDeviceSurfacePresentModesKHR");
  modes_of(physical_, surface_, &count, nullptr);
  std::vector<VkPresentModeKHR> modes(count);
  modes_of(physical_, surface_, &count, modes.data());
  modes.resize(count);
  // FIFO would block this process for a refresh (or, for a hidden Wayland
  // window, indefinitely); harmless here, but the others show the latest frame.
  VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
  if (std::ranges::find(modes, VK_PRESENT_MODE_MAILBOX_KHR) != modes.end()) mode = VK_PRESENT_MODE_MAILBOX_KHR;
  else if (std::ranges::find(modes, VK_PRESENT_MODE_IMMEDIATE_KHR) != modes.end()) mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
  VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  info.surface = surface_;
  info.minImageCount = std::max(caps.minImageCount + 1, 3u);
  if (caps.maxImageCount) info.minImageCount = std::min(info.minImageCount, caps.maxImageCount);
  info.imageFormat = chosen.format;
  info.imageColorSpace = chosen.colorSpace;
  info.imageExtent = extent;
  info.imageArrayLayers = 1;
  info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.preTransform = caps.currentTransform;
  info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  for (auto alpha : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
                     VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
    if (caps.supportedCompositeAlpha & alpha) {
      info.compositeAlpha = alpha;
      break;
    }
  info.presentMode = mode;
  info.clipped = VK_TRUE;
  info.oldSwapchain = swapchain_;
  VkSwapchainKHR created{};
  // The copy fence does not cover presentation's wait on rendered_[index].
  // A new swapchain can immediately reuse that index. Drain only the mirror's
  // queue on resize before recycling those semaphores and the old images.
  if (swapchain_ && fn<PFN_vkQueueWaitIdle>("vkQueueWaitIdle")(queue_) != VK_SUCCESS) {
    log(true, "Desktop mirror queue failed while resizing");
    closed_ = true;
    return false;
  }
  const auto r = fn<PFN_vkCreateSwapchainKHR>("vkCreateSwapchainKHR")(device_, &info, nullptr, &created);
  // Passing oldSwapchain retires it even if creation fails. Never retry with it.
  if (swapchain_) fn<PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR")(device_, swapchain_, nullptr);
  swapchain_ = r == VK_SUCCESS ? created : VK_NULL_HANDLE;
  if (r != VK_SUCCESS) {
    log(true, std::format("Desktop mirror swapchain failed: {}", int(r)));
    return false;
  }
  const auto images_of = fn<PFN_vkGetSwapchainImagesKHR>("vkGetSwapchainImagesKHR");
  images_of(device_, swapchain_, &count, nullptr);
  images_.resize(count);
  images_of(device_, swapchain_, &count, images_.data());
  images_.resize(count);
  while (rendered_.size() < images_.size()) {
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore s{};
    if (fn<PFN_vkCreateSemaphore>("vkCreateSemaphore")(device_, &semaphore, nullptr, &s) != VK_SUCCESS) return false;
    rendered_.push_back(s);
  }
  const auto* display = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_));
  const float refresh = display && display->refresh_rate > 1 ? display->refresh_rate : 0.0f;
  if (format_ != chosen.format || extent_.width != extent.width || extent_.height != extent.height)
    log(false, std::format("Desktop mirror {}x{} format={} present_mode={} images={} refresh={:.0f} Hz", extent.width,
                           extent.height, int(chosen.format), int(mode), images_.size(), refresh));
  format_ = chosen.format;
  extent_ = extent;
  VkFormatProperties properties{};
  fn<PFN_vkGetPhysicalDeviceFormatProperties>("vkGetPhysicalDeviceFormatProperties")(physical_, VK_FORMAT_R8G8B8A8_SRGB,
                                                                                     &properties);
  linear_ = properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
  const MirrorSize size{extent.width, extent.height, std::uint32_t(refresh * 1000.0f)};
  channel_.send(MirrorMessageType::size, size);
  return true;
}

void Window::drop_images() {
  for (auto& i : imported_) {
    if (i.image) fn<PFN_vkDestroyImage>("vkDestroyImage")(device_, i.image, nullptr);
    if (i.memory) fn<PFN_vkFreeMemory>("vkFreeMemory")(device_, i.memory, nullptr);
  }
  imported_.clear();
  shared_ = {};
}

void Window::import(const MirrorMessage& message) {
  MirrorImages images{};
  auto release = [&] {
    for (auto h : message.handles) close_mirror_handle(h);
  };
  if (!message.read(images) || images.count > 4 || message.handles.size() != images.count) {
    release();
    return;
  }
  if (have_device_ && std::memcmp(uuid_.data(), images.device_uuid, uuid_.size()) != 0) {
    release();
    log(true, "Desktop mirror images moved to another GPU");
    closed_ = true;
    return;
  }
  if (!have_device_) {
    release();
    return;
  }
  if (fence_) fn<PFN_vkWaitForFences>("vkWaitForFences")(device_, 1, &fence_, VK_TRUE, UINT64_MAX);
  drop_images();
  shared_ = images;
  for (std::uint32_t i = 0; i < images.count; ++i) {
    Imported out;
    VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, nullptr,
                                             VkExternalMemoryHandleTypeFlags(images.handle_type)};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &external};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VkFormat(images.format);
    info.extent = {images.width, images.height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = images.usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    bool ok = fn<PFN_vkCreateImage>("vkCreateImage")(device_, &info, nullptr, &out.image) == VK_SUCCESS;
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, out.image,
                                            VK_NULL_HANDLE};
#ifdef _WIN32
    VkImportMemoryWin32HandleInfoKHR handle{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &dedicated,
                                            VkExternalMemoryHandleTypeFlagBits(images.handle_type),
                                            reinterpret_cast<HANDLE>(message.handles[i]), nullptr};
#else
    VkImportMemoryFdInfoKHR handle{VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, &dedicated,
                                   VkExternalMemoryHandleTypeFlagBits(images.handle_type), int(message.handles[i])};
#endif
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &handle, images.allocation_size[i],
                                  images.memory_type[i]};
    ok = ok && fn<PFN_vkAllocateMemory>("vkAllocateMemory")(device_, &allocate, nullptr, &out.memory) == VK_SUCCESS;
#ifdef _WIN32
    close_mirror_handle(message.handles[i]);  // importing an NT handle does not take it
#else
    if (!ok || !out.memory) close_mirror_handle(message.handles[i]);  // a successful import took the descriptor
#endif
    ok = ok && fn<PFN_vkBindImageMemory>("vkBindImageMemory")(device_, out.image, out.memory, 0) == VK_SUCCESS;
    imported_.push_back(out);
    if (!ok) {
      log(true, "Desktop mirror could not import the game's images");
      drop_images();
#ifndef _WIN32
      for (std::uint32_t j = i + 1; j < images.count; ++j) close_mirror_handle(message.handles[j]);
#endif
      closed_ = true;
      return;
    }
  }
}

// Copies one shared image to the window. False when the window must be rebuilt.
bool Window::show(const MirrorFrame& frame) {
  if (frame.generation != shared_.generation || frame.index >= imported_.size() || !swapchain_) return true;
  std::uint32_t index = 0;
  auto r = fn<PFN_vkAcquireNextImageKHR>("vkAcquireNextImageKHR")(device_, swapchain_, 100'000'000, acquired_,
                                                                  VK_NULL_HANDLE, &index);
  if (r == VK_TIMEOUT || r == VK_NOT_READY) return true;
  if (r == VK_ERROR_OUT_OF_DATE_KHR) return false;
  if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
    log(true, std::format("Desktop mirror acquire failed: {}", int(r)));
    closed_ = true;
    return true;
  }
  const VkImage source = imported_[frame.index].image, target = images_[index];
  fn<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(command_, 0);
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  fn<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(command_, &begin);
  const auto barrier = fn<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
  auto transition = [&](VkImage image, VkImageLayout before, VkImageLayout after, VkAccessFlags src_access,
                        VkAccessFlags dst_access, VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage,
                        std::uint32_t src_family, std::uint32_t dst_family) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    b.oldLayout = before;
    b.newLayout = after;
    b.srcQueueFamilyIndex = src_family;
    b.dstQueueFamilyIndex = dst_family;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barrier(command_, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &b);
  };
  // Acquired from the game's device, which released it in GENERAL.
  transition(source, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, VK_ACCESS_TRANSFER_READ_BIT,
             VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_QUEUE_FAMILY_EXTERNAL, family_);
  transition(target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_QUEUE_FAMILY_IGNORED,
             VK_QUEUE_FAMILY_IGNORED);
  VkImageBlit blit{};
  blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  blit.srcOffsets[1] = {std::int32_t(shared_.width), std::int32_t(shared_.height), 1};
  blit.dstOffsets[1] = {std::int32_t(extent_.width), std::int32_t(extent_.height), 1};
  fn<PFN_vkCmdBlitImage>("vkCmdBlitImage")(command_, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target,
                                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                                           linear_ ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
  transition(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_READ_BIT, 0,
             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, family_, VK_QUEUE_FAMILY_EXTERNAL);
  transition(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_QUEUE_FAMILY_IGNORED,
             VK_QUEUE_FAMILY_IGNORED);
  fn<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(command_);
  fn<PFN_vkResetFences>("vkResetFences")(device_, 1, &fence_);
  const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.waitSemaphoreCount = 1;
  submit.pWaitSemaphores = &acquired_;
  submit.pWaitDstStageMask = &wait_stage;
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &command_;
  submit.signalSemaphoreCount = 1;
  submit.pSignalSemaphores = &rendered_[index];
  if (fn<PFN_vkQueueSubmit>("vkQueueSubmit")(queue_, 1, &submit, fence_) != VK_SUCCESS) {
    log(true, "Desktop mirror submission failed");
    closed_ = true;
    return true;
  }
  VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
  present.waitSemaphoreCount = 1;
  present.pWaitSemaphores = &rendered_[index];
  present.swapchainCount = 1;
  present.pSwapchains = &swapchain_;
  present.pImageIndices = &index;
  r = fn<PFN_vkQueuePresentKHR>("vkQueuePresentKHR")(queue_, &present);
  // The copy finished before the game's process may write the image again.
  fn<PFN_vkWaitForFences>("vkWaitForFences")(device_, 1, &fence_, VK_TRUE, UINT64_MAX);
  if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) return false;
  if (r != VK_SUCCESS) {
    log(true, std::format("Desktop mirror present failed: {}", int(r)));
    closed_ = true;
  }
  return true;
}

void Window::pump() {
  SDL_Event event;
  while (SDL_PollEvent(&event)) switch (event.type) {
      case SDL_EVENT_WINDOW_CLOSE_REQUESTED: closed_ = true; channel_.send_text(MirrorMessageType::closed, {}); break;
      case SDL_EVENT_WINDOW_MINIMIZED:
      case SDL_EVENT_WINDOW_HIDDEN:
      case SDL_EVENT_WINDOW_OCCLUDED: hidden_ = true; break;
      case SDL_EVENT_WINDOW_RESTORED:
      case SDL_EVENT_WINDOW_SHOWN:
      case SDL_EVENT_WINDOW_EXPOSED:
      case SDL_EVENT_WINDOW_MAXIMIZED: hidden_ = false; resize_ = true; break;
      case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
      case SDL_EVENT_WINDOW_DISPLAY_CHANGED: resize_ = true; break;
      case SDL_EVENT_KEY_DOWN:
        // F11 switches between a window and fullscreen (borderless, on its display).
        if (event.key.key == SDLK_F11 && !event.key.repeat)
          SDL_SetWindowFullscreen(window_, !(SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN));
        if (typing_) {
          // Android key codes: DEL, ENTER, BACK. A held Backspace repeats.
          std::int32_t code = 0;
          if (event.key.key == SDLK_BACKSPACE) code = 67;
          else if ((event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER) && !event.key.repeat) code = 66;
          else if (event.key.key == SDLK_ESCAPE && !event.key.repeat) code = 111;
          if (code) channel_.send(MirrorMessageType::key, code);
        }
        break;
      case SDL_EVENT_TEXT_INPUT:
        if (typing_ && event.text.text) channel_.send_text(MirrorMessageType::text, event.text.text);
        break;
      default: break;
    }
  if (const bool visible = !hidden_; visible != reported_visible_) {
    reported_visible_ = visible;
    channel_.send(MirrorMessageType::visible, std::uint32_t(visible));
  }
}

int Window::run() {
  // A reader thread waits on the channel and wakes the window's event loop,
  // which then shows a frame as soon as it arrives. It ends with the process.
  struct Inbox {
    std::mutex mutex;
    std::condition_variable arrived;
    std::deque<MirrorMessage> messages;
    bool closed = false;
  };
  auto inbox = std::make_shared<Inbox>();
  const Uint32 wake = SDL_RegisterEvents(1);
  std::thread([inbox, wake, channel = &channel_] {
    MirrorMessage message;
    for (;;) {
      const bool got = channel->receive_blocking(message) == 1;
      {
        std::lock_guard lock(inbox->mutex);
        if (got) inbox->messages.push_back(std::move(message));
        else inbox->closed = true;
      }
      inbox->arrived.notify_all();
      SDL_Event event{};
      event.type = wake;
      SDL_PushEvent(&event);
      if (!got) return;
    }
  }).detach();
  auto next = [&](MirrorMessage& out) {
    std::lock_guard lock(inbox->mutex);
    if (inbox->messages.empty()) return inbox->closed ? -1 : 0;
    out = std::move(inbox->messages.front());
    inbox->messages.pop_front();
    return 1;
  };
  // The configuration arrives first.
  MirrorMessage message;
  {
    std::unique_lock lock(inbox->mutex);
    if (!inbox->arrived.wait_for(lock, 10s, [&] { return inbox->closed || !inbox->messages.empty(); })) return 2;
  }
  if (next(message) != 1 || message.type != MirrorMessageType::config) return 2;
  MirrorConfig config{};
  message.read(config);
  std::string title(message.data.begin() + std::min(message.data.size(), sizeof config), message.data.end());
  if (title.empty()) title = "Venture";
  if (!open(config, title) || !create_device(config.device_uuid)) return 3;
  SDL_ShowWindow(window_);
  int got = 0;
  while (!closed_) {
    pump();
    if (closed_) break;
    if (resize_ && !hidden_ && create_swapchain()) resize_ = false;
    // Frames and settings from the game.
    while (!closed_ && (got = next(message)) == 1) {
      switch (message.type) {
        case MirrorMessageType::images: import(message); break;
        case MirrorMessageType::frame: {
          MirrorFrame frame{};
          if (!message.read(frame)) break;
          if (!hidden_ && !resize_ && !show(frame)) resize_ = true;
          channel_.send(MirrorMessageType::freed, frame);
          break;
        }
        case MirrorMessageType::typing: {
          std::uint32_t on = 0;
          message.read(on);
          if (bool(on) != typing_) {
            typing_ = on;
            if (typing_) SDL_StartTextInput(window_);
            else SDL_StopTextInput(window_);
          }
          break;
        }
        default:
          for (auto h : message.handles) close_mirror_handle(h);
          break;
      }
      if (resize_) break;
    }
    if (got < 0) break;  // the game's process let the mirror go or ended
    // Window events and channel messages both wake this; the timeout only
    // retries a swapchain the window was too small for.
    if (got == 0) SDL_WaitEventTimeout(nullptr, 100);
  }
  return 0;
}

void Window::close() {
  if (device_) {
    fn<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")(device_);
    drop_images();
    if (swapchain_) fn<PFN_vkDestroySwapchainKHR>("vkDestroySwapchainKHR")(device_, swapchain_, nullptr);
    for (auto s : rendered_) fn<PFN_vkDestroySemaphore>("vkDestroySemaphore")(device_, s, nullptr);
    if (acquired_) fn<PFN_vkDestroySemaphore>("vkDestroySemaphore")(device_, acquired_, nullptr);
    if (fence_) fn<PFN_vkDestroyFence>("vkDestroyFence")(device_, fence_, nullptr);
    if (pool_) fn<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(device_, pool_, nullptr);
    fn<PFN_vkDestroyDevice>("vkDestroyDevice")(device_, nullptr);
  }
  if (surface_) fn<PFN_vkDestroySurfaceKHR>("vkDestroySurfaceKHR")(instance_, surface_, nullptr);
  if (instance_) fn<PFN_vkDestroyInstance>("vkDestroyInstance")(instance_, nullptr);
  device_ = {};
  surface_ = {};
  instance_ = {};
  swapchain_ = {};
  rendered_.clear();
  if (window_) SDL_DestroyWindow(window_);
  window_ = nullptr;
  if (video_) SDL_QuitSubSystem(SDL_INIT_VIDEO);
  video_ = false;
}
}  // namespace

int run_mirror_window(std::string_view name) {
  auto channel = MirrorChannel::attach(name);
  if (!channel) return 1;
  Window window(*channel);
  return window.run();
}
}  // namespace venture::xr
