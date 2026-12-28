#include "gfx/gpu_device.h"
#include "platform/profile.h"
#include "vulkan_test_support.h"
#include "xr/color_images.h"
#include "xr/guest_images.h"
#include "xr/sphere_images.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
using namespace venture;
using namespace venture::test;
using namespace venture::xr;

XrSwapchainCreateInfo description(unsigned size, unsigned layers) {
  XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
  info.format = VK_FORMAT_R8G8B8A8_UNORM;
  info.width = info.height = size;
  info.arraySize = layers;
  info.faceCount = info.mipCount = info.sampleCount = 1;
  return info;
}

// Give two image sets distinct loaders for the same Vulkan instance. The
// limited one advertises no linear filtering and no sRGB blit destination.
template <bool limited> struct ImageProbe {
  inline static PFN_vkGetInstanceProcAddr original;
  inline static PFN_vkGetPhysicalDeviceFormatProperties properties;
  inline static PFN_vkCmdBlitImage blit;
  inline static PFN_vkQueueSubmit submit;
  inline static PFN_vkCreateRenderPass create_pass;
  inline static unsigned ordered_passes;
  inline static unsigned lookups, queries, submissions;
  inline static VkFilter last_filter;

  static void VKAPI_CALL on_properties(VkPhysicalDevice physical, VkFormat format,
                                        VkFormatProperties *value) {
    ++queries;
    properties(physical, format, value);
    if (limited) {
      value->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
      if (format == VK_FORMAT_R8G8B8A8_SRGB)
        value->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_BLIT_DST_BIT;
    }
  }
  static void VKAPI_CALL on_blit(VkCommandBuffer command, VkImage src, VkImageLayout before,
                                  VkImage dst, VkImageLayout after, std::uint32_t count,
                                  const VkImageBlit *regions, VkFilter filter) {
    last_filter = filter;
    blit(command, src, before, dst, after, count, regions, filter);
  }
  static VkResult VKAPI_CALL on_submit(VkQueue queue, std::uint32_t count,
                                       const VkSubmitInfo *infos, VkFence fence) {
    ++submissions;
    return submit(queue, count, infos, fence);
  }
  static VkResult VKAPI_CALL on_create_pass(VkDevice device, const VkRenderPassCreateInfo *info,
                                             const VkAllocationCallbacks *allocator, VkRenderPass *pass) {
    for (std::uint32_t i = 0; i < info->dependencyCount; ++i) {
      const auto &d = info->pDependencies[i];
      if (d.srcSubpass == VK_SUBPASS_EXTERNAL && d.dstSubpass == 0 &&
          (d.srcStageMask & d.dstStageMask & VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT) &&
          (d.srcAccessMask & d.dstAccessMask & VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT)) {
        ++ordered_passes;
        break;
      }
    }
    return create_pass(device, info, allocator, pass);
  }
  static PFN_vkVoidFunction VKAPI_CALL get(VkInstance instance, const char *name) {
    ++lookups;
    const auto entry = original(instance, name);
    if (!std::strcmp(name, "vkGetPhysicalDeviceFormatProperties")) {
      properties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(entry);
      return reinterpret_cast<PFN_vkVoidFunction>(on_properties);
    }
    if (!std::strcmp(name, "vkCmdBlitImage")) {
      blit = reinterpret_cast<PFN_vkCmdBlitImage>(entry);
      return reinterpret_cast<PFN_vkVoidFunction>(on_blit);
    }
    if (!std::strcmp(name, "vkCreateRenderPass")) {
      create_pass = reinterpret_cast<PFN_vkCreateRenderPass>(entry);
      return reinterpret_cast<PFN_vkVoidFunction>(on_create_pass);
    }
    if (!std::strcmp(name, "vkQueueSubmit")) {
      submit = reinterpret_cast<PFN_vkQueueSubmit>(entry);
      return reinterpret_cast<PFN_vkVoidFunction>(on_submit);
    }
    return entry;
  }
  static void reset() {
    original = gfx::gpu_device().get_instance_proc_addr;
    lookups = queries = submissions = ordered_passes = 0;
    last_filter = VK_FILTER_MAX_ENUM;
  }
};

