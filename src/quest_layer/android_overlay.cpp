// SPDX-License-Identifier: GPL-3.0-or-later
#include "quest_layer/android_overlay.h"
#include "quest_layer/records.h"
#include "xr/stats_panel.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <jni.h>
#include <vulkan/vulkan.h>
#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <type_traits>
#include <utility>
#include <unistd.h>

namespace venture::quest_layer {
namespace {
namespace stats = venture::xr::stats_overlay;
using Clock = std::chrono::steady_clock;
constexpr auto width = stats::panel_width, height = stats::panel_height;
constexpr auto bytes = width * height * sizeof(std::uint32_t);

double process_seconds() {
  timespec t{};
  return clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t) == 0 ? t.tv_sec + t.tv_nsec * 1e-9 : -1;
}

double resident_gib() {
  // Only the current game process. statm gives pages, including on 16K devices.
  static const auto page = sysconf(_SC_PAGESIZE);
  auto* statm = std::fopen("/proc/self/statm", "re");
  if (!statm) return -1;
  unsigned long long total{}, resident{};
  const auto fields = std::fscanf(statm, "%llu %llu", &total, &resident);
  std::fclose(statm);
  return fields == 2 && page > 0 ? double(resident) * page / (1u << 30) : -1;
}

void rgba(std::vector<std::uint32_t>& pixels) {
  for (auto& c : pixels) c = (c & 0xff00ff00u) | ((c & 0xffu) << 16) | ((c >> 16) & 0xffu);
}

// Upload from the game's current GLES context. Keep all its texture and
// pixel-unpack state, including a bound PBO. No state changes between paints.
void upload_gl(GLuint texture, std::vector<std::uint32_t>& pixels) {
  rgba(pixels);
  // OpenXR's GLES image origin is lower left.
  for (std::size_t y = 0; y < height / 2; ++y)
    std::swap_ranges(pixels.begin() + y * width, pixels.begin() + (y + 1) * width,
                     pixels.begin() + (height - 1 - y) * width);
  GLint bound{}, buffer{}, align{}, row{}, columns{}, rows{};
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
  glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &buffer);
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &align);
  glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row);
  glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &columns);
  glGetIntegerv(GL_UNPACK_SKIP_ROWS, &rows);
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
  glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
  glBindTexture(GL_TEXTURE_2D, bound);
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer);
  glPixelStorei(GL_UNPACK_ALIGNMENT, align);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, row);
  glPixelStorei(GL_UNPACK_SKIP_PIXELS, columns);
  glPixelStorei(GL_UNPACK_SKIP_ROWS, rows);
}

// A single reusable transfer buffer. Submit to the queue named by the
// session's graphics binding. Never wait on a fence during a frame.
struct VulkanUpload {
  VkDevice device{};
  VkQueue queue{};
  VkBuffer buffer{};
  VkDeviceMemory memory{};
  VkCommandPool pool{};
  VkCommandBuffer commands{};
  VkFence fence{};
  bool submitted = false;
  void* mapped = nullptr;