TEST_CASE("XR guest image dispatch stays local to each binding") {
  VulkanDevice gpu;
  const XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr,
                                           gpu.instance, gpu.physical, gpu.device, gpu.family, 0};
  using Normal = ImageProbe<false>;
  using Limited = ImageProbe<true>;
  Normal::reset();
  Limited::reset();
  const auto info = description(8, 2);
  GuestImages normal(binding, Normal::get, info), limited(binding, Limited::get, info);
  REQUIRE(normal.drain() == XR_SUCCESS);
  REQUIRE(limited.drain() == XR_SUCCESS);
  constexpr auto rgba = VK_FORMAT_R8G8B8A8_UNORM;
  constexpr auto srgb = VK_FORMAT_R8G8B8A8_SRGB;
  VulkanImage target(gpu, rgba, 8, 8, 1, 2, 0, nullptr, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  VulkanImage small(gpu, rgba, 4, 4, 1, 2, 0, nullptr, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  VulkanImage encoded(gpu, srgb, 8, 8, 1, 2, 0, nullptr, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  const auto normal_calls = Normal::lookups, limited_calls = Limited::lookups;
  const auto normal_submits = Normal::submissions, limited_submits = Limited::submissions;
  for (unsigned index : {0u, 1u}) {
    REQUIRE(normal.copy(index, target.image, rgba) == XR_SUCCESS);
    REQUIRE(normal.wait(index) == XR_SUCCESS);
    REQUIRE(limited.copy(index, target.image, rgba) == XR_SUCCESS);
    REQUIRE(limited.wait(index) == XR_SUCCESS);
  }
  CHECK(Normal::queries == 0);
  CHECK(Limited::queries == 0);
  for (unsigned index : {0u, 1u}) {
    REQUIRE(normal.copy(index, small.image, rgba, {4, 4}) == XR_SUCCESS);
    REQUIRE(normal.wait(index) == XR_SUCCESS);
    CHECK(Normal::last_filter == VK_FILTER_LINEAR);
    REQUIRE(limited.copy(index, small.image, rgba, {4, 4}) == XR_SUCCESS);
    REQUIRE(limited.wait(index) == XR_SUCCESS);
    CHECK(Limited::last_filter == VK_FILTER_NEAREST);
    REQUIRE(normal.copy(index, encoded.image, srgb) == XR_SUCCESS);
    REQUIRE(normal.wait(index) == XR_SUCCESS);
    CHECK(Normal::last_filter == VK_FILTER_NEAREST);
    CHECK(limited.copy(index, encoded.image, srgb) == XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED);
  }
  CHECK(Normal::submissions == normal_submits + 6);
  CHECK(Limited::submissions == limited_submits + 4);
  CHECK(Normal::queries == 2);
  CHECK(Limited::queries == 2);
  CHECK(Normal::lookups == normal_calls);
  CHECK(Limited::lookups == limited_calls);

  const XrSwapchainImageVulkanKHR output{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR, nullptr, target.image};
  ColorImages color(binding, Normal::get, info, {&output, 1});
  auto draw = [&] {
    return normal.submit(0, [&](VkCommandBuffer command, VkImage image, VkImageLayout layout) {
      return color.record_from(command, image, layout, 0, {1,0,0, 0,1,0, 0,0,1});
    });
  };
  REQUIRE(draw() == XR_SUCCESS);
  REQUIRE(normal.wait(0) == XR_SUCCESS);
  const auto prepared = Normal::lookups;
  REQUIRE(draw() == XR_SUCCESS);
  REQUIRE(normal.wait(0) == XR_SUCCESS);
  CHECK(Normal::lookups == prepared);
  CHECK(Normal::submissions == normal_submits + 8);
}

void transfer(VulkanDevice &gpu, VulkanBuffer &buffer, VkImage image, unsigned width,
              unsigned layers, bool upload) {
  REQUIRE(vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  gpu.begin();
  const auto layout = upload ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  auto barrier = [&](VkImageLayout before, VkImageLayout after) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = before;
    b.newLayout = after;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.srcAccessMask = b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
    vk_call("vkCmdPipelineBarrier", gpu.command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0u, 0u, nullptr, 0u, nullptr, 1u, &b);
  };
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, layers};
  region.imageExtent = {width, width, 1};
  barrier(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, layout);
  if (upload)
    vk_call("vkCmdCopyBufferToImage", gpu.command, buffer.buffer, image, layout, 1u, &region);
  else
    vk_call("vkCmdCopyImageToBuffer", gpu.command, image, layout, buffer.buffer, 1u, &region);
  barrier(layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  gpu.submit();
}

enum class Path { copy, flip, slice, srgb, staged, direct, in_place, overlap };

TEST_CASE("XR guest image handoff replay" * doctest::skip()) {
  VulkanDevice gpu;
  const auto get = gfx::gpu_device().get_instance_proc_addr;
  const XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr,
                                           gpu.instance, gpu.physical, gpu.device, gpu.family, 0};
  const auto thread = platform::profile_current_thread();
  auto run = [&](const char *label, Path path, unsigned layers, unsigned size, unsigned target, unsigned frames) {
    CAPTURE(label);
    const auto info = description(size, layers);
    const bool staged = path == Path::staged;
    const auto output_layers = path == Path::slice ? 1u : layers;
    const auto format = path == Path::srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    // Staging provides one distinct image per eye, initially in its idle layout.
    std::unique_ptr<GuestImages> eyes;
    if (staged) eyes = std::make_unique<GuestImages>(binding, get, description(size, 1));
    GuestImages source(binding, get, info, staged);
    REQUIRE(source.drain() == XR_SUCCESS);
    if (staged) {
      REQUIRE(eyes->drain() == XR_SUCCESS);
      auto &slot = source.staged()[0];
      slot.idle_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      for (unsigned i = 0; i < layers; ++i) slot.layers.push_back(eyes->images()[i].image);
      slot.layouts.assign(layers, slot.idle_layout);
      slot.staged = true;
    }
    VulkanImage host(gpu, format, target, target, 1, output_layers, 0, nullptr, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    const XrSwapchainImageVulkanKHR output{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR, nullptr, host.image};
    std::unique_ptr<ColorImages> color;
    constexpr ColorMatrix identity{1,0,0, 0,1,0, 0,0,1};
    if (path == Path::direct || path == Path::in_place)
      color = std::make_unique<ColorImages>(binding, get, info, std::span{&output, 1});
    auto handoff = [&] {
      XrResult result;
      if (path == Path::direct) {
        result = source.submit(0, [&](VkCommandBuffer command, VkImage image, VkImageLayout layout) {
          return color->record_from(command, image, layout, 0, identity);
        });
      } else {
        result = source.copy(0, host.image, format, {target, target}, path == Path::flip,
                             path == Path::slice ? 1 : -1);
        if (result == XR_SUCCESS && path == Path::in_place) result = color->convert(0, identity);
      }
      return result == XR_SUCCESS && path != Path::overlap ? source.wait(0) : result;
    };
    VulkanBuffer buffer(gpu, size * size * layers * 4);
    auto *pixels = static_cast<unsigned char *>(buffer.mapped);
    for (unsigned sample = 0; sample < 8; ++sample) {
      // Change the pixels between groups. Exclude both upload and readback
      // from the measurements of recording, submission and slot reuse.
      for (unsigned eye = 0; eye < layers; ++eye) {
        for (unsigned i = 0; i < size * size; ++i) {
          auto *p = pixels + ((staged ? 0 : eye * size * size) + i) * 4;
          p[0] = sample % 2 ? 128 : 64;
          p[1] = i < size * size / 2 ? 0 : 255;
          p[2] = eye ? 255 : 0;
          p[3] = 255;
        }
        if (staged) transfer(gpu, buffer, eyes->images()[eye].image, size, 1, true);
      }
      if (!staged) transfer(gpu, buffer, source.images()[0].image, size, layers, true);
      REQUIRE(handoff() == XR_SUCCESS);
      XrResult result = XR_SUCCESS;
      std::uint64_t begin{}, end{};
      const bool timed = platform::profile_cpu_time(thread, begin);
      const auto start = std::chrono::steady_clock::now();
      for (unsigned i = 0; i < frames && result == XR_SUCCESS; ++i) result = handoff();
      const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
      const auto cpu = timed && platform::profile_cpu_time(thread, end) && end >= begin ?
          double(end - begin) / frames : -1.0;
      REQUIRE(result == XR_SUCCESS);
      REQUIRE(source.drain() == XR_SUCCESS);
      transfer(gpu, buffer, host.image, target, output_layers, false);
      for (unsigned eye = 0; eye < output_layers; ++eye) {
        for (unsigned row : {0u, target - 1}) {
          const auto *p = pixels + (eye * target + row) * target * 4;
          const int red = path == Path::srgb ? (sample % 2 ? 188 : 137) : (sample % 2 ? 128 : 64);
          const bool reversed = staged || path == Path::flip;
          CHECK(std::abs(int(p[0]) - red) <= 2);
          CHECK(p[1] == ((row != 0) != reversed ? 255 : 0));
          CHECK(p[2] == ((eye || path == Path::slice) ? 255 : 0));
          CHECK(p[3] == 255);
        }
      }
      std::printf("XRGUEST %s %u %u %u %u %u %.3f %.3f\n", label, sample,
                  layers, size, target, frames, elapsed.count() / frames, cpu);
    }
  };
  run("copy", Path::copy, 1, 48, 48, 48);
  run("stereo", Path::copy, 2, 48, 48, 48);
  run("slice", Path::slice, 2, 48, 48, 48);
  run("flip", Path::flip, 2, 48, 48, 32);
  run("srgb", Path::srgb, 1, 48, 48, 32);
  run("scale", Path::copy, 2, 144, 72, 24);
  run("staged", Path::staged, 2, 48, 48, 32);
  run("direct", Path::direct, 2, 48, 48, 32);
  run("in_place", Path::in_place, 2, 48, 48, 32);
  run("overlap", Path::overlap, 2, 48, 48, 48);
  run("large", Path::copy, 2, 512, 512, 16);
}

// Use a fresh device for each replay. Two backing slots have different
// colors and both have eye-specific pixels. Every draw samples one slot.
void layer_replay(PFN_vkGetInstanceProcAddr resolver, unsigned *lookups = nullptr,
                  unsigned *submissions = nullptr) {
  VulkanDevice gpu;
  const XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr,
                                           gpu.instance, gpu.physical, gpu.device, gpu.family, 0};
  const auto get = gfx::gpu_device().get_instance_proc_addr;
  const bool timing = !lookups;
  if (!resolver) resolver = get;
  const auto thread = platform::profile_current_thread();
  constexpr auto format = VK_FORMAT_R8G8B8A8_UNORM;
  constexpr unsigned size = 48;
  const auto info = description(size, 2);
  GuestImages sources(binding, get, info);
  REQUIRE(sources.drain() == XR_SUCCESS);
  VulkanBuffer buffer(gpu, size * size * 8);
  auto *pixels = static_cast<unsigned char *>(buffer.mapped);
  for (unsigned slot = 0; slot < 2; ++slot) {
    for (unsigned i = 0; i < size * size * 2; ++i) {
      pixels[i * 4] = slot ? 96 : 32;
      pixels[i * 4 + 1] = 64;
      pixels[i * 4 + 2] = i < size * size ? 0 : 255;
      pixels[i * 4 + 3] = 255;
    }
    transfer(gpu, buffer, sources.images()[slot].image, size, 2, true);
  }
  VulkanImage target(gpu, format, size, size, 1, 2, 0, nullptr, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  XrSwapchainImageVulkanKHR output{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR, nullptr, target.image};
  LayerFrame frame(binding, resolver);
  SphereImages images(binding, resolver, info, {&output, 1}, frame);
  const auto add = [&](unsigned key, unsigned slot) {
    REQUIRE(images.external(key, sources.images()[slot].image, format, 2) == XR_SUCCESS);
  };
  add(1, 0);
  add(2, 1);
  std::vector<SphereImages::Draw> draws;
  const auto compose = [&] {
    const auto command = frame.begin();
    if (!command) return XR_ERROR_RUNTIME_FAILURE;
    const auto result = images.record(command, 0, draws);
    if (result != XR_SUCCESS) {
      frame.abandon();
      return result;
    }
    return frame.submit();
  };
  auto check_pixels = [&](unsigned count, bool swapped = false) {
    frame.idle();
    transfer(gpu, buffer, target.image, size, 2, false);
    for (unsigned eye = 0; eye < 2; ++eye)
      for (unsigned i = 0; i < count; ++i) {
        const auto *p = pixels + (eye * size * size + i * (size / count)) * 4;
        CHECK(p[0] == ((i % 2 != 0) != swapped ? 96 : 32));
        CHECK(p[1] == 64);
        CHECK(p[2] == (eye ? 255 : 0));
        CHECK(p[3] == 255);
      }
  };
  for (unsigned count : {1u, 4u, 8u, 16u}) {
    CAPTURE(count);
    draws.clear();
    for (unsigned eye = 0; eye < 2; ++eye) {
      LayerPlacement layer{};
      layer.shape = LayerShape::far_sphere;
      layer.frame.orientation.w = 1;
      for (int i = 0; i < 4; ++i) layer.local[i][i] = 1;
      layer.map[0][2] = layer.map[1][2] = .5f;
      layer.clip[2] = layer.clip[3] = 1;
      layer.source_factor = 1;
      layer.source_layer = eye;
      XrView view{XR_TYPE_VIEW};
      view.pose.orientation.w = 1;
      view.fov = {-.75f, .75f, .75f, -.75f};
      const auto constants = layer_constants(layer, view, {size, size});
      // Equal pixel count for each case. Each layer covers one strip.
      for (unsigned i = 0; i < count; ++i) {
        VkRect2D area{{int(i * (size / count)), 0}, {size / count, size}};
        draws.push_back({1 + i % 2, eye, constants, area});
      }
    }
    REQUIRE(compose() == XR_SUCCESS);
    frame.idle();
    if (!timing) {
      const auto warmed = *lookups, submitted = *submissions;
      REQUIRE(frame.begin());
      frame.abandon();
      REQUIRE(frame.submit() == XR_SUCCESS);
      for (unsigned i = 0; i < 7; ++i) REQUIRE(compose() == XR_SUCCESS);
      check_pixels(count);
      CHECK(*submissions == submitted + 7);
      CHECK(*lookups == warmed);
      if (count == 4) {
        // Change both source handles with a submission still pending.
        REQUIRE(compose() == XR_SUCCESS);
        add(1, 1);
        add(2, 0);
        REQUIRE(compose() == XR_SUCCESS);
        check_pixels(count, true);
        const std::array drop{sources.images()[0].image, sources.images()[1].image};
        images.forget(drop);
        add(1, 0);
        add(2, 1);
      }
      continue;
    }
    constexpr unsigned frames = 32;
    for (unsigned sample = 0; sample < 8; ++sample) {
      std::uint64_t begin{}, end{};
      const bool timed = platform::profile_cpu_time(thread, begin);
      const auto start = std::chrono::steady_clock::now();
      XrResult result = XR_SUCCESS;
      for (unsigned i = 0; i < frames && result == XR_SUCCESS; ++i) result = compose();
      frame.idle();
      const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
      const auto cpu = timed && platform::profile_cpu_time(thread, end) && end >= begin ?
          double(end - begin) / frames : -1.0;
      REQUIRE(result == XR_SUCCESS);
      check_pixels(count);
      std::printf("XRLAYER layers%u %u %u %u %u %u %.3f %.3f\n", count, sample, count,
                  size, size, frames, elapsed.count() / frames, cpu);
    }
  }
  // Destruction retires this last frame before freeing descriptor views.
  REQUIRE(compose() == XR_SUCCESS);
}

TEST_CASE("XR composition image binding lifetime") {
  using First = ImageProbe<false>;
  using Second = ImageProbe<true>;
  First::reset();
  layer_replay(First::get, &First::lookups, &First::submissions);
  const auto first = First::submissions;
  Second::reset();
  layer_replay(Second::get, &Second::lookups, &Second::submissions);
  CHECK(First::submissions == first);
  CHECK(Second::submissions == first);
  CHECK(First::ordered_passes == 1);
  CHECK(Second::ordered_passes == 1);
}

TEST_CASE("XR composition image replay" * doctest::skip()) {
  layer_replay(nullptr);
}
} // namespace