  bool open(const XrGraphicsBindingVulkanKHR& binding) {
    device = binding.device;
    vkGetDeviceQueue(device, binding.queueFamilyIndex, binding.queueIndex, &queue);
    VkBufferCreateInfo create{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    create.size = bytes;
    create.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (vkCreateBuffer(device, &create, nullptr, &buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device, buffer, &req);
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(binding.physicalDevice, &props);
    constexpr auto mask = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = req.size;
    for (auto& index = allocation.memoryTypeIndex; index < props.memoryTypeCount; ++index) {
      if ((req.memoryTypeBits & (1u << index)) && (props.memoryTypes[index].propertyFlags & mask) == mask) break;
    }
    if (allocation.memoryTypeIndex == props.memoryTypeCount ||
        vkAllocateMemory(device, &allocation, nullptr, &memory) != VK_SUCCESS ||
        vkBindBufferMemory(device, buffer, memory, 0) != VK_SUCCESS ||
        vkMapMemory(device, memory, 0, bytes, 0, &mapped) != VK_SUCCESS) return false;
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cp.queueFamilyIndex = binding.queueFamilyIndex;
    if (vkCreateCommandPool(device, &cp, nullptr, &pool) != VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = pool;
    alloc.commandBufferCount = 1;
    VkFenceCreateInfo f{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    return vkAllocateCommandBuffers(device, &alloc, &commands) == VK_SUCCESS &&
           vkCreateFence(device, &f, nullptr, &fence) == VK_SUCCESS;
  }

  bool ready() const { return !submitted || vkGetFenceStatus(device, fence) == VK_SUCCESS; }

  bool copy(VkImage image, const void* pixels) {
    std::memcpy(mapped, pixels, bytes);
    if (submitted && vkResetFences(device, 1, &fence) != VK_SUCCESS) return false;
    submitted = false;
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(commands, &begin) != VK_SUCCESS) return false;
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.image = image;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &barrier);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {width, height, 1};
    vkCmdCopyBufferToImage(commands, buffer, image, barrier.newLayout, 1, &region);
    barrier.oldLayout = barrier.newLayout;
    barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &barrier);
    if (vkEndCommandBuffer(commands) != VK_SUCCESS) return false;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    submitted = vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS;
    return submitted;
  }

  void finish() {
    if (submitted) vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX);
    submitted = false;
  }
  ~VulkanUpload() {
    finish();
    if (fence) vkDestroyFence(device, fence, nullptr);
    if (pool) vkDestroyCommandPool(device, pool, nullptr);
    if (mapped) vkUnmapMemory(device, memory);
    if (buffer) vkDestroyBuffer(device, buffer, nullptr);
    if (memory) vkFreeMemory(device, memory, nullptr);
  }
};
}  // namespace

struct AndroidOverlay::Panel {
  XrSession session{};
  XrSpace view{};
  XrSwapchain chain{};
  XrGraphicsBindingVulkanKHR vk{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
  EGLContext context = EGL_NO_CONTEXT;
  std::vector<XrSwapchainImageOpenGLESKHR> gl_images;
  std::vector<XrSwapchainImageVulkanKHR> vk_images;
  VulkanUpload upload;
  PFN_xrDestroySpace destroy_space{};
  PFN_xrCreateSwapchain create_chain{};
  PFN_xrDestroySwapchain destroy_chain{};
  PFN_xrEnumerateSwapchainFormats formats{};
  PFN_xrEnumerateSwapchainImages images{};
  PFN_xrAcquireSwapchainImage acquire{};
  PFN_xrWaitSwapchainImage wait{};
  PFN_xrReleaseSwapchainImage release{};
  std::uint32_t limit{}, image{};
  bool acquired = false, painted = false, red_first = true;
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
  XrFrameEndInfo composed{XR_TYPE_FRAME_END_INFO};
  std::vector<const XrCompositionLayerBaseHeader*> layers;

  Clock::time_point start{}, previous{};
  unsigned frames = 0;
  std::array<float, 512> intervals{};
  double cpu = -1, worst = 0;
  long cores = 1;
  std::uint32_t eye_width{}, eye_height{};
  std::vector<float> display_series, game_series;

  bool init(XrInstance instance, PFN_xrGetInstanceProcAddr next, XrSession handle, const XrSessionCreateInfo& info) {
    session = handle;
    for (auto* item = static_cast<const XrBaseInStructure*>(info.next); item; item = item->next) {
      if (item->type == XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR) {
        vk = *reinterpret_cast<const XrGraphicsBindingVulkanKHR*>(item);
        vk.next = nullptr;
      } else if (item->type == XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR) {
        context = reinterpret_cast<const XrGraphicsBindingOpenGLESAndroidKHR*>(item)->context;
      }
    }
    if (!vk.device && !context) return false;
    const auto resolve = [&](const char* name, auto& function) {
      PFN_xrVoidFunction proc{};
      if (XR_FAILED(next(instance, name, &proc)) || !proc) return false;
      function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(proc);
      return true;
    };
    PFN_xrGetSystemProperties get_system{};
    PFN_xrCreateReferenceSpace create_space{};
    if (!resolve("xrGetSystemProperties", get_system) || !resolve("xrCreateReferenceSpace", create_space) ||
        !resolve("xrDestroySpace", destroy_space) || !resolve("xrCreateSwapchain", create_chain) ||
        !resolve("xrDestroySwapchain", destroy_chain) || !resolve("xrEnumerateSwapchainFormats", formats) ||
        !resolve("xrEnumerateSwapchainImages", images) || !resolve("xrAcquireSwapchainImage", acquire) ||
        !resolve("xrWaitSwapchainImage", wait) || !resolve("xrReleaseSwapchainImage", release)) return false;
    XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
    if (XR_FAILED(get_system(instance, info.systemId, &properties))) return false;
    limit = properties.graphicsProperties.maxLayerCount;
    if (limit < 2 || properties.graphicsProperties.maxSwapchainImageWidth < width ||
        properties.graphicsProperties.maxSwapchainImageHeight < height) return false;
    XrReferenceSpaceCreateInfo ref{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    ref.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    ref.poseInReferenceSpace.orientation.w = 1.0f;
    if (XR_FAILED(create_space(session, &ref, &view))) return false;
    cores = std::max(1L, sysconf(_SC_NPROCESSORS_ONLN));
    display_series.reserve(100);
    game_series.reserve(100);
    return true;
  }

  bool open() {
    std::uint32_t count{};
    if (XR_FAILED(formats(session, 0, &count, nullptr)) || !count) return false;
    std::vector<std::int64_t> supported(count);
    if (XR_FAILED(formats(session, count, &count, supported.data()))) return false;
    XrSwapchainCreateInfo desc{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    desc.width = width;
    desc.height = height;
    desc.mipCount = desc.faceCount = desc.arraySize = desc.sampleCount = 1;
    desc.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    const auto select = [&](std::initializer_list<std::int64_t> choices) {
      for (auto choice : choices)
        if (std::ranges::find(supported, choice) != supported.end()) return choice;
      return std::int64_t{0};
    };
    if (vk.device) {
      desc.usageFlags |= XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
      desc.format = select({VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB,
                            VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM});
      red_first = desc.format == VK_FORMAT_R8G8B8A8_SRGB || desc.format == VK_FORMAT_R8G8B8A8_UNORM;
      if (!desc.format || !upload.open(vk)) return false;
    } else {
      desc.format = select({GL_SRGB8_ALPHA8, GL_RGBA8});
    }
    if (!desc.format || XR_FAILED(create_chain(session, &desc, &chain)) ||
        XR_FAILED(images(chain, 0, &count, nullptr)) || !count) return false;
    XrSwapchainImageBaseHeader* header = nullptr;
    if (vk.device) {
      vk_images.resize(count, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
      header = reinterpret_cast<XrSwapchainImageBaseHeader*>(vk_images.data());
    } else {
      gl_images.resize(count, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
      header = reinterpret_cast<XrSwapchainImageBaseHeader*>(gl_images.data());
    }
    if (XR_FAILED(images(chain, count, &count, header))) return false;
    quad.space = view;
    quad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad.subImage.swapchain = chain;
    quad.subImage.imageRect.extent = {int(width), int(height)};
    quad.pose = {{0, 0, 0, 1}, {0, 0.22f, -1}};
    quad.size = {0.5f, 0.5f * height / width};
    return true;
  }

  bool update(Clock::time_point now, double elapsed, float hz) {
    // If the rendering thread has relinquished its GLES context, leave the
    // last picture in place. Never change the game's EGL current context.
    if (!vk.device && eglGetCurrentContext() != context) return true;
    if (!chain && !open()) return false;
    if (!upload.ready()) return true;
    if (!acquired) {
      const XrSwapchainImageAcquireInfo take{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
      if (XR_FAILED(acquire(chain, &take, &image))) return false;
      acquired = true;
    }
    const XrSwapchainImageWaitInfo pending{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, 0};
    auto result = wait(chain, &pending);
    if (result == XR_TIMEOUT_EXPIRED) return true;
    if (XR_FAILED(result)) return false;
    stats::Snapshot sample;
    sample.headset_hz = hz;
    sample.game_fps = frames / elapsed;
    sample.worst_ms = worst;
    sample.ram_gib = resident_gib();
    // The last 512 intervals bound the work if the runtime withholds
    // images. At 120 Hz an ordinary half-second sample has 60 intervals.
    const auto count = std::min<std::size_t>(frames, intervals.size());
    auto p95 = intervals.begin() + count - 1 - count / 20;
    std::nth_element(intervals.begin(), p95, intervals.begin() + count);
    sample.p95_ms = *p95;
    sample.eye_width = eye_width;
    sample.eye_height = eye_height;
    double current = process_seconds();
    if (cpu >= 0 && current >= cpu) sample.cpu_percent = std::min(100., 100 * (current - cpu) / (elapsed * cores));
    cpu = current;
    const auto remember = [](auto& history, float value) {
      if (history.size() == 100) history.erase(history.begin());
      history.push_back(value);
    };
    remember(display_series, hz);
    remember(game_series, float(sample.game_fps));
    auto pixels = stats::paint(sample, display_series, game_series);
    bool copied = false;
    if (vk.device && image < vk_images.size()) {
      if (red_first) rgba(pixels);
      copied = upload.copy(vk_images[image].image, pixels.data());
    } else if (!vk.device && image < gl_images.size()) {
      upload_gl(gl_images[image].image, pixels);
      copied = true;
    }
    const XrSwapchainImageReleaseInfo done{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    acquired = false;
    if (XR_FAILED(release(chain, &done)) || !copied) return false;
    if (!painted) records::write(vk.device ? "Performance overlay active on Vulkan" : "Performance overlay active on GLES");
    painted = true;
    start = now;
    frames = 0;
    worst = 0;
    return true;
  }

  const XrFrameEndInfo* append(const XrFrameEndInfo* info, float hz) {
    if (!info || !info->layers || !info->layerCount || !stats::fits(info->layerCount, limit)) return info;
    const auto now = Clock::now();
    if (start == Clock::time_point{}) {
      previous = start = now;
      cpu = process_seconds();
      return info;
    }
    const auto interval = std::chrono::duration<double, std::milli>(now - previous).count();
    intervals[frames++ % intervals.size()] = float(interval);
    worst = std::max(worst, interval);
    previous = now;
    const double elapsed = std::chrono::duration<double>(now - start).count();
    if (elapsed >= 0.5) {
      for (unsigned i = 0; i < info->layerCount; ++i) {
        if (!info->layers[i] || info->layers[i]->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) continue;
        const auto* projection = reinterpret_cast<const XrCompositionLayerProjection*>(info->layers[i]);
        if (!projection->viewCount || !projection->views) continue;
        const auto& size = projection->views[0].subImage.imageRect.extent;
        if (size.width > 0 && size.height > 0) {
          eye_width = size.width;
          eye_height = size.height;
        }
        break;
      }
      if (!update(now, elapsed, hz)) return nullptr;
    }
    if (!painted) return info;
    layers.assign(info->layers, info->layers + info->layerCount);
    layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad));
    composed = *info;
    composed.layerCount = std::uint32_t(layers.size());
    composed.layers = layers.data();
    return &composed;
  }

  ~Panel() {
    upload.finish();
    if (chain) destroy_chain(chain);
    if (view) destroy_space(view);
  }
};

AndroidOverlay::AndroidOverlay(XrInstance instance, PFN_xrGetInstanceProcAddr next, XrSession session,
                               const XrSessionCreateInfo& info) noexcept {
  try {
    auto created = std::make_unique<Panel>();
    if (created->init(instance, next, session, info)) panel_ = std::move(created);
  } catch (...) {
    // An optional overlay must never prevent a game from starting.
  }
  if (!panel_) records::write("Performance overlay unavailable for this graphics binding or layer limit");
}
AndroidOverlay::~AndroidOverlay() = default;

const XrFrameEndInfo* AndroidOverlay::append(const XrFrameEndInfo* info, float hz) noexcept {
  if (!panel_) return info;
  try {
    if (const auto* result = panel_->append(info, hz)) return result;
  } catch (...) {
  }
  records::write("Performance overlay disabled after an upload failure");
  panel_.reset();
  return info;
}
}  // namespace venture::quest_layer
