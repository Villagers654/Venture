#include <astcenc.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string_view>

#include "gfx/gpu_device.h"
#include "gfx/pipeline_trace.h"
#include "gfx/texture_decode.h"
#include "core/alloc_failure.h"
#include "hle/vulkan/texture.h"
#include "hle/vulkan/texture_companions.h"
#include "hle/vulkan/texture_memory.h"
#include "hle/vulkan/full_rate_image.h"
#include "hle/vulkan/internal.h"
#include "hle/vulkan/chain.h"
#include "vulkan_test_support.h"

using namespace venture;

TEST_CASE("Identity density maps used through KHR shading rate render full rate") {
  // Captured bad state: a stereo MSAA pass supplies the XR R8G8 density image
  // as a 16x16 KHR shading-rate attachment. Inspect translation without ever
  // creating this invalid native render pass or submitting it to a GPU.
  for (const auto format : {VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8_UINT}) {
    CAPTURE(format);
    VkAttachmentDescription2 attachments[4]{};
    for (auto& a : attachments) {
      a.sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
      a.format = VK_FORMAT_R8G8B8A8_SRGB;
      a.samples = VK_SAMPLE_COUNT_4_BIT;
      a.initialLayout = a.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[2].format = VK_FORMAT_D24_UNORM_S8_UINT;
    attachments[2].initialLayout = attachments[2].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    attachments[3].format = format;
    attachments[3].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[3].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[3].initialLayout = attachments[3].finalLayout = VK_IMAGE_LAYOUT_FRAGMENT_SHADING_RATE_ATTACHMENT_OPTIMAL_KHR;
    VkAttachmentReference2 color{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, nullptr, 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference2 resolve{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, nullptr, 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference2 depth{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, nullptr, 2, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkAttachmentReference2 rate{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, nullptr, 3, VK_IMAGE_LAYOUT_FRAGMENT_SHADING_RATE_ATTACHMENT_OPTIMAL_KHR};
    VkSubpassDescriptionDepthStencilResolve tail{VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE};
    VkFragmentShadingRateAttachmentInfoKHR shading{VK_STRUCTURE_TYPE_FRAGMENT_SHADING_RATE_ATTACHMENT_INFO_KHR, &tail, &rate, {16, 16}};
    VkSubpassDescription2 subpasses[2]{};
    for (auto& s : subpasses) {
      s.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2;
      s.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
      s.viewMask = 3;
      s.colorAttachmentCount = 1;
      s.pColorAttachments = &color;
      s.pDepthStencilAttachment = &depth;
    }
    subpasses[0].pNext = &shading;
    subpasses[1].pResolveAttachments = &resolve;
    subpasses[1].inputAttachmentCount = 1;
    subpasses[1].pInputAttachments = &depth;
    VkRenderPassCreateInfo2 pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2};
    pass.attachmentCount = 4; pass.pAttachments = attachments;
    pass.subpassCount = 2; pass.pSubpasses = subpasses;
    CHECK_FALSE(vulkan::borrowable_chain(&pass));
    vulkan::Chain chain;
    const auto* host = static_cast<const VkRenderPassCreateInfo2*>(chain.translate(&pass));
    REQUIRE(host);
    REQUIRE(chain.result() == VK_SUCCESS);
    CHECK(host->attachmentCount == 4);
    CHECK(host->pSubpasses[1].pResolveAttachments->attachment == 1);
    CHECK(host->pSubpasses[1].pInputAttachments->attachment == 2);
    CHECK(host->pSubpasses[0].viewMask == 3);
    const auto* node = static_cast<const VkBaseInStructure*>(host->pSubpasses[0].pNext);
    REQUIRE(node);
    if (format == VK_FORMAT_R8G8_UNORM) {
      CHECK(node->sType == VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE);
      CHECK(host->pAttachments[3].initialLayout == VK_IMAGE_LAYOUT_GENERAL);
      CHECK(host->pAttachments[3].finalLayout == VK_IMAGE_LAYOUT_GENERAL);
    } else {
      CHECK(node->sType == VK_STRUCTURE_TYPE_FRAGMENT_SHADING_RATE_ATTACHMENT_INFO_KHR);
      CHECK(host->pAttachments[3].finalLayout == VK_IMAGE_LAYOUT_FRAGMENT_SHADING_RATE_ATTACHMENT_OPTIMAL_KHR);
      const auto* kept = reinterpret_cast<const VkFragmentShadingRateAttachmentInfoKHR*>(node);
      CHECK(kept->pFragmentShadingRateAttachment->attachment == 3);
      REQUIRE(node->pNext);
      CHECK(node->pNext->sType == VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE);
    }
    CHECK(attachments[3].finalLayout == VK_IMAGE_LAYOUT_FRAGMENT_SHADING_RATE_ATTACHMENT_OPTIMAL_KHR);
    CHECK(subpasses[0].pNext == &shading);
    CHECK(shading.pNext == &tail);
    CHECK(shading.pFragmentShadingRateAttachment == &rate);
  }
}

TEST_CASE("Guest D24 depth reaches hosts without D24 attachments as 32-bit float depth") {
  // HITMAN 3 creates D24_UNORM_S8_UINT depth; RADV attaches no D24 format.
  test::VulkanDevice device;
  auto attaches = [&](VkFormat format) {
    // The host's answer: a guest query is itself translated.
    VkFormatProperties properties{};
    reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(vulkan::raw_physical_proc(
        device.physical, "vkGetPhysicalDeviceFormatProperties"))(device.physical, format, &properties);
    return (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;
  };
  auto expected = [&](VkFormat guest, VkFormat wide) { return attaches(guest) || !attaches(wide) ? guest : wide; };
  const auto d24s8 = expected(VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT);
  const auto x8d24 = expected(VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D32_SFLOAT);
  CHECK(vulkan::host_depth_format(device.physical, VK_FORMAT_D24_UNORM_S8_UINT) == d24s8);
  CHECK(vulkan::host_depth_format(device.physical, VK_FORMAT_X8_D24_UNORM_PACK32) == x8d24);
  CHECK(vulkan::host_depth_format(device.physical, VK_FORMAT_D16_UNORM) == VK_FORMAT_D16_UNORM);
  CHECK(vulkan::host_depth_format(VK_NULL_HANDLE, VK_FORMAT_D24_UNORM_S8_UINT) == VK_FORMAT_D24_UNORM_S8_UINT);

  const VkFormat views[] = {VK_FORMAT_D24_UNORM_S8_UINT};
  VkImageFormatListCreateInfo list{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, nullptr, 1, views};
  VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &list};
  image.imageType = VK_IMAGE_TYPE_2D;
  image.format = VK_FORMAT_D24_UNORM_S8_UINT;
  image.extent = {64, 64, 1};
  image.mipLevels = image.arrayLayers = 1;
  image.samples = VK_SAMPLE_COUNT_1_BIT;
  image.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  CHECK_FALSE(vulkan::borrowable_chain(&image));
  vulkan::Chain chain;
  chain.set_device(device.device);
  const auto* host = static_cast<const VkImageCreateInfo*>(chain.translate(&image));
  REQUIRE(host);
  CHECK(chain.result() == VK_SUCCESS);
  CHECK(host->format == d24s8);
  const auto* host_list = static_cast<const VkImageFormatListCreateInfo*>(host->pNext);
  REQUIRE(host_list);
  CHECK(host_list->pViewFormats[0] == d24s8);
  CHECK(image.format == VK_FORMAT_D24_UNORM_S8_UINT);
  CHECK(views[0] == VK_FORMAT_D24_UNORM_S8_UINT);

  VkAttachmentDescription attachment{};
  attachment.format = VK_FORMAT_X8_D24_UNORM_PACK32;
  attachment.samples = VK_SAMPLE_COUNT_1_BIT;
  attachment.initialLayout = attachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  pass.attachmentCount = 1;
  pass.pAttachments = &attachment;
  vulkan::Chain passes;
  passes.set_device(device.device);
  const auto* host_pass = static_cast<const VkRenderPassCreateInfo*>(passes.translate(&pass));
  REQUIRE(host_pass);
  CHECK(host_pass->pAttachments[0].format == x8d24);

  VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
  rendering.depthAttachmentFormat = rendering.stencilAttachmentFormat = VK_FORMAT_D24_UNORM_S8_UINT;
  vulkan::Chain pipelines;
  pipelines.set_physical(device.physical);
  const auto* host_rendering = static_cast<const VkPipelineRenderingCreateInfo*>(pipelines.translate(&rendering));
  REQUIRE(host_rendering);
  CHECK(host_rendering->depthAttachmentFormat == d24s8);
  CHECK(host_rendering->stencilAttachmentFormat == d24s8);

  // Format queries answer for the substituted format under the guest's name.
  VkFormat queried = VK_FORMAT_D24_UNORM_S8_UINT;
  pipelines.translate_format(queried);
  CHECK(queried == d24s8);
  // Other formats keep borrowing the guest's structures untouched.
  image.pNext = nullptr;
  image.format = VK_FORMAT_D32_SFLOAT_S8_UINT;
  CHECK(vulkan::borrowable_chain(&image));
}

TEST_SUITE_BEGIN("gpu");

namespace {
struct EmulatedTextures {
  explicit EmulatedTextures(int compression) {
    vulkan::force_texture_emulation(true);
    vulkan::force_texture_compression(compression);
  }
  ~EmulatedTextures() {
    vulkan::force_texture_compression(-1);
    vulkan::force_texture_emulation(false);
  }
};
}  // namespace

static bool native_astc(VkPhysicalDevice physical) {
  VkFormatProperties properties{};
  reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
      vulkan::raw_physical_proc(physical, "vkGetPhysicalDeviceFormatProperties"))(
      physical, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, &properties);
  return (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
}

// The standalone decoder accepts caller-owned buffers and uses descriptors.
// Also run the same block data through the private upload shader and check
// the native image, since a guest read of a compressed image reads its shadow.
static void check_astc_upload(test::VulkanDevice& gpu, vulkan::TextureFormat format, std::uint32_t width,
                              std::uint32_t height, const test::VulkanBuffer& source,
                              const test::VulkanBuffer& decoded) {
  if (!vulkan::texture_buffer_address(gpu.device) ||
      format.decoded != vulkan::texture_format(format.compressed).decoded) return;
  EmulatedTextures force(0);
  test::VulkanImage image(gpu, format.compressed, width, height);
  test::VulkanBuffer output(gpu, decoded.size);
  const auto read = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(
      vulkan::raw_device_proc(gpu.device, "vkCmdCopyImageToBuffer"));
  REQUIRE(read);
  VkBufferImageCopy copy{};
  copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  copy.imageExtent = {width, height, 1};
  gpu.begin();
  image.transition();
  test::vk_call("vkCmdCopyBufferToImage", gpu.command, source.buffer, image.image, VK_IMAGE_LAYOUT_GENERAL, 1u, &copy);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
  read(gpu.command, image.image, VK_IMAGE_LAYOUT_GENERAL, output.buffer, 1, &copy);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  CHECK(std::memcmp(output.mapped, decoded.mapped, decoded.size) == 0);
}

TEST_CASE("Vulkan GPU ASTC decode is bit-exact to astcenc for all LDR footprints and sRGB") {
  test::VulkanDevice gpu;
  constexpr std::uint32_t width = 31, height = 23;
  std::vector<std::uint8_t> rgba(width * height * 4);
  std::mt19937 random(812);
  for (std::uint32_t y = 0; y < height; ++y)
    for (std::uint32_t x = 0; x < width; ++x) {
      auto i = (y * width + x) * 4;
      rgba[i] = (x * 7 + y * 3) & 255;
      rgba[i + 1] = (y * 11) & 255;
      rgba[i + 2] = random() & 255;
      rgba[i + 3] = (x * 3 + y * 13) & 255;
    }
  astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};
  for (int value = VK_FORMAT_ASTC_4x4_UNORM_BLOCK; value <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK; ++value) for (bool float16 : {false, true}) {
    auto format = vulkan::texture_format(static_cast<VkFormat>(value));
    bool srgb = format.decoded == VK_FORMAT_R8G8B8A8_SRGB;
    if (float16 && srgb) continue;
    if (float16) { format.decoded = VK_FORMAT_R16G16B16A16_SFLOAT; format.texel_bytes = 8; }
    CAPTURE(float16);
    CAPTURE(value);
    CAPTURE(format.width);
    CAPTURE(format.height);
    astcenc_config config{};
    REQUIRE(astcenc_config_init(srgb ? ASTCENC_PRF_LDR_SRGB : ASTCENC_PRF_LDR, format.width, format.height, 1,
                                ASTCENC_PRE_MEDIUM, 0, &config) == ASTCENC_SUCCESS);
    astcenc_context* raw{};
    REQUIRE(astcenc_context_alloc(&config, 1, &raw) == ASTCENC_SUCCESS);
    std::unique_ptr<astcenc_context, decltype(&astcenc_context_free)> context(raw, astcenc_context_free);
    void* input = rgba.data();
    astcenc_image in{width, height, 1, ASTCENC_TYPE_U8, &input};
    std::size_t compressed_size =
        ((width + format.width - 1) / format.width) * ((height + format.height - 1) / format.height) * 16;
    test::VulkanBuffer source(gpu, compressed_size), dest(gpu, width * height * format.texel_bytes);
    REQUIRE(astcenc_compress_image(raw, &in, &swizzle, static_cast<std::uint8_t*>(source.mapped),
                                   compressed_size, 0) == ASTCENC_SUCCESS);
    std::vector<std::uint8_t> expected(dest.size);
    void* output = expected.data();
    astcenc_image out{width, height, 1, float16 ? ASTCENC_TYPE_F16 : ASTCENC_TYPE_U8, &output};
    REQUIRE(astcenc_decompress_image(raw, static_cast<const std::uint8_t*>(source.mapped), compressed_size,
                                     &out, &swizzle, 0) == ASTCENC_SUCCESS);
    gpu.begin();
    auto resources =
        vulkan::record_decode(gpu.device, gpu.command, source.buffer, source.size, dest.buffer, dest.size,
                              {format, width, height, (width + format.width - 1) / format.width, 0});
    gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                VK_ACCESS_HOST_READ_BIT);
    gpu.submit();
    auto* actual = static_cast<std::uint8_t*>(dest.mapped);
    std::size_t mismatches = 0, first = 0;
    for (std::size_t i = 0; i < expected.size(); ++i)
      if (expected[i] != actual[i]) {
        if (!mismatches) first = i;
        ++mismatches;
      }
    CAPTURE(first);
    CAPTURE(expected[first]);
    CAPTURE(actual[first]);
    CHECK(mismatches == 0);
    REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
    check_astc_upload(gpu, format, width, height, source, dest);
  }
}

// Decodes `blocks` with astcenc (profile) and the GPU decoder (format, FP16 or
// UNORM8 per the format's TextureFormat), returning mismatched bytes. Any two
// FP16 NaNs match: astcenc round-trips void-extent payloads through FP32. Its
// NaN error color is magenta for LDR profiles, as the specification requires.
static std::size_t astc_mismatches(test::VulkanDevice& gpu, vulkan::TextureFormat format, astcenc_profile profile,
                                   const std::vector<std::uint8_t>& blocks, std::uint32_t width,
                                   std::uint32_t height) {
  astcenc_config config{};
  REQUIRE(astcenc_config_init(profile, format.width, format.height, 1, ASTCENC_PRE_FASTEST,
                              ASTCENC_FLG_DECOMPRESS_ONLY, &config) == ASTCENC_SUCCESS);
  astcenc_context* raw{};
  REQUIRE(astcenc_context_alloc(&config, 1, &raw) == ASTCENC_SUCCESS);
  std::unique_ptr<astcenc_context, decltype(&astcenc_context_free)> context(raw, astcenc_context_free);
  const bool half = format.texel_bytes == 8;
  test::VulkanBuffer source(gpu, blocks.size()), dest(gpu, width * height * format.texel_bytes);
  std::memcpy(source.mapped, blocks.data(), blocks.size());
  std::vector<std::uint8_t> expected(dest.size);
  void* output = expected.data();
  astcenc_image out{width, height, 1, half ? ASTCENC_TYPE_F16 : ASTCENC_TYPE_U8, &output};
  astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};
  REQUIRE(astcenc_decompress_image(raw, blocks.data(), blocks.size(), &out, &swizzle, 0) == ASTCENC_SUCCESS);
  gpu.begin();
  auto resources = vulkan::record_decode(gpu.device, gpu.command, source.buffer, source.size, dest.buffer, dest.size,
                                         {format, width, height, (width + format.width - 1) / format.width, 0});
  gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  check_astc_upload(gpu, format, width, height, source, dest);
  const auto* actual = static_cast<const std::uint8_t*>(dest.mapped);
  auto nan = [](const std::uint8_t* p) {
    const auto v = std::uint16_t(p[0] | (p[1] << 8));
    return (v & 0x7c00) == 0x7c00 && (v & 0x3ff);
  };
  std::size_t mismatches = 0, first = 0;
  for (std::size_t i = 0; i < expected.size(); i += half ? 2 : 1) {
    const auto magenta = (i / 2) % 4 == 1 ? 0x0000 : 0x3c00;
    if (half ? std::memcmp(&expected[i], &actual[i], 2) == 0 || (nan(&expected[i]) && nan(&actual[i])) ||
                   (profile != ASTCENC_PRF_HDR && nan(&expected[i]) && (actual[i] | (actual[i + 1] << 8)) == magenta)
             : expected[i] == actual[i])
      continue;
    if (!mismatches) first = i;
    ++mismatches;
  }
  if (mismatches) {
    const auto texel = first / (format.texel_bytes);
    const auto x = texel % width, y = texel / width;
    const auto block = (y / format.height) * ((width + format.width - 1) / format.width) + x / format.width;
    std::string bytes;
    for (int b = 0; b < 16; ++b) {
      char hex[3];
      std::snprintf(hex, sizeof(hex), "%02x", blocks[block * 16 + b]);
      bytes += hex;
    }
    INFO("first mismatch at texel " << x << "," << y << " channel byte " << first % format.texel_bytes
         << " block " << bytes << " expected " << int(expected[first]) << " actual " << int(actual[first]));
    CHECK(mismatches == 0);
  }
  return mismatches;
}

TEST_CASE("Vulkan GPU ASTC HDR decode is bit-exact to astcenc for all footprints") {
  test::VulkanDevice gpu;
  constexpr std::uint32_t width = 31, height = 23;
  // HDR gradients from 2^-12 to 2^14, an LDR band, LDR and HDR alpha, and a
  // flat HDR corner for FP16 void extents.
  std::vector<float> rgba(width * height * 4);
  std::mt19937 random(1031);
  for (std::uint32_t y = 0; y < height; ++y)
    for (std::uint32_t x = 0; x < width; ++x) {
      auto* p = &rgba[(y * width + x) * 4];
      if (x < 12 && y < 12) {
        p[0] = 3.5f, p[1] = 0.25f, p[2] = 900.0f, p[3] = 1.0f;
        continue;
      }
      const bool ldr = y >= 16;
      p[0] = ldr ? x / 31.0f : std::exp2(x * 0.8f - 12.0f);
      p[1] = ldr ? (y * 11 % 23) / 23.0f : std::exp2(y * 1.1f - 10.0f);
      p[2] = ldr ? (random() & 255) / 255.0f : std::exp2((random() % 2600) / 100.0f - 12.0f);
      p[3] = x % 3 == 0 ? 1.0f : x % 3 == 1 ? (y * 13 % 23) / 23.0f : std::exp2((x + y) * 0.3f - 4.0f);
    }
  astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};
  for (int value = VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK; value <= VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK; ++value)
    for (auto profile : {ASTCENC_PRF_HDR, ASTCENC_PRF_HDR_RGB_LDR_A}) {
      const auto format = vulkan::texture_format(static_cast<VkFormat>(value));
      REQUIRE(format.decoded == VK_FORMAT_R16G16B16A16_SFLOAT);
      CAPTURE(value);
      CAPTURE(int(profile));
      astcenc_config config{};
      REQUIRE(astcenc_config_init(profile, format.width, format.height, 1, ASTCENC_PRE_FAST, 0, &config) ==
              ASTCENC_SUCCESS);
      astcenc_context* raw{};
      REQUIRE(astcenc_context_alloc(&config, 1, &raw) == ASTCENC_SUCCESS);
      std::unique_ptr<astcenc_context, decltype(&astcenc_context_free)> context(raw, astcenc_context_free);
      void* input = rgba.data();
      astcenc_image in{width, height, 1, ASTCENC_TYPE_F32, &input};
      std::vector<std::uint8_t> blocks(((width + format.width - 1) / format.width) *
                                       ((height + format.height - 1) / format.height) * 16);
      REQUIRE(astcenc_compress_image(raw, &in, &swizzle, blocks.data(), blocks.size(), 0) == ASTCENC_SUCCESS);
      // SFLOAT formats always decode with the full HDR profile.
      astc_mismatches(gpu, format, ASTCENC_PRF_HDR, blocks, width, height);
    }
}

TEST_CASE("ASTC 6x6 LDR decodes a tightly sized 256x128 upload including both clipped edges") {
  test::VulkanDevice gpu;
  constexpr unsigned width = 256, height = 128;
  std::vector<std::uint8_t> pixels(width * height * 4);
  std::mt19937 random(2718);
  for (unsigned i = 0; i < width * height; ++i) {
    pixels[4 * i] = std::uint8_t(i % width);
    pixels[4 * i + 1] = std::uint8_t(i / width);
    pixels[4 * i + 2] = std::uint8_t(random());
    pixels[4 * i + 3] = i % width < 128 ? 255 : std::uint8_t(random());
  }
  // 43 by 22 blocks with no padding after the last block.
  std::vector<std::uint8_t> blocks(43 * 22 * 16);
  astcenc_config config{};
  REQUIRE(astcenc_config_init(ASTCENC_PRF_LDR, 6, 6, 1, ASTCENC_PRE_FASTEST, 0, &config) == ASTCENC_SUCCESS);
  astcenc_context* raw{};
  REQUIRE(astcenc_context_alloc(&config, 1, &raw) == ASTCENC_SUCCESS);
  std::unique_ptr<astcenc_context, decltype(&astcenc_context_free)> context(raw, astcenc_context_free);
  void* input = pixels.data();
  astcenc_image in{width, height, 1, ASTCENC_TYPE_U8, &input};
  astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};
  REQUIRE(astcenc_compress_image(raw, &in, &swizzle, blocks.data(), blocks.size(), 0) == ASTCENC_SUCCESS);
  astc_mismatches(gpu, vulkan::texture_format(VK_FORMAT_ASTC_6x6_UNORM_BLOCK), ASTCENC_PRF_LDR, blocks, width, height);
  astc_mismatches(gpu, vulkan::texture_format(VK_FORMAT_ASTC_6x6_SRGB_BLOCK), ASTCENC_PRF_LDR_SRGB, blocks, width, height);
}

TEST_CASE("ASTC 6x6 HDR decodes the partial blocks at the edges of a 128x128 face") {
  // Batman: Arkham Shadow, first mip. The last block in each direction
  // contains only two visible texels. Mix valid HDR colors and encoded data.
  test::VulkanDevice gpu;
  constexpr std::uint32_t width = 128, height = 128;
  const auto format = vulkan::texture_format(VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK);
  std::vector<std::uint8_t> blocks(22 * 22 * 16);
  std::mt19937 random(350961);
  for (auto& byte : blocks) byte = static_cast<std::uint8_t>(random());
  for (unsigned i = 0; i < 22 * 22; ++i) {
    if (i % 22 != 21 && i / 22 != 21 && i % 3 != 0) continue;
    // FP16 void extent, with a distinct red channel for each block.
    const std::uint8_t constant[16] = {0xfc, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                       std::uint8_t(i), std::uint8_t(0x40 + (i >> 8)), 0, 0x38, 0, 0x48, 0, 0x3c};
    std::memcpy(blocks.data() + i * 16, constant, sizeof(constant));
  }
  astc_mismatches(gpu, format, ASTCENC_PRF_HDR, blocks, width, height);
}

TEST_CASE("ASTC 6x6 HDR cube uploads preserve FP16 on every face and mip") {
  EmulatedTextures force(1);
  test::VulkanDevice gpu;
  constexpr unsigned size = 128, levels = 8, faces = 6;
  test::VulkanImage cube(gpu, VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK, size, size, levels, faces,
                         VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT);
  const auto plane = vulkan::emulated_texture_planes(cube.image).at(0);
  astcenc_config config{};
  REQUIRE(astcenc_config_init(ASTCENC_PRF_HDR, 6, 6, 1, ASTCENC_PRE_FASTEST,
                              ASTCENC_FLG_DECOMPRESS_ONLY, &config) == ASTCENC_SUCCESS);
  astcenc_context* raw{};
  REQUIRE(astcenc_context_alloc(&config, 1, &raw) == ASTCENC_SUCCESS);
  std::unique_ptr<astcenc_context, decltype(&astcenc_context_free)> context(raw, astcenc_context_free);
  astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};
  std::array<VkBufferImageCopy, faces * levels> uploads{}, reads{};
  std::vector<std::uint8_t> blocks;
  std::vector<std::uint16_t> expected;
  std::mt19937 random(350961);
  unsigned mode = 0;
  for (unsigned i = 0; i < uploads.size(); ++i) {
    const unsigned mip = i % levels, face = i / levels, side = size >> mip, row = (side + 5) / 6;
    auto& copy = uploads[i];
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, face, 1};
    copy.imageExtent = {side, side, 1};
    copy.bufferOffset = blocks.size();
    reads[i] = copy;
    reads[i].bufferOffset = expected.size() * sizeof(std::uint16_t);
    for (unsigned b = 0; b < row * row; ++b) {
      // Cycle through every 11-bit block mode, including illegal encodings.
      // Give clipped edges and the small mips a distinct valid FP16 color.
      std::uint8_t block[16] = {0xfc, 0xff, 255, 255, 255, 255, 255, 255,
                                std::uint8_t(i), 0x40, std::uint8_t(b), 0x38, 0, 0x48, 0, 0x3c};
      if (b % row != row - 1 && b / row != row - 1) {
        for (auto& byte : block) byte = std::uint8_t(random());
        block[0] = std::uint8_t(mode);
        block[1] = (block[1] & 0xf8) | ((mode >> 8) & 7);
        ++mode;
      }
      blocks.insert(blocks.end(), std::begin(block), std::end(block));
    }
    expected.resize(expected.size() + side * side * 4);
    void* data = expected.data() + reads[i].bufferOffset / sizeof(std::uint16_t);
    astcenc_image out{side, side, 1, ASTCENC_TYPE_F16, &data};
    REQUIRE(astcenc_decompress_image(raw, blocks.data() + copy.bufferOffset, row * row * 16,
                                     &out, &swizzle, 0) == ASTCENC_SUCCESS);
  }
  REQUIRE(mode >= 2048);
  REQUIRE(blocks.size() == 63072);
  test::VulkanBuffer source(gpu, blocks.size()), result(gpu, expected.size() * sizeof(std::uint16_t));
  std::memcpy(source.mapped, blocks.data(), blocks.size());
  gpu.begin();
  cube.transition();
  test::vk_call("vkCmdCopyBufferToImage", gpu.command, source.buffer, cube.image, VK_IMAGE_LAYOUT_GENERAL,
                unsigned(uploads.size()), uploads.data());
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_READ_BIT);
  // Read the actual backing image. Guest readback would just return the source blocks.
  reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(vulkan::raw_device_proc(gpu.device, "vkCmdCopyImageToBuffer"))(
      gpu.command, plane, VK_IMAGE_LAYOUT_GENERAL, result.buffer, unsigned(reads.size()), reads.data());
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  const auto* actual = static_cast<const std::uint16_t*>(result.mapped);
  auto equal = [](std::uint16_t a, std::uint16_t b) {
    return a == b || ((a & 0x7fff) > 0x7c00 && (b & 0x7fff) > 0x7c00);
  };
  const auto first = std::mismatch(expected.begin(), expected.end(), actual, equal).first;
  CAPTURE(first - expected.begin());
  CHECK(first == expected.end());
}

TEST_CASE("ASTC interleaved trits and quints decode across word boundaries") {
  test::VulkanDevice gpu;
  // Single-partition 6x6 blocks with eight endpoint values. The space left
  // by these weight grids selects 6..1 binary bits per trit, then 5..1 per
  // quint. The weights themselves include pure trits and pure quints.
  constexpr unsigned modes[] = {0x07d, 0x05e, 0x0e3, 0x271, 0x24d, 0x692, 0x063, 0x43d, 0x261, 0x603, 0x118};
  constexpr unsigned width = 256 * 6, height = std::size(modes) * 6;
  std::vector<std::uint8_t> blocks(std::size(modes) * 256 * 16);
  for (const bool hdr : {false, true}) {
    std::mt19937 random(267);
    for (unsigned row = 0; row < std::size(modes); ++row) {
      const bool trit = row < 6;
      const unsigned bits = (trit ? 6 : 11) - row;
      const auto groups = trit ? std::array{2u, 2u, 1u, 2u, 1u} : std::array{3u, 2u, 2u, 0u, 0u};
      const unsigned header = modes[row] | ((hdr ? 15u : 12u) << 13);
      for (unsigned code = 0; code < 256; ++code) {
        auto* block = &blocks[(row * 256 + code) * 16];
        for (unsigned i = 0; i < 16; ++i) block[i] = std::uint8_t(random());
        block[0] = std::uint8_t(header);
        block[1] = std::uint8_t(header >> 8);
        block[2] = (block[2] & 0xfe) | (header >> 16);
        // Visit every code for the first group, including the 38-bit
        // trit group starting at bit 17. Leave the binary fields random.
        unsigned pos = 17, shift = 0;
        for (unsigned n : groups) {
          pos += bits;
          for (unsigned j = 0; j < n; ++j, ++pos, ++shift) {
            const auto mask = 1u << (pos % 8);
            block[pos / 8] = std::uint8_t((block[pos / 8] & ~mask) | ((code >> shift) & 1u) * mask);
          }
        }
      }
    }
    auto format = vulkan::texture_format(hdr ? VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK : VK_FORMAT_ASTC_6x6_UNORM_BLOCK);
    astc_mismatches(gpu, format, hdr ? ASTCENC_PRF_HDR : ASTCENC_PRF_LDR, blocks, width, height);
  }
}

TEST_CASE("Vulkan GPU ASTC decode matches astcenc on random blocks in every profile") {
  // Random bits reach every block mode, endpoint mode, and illegal encoding.
  test::VulkanDevice gpu;
  constexpr std::uint32_t width = 120, height = 120;
  std::mt19937 random(31);
  for (auto [first, last] : {std::pair{VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK, VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK},
                             std::pair{VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_ASTC_12x12_SRGB_BLOCK}})
    for (int value = first; value <= last; ++value) {
      auto format = vulkan::texture_format(static_cast<VkFormat>(value));
      const bool hdr = value >= VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK;
      const bool srgb = format.decoded == VK_FORMAT_R8G8B8A8_SRGB;
      CAPTURE(value);
      std::vector<std::uint8_t> blocks(((width + format.width - 1) / format.width) *
                                       ((height + format.height - 1) / format.height) * 16);
      for (std::size_t i = 0; i < blocks.size(); i += 16) {
        for (int b = 0; b < 16; ++b) blocks[i + b] = std::uint8_t(random());
        // A quarter are void extents, whose bits random data rarely forms.
        if (random() % 4 == 0) {
          blocks[i] = 0xfc;
          blocks[i + 1] = (blocks[i + 1] & 0x02) | 0xfd;
          if (random() % 2) std::memset(&blocks[i + 2], 0xff, 6);
        }
      }
      astc_mismatches(gpu, format, hdr ? ASTCENC_PRF_HDR : srgb ? ASTCENC_PRF_LDR_SRGB : ASTCENC_PRF_LDR, blocks,
                      width, height);
      if (!hdr && !srgb) {
        format.decoded = VK_FORMAT_R16G16B16A16_SFLOAT;
        format.texel_bytes = 8;
        astc_mismatches(gpu, format, ASTCENC_PRF_LDR, blocks, width, height);
      }
    }
}

TEST_CASE("Direct ASTC image decode respects activation and partial blocks in arrays and volumes") {
  test::VulkanDevice gpu;
  constexpr unsigned width = 21, height = 9, bytes = width * height * 4;
  const auto format = vulkan::texture_format(VK_FORMAT_ASTC_10x8_UNORM_BLOCK);
  test::VulkanBuffer source(gpu, 6 * 16), off(gpu, 4), on(gpu, 4), output(gpu, bytes * 2);
  *static_cast<std::uint32_t*>(off.mapped) = 0;
  *static_cast<std::uint32_t*>(on.mapped) = 1;
  // Distinct constant-color blocks. A full block needs more than 64 lanes' first iteration.
  for (unsigned i = 0; i < 6; ++i) {
    auto* block = static_cast<std::uint8_t*>(source.mapped) + i * 16;
    std::memset(block, 0xff, 16);
    block[0] = 0xfc;
    block[1] = 0xfd;
    block[8] = block[9] = std::uint8_t(10 + i);
  }
  std::vector<std::uint8_t> expected(bytes * 2, 0);
  std::fill(expected.begin() + bytes, expected.end(), 255);
  for (unsigned y = 0; y < height; ++y)
    for (unsigned x = 0; x < width; ++x)
      expected[bytes + 4 * (y * width + x)] = std::uint8_t(10 + y / 8 * 3 + x / 10);
  // The first slice starts disabled. Later update just its bottom-right
  // edge from the second column, including the one-pixel corner block.
  std::memcpy(expected.data() + 4 * (8 * width + 10), expected.data() + bytes + 4 * (8 * width + 10), 11 * 4);

  for (bool volume : {false, true}) {
    CAPTURE(volume);
    test::VulkanImage image(gpu, format.decoded, width, height, 1, volume ? 1 : 2, 0, nullptr,
                            volume ? 2 : 1, VK_IMAGE_USAGE_STORAGE_BIT);
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    info.image = image.image;
    info.viewType = volume ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    info.format = format.decoded;
    info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, image.layers};
    VkImageView view{};
    REQUIRE(test::vk_call("vkCreateImageView", gpu.device, &info, nullptr, &view) == VK_SUCCESS);
    gpu.begin();
    image.transition();
    VkClearColorValue zero{};
    test::vk_call("vkCmdClearColorImage", gpu.command, image.image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1u,
                  &info.subresourceRange);
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    auto decode = [&](VkBuffer activation, unsigned slice) {
      return vulkan::record_decode_image(gpu.device, gpu.command, source.buffer, source.size, view,
                                         activation, {format, width, height, 3, 0}, volume, slice);
    };
    auto disabled = decode(off.buffer, 0);
    auto enabled = decode(on.buffer, 1);
    gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    auto edge = vulkan::record_decode_image(gpu.device, gpu.command, source.buffer, source.size, view, on.buffer,
                                             {format, 11, 1, 3, 4 * 4, {10, 8}}, volume, 0);
    gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, image.layers};
    copy.imageExtent = {width, height, volume ? 2u : 1u};
    test::vk_call("vkCmdCopyImageToBuffer", gpu.command, image.image, VK_IMAGE_LAYOUT_GENERAL, output.buffer,
                  1u, &copy);
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                VK_ACCESS_HOST_READ_BIT);
    gpu.submit();
    test::vk_call("vkDestroyImageView", gpu.device, view, nullptr);
    CHECK(std::memcmp(output.mapped, expected.data(), expected.size()) == 0);
    REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  }
}

TEST_CASE("ETC2 RGBA8 decodes partial edge blocks with a padded source and nonzero offset") {
  test::VulkanDevice gpu;
  constexpr unsigned width = 127, height = 129, pitch = 35, offset = 4;
  const auto format = vulkan::texture_format(VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK);
  test::VulkanBuffer source(gpu, offset * 4 + pitch * 33 * 16), output(gpu, width * height * 4);
  std::memset(source.mapped, 0, source.size);
  // EAC alpha multiplier zero gives the first byte of the block verbatim.
  auto* bytes = static_cast<std::uint8_t*>(source.mapped) + offset * 4;
  for (unsigned i = 0; i < pitch * 33; ++i) bytes[16 * i] = std::uint8_t(i);
  gpu.begin();
  auto resources = vulkan::record_decode(gpu.device, gpu.command, source.buffer, source.size, output.buffer,
                                         output.size, {format, width, height, pitch, offset});
  gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  std::vector<std::uint8_t> expected(width * height * 4, 2);
  for (unsigned y = 0; y < height; ++y)
    for (unsigned x = 0; x < width; ++x)
      expected[4 * (y * width + x) + 3] = std::uint8_t(y / 4 * pitch + x / 4);
  REQUIRE(std::memcmp(output.mapped, expected.data(), expected.size()) == 0);
}

TEST_CASE("ETC2 uses column-major selectors for both subblock orientations") {
  test::VulkanDevice gpu;
  // The two adjacent blocks have the same colors and selectors. The first
  // splits left/right and the second splits top/bottom. Each half sees all
  // four selectors, including transparent black in RGB8A1 non-opaque mode.
  for (bool punch : {false, true}) {
    const auto format =
        vulkan::texture_format(punch ? VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK : VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK);
    test::VulkanBuffer source(gpu, 16), output(gpu, 8 * 4 * 4);
    constexpr std::uint8_t individual[]{0x2b, 0x4d, 0x6f};
    constexpr std::uint8_t differential[]{0x21, 0x42, 0x63};
    for (unsigned flip = 0; flip < 2; ++flip) {
      auto* block = static_cast<std::uint8_t*>(source.mapped) + 8 * flip;
      std::memcpy(block, punch ? differential : individual, 3);
      block[3] = std::uint8_t(4 + flip);  // modifier tables 0 and 1
      block[4] = block[5] = 0x3c;
      block[6] = block[7] = 0xaa;
    }
    gpu.begin();
    auto resources = vulkan::record_decode(gpu.device, gpu.command, source.buffer, source.size,
                                            output.buffer, output.size, {format, 8, 4, 2, 0});
    gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                VK_ACCESS_HOST_READ_BIT);
    gpu.submit();
    constexpr int bases[2][2][3] = {{{34, 68, 102}, {187, 221, 255}}, {{33, 66, 99}, {41, 82, 123}}};
    constexpr int deltas[2][4] = {{2, 8, -2, -8}, {5, 17, -5, -17}};
    for (unsigned y = 0; y < 4; ++y)
      for (unsigned x = 0; x < 8; ++x) {
        CAPTURE(punch);
        CAPTURE(x);
        CAPTURE(y);
        const auto* pixel = static_cast<const std::uint8_t*>(output.mapped) + 4 * (8 * y + x);
        const unsigned selector = (2 * x + y) % 4;
        const bool second = x < 4 ? x >= 2 : y >= 2;
        const bool transparent = punch && selector == 2;
        const int delta = punch && selector == 0 ? 0 : deltas[second][selector];
        for (unsigned c = 0; c < 3; ++c)
          CHECK(pixel[c] == (transparent ? 0 : std::clamp(bases[punch][second][c] + delta, 0, 255)));
        CHECK(pixel[3] == (transparent ? 0 : 255));
      }
  }
}

TEST_CASE("Vulkan ETC2 EAC GPU decoder covers alpha signed and sRGB formats") {
  test::VulkanDevice gpu;
  for (int value = VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK; value <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK; ++value) {
    CAPTURE(value);
    auto format = vulkan::texture_format(static_cast<VkFormat>(value));
    test::VulkanBuffer source(gpu, format.block_bytes), output(gpu, 16 * format.texel_bytes);
    std::memset(source.mapped, 0, source.size);
    gpu.begin();
    auto resources = vulkan::record_decode(gpu.device, gpu.command, source.buffer, source.size, output.buffer,
                                           output.size, {format, 4, 4, 1, 0});
    gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                VK_ACCESS_HOST_READ_BIT);
    gpu.submit();
    if (value >= VK_FORMAT_EAC_R11_UNORM_BLOCK) {
      bool signed_format = (value & 1) == 0;
      float expected = signed_format ? -3.f / 1023.f : 1.f / 2047.f;
      auto* actual = static_cast<float*>(output.mapped);
      for (std::size_t i = 0; i < output.size / sizeof(float); ++i)
        CHECK(actual[i] == doctest::Approx(expected).epsilon(0.000001));
    } else {
      auto* actual = static_cast<std::uint8_t*>(output.mapped);
      auto rgb =
          value == VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK || value == VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK ? 0 : 2;
      auto alpha = value >= VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK ? 0 : 255;
      for (int i = 0; i < 16; ++i) {
        CHECK(actual[i * 4] == rgb);
        CHECK(actual[i * 4 + 1] == rgb);
        CHECK(actual[i * 4 + 2] == rgb);
        CHECK(actual[i * 4 + 3] == alpha);
      }
    }
    REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  }
}

namespace {
// BC7 mode 6 reference decode (the only mode the encoder writes).
std::array<std::uint8_t, 64> decode_bc7_mode6(const std::uint8_t* block) {
  unsigned position = 0;
  auto bits = [&](unsigned count) {
    unsigned value = 0;
    for (unsigned i = 0; i < count; ++i, ++position) value |= ((block[position / 8] >> (position % 8)) & 1u) << i;
    return value;
  };
  REQUIRE(bits(7) == 64);
  unsigned endpoints[2][4];
  for (auto& channel : {0, 1, 2, 3})
    for (auto& end : endpoints) end[channel] = bits(7) << 1;
  for (auto& end : endpoints) {
    const auto p = bits(1);
    for (auto& c : end) c |= p;
  }
  constexpr unsigned weights[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
  std::array<std::uint8_t, 64> out{};
  for (unsigned i = 0; i < 16; ++i) {
    const auto w = weights[bits(i ? 4 : 3)];
    for (unsigned c = 0; c < 4; ++c)
      out[i * 4 + c] = std::uint8_t(((64 - w) * endpoints[0][c] + w * endpoints[1][c] + 32) >> 6);
  }
  return out;
}
}  // namespace

TEST_CASE("Vulkan mutable compressed storage uses the permitted views in the correct order") {
  const VkFormat linear[]{VK_FORMAT_ASTC_6x6_UNORM_BLOCK};
  for (bool compressed : {false, true}) {
    CAPTURE(compressed);
    const auto astc = vulkan::texture_storage(VK_FORMAT_ASTC_6x6_SRGB_BLOCK, true, linear, compressed);
    REQUIRE(astc.planes().size() == 1);
    CHECK(astc.planes()[0].decode == linear[0]);
    CHECK(astc.planes()[0].format == (compressed ? VK_FORMAT_BC7_UNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM));
    CHECK_FALSE(vulkan::texture_view(astc, VK_FORMAT_ASTC_6x6_SRGB_BLOCK).has_value());
    const auto etc2 = vulkan::texture_storage(VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK, true, {}, compressed);
    REQUIRE(etc2.planes().size() == 1);
    CHECK(etc2.planes()[0].format == (compressed ? VK_FORMAT_BC7_UNORM_BLOCK : VK_FORMAT_R8G8B8A8_UNORM));
    CHECK(etc2.planes()[0].decode == VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK);
    const auto primary = vulkan::texture_view(etc2, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK);
    REQUIRE(primary.has_value());
    CHECK(primary->plane == 0);
    CHECK(primary->format == etc2.planes()[0].format);
    CHECK_FALSE(vulkan::texture_view(etc2, VK_FORMAT_UNDEFINED).has_value());
    const auto view = vulkan::texture_view(etc2, VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK);
    REQUIRE(view.has_value());
    CHECK(view->format == (compressed ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_R8G8B8A8_SRGB));
    CHECK(view->plane == primary->plane);
    const VkFormat srgb[]{VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK};
    const auto restricted = vulkan::texture_storage(VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, true, srgb, compressed);
    REQUIRE(restricted.planes().size() == 1);
    CHECK(restricted.planes()[0].format == view->format);
    CHECK_FALSE(vulkan::texture_view(restricted, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK).has_value());
    CHECK_FALSE(vulkan::texture_view(restricted, VK_FORMAT_UNDEFINED).has_value());
    CHECK(vulkan::texture_storage(VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK, true, linear, compressed).planes().empty());
  }
}

TEST_CASE("Vulkan texture storage for memory pressure maps 8-bit planes to BC7") {
  const auto astc = vulkan::texture_storage(VK_FORMAT_ASTC_6x6_SRGB_BLOCK, true, {}, true);
  REQUIRE(astc.planes().size() == 2);
  CHECK(astc.planes()[0].format == VK_FORMAT_BC7_SRGB_BLOCK);
  CHECK(astc.planes()[1].format == VK_FORMAT_BC7_UNORM_BLOCK);
  CHECK(vulkan::texture_view(astc, VK_FORMAT_ASTC_6x6_UNORM_BLOCK, VK_FORMAT_R8G8B8A8_UNORM)->plane == 1);
  const auto etc2 = vulkan::texture_storage(VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, true, {}, true);
  REQUIRE(etc2.planes().size() == 1);
  CHECK(etc2.planes()[0].format == VK_FORMAT_BC7_UNORM_BLOCK);
  CHECK(vulkan::texture_view(etc2, VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK)->format == VK_FORMAT_BC7_SRGB_BLOCK);
  const auto eac = vulkan::texture_storage(VK_FORMAT_EAC_R11G11_UNORM_BLOCK, false, {}, true);
  CHECK(eac.planes()[0].format == VK_FORMAT_R32G32_SFLOAT);
  CHECK(vulkan::plane_bytes(astc.planes()[0], 61, 37) == 16 * 10 * 16);
  CHECK(vulkan::plane_bytes(eac.planes()[0], 61, 37) == 61 * 37 * 8);
}

TEST_CASE("Vulkan emulated textures under memory pressure are stored as BC7 close to the RGBA8 decode") {
  EmulatedTextures force(1);
  test::VulkanDevice gpu;
  VkPhysicalDeviceFeatures features{};
  test::vk_call("vkGetPhysicalDeviceFeatures", gpu.physical, &features);
  if (!features.textureCompressionBC) {
    MESSAGE("host has no BC textures");
    return;
  }
  constexpr std::uint32_t width = 61, height = 37;
  std::vector<std::uint8_t> rgba(width * height * 4);
  std::mt19937 random(4417);
  for (std::uint32_t y = 0; y < height; ++y)
    for (std::uint32_t x = 0; x < width; ++x) {
      auto i = (y * width + x) * 4;
      rgba[i] = (x * 4 + y) & 255;
      rgba[i + 1] = (y * 6 + (random() & 15)) & 255;
      rgba[i + 2] = 128 + int((random() & 31)) - 16;
      rgba[i + 3] = x < width / 2 ? 255 : (x * 3 + y * 5) & 255;
    }
  astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};
  auto blit = reinterpret_cast<PFN_vkCmdBlitImage>(vulkan::raw_device_proc(gpu.device, "vkCmdBlitImage"));
  auto read = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(
      vulkan::raw_device_proc(gpu.device, "vkCmdCopyImageToBuffer"));
  for (auto format : {VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_ASTC_6x6_UNORM_BLOCK,
                      VK_FORMAT_ASTC_6x6_SRGB_BLOCK, VK_FORMAT_ASTC_8x8_UNORM_BLOCK}) {
    CAPTURE(int(format));
    const auto info = vulkan::texture_format(format);
    const bool srgb = info.decoded == VK_FORMAT_R8G8B8A8_SRGB;
    astcenc_config config{};
    REQUIRE(astcenc_config_init(srgb ? ASTCENC_PRF_LDR_SRGB : ASTCENC_PRF_LDR, info.width, info.height, 1,
                                ASTCENC_PRE_FAST, 0, &config) == ASTCENC_SUCCESS);
    astcenc_context* raw{};
    REQUIRE(astcenc_context_alloc(&config, 1, &raw) == ASTCENC_SUCCESS);
    std::unique_ptr<astcenc_context, decltype(&astcenc_context_free)> context(raw, astcenc_context_free);
    void* input = rgba.data();
    astcenc_image in{width, height, 1, ASTCENC_TYPE_U8, &input};
    const auto row_blocks = (width + info.width - 1) / info.width;
    const std::size_t compressed_size = row_blocks * ((height + info.height - 1) / info.height) * 16;
    test::VulkanBuffer upload(gpu, compressed_size), reference(gpu, width * height * 4);
    REQUIRE(astcenc_compress_image(raw, &in, &swizzle, static_cast<std::uint8_t*>(upload.mapped),
                                   compressed_size, 0) == ASTCENC_SUCCESS);
    constexpr std::uint32_t blocks = 16 * 10;
    test::VulkanBuffer encoded(gpu, blocks * 16), hardware(gpu, width * height * 4);
    test::VulkanImage texture(gpu, format, width, height);
    // An sRGB destination keeps the blit from converting to linear; it may round by one.
    test::VulkanImage decompressed(gpu, srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, width, height);
    const auto plane = vulkan::emulated_texture_planes(texture.image).at(0);
    VkFormatProperties bc7{};
    test::vk_call("vkGetPhysicalDeviceFormatProperties", gpu.physical, VK_FORMAT_BC7_UNORM_BLOCK, &bc7);
    const bool blit_supported = bc7.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT;
    gpu.begin();
    texture.transition();
    decompressed.transition();
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {width, height, 1};
    if (format == VK_FORMAT_ASTC_6x6_UNORM_BLOCK) {
      // Disjoint ASTC regions share a column of BC7 blocks at x=30.
      VkBufferImageCopy halves[] = {copy, copy};
      halves[0].bufferRowLength = halves[1].bufferRowLength = row_blocks * info.width;
      halves[0].imageExtent.width = 30;
      halves[1].imageOffset.x = 30;
      halves[1].imageExtent.width -= 30;
      halves[1].bufferOffset = 5 * 16;
      test::vk_call("vkCmdCopyBufferToImage", gpu.command, upload.buffer, texture.image, VK_IMAGE_LAYOUT_GENERAL,
                    2u, halves);
    } else {
      test::vk_call("vkCmdCopyBufferToImage", gpu.command, upload.buffer, texture.image, VK_IMAGE_LAYOUT_GENERAL,
                    1u, &copy);
    }
    auto resources = vulkan::record_decode(gpu.device, gpu.command, upload.buffer, upload.size, reference.buffer,
                                           reference.size, {info, width, height, row_blocks, 0});
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);
    read(gpu.command, plane, VK_IMAGE_LAYOUT_GENERAL, encoded.buffer, 1, &copy);
    if (blit_supported) {
      VkImageBlit region{};
      region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.srcOffsets[1] = region.dstOffsets[1] = {std::int32_t(width), std::int32_t(height), 1};
      blit(gpu.command, plane, VK_IMAGE_LAYOUT_GENERAL, decompressed.image, VK_IMAGE_LAYOUT_GENERAL, 1, &region,
           VK_FILTER_NEAREST);
      gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                  VK_ACCESS_TRANSFER_READ_BIT);
      read(gpu.command, decompressed.image, VK_IMAGE_LAYOUT_GENERAL, hardware.buffer, 1, &copy);
    }
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                VK_ACCESS_HOST_READ_BIT);
    gpu.submit();
    const auto* expected = static_cast<const std::uint8_t*>(reference.mapped);
    const auto* bytes = static_cast<const std::uint8_t*>(encoded.mapped);
    const auto* sampled = static_cast<const std::uint8_t*>(hardware.mapped);
    double squared = 0;
    int worst = 0;
    std::size_t hardware_mismatches = 0;
    for (std::uint32_t by = 0; by < 10; ++by)
      for (std::uint32_t bx = 0; bx < 16; ++bx) {
        const auto texels = decode_bc7_mode6(bytes + (by * 16 + bx) * 16);
        for (std::uint32_t i = 0; i < 16; ++i) {
          const auto x = bx * 4 + i % 4, y = by * 4 + i / 4;
          if (x >= width || y >= height) continue;
          for (std::uint32_t c = 0; c < 4; ++c) {
            const auto at = (y * width + x) * 4 + c;
            const int error = int(texels[i * 4 + c]) - int(expected[at]);
            squared += double(error) * error;
            worst = std::max(worst, std::abs(error));
            if (blit_supported && std::abs(int(sampled[at]) - int(texels[i * 4 + c])) > (srgb ? 1 : 0))
              ++hardware_mismatches;
          }
        }
      }
    const double psnr = 10 * std::log10(255.0 * 255.0 / (squared / (width * height * 4)));
    MESSAGE("BC7 vs RGBA8 decode: format ", int(format), " PSNR ", psnr, " dB, worst ", worst);
    // Noisy, weakly correlated channels: the hard case for single-subset BC7.
    CHECK(psnr > 35);
    CHECK(worst <= 32);
    CHECK(hardware_mismatches == 0);
    REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  }
}

TEST_CASE("Vulkan BC7 mode 6 preserves all interpolation weights in both endpoint orders") {
  test::VulkanDevice gpu;
  // Each block contains the exact ramp from 0 to 255. Rotate it so each
  // selector becomes the anchor, including the eight that require a swap.
  constexpr unsigned ramp[] = {0, 16, 36, 52, 68, 84, 104, 120, 135, 151, 171, 187, 203, 219, 239, 255};
  constexpr unsigned width = 4 * 16, height = 4;
  test::VulkanBuffer source(gpu, width * height * 4), encoded(gpu, 16 * 16);
  auto* rgba = static_cast<std::uint8_t*>(source.mapped);
  for (unsigned block = 0; block < 16; ++block)
    for (unsigned i = 0; i < 16; ++i) {
      auto* pixel = rgba + ((i / 4) * width + block * 4 + i % 4) * 4;
      std::memset(pixel, ramp[(i + block) % 16], 4);
    }
  gpu.begin();
  auto resources = vulkan::record_encode_bc7(gpu.device, gpu.command, source.buffer, source.size, encoded.buffer,
                                             encoded.size, width, height);
  gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  for (unsigned block = 0; block < 16; ++block) {
    CAPTURE(block);
    auto texels = decode_bc7_mode6(static_cast<const std::uint8_t*>(encoded.mapped) + block * 16);
    for (unsigned i = 0; i < texels.size(); ++i)
      CHECK(texels[i] == ramp[(block + i / 4) % 16]);
  }
}

TEST_CASE("Vulkan BC7 encode preserves edges between opposing colors") {
  test::VulkanDevice gpu;
  // Equal and opposite changes in two channels give the bounding-box
  // diagonal no variance. Cover all channel pairs and unbalanced splits.
  constexpr unsigned blocks = 3 * 15, width = blocks * 4;
  test::VulkanBuffer source(gpu, width * 4 * 4), encoded(gpu, blocks * 16);
  auto* rgba = static_cast<std::uint8_t*>(source.mapped);
  for (unsigned block = 0; block < blocks; ++block) {
    const auto split = block % 15 + 1;
    for (unsigned i = 0; i < 16; ++i) {
      auto* pixel = rgba + ((i / 4) * width + block * 4 + i % 4) * 4;
      const auto channel = (block / 15 + (i < split)) % 3;
      for (unsigned c = 0; c < 4; ++c) pixel[c] = c == channel || c == 3 ? 255 : 0;
    }
  }
  gpu.begin();
  auto resources = vulkan::record_encode_bc7(gpu.device, gpu.command, source.buffer, source.size, encoded.buffer,
                                             encoded.size, width, 4);
  gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  const auto* bytes = static_cast<const std::uint8_t*>(encoded.mapped);
  for (unsigned block = 0; block < blocks; ++block) {
    CAPTURE(block);
    const auto texels = decode_bc7_mode6(bytes + block * 16);
    int worst = 0;
    for (unsigned i = 0; i < 16; ++i) {
      const auto* pixel = rgba + ((i / 4) * width + block * 4 + i % 4) * 4;
      for (unsigned c = 0; c < 4; ++c)
        worst = std::max(worst, std::abs(int(texels[i * 4 + c]) - int(pixel[c])));
    }
    CHECK(worst <= 1);
  }
}

TEST_CASE("Vulkan BC7 encode keeps transparent and opaque texels exact") {
  // An icon: an opaque disc with a soft rim over a transparent background whose
  // colors are arbitrary (Batman: Arkham Shadow's combat icons showed their box).
  test::VulkanDevice gpu;
  constexpr std::uint32_t size = 64;
  std::vector<std::uint8_t> rgba(size * size * 4);
  std::mt19937 random(31);
  for (std::uint32_t y = 0; y < size; ++y)
    for (std::uint32_t x = 0; x < size; ++x) {
      auto i = (y * size + x) * 4;
      const double r = std::hypot(x - 31.5, y - 31.5);
      rgba[i] = random() & 255; rgba[i + 1] = random() & 255; rgba[i + 2] = random() & 255;
      rgba[i + 3] = r < 20 ? 255 : r > 23 ? 0 : std::uint8_t((23 - r) / 3 * 255);
      if (r < 20) rgba[i] = 230, rgba[i + 1] = (x * 7) & 255, rgba[i + 2] = 40;
    }
  test::VulkanBuffer source(gpu, rgba.size()), encoded(gpu, size * size);
  std::memcpy(source.mapped, rgba.data(), rgba.size());
  gpu.begin();
  auto resources = vulkan::record_encode_bc7(gpu.device, gpu.command, source.buffer, source.size, encoded.buffer,
                                             encoded.size, size, size);
  gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  const auto* bytes = static_cast<const std::uint8_t*>(encoded.mapped);
  int transparent = 0, opaque = 0, worst = 0;
  for (std::uint32_t by = 0; by < size / 4; ++by)
    for (std::uint32_t bx = 0; bx < size / 4; ++bx) {
      const auto texels = decode_bc7_mode6(bytes + (by * (size / 4) + bx) * 16);
      for (std::uint32_t i = 0; i < 16; ++i) {
        const auto alpha = rgba[((by * 4 + i / 4) * size + bx * 4 + i % 4) * 4 + 3], decoded = texels[i * 4 + 3];
        if (alpha == 0 && decoded != 0) ++transparent;
        if (alpha == 255 && decoded != 255) ++opaque;
        worst = std::max(worst, std::abs(int(alpha) - int(decoded)));
      }
    }
  CHECK(transparent == 0);
  CHECK(opaque == 0);
  CHECK(worst <= 24);
}

TEST_CASE("Vulkan BC7 cutouts use the closest color of every index preserving exact alpha") {
  // Near-equal endpoints allow multiple indices at alpha 0 or 255. In
  // particular, the halfway case rounds up at an endpoint difference of 8.
  test::VulkanDevice gpu;
  constexpr unsigned width = 128, height = 128;
  test::VulkanBuffer source(gpu, width * height * 4), encoded(gpu, width * height);
  auto* rgba = static_cast<std::uint8_t*>(source.mapped);
  std::mt19937 random(308);
  for (unsigned i = 0; i < width * height; ++i) {
    const auto x = i % width, y = i / width;
    const unsigned span = 1 + x / 4 % 12;
    const unsigned alpha = x % 4 == 0 ? 0 : x % 4 == 3 ? span : random() % (span + 1);
    for (unsigned c = 0; c < 3; ++c) rgba[4 * i + c] = random() & 255;
    rgba[4 * i + 3] = (y / 4) % 2 ? 255 - alpha : alpha;
  }
  gpu.begin();
  auto resources = vulkan::record_encode_bc7(gpu.device, gpu.command, source.buffer, source.size, encoded.buffer,
                                             encoded.size, width, height);
  gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();

  unsigned transparent = 0, opaque = 0;
  for (unsigned block = 0; block < width * height / 16; ++block) {
    const auto* bytes = static_cast<const std::uint8_t*>(encoded.mapped) + block * 16;
    const auto pixels = decode_bc7_mode6(bytes);
    // Keep the emitted endpoints and replace just the selectors with 0..15.
    std::uint8_t ramp[16];
    std::memcpy(ramp, bytes, 9);
    ramp[8] = (ramp[8] & 1) | 0x10;
    for (unsigned k = 2; k < 16; k += 2) ramp[8 + k / 2] = k | ((k + 1) << 4);
    const auto palette = decode_bc7_mode6(ramp);
    if (palette[3] == palette[63]) continue;
    for (unsigned i = 0; i < 16; ++i) {
      const unsigned x = block % (width / 4) * 4 + i % 4, y = block / (width / 4) * 4 + i / 4;
      const auto* src = rgba + 4 * (y * width + x);
      if (src[3] != 0 && src[3] != 255) continue;
      auto error = [&](const std::uint8_t* color) {
        int sum = 0;
        for (unsigned c = 0; c < 3; ++c) {
          const int delta = int(src[c]) - int(color[c]);
          sum += delta * delta;
        }
        return sum;
      };
      int best = 3 * 255 * 255 + 1;
      unsigned choices = 0;
      for (unsigned k = 0; k < 16; ++k)
        if (palette[4 * k + 3] == src[3]) {
          ++choices;
          best = std::min(best, error(&palette[4 * k]));
        }
      if (choices > 1) ++(src[3] ? opaque : transparent);
      CHECK(pixels[4 * i + 3] == src[3]);
      CHECK(error(&pixels[4 * i]) == best);
    }
  }
  CHECK(transparent > 0);
  CHECK(opaque > 0);
}

// Encodes each <name>_<w>x<h>.rgba in VENTURE_BC7_IMAGES and writes the decoded
// blocks beside it as <name>_<w>x<h>.bc7.rgba, for checks on real textures.
TEST_CASE("Vulkan BC7 encode of RGBA images (VENTURE_BC7_IMAGES)") {
  const char* dir = std::getenv("VENTURE_BC7_IMAGES");
  if (!dir) return;
  test::VulkanDevice gpu;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    const auto name = entry.path().filename().string();
    if (!name.ends_with(".rgba") || name.ends_with(".bc7.rgba")) continue;
    const auto size = name.substr(name.rfind('_') + 1);
    const std::uint32_t width = std::stoul(size), height = std::stoul(size.substr(size.find('x') + 1));
    std::ifstream in(entry.path(), std::ios::binary);
    std::vector<char> rgba((std::istreambuf_iterator<char>(in)), {});
    REQUIRE(rgba.size() == std::size_t(width) * height * 4);
    const std::uint32_t bw = (width + 3) / 4, bh = (height + 3) / 4;
    test::VulkanBuffer source(gpu, rgba.size()), encoded(gpu, bw * bh * 16);
    std::memcpy(source.mapped, rgba.data(), rgba.size());
    gpu.begin();
    auto resources = vulkan::record_encode_bc7(gpu.device, gpu.command, source.buffer, source.size, encoded.buffer,
                                               encoded.size, width, height);
    gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                VK_ACCESS_HOST_READ_BIT);
    gpu.submit();
    std::vector<char> decoded(rgba.size());
    for (std::uint32_t by = 0; by < bh; ++by)
      for (std::uint32_t bx = 0; bx < bw; ++bx) {
        const auto texels = decode_bc7_mode6(static_cast<const std::uint8_t*>(encoded.mapped) + (by * bw + bx) * 16);
        for (std::uint32_t i = 0; i < 16; ++i) {
          const auto x = bx * 4 + i % 4, y = by * 4 + i / 4;
          if (x < width && y < height) std::memcpy(&decoded[(y * width + x) * 4], &texels[i * 4], 4);
        }
      }
    auto out = entry.path();
    out.replace_extension(".bc7.rgba");
    std::ofstream(out, std::ios::binary).write(decoded.data(), std::streamsize(decoded.size()));
    REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  }
}

TEST_CASE("Vulkan BC7 encode GPU time against the RGBA8 decode (VENTURE_BC7_BENCH)") {
  if (!std::getenv("VENTURE_BC7_BENCH")) return;
  test::VulkanDevice gpu;
  constexpr std::uint32_t size = 2048;
  const auto info = vulkan::texture_format(VK_FORMAT_ASTC_6x6_UNORM_BLOCK);
  std::vector<std::uint8_t> rgba(size * size * 4);
  std::mt19937 random(9);
  for (std::uint32_t y = 0; y < size; ++y)
    for (std::uint32_t x = 0; x < size; ++x) {
      auto i = (y * size + x) * 4;
      rgba[i] = (x + (random() & 7)) & 255; rgba[i + 1] = (y / 3) & 255;
      rgba[i + 2] = ((x ^ y) >> 2) & 255; rgba[i + 3] = 255;
    }
  astcenc_config config{};
  REQUIRE(astcenc_config_init(ASTCENC_PRF_LDR, 6, 6, 1, ASTCENC_PRE_FASTEST, 0, &config) == ASTCENC_SUCCESS);
  astcenc_context* raw{};
  REQUIRE(astcenc_context_alloc(&config, 1, &raw) == ASTCENC_SUCCESS);
  std::unique_ptr<astcenc_context, decltype(&astcenc_context_free)> context(raw, astcenc_context_free);
  astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};
  void* input = rgba.data();
  astcenc_image in{size, size, 1, ASTCENC_TYPE_U8, &input};
  const auto row_blocks = (size + 5) / 6;
  const std::size_t compressed_size = row_blocks * row_blocks * 16;
  test::VulkanBuffer source(gpu, compressed_size), rgba8(gpu, size * size * 4), bc7(gpu, size * size);
  REQUIRE(astcenc_compress_image(raw, &in, &swizzle, static_cast<std::uint8_t*>(source.mapped), compressed_size,
                                 0) == ASTCENC_SUCCESS);
  VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
  qi.queryCount = 4;
  VkQueryPool pool{};
  REQUIRE(test::vk_call("vkCreateQueryPool", gpu.device, &qi, nullptr, &pool) == VK_SUCCESS);
  VkPhysicalDeviceProperties props{};
  test::vk_call("vkGetPhysicalDeviceProperties", gpu.physical, &props);
  double best[2] = {1e9, 1e9};
  for (int run = 0; run < 8; ++run) {
    gpu.begin();
    test::vk_call("vkCmdResetQueryPool", gpu.command, pool, 0u, 4u);
    auto decoded = info;
    test::vk_call("vkCmdWriteTimestamp", gpu.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, pool, 0u);
    auto a = vulkan::record_decode(gpu.device, gpu.command, source.buffer, source.size, rgba8.buffer, rgba8.size,
                                   {decoded, size, size, row_blocks, 0});
    test::vk_call("vkCmdWriteTimestamp", gpu.command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, 1u);
    gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_SHADER_WRITE_BIT);
    test::vk_call("vkCmdWriteTimestamp", gpu.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, pool, 2u);
    auto b = vulkan::record_encode_bc7(gpu.device, gpu.command, rgba8.buffer, rgba8.size, bc7.buffer, bc7.size,
                                       size, size);
    test::vk_call("vkCmdWriteTimestamp", gpu.command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, 3u);
    gpu.submit();
    std::uint64_t t[4]{};
    REQUIRE(test::vk_call("vkGetQueryPoolResults", gpu.device, pool, 0u, 4u, sizeof(t), t, sizeof(std::uint64_t),
                          VkQueryResultFlags(VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT)) == VK_SUCCESS);
    best[0] = std::min(best[0], double(t[1] - t[0]) * props.limits.timestampPeriod / 1e6);
    best[1] = std::min(best[1], double(t[3] - t[2]) * props.limits.timestampPeriod / 1e6);
    REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  }
  MESSAGE(props.deviceName, ": 2048x2048 ASTC 6x6 -> RGBA8 ", best[0], " ms, RGBA8 -> BC7 ", best[1], " ms");
  test::vk_call("vkDestroyQueryPool", gpu.device, pool, nullptr);
}

TEST_CASE("Vulkan pageable compressed sources retain replay and restore partial updates exactly") {
  struct Force {
    Force() { vulkan::force_texture_emulation(true); vulkan::force_pageable_texture_sources(true); }
    ~Force() { vulkan::force_pageable_texture_sources(false); vulkan::force_texture_emulation(false); }
  } force;
  test::VulkanDevice gpu;
  vulkan::ensure_texture_source_test_queue(gpu.device, gpu.queue, gpu.family);
  test::VulkanBuffer upload(gpu, 64), raw(gpu, 64), pixels(gpu, 8 * 8 * 4);
  test::VulkanImage image(gpu, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, 8, 8);
  const std::array<std::uint8_t, 16> red{0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                      0xff, 0xff, 0, 0, 0, 0, 0xff, 0xff};
  auto green = red;
  green[8] = green[9] = 0; green[10] = green[11] = 255;
  for (int i = 0; i < 4; ++i) std::memcpy(static_cast<char*>(upload.mapped) + i * 16, red.data(), 16);
  VkBufferImageCopy full{};
  full.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  full.imageExtent = {8, 8, 1};
  auto read = [&] {
    test::vk_call("vkCmdCopyImageToBuffer", gpu.command, image.image, VK_IMAGE_LAYOUT_GENERAL,
                  raw.buffer, 1u, &full);
    auto native = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(
        vulkan::raw_device_proc(gpu.device, "vkCmdCopyImageToBuffer"));
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    native(gpu.command, image.image, VK_IMAGE_LAYOUT_GENERAL, pixels.buffer, 1, &full);
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
  };
  auto trim = [&] {
    vulkan::trim_texture_sources(gpu.device);
    vulkan::wait_texture_sources(gpu.device);
  };
  gpu.begin(); image.transition();
  test::vk_call("vkCmdCopyBufferToImage", gpu.command, upload.buffer, image.image,
                VK_IMAGE_LAYOUT_GENERAL, 1u, &full);
  read();
  // Even an unsubmitted command owns its source: retirement cannot invalidate it.
  trim(); CHECK(vulkan::texture_source_gpu_resident(image.image));
  gpu.submit();
  trim(); CHECK(vulkan::texture_source_gpu_resident(image.image));
  // Replay consumes changed GPU input, rather than a stale CPU snapshot.
  std::memcpy(upload.mapped, green.data(), 16);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &gpu.command;
  REQUIRE(test::vk_call("vkQueueSubmit", gpu.queue, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS);
  REQUIRE(test::vk_call("vkQueueWaitIdle", gpu.queue) == VK_SUCCESS);
  CHECK(std::memcmp(raw.mapped, upload.mapped, 64) == 0);
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  trim(); CHECK_FALSE(vulkan::texture_source_gpu_resident(image.image));
  // A later partial upload restores all untouched blocks from pageable storage.
  gpu.begin();
  VkBufferImageCopy partial = full; partial.imageOffset = {4, 4, 0}; partial.imageExtent = {4, 4, 1};
  test::vk_call("vkCmdCopyBufferToImage", gpu.command, upload.buffer, image.image,
                VK_IMAGE_LAYOUT_GENERAL, 1u, &partial);
  read(); gpu.submit();
  std::array<std::uint8_t, 64> expected{};
  for (int i = 0; i < 4; ++i) std::memcpy(expected.data() + i * 16, i == 0 || i == 3 ? green.data() : red.data(), 16);
  CHECK(std::memcmp(raw.mapped, expected.data(), expected.size()) == 0);
  auto* rgba = static_cast<std::uint8_t*>(pixels.mapped);
  for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) {
    const int channel = (x < 4) == (y < 4) ? 1 : 0;
    for (int c = 0; c < 4; ++c) CHECK(rgba[(y * 8 + x) * 4 + c] == (c == channel || c == 3 ? 255 : 0));
  }
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  trim(); CHECK_FALSE(vulkan::texture_source_gpu_resident(image.image));
  // Pure readback also restores exact blocks without a new upload.
  gpu.begin(); read(); gpu.submit();
  CHECK(std::memcmp(raw.mapped, expected.data(), expected.size()) == 0);
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  trim(); CHECK_FALSE(vulkan::texture_source_gpu_resident(image.image));
  // A copy into another emulated image consumes the retained source exactly.
  test::VulkanImage copied(gpu, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, 8, 8);
  gpu.begin(); copied.transition();
  VkImageCopy copy{}; copy.srcSubresource = copy.dstSubresource = full.imageSubresource;
  copy.extent = full.imageExtent;
  test::vk_call("vkCmdCopyImage", gpu.command, image.image, VK_IMAGE_LAYOUT_GENERAL,
                copied.image, VK_IMAGE_LAYOUT_GENERAL, 1u, &copy);
  test::vk_call("vkCmdCopyImageToBuffer", gpu.command, copied.image, VK_IMAGE_LAYOUT_GENERAL,
                raw.buffer, 1u, &full);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  CHECK(std::memcmp(raw.mapped, expected.data(), expected.size()) == 0);
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  { test::VulkanImage never_uploaded(gpu, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, 8, 8); }
  vulkan::trim_texture_sources(gpu.device);
  vulkan::wait_texture_sources(gpu.device);
}

TEST_CASE("Vulkan GPU-produced strided partial ASTC uploads copy mips layers and replay") {
  test::VulkanDevice gpu;
  test::VulkanBuffer upload(gpu, 2048), produced(gpu, 2048), readback(gpu, 320), decoded(gpu, 16 * 8 * 8);
  test::VulkanImage a(gpu, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, 16, 8, 2, 2),
      b(gpu, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, 16, 8, 2, 1);
  const std::array<std::uint8_t, 16> red{0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                         0xff, 0xff, 0,    0,    0,    0,    0xff, 0xff};
  auto green = red;
  green[8] = green[9] = 0;
  green[10] = green[11] = 255;
  auto blue = red;
  blue[8] = blue[9] = 0;
  blue[12] = blue[13] = 255;
  std::memset(readback.mapped, 0x5a, readback.size);
  auto* bytes = static_cast<std::uint8_t*>(upload.mapped);
  std::memset(bytes, 0, upload.size);
  for (int i = 0; i < 16; ++i) std::memcpy(bytes + i * 16, blue.data(), 16);
  std::memcpy(bytes + 512, red.data(), 16);
  std::memcpy(bytes + 528, red.data(), 16);
  std::memcpy(bytes + 592, green.data(), 16);
  std::memcpy(bytes + 608, green.data(), 16);
  std::memcpy(bytes + 1024, red.data(), 16);
  std::memcpy(bytes + 1040, red.data(), 16);
  gpu.begin();
  a.transition();
  b.transition();
  VkBufferCopy buffer_copy{0, 0, 2048};
  test::vk_call("vkCmdCopyBuffer", gpu.command, upload.buffer, produced.buffer, 1u, &buffer_copy);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_READ_BIT);
  // The left, middle and right updates on layer 1 do not overlap in
  // guest space. Each one must preserve the other rectangles on replay.
  VkBufferImageCopy regions[4]{};
  regions[0].bufferRowLength = 16;
  regions[0].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 2};
  regions[0].imageExtent = {4, 8, 1};
  regions[1].bufferOffset = 512;
  regions[1].bufferRowLength = 20;
  regions[1].bufferImageHeight = 12;
  regions[1].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1};
  regions[1].imageOffset = {4, 0, 0};
  regions[1].imageExtent = {8, 8, 1};
  regions[2].bufferOffset = 1024;
  regions[2].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, 1};
  regions[2].imageExtent = {8, 4, 1};
  regions[3] = regions[0];
  regions[3].bufferOffset = 48;
  regions[3].imageOffset.x = 12;
  test::vk_call("vkCmdCopyBufferToImage", gpu.command, produced.buffer, a.image, VK_IMAGE_LAYOUT_GENERAL, 4u,
                regions);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_READ_BIT);
  VkImageCopy image_copies[2]{};
  image_copies[0].srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1};
  image_copies[0].dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  image_copies[0].extent = {16, 8, 1};
  image_copies[1].srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, 1};
  image_copies[1].dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, 1};
  image_copies[1].extent = {8, 4, 1};
  test::vk_call("vkCmdCopyImage", gpu.command, a.image, VK_IMAGE_LAYOUT_GENERAL, b.image,
                VK_IMAGE_LAYOUT_GENERAL, 2u, image_copies);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_READ_BIT);
  VkBufferImageCopy reads[3]{};
  reads[0].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  reads[0].imageExtent = {16, 8, 1};
  reads[1].bufferOffset = 128;
  reads[1].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, 1};
  reads[1].imageExtent = {8, 4, 1};
  reads[2] = reads[0];
  reads[2].bufferOffset = 160;
  reads[2].bufferRowLength = 20;  // Four blocks of data followed by one of padding.
  test::vk_call("vkCmdCopyImageToBuffer", gpu.command, b.image, VK_IMAGE_LAYOUT_GENERAL, readback.buffer, 3u,
                reads);
  reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(vulkan::raw_device_proc(gpu.device, "vkCmdCopyImageToBuffer"))(
      gpu.command, b.image, VK_IMAGE_LAYOUT_GENERAL, decoded.buffer, 1, reads);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  auto verify = [&](bool replay) {
    auto* raw = static_cast<std::uint8_t*>(readback.mapped);
    for (int i = 0; i < 10; ++i) {
      auto& expected = i == 1 || i == 2   ? (replay ? green : red)
                       : i == 5 || i == 6 ? green
                       : i >= 8           ? red
                                          : blue;
      CHECK(std::memcmp(raw + i * 16, expected.data(), 16) == 0);
    }
    for (int row = 0; row < 2; ++row) {
      auto* padded = raw + 160 + row * 80;
      CHECK(std::memcmp(padded, raw + row * 64, 64) == 0);
      CHECK(std::all_of(padded + 64, padded + 80, [](auto b) { return b == 0x5a; }));
    }
    auto* pixels = static_cast<std::uint8_t*>(decoded.mapped);
    if (native_astc(gpu.physical)) {
      CHECK(std::memcmp(raw, decoded.mapped, 128) == 0);
      return;
    }
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 16; ++x) {
        int channel = x < 4 || x >= 12 ? 2 : y < 4 && !replay ? 0 : 1;
        for (int c = 0; c < 4; ++c)
          CHECK(pixels[(y * 16 + x) * 4 + c] == ((c == channel || c == 3) ? 255 : 0));
      }
  };
  verify(false);
  // No re-recording: the original command buffer must consume new producer
  // bytes at each submission, rather than retaining a CPU-decoded snapshot.
  std::memcpy(bytes + 512, green.data(), 16);
  std::memcpy(bytes + 528, green.data(), 16);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &gpu.command;
  REQUIRE(test::vk_call("vkQueueSubmit", gpu.queue, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS);
  REQUIRE(test::vk_call("vkQueueWaitIdle", gpu.queue) == VK_SUCCESS);
  verify(true);
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
}

TEST_CASE("Vulkan emulated mutable compressed images back every view format of their class") {
  struct ForceEmulation {
    ForceEmulation() { vulkan::force_texture_emulation(true); vulkan::force_pageable_texture_sources(true); }
    ~ForceEmulation() { vulkan::force_pageable_texture_sources(false); vulkan::force_texture_emulation(false); }
  } force;
  test::VulkanDevice gpu;
  vulkan::ensure_texture_source_test_queue(gpu.device, gpu.queue, gpu.family);
  VkImageFormatProperties limits{};
  CHECK(test::vk_call("vkGetPhysicalDeviceImageFormatProperties", gpu.physical, VK_FORMAT_ASTC_6x6_SRGB_BLOCK,
                      VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT,
                      VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, &limits) == VK_SUCCESS);
  // Views of raw blocks would need the compressed bytes in the image itself.
  CHECK(static_cast<std::int32_t>(test::vk_call(
            "vkGetPhysicalDeviceImageFormatProperties", gpu.physical, VK_FORMAT_ASTC_6x6_SRGB_BLOCK,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT, &limits)) ==
        VK_ERROR_FORMAT_NOT_SUPPORTED);

  constexpr std::uint32_t width = 12, height = 12;
  std::vector<std::uint8_t> rgba(width * height * 4);
  for (std::uint32_t i = 0; i < width * height; ++i) {
    rgba[i * 4] = (i * 37) & 255;
    rgba[i * 4 + 1] = (i * 11 + 64) & 255;
    rgba[i * 4 + 2] = 255 - ((i * 5) & 255);
    rgba[i * 4 + 3] = (i * 23 + 9) & 255;
  }
  auto read_image = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(
      vulkan::raw_device_proc(gpu.device, "vkCmdCopyImageToBuffer"));
  std::mt19937 random(4421);
  const VkFormat astc_views[] = {VK_FORMAT_ASTC_6x6_UNORM_BLOCK, VK_FORMAT_ASTC_6x6_SRGB_BLOCK};
  VkImageFormatListCreateInfo astc_list{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
  astc_list.viewFormatCount = 2;
  astc_list.pViewFormats = astc_views;
  struct Case { VkFormat format; const VkImageFormatListCreateInfo* list; };
  for (auto [format, list] : {Case{VK_FORMAT_ASTC_6x6_SRGB_BLOCK, &astc_list},
                              Case{VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK, nullptr},
                              Case{VK_FORMAT_EAC_R11_SNORM_BLOCK, nullptr},
                              Case{VK_FORMAT_EAC_R11G11_UNORM_BLOCK, nullptr}}) {
    CAPTURE(format);
    const auto block = vulkan::texture_format(format);
    const auto storage = vulkan::texture_storage(
        format, true, list ? std::span<const VkFormat>(list->pViewFormats, list->viewFormatCount)
                           : std::span<const VkFormat>{});
    const std::uint32_t row_blocks = (width + block.width - 1) / block.width;
    const std::uint32_t blocks = row_blocks * ((height + block.height - 1) / block.height);
    test::VulkanBuffer upload(gpu, blocks * block.block_bytes), raw_back(gpu, upload.size);
    auto* bytes = static_cast<std::uint8_t*>(upload.mapped);
    // astcenc references for the ASTC planes: sRGB and UNORM to their respective top-eight-bit results.
    std::vector<std::uint8_t> reference, reference_f16;
    if (block.width == 6) {
      astcenc_config config{};
      REQUIRE(astcenc_config_init(ASTCENC_PRF_LDR_SRGB, 6, 6, 1, ASTCENC_PRE_FASTEST, 0, &config) ==
              ASTCENC_SUCCESS);
      astcenc_context* raw{};
      REQUIRE(astcenc_context_alloc(&config, 1, &raw) == ASTCENC_SUCCESS);
      std::unique_ptr<astcenc_context, decltype(&astcenc_context_free)> context(raw, astcenc_context_free);
      astcenc_swizzle swizzle{ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};
      void* input = rgba.data();
      astcenc_image in{width, height, 1, ASTCENC_TYPE_U8, &input};
      REQUIRE(astcenc_compress_image(raw, &in, &swizzle, bytes, upload.size, 0) == ASTCENC_SUCCESS);
      reference.resize(width * height * 4);
      void* output = reference.data();
      astcenc_image out{width, height, 1, ASTCENC_TYPE_U8, &output};
      REQUIRE(astcenc_decompress_image(raw, bytes, upload.size, &out, &swizzle, 0) == ASTCENC_SUCCESS);
      astcenc_config ldr{};
      REQUIRE(astcenc_config_init(ASTCENC_PRF_LDR, 6, 6, 1, ASTCENC_PRE_FASTEST, 0, &ldr) == ASTCENC_SUCCESS);
      astcenc_context* raw_ldr{};
      REQUIRE(astcenc_context_alloc(&ldr, 1, &raw_ldr) == ASTCENC_SUCCESS);
      std::unique_ptr<astcenc_context, decltype(&astcenc_context_free)> ldr_context(raw_ldr, astcenc_context_free);
      reference_f16.resize(width * height * 4);
      void* f16 = reference_f16.data();
      astcenc_image f16_out{width, height, 1, ASTCENC_TYPE_U8, &f16};
      REQUIRE(astcenc_decompress_image(raw_ldr, bytes, upload.size, &f16_out, &swizzle, 0) == ASTCENC_SUCCESS);
    } else {
      for (std::size_t i = 0; i < upload.size; ++i) bytes[i] = random() & 255;
    }
    // Oracle: each plane's format decoded on its own.
    std::vector<std::unique_ptr<test::VulkanBuffer>> singles, backing;
    gpu.begin();
    std::vector<std::shared_ptr<vulkan::DecodeResources>> resources;
    for (const auto& plane : storage.planes()) {
      const auto single = vulkan::texture_format(plane.decode);
      singles.push_back(std::make_unique<test::VulkanBuffer>(gpu, width * height * single.texel_bytes));
      backing.push_back(std::make_unique<test::VulkanBuffer>(gpu, width * height * plane.texel_bytes));
      resources.push_back(vulkan::record_decode(gpu.device, gpu.command, upload.buffer, upload.size,
                                                singles.back()->buffer, singles.back()->size,
                                                {single, width, height, row_blocks, 0}));
    }
    test::VulkanImage image(gpu, format, width, height, 1, 1, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, list);
    image.transition();
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {width, height, 1};
    test::vk_call("vkCmdCopyBufferToImage", gpu.command, upload.buffer, image.image, VK_IMAGE_LAYOUT_GENERAL, 1u,
                  &copy);
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);
    test::vk_call("vkCmdCopyImageToBuffer", gpu.command, image.image, VK_IMAGE_LAYOUT_GENERAL, raw_back.buffer,
                  1u, &copy);
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                VK_ACCESS_HOST_READ_BIT);
    gpu.submit();
    CHECK(std::memcmp(upload.mapped, raw_back.mapped, upload.size) == 0);
    REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
    vulkan::trim_texture_sources(gpu.device);
    vulkan::wait_texture_sources(gpu.device);
    CHECK_FALSE(vulkan::texture_source_gpu_resident(image.image));
    // Creating a guest view activates a sparse companion and decodes the
    // submitted producer. Peeking at its raw VkImage before that would read
    // intentionally unbound memory on a sparse-capable host.
    VkImageView activated_view{};
    VkImageViewCreateInfo activate{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    activate.image = image.image;
    activate.viewType = VK_IMAGE_VIEW_TYPE_2D;
    activate.format = storage.planes().back().guest;
    activate.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    REQUIRE(test::vk_call("vkCreateImageView", gpu.device, &activate, nullptr, &activated_view) == VK_SUCCESS);
    gpu.begin();
    // The layer kept every plane in the guest image's layout (GENERAL).
    const auto planes = vulkan::emulated_texture_planes(image.image);
    REQUIRE(planes.size() == storage.planes().size());
    for (std::size_t i = 0; i < planes.size(); ++i)
      read_image(gpu.command, planes[i], VK_IMAGE_LAYOUT_GENERAL, backing[i]->buffer, 1, &copy);
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                VK_ACCESS_HOST_READ_BIT);
    gpu.submit();
    test::vk_call("vkDestroyImageView", gpu.device, activated_view, nullptr);
    for (std::size_t i = 0; i < planes.size(); ++i) {
      CAPTURE(i);
      if (std::memcmp(singles[i]->mapped, backing[i]->mapped, backing[i]->size) != 0) {
        const auto* a = static_cast<const std::uint16_t*>(singles[i]->mapped);
        const auto* b = static_cast<const std::uint16_t*>(backing[i]->mapped);
        unsigned shown = 0;
        for (std::size_t n = 0; n < backing[i]->size / 2 && shown < 8; ++n) if (a[n] != b[n]) {
          MESSAGE("decode/backing mismatch half element=", n, " direct_bits=", a[n], " image_bits=", b[n]);
          ++shown;
        }
      }
      CHECK(std::memcmp(singles[i]->mapped, backing[i]->mapped, backing[i]->size) == 0);
      if (reference.empty()) continue;
      const auto& expected = storage.planes()[i].decode == VK_FORMAT_ASTC_6x6_SRGB_BLOCK ? reference : reference_f16;
      REQUIRE(expected.size() == backing[i]->size);
      CHECK(std::memcmp(expected.data(), backing[i]->mapped, expected.size()) == 0);
    }
    // Every format of the class is a valid view; other classes are not.
    std::vector<VkFormat> guest_views;
    for (const auto& plane : storage.planes()) {
      guest_views.push_back(plane.guest);
      if (plane.shared()) guest_views.push_back(plane.alternate_guest);
    }
    for (auto view_format : guest_views) {
      CAPTURE(view_format);
      VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      vi.image = image.image;
      vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
      vi.format = view_format;
      vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      VkImageView view{};
      REQUIRE(test::vk_call("vkCreateImageView", gpu.device, &vi, nullptr, &view) == VK_SUCCESS);
      test::vk_call("vkDestroyImageView", gpu.device, view, nullptr);
    }
    CHECK(guest_views.size() == 2);
    VkImageViewCreateInfo wrong{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    wrong.image = image.image;
    wrong.viewType = VK_IMAGE_VIEW_TYPE_2D;
    wrong.format = VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
    wrong.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view{};
    CHECK(static_cast<std::int32_t>(test::vk_call("vkCreateImageView", gpu.device, &wrong, nullptr, &view)) ==
          VK_ERROR_FORMAT_NOT_SUPPORTED);
    resources.clear();
    REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  }
}

namespace {
// Wraps the host loader to observe or fail individual host commands.
struct HostHooks {
  static inline PFN_vkGetInstanceProcAddr gipa{};
  static inline PFN_vkGetPhysicalDeviceProperties properties{};
  static inline PFN_vkGetPhysicalDeviceProperties2 properties2{};
  static inline bool simulate_navi48 = false;
  static inline std::uint32_t device_id = 0x7550;
  static inline VkDriverId driver = VK_DRIVER_ID_AMD_PROPRIETARY;
  static inline std::uint32_t min_subgroup = 32;
  static inline VkShaderStageFlags subgroup_stages = VK_SHADER_STAGE_COMPUTE_BIT;
  static inline bool watch_layout = false, allow_libraries = false;
  static inline VkPipeline observed_pipeline{};
  static inline std::optional<std::uint32_t> layout_tag;
  // The prewarm worker and the test can resolve procedures concurrently.
  static inline std::atomic<PFN_vkGetDeviceProcAddr> gdpa{};
  static inline PFN_vkDestroyImage destroy_image{};
  static inline PFN_vkBindImageMemory bind_image{};
  static inline VkImage watched_image{};
  static inline unsigned image_binds{};
  static inline bool refuse_image_bind = false;
  static inline PFN_vkCreateDescriptorPool create_pool{};
  static inline PFN_vkAllocateDescriptorSets allocate_sets{};
  static inline PFN_vkCmdPushDescriptorSetKHR push_set{};
  static inline VkCommandBuffer watched_uploads{};
  static inline std::vector<VkDeviceSize> pushed_sources;
  static inline PFN_vkCmdDispatch dispatch{};
  static inline PFN_vkCmdCopyBufferToImage copy_output{};
  static inline VkCommandBuffer measured{};
  static inline std::uint64_t texels{}, groups{};
  static inline VkCommandBuffer watched_dispatch{};
  static inline std::size_t pools_created{}, sets_allocated{};
  static inline bool refuse_large_pools = false;
  static inline unsigned refused_pools{};
  static inline bool hide_push_descriptors = false;
  static inline bool hide_addresses = false;
  static inline bool misalign_address = false;
  static inline bool pack_buffers = false, collecting_sources = false;
  static inline std::vector<VkDeviceSize> source_offsets;
  static inline PFN_vkGetBufferMemoryRequirements2 requirements2{};
  static inline PFN_vkBindBufferMemory bind_buffer{};
  static inline PFN_vkGetBufferDeviceAddress get_address{};
  static inline bool refuse_groups = false, refused_groups = false;
  static inline bool refuse_addresses = false, refused_addresses = false;
  static inline PFN_vkCreateInstance create_instance{};
  static inline PFN_vkCreateDevice create_device{};
  static inline PFN_vkGetPhysicalDeviceMemoryProperties memory_properties{};
  static inline PFN_vkGetBufferMemoryRequirements buffer_requirements{};
  static inline PFN_vkAllocateMemory allocate_memory{};
  // A discrete GPU's memory types: host memory, the BAR window, AMD device-
  // coherent memory, then two plain device-local types. Allocations fail.
  static inline bool discrete_memory = false;
  static inline bool restore_memory = false, fail_cached = false, fail_mapped = false,
      fail_coherent = false, noncoherent = false, lost_idle = false;
  static inline VkResult allocation_failure = VK_SUCCESS;
  static inline std::atomic<int> lost_waits{0};
  static inline std::set<VkDeviceMemory> map_failures;
  static inline PFN_vkMapMemory map_memory{};
  static inline PFN_vkFlushMappedMemoryRanges flush_memory{};
  static inline PFN_vkQueueWaitIdle wait_idle{};
  static inline std::uint32_t buffer_type_bits{};
  static inline std::vector<std::uint32_t> allocated_types;
  static void VKAPI_CALL on_memory_properties(VkPhysicalDevice physical, VkPhysicalDeviceMemoryProperties* out) {
    if (restore_memory) {
      *out = {};
      out->memoryTypeCount = 3;
      out->memoryTypes[0] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT |
          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0};
      out->memoryTypes[1] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
          (noncoherent ? 0u : VK_MEMORY_PROPERTY_HOST_COHERENT_BIT), 0};
      out->memoryTypes[2] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 1};
      out->memoryHeapCount = 2;
      out->memoryHeaps[0].size = out->memoryHeaps[1].size = VkDeviceSize(8) << 30;
      out->memoryHeaps[1].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
      return;
    }
    if (!discrete_memory) return memory_properties(physical, out);
    *out = {};
    constexpr VkMemoryPropertyFlags local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                    host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const VkMemoryPropertyFlags types[] = {
        host, local | host, local | VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD | VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD,
        local, local};
    out->memoryTypeCount = std::uint32_t(std::size(types));
    for (std::uint32_t i = 0; i < out->memoryTypeCount; ++i)
      out->memoryTypes[i] = {types[i], (types[i] & local) ? 0u : 1u};
    out->memoryHeapCount = 2;
    out->memoryHeaps[0] = {VkDeviceSize(8) << 30, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
    out->memoryHeaps[1] = {VkDeviceSize(16) << 30, 0};
  }
  static void VKAPI_CALL on_buffer_requirements(VkDevice d, VkBuffer buffer, VkMemoryRequirements* out) {
    buffer_requirements(d, buffer, out);
    if (buffer_type_bits) out->memoryTypeBits = buffer_type_bits;
  }
  static VkResult VKAPI_CALL on_allocate(VkDevice d, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* a,
                                         VkDeviceMemory* out) {
    if (restore_memory) {
      const auto type = info->memoryTypeIndex;
      allocated_types.push_back(type);
      if (allocation_failure != VK_SUCCESS) return allocation_failure;
      if ((type == 0 && fail_cached) || (type == 1 && fail_coherent)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
      VkPhysicalDeviceMemoryProperties properties{};
      memory_properties(vulkan::device_physical(d), &properties);
      auto copy = *info;
      // Fake type indices all bind real compatible coherent test-host memory.
      copy.memoryTypeIndex = 0;
      while (copy.memoryTypeIndex < properties.memoryTypeCount &&
          (properties.memoryTypes[copy.memoryTypeIndex].propertyFlags &
          (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) !=
          (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ++copy.memoryTypeIndex;
      auto r = allocate_memory(d, &copy, a, out);
      if (r == VK_SUCCESS && type == 0 && fail_mapped) map_failures.insert(*out);
      return r;
    }
    if (!discrete_memory) return allocate_memory(d, info, a, out);
    allocated_types.push_back(info->memoryTypeIndex);
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  }
  static VkResult VKAPI_CALL on_map(VkDevice d, VkDeviceMemory memory, VkDeviceSize offset,
      VkDeviceSize size, VkMemoryMapFlags flags, void** out) {
    if (map_failures.erase(memory)) return VK_ERROR_MEMORY_MAP_FAILED;
    return map_memory(d, memory, offset, size, flags, out);
  }
  static VkResult VKAPI_CALL on_flush(VkDevice d, std::uint32_t count, const VkMappedMemoryRange* ranges) {
    return flush_memory(d, count, ranges);
  }
  static VkResult VKAPI_CALL on_idle(VkQueue queue) {
    if (lost_idle) { ++lost_waits; return VK_ERROR_DEVICE_LOST; }
    return wait_idle(queue);
  }
  static void VKAPI_CALL on_destroy_image(VkDevice d, VkImage image, const VkAllocationCallbacks* a) {
    destroy_image(d, image, a);
  }
  static VkResult VKAPI_CALL on_bind_image(VkDevice d, VkImage image, VkDeviceMemory memory, VkDeviceSize offset) {
    if (image == watched_image && refuse_image_bind) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto result = bind_image(d, image, memory, offset);
    if (image == watched_image && result == VK_SUCCESS) ++image_binds;
    return result;
  }
  static VkResult VKAPI_CALL on_create_pool(VkDevice d, const VkDescriptorPoolCreateInfo* info,
                                            const VkAllocationCallbacks* a, VkDescriptorPool* out) {
    if (refuse_large_pools && info->maxSets > 1 && info->poolSizeCount == 1 &&
        info->pPoolSizes[0].type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) {
      ++refused_pools;
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    auto r = create_pool(d, info, a, out);
    if (r == VK_SUCCESS) ++pools_created;
    return r;
  }
  static VkResult VKAPI_CALL on_allocate_sets(VkDevice d, const VkDescriptorSetAllocateInfo* info,
                                              VkDescriptorSet* out) {
    auto r = allocate_sets(d, info, out);
    if (r == VK_SUCCESS) sets_allocated += info->descriptorSetCount;
    return r;
  }
  static void VKAPI_CALL on_push_set(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipelineLayout layout,
                                     unsigned set, unsigned count, const VkWriteDescriptorSet* writes) {
    if (cmd == watched_uploads && point == VK_PIPELINE_BIND_POINT_COMPUTE && set == 0 && count >= 2 &&
        writes[0].dstBinding == 0 && writes[0].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
      pushed_sources.push_back(writes[0].pBufferInfo->range);
    push_set(cmd, point, layout, set, count, writes);
  }
  static void VKAPI_CALL on_dispatch(VkCommandBuffer cmd, std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    if (cmd == measured) groups += std::uint64_t(x) * y * z;
    dispatch(cmd, x, y, z);
    if (cmd == watched_dispatch) {
      watched_dispatch = VK_NULL_HANDLE;
      pools_created = sets_allocated = 0;
    }
  }
  static void VKAPI_CALL on_copy_output(VkCommandBuffer cmd, VkBuffer b, VkImage image, VkImageLayout layout,
                                       std::uint32_t n, const VkBufferImageCopy* copies) {
    if (cmd == measured) for (std::uint32_t i = 0; i < n; ++i)
      texels += std::uint64_t(copies[i].imageExtent.width) * copies[i].imageExtent.height;
    copy_output(cmd, b, image, layout, n, copies);
  }
  template <class F, class H>
  static PFN_vkVoidFunction hook(PFN_vkVoidFunction real, F& saved, H handler) {
    saved = reinterpret_cast<F>(real);
    return reinterpret_cast<PFN_vkVoidFunction>(handler);
  }
  static VkDeviceAddress VKAPI_CALL on_address(VkDevice d, const VkBufferDeviceAddressInfo* info) {
    if (collecting_sources) return 0;
    return get_address(d, info) | VkDeviceAddress(misalign_address);
  }
  // Model a host that packs buffers on four-byte boundaries. The first source
  // ends halfway through a 16-byte block. Never submit these mock bindings.
  static void VKAPI_CALL on_requirements2(VkDevice d, const VkBufferMemoryRequirementsInfo2* info,
                                          VkMemoryRequirements2* out) {
    requirements2(d, info, out);
    if (!collecting_sources) return;
    out->memoryRequirements.alignment = 4;
    out->memoryRequirements.size = source_offsets.empty() ? 8 : 16;
  }
  static VkResult VKAPI_CALL on_source_bind(VkDevice d, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset) {
    if (!collecting_sources) return bind_buffer(d, buffer, memory, offset);
    source_offsets.push_back(offset);
    return VK_SUCCESS;
  }
  static VkResult VKAPI_CALL on_compute(VkDevice d, VkPipelineCache cache, std::uint32_t count,
                                        const VkComputePipelineCreateInfo* infos, const VkAllocationCallbacks* a,
                                        VkPipeline* out) {
    auto create = reinterpret_cast<PFN_vkCreateComputePipelines>(gdpa.load()(d, "vkCreateComputePipelines"));
    auto r = create(d, cache, count, infos, a, out);
    if (r != VK_SUCCESS || count != 1) return r;
    const auto* spec = infos->stage.pSpecializationInfo;
    if (spec) {
      const auto* entry = spec->pMapEntries;
      if (spec->mapEntryCount != 1 || entry->constantID != 31 || entry->offset != 0 ||
          entry->size != sizeof(std::uint32_t) || spec->dataSize != entry->size) return r;
      std::memcpy(&layout_tag.emplace(), spec->pData, entry->size);
    }
    observed_pipeline = *out;
    return r;
  }
  static PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice d, const char* name) {
    auto real = gdpa.load()(d, name);
    std::string_view n = name;
    if (!real) return real;
    if (watch_layout && n == "vkCreateComputePipelines") return reinterpret_cast<PFN_vkVoidFunction>(on_compute);
    if (n == "vkGetBufferDeviceAddress" || n == "vkGetBufferDeviceAddressKHR") {
      if (hide_addresses) return nullptr;
      if (misalign_address || pack_buffers) return hook(real, get_address, on_address);
    }
    if (pack_buffers && n == "vkGetBufferMemoryRequirements2") return hook(real, requirements2, on_requirements2);
    if (pack_buffers && n == "vkBindBufferMemory") return hook(real, bind_buffer, on_source_bind);
    if (n == "vkCmdPushDescriptorSetKHR") return hide_push_descriptors ? nullptr : hook(real, push_set, on_push_set);
    if (n == "vkDestroyImage") return hook(real, destroy_image, on_destroy_image);
    if (n == "vkBindImageMemory") return hook(real, bind_image, on_bind_image);
    if (n == "vkCreateDescriptorPool") return hook(real, create_pool, on_create_pool);
    if (n == "vkAllocateDescriptorSets") return hook(real, allocate_sets, on_allocate_sets);
    if (n == "vkCmdDispatch") return hook(real, dispatch, on_dispatch);
    if (n == "vkCmdCopyBufferToImage") return hook(real, copy_output, on_copy_output);
    if (n == "vkGetBufferMemoryRequirements") return hook(real, buffer_requirements, on_buffer_requirements);
    if (n == "vkAllocateMemory") return hook(real, allocate_memory, on_allocate);
    if (n == "vkMapMemory") return hook(real, map_memory, on_map);
    if (n == "vkFlushMappedMemoryRanges") return hook(real, flush_memory, on_flush);
    if (n == "vkQueueWaitIdle") return hook(real, wait_idle, on_idle);
    return real;
  }
  static VkResult VKAPI_CALL on_create_instance(const VkInstanceCreateInfo* info,
                                                const VkAllocationCallbacks* a, VkInstance* out) {
    for (unsigned i = 0; i < info->enabledExtensionCount; ++i) {
      if (std::string_view(info->ppEnabledExtensionNames[i]) == VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME) {
        refused_groups = true;
        return VK_ERROR_EXTENSION_NOT_PRESENT;
      }
    }
    return create_instance(info, a, out);
  }
  static VkResult VKAPI_CALL on_create_device(VkPhysicalDevice d, const VkDeviceCreateInfo* info,
                                              const VkAllocationCallbacks* a, VkDevice* out) {
    if (watch_layout) {
      // Reject an optional library request so the retry uses just the guest's
      // extensions. Simulate support for these names even on a host without them.
      const auto* first = static_cast<const VkBaseInStructure*>(info->pNext);
      if (first && first->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GRAPHICS_PIPELINE_LIBRARY_FEATURES_EXT)
        return VK_ERROR_FEATURE_NOT_PRESENT;
      auto copy = *info;
      std::vector<const char*> names;
      for (std::string_view name : std::span(info->ppEnabledExtensionNames, info->enabledExtensionCount))
        if (name != VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME && name != VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME &&
            name != VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME && name != VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME)
          names.push_back(name.data());
      copy.ppEnabledExtensionNames = names.data();
      copy.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
      return create_device(d, &copy, a, out);
    }
    for (auto* p = static_cast<const VkBaseInStructure*>(info->pNext); p; p = p->pNext) {
      if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES &&
          reinterpret_cast<const VkPhysicalDeviceBufferDeviceAddressFeatures*>(p)->bufferDeviceAddress) {
        refused_addresses = true;
        return VK_ERROR_FEATURE_NOT_PRESENT;
      }
    }
    return create_device(d, info, a, out);
  }
  // Select the smaller upload shaders on the actual test device. Keep
  // its Vulkan version, enabled features and device entry points.
  static void VKAPI_CALL on_properties(VkPhysicalDevice p, VkPhysicalDeviceProperties* out) {
    properties(p, out);
    out->vendorID = 0x1002;
    out->deviceID = device_id;
  }
  static void VKAPI_CALL on_properties2(VkPhysicalDevice p, VkPhysicalDeviceProperties2* out) {
    properties2(p, out);
    // Other driver queries (e.g. input attachments) use the real driver.
    auto* id = static_cast<VkBaseOutStructure*>(out->pNext);
    if (!id || id->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES) return;
    auto* next = id->pNext;
    if (!next || next->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES) return;
    reinterpret_cast<VkPhysicalDeviceDriverProperties*>(id)->driverID = driver;
    auto* sizes = reinterpret_cast<VkPhysicalDeviceSubgroupSizeControlProperties*>(next);
    sizes->minSubgroupSize = min_subgroup;
    sizes->requiredSubgroupSizeStages = subgroup_stages;
  }
  static PFN_vkVoidFunction VKAPI_CALL instance_proc(VkInstance i, const char* name) {
    auto real = gipa(i, name);
    if (real && simulate_navi48 && std::string_view(name) == "vkGetPhysicalDeviceProperties")
      return hook(real, properties, on_properties);
    if (real && simulate_navi48 && std::string_view(name) == "vkGetPhysicalDeviceProperties2")
      return hook(real, properties2, on_properties2);
    if (real && refuse_groups && std::string_view(name) == "vkCreateInstance")
      return hook(real, create_instance, on_create_instance);
    if (real && (refuse_addresses || (watch_layout && !allow_libraries)) && std::string_view(name) == "vkCreateDevice")
      return hook(real, create_device, on_create_device);
    if (real && std::string_view(name) == "vkGetDeviceProcAddr") {
      gdpa.store(reinterpret_cast<PFN_vkGetDeviceProcAddr>(real));
      return reinterpret_cast<PFN_vkVoidFunction>(device_proc);
    }
    if (real && std::string_view(name) == "vkGetPhysicalDeviceMemoryProperties")
      return hook(real, memory_properties, on_memory_properties);
    return real;
  }
  HostHooks() {
    auto& device = gfx::gpu_device();
    gipa = device.get_instance_proc_addr;
    device.get_instance_proc_addr = instance_proc;
  }
  ~HostHooks() {
    gfx::gpu_device().get_instance_proc_addr = gipa;
    simulate_navi48 = false;
    watch_layout = allow_libraries = false;
    observed_pipeline = VK_NULL_HANDLE;
    layout_tag.reset();
    device_id = 0x7550;
    driver = VK_DRIVER_ID_AMD_PROPRIETARY;
    min_subgroup = 32;
    subgroup_stages = VK_SHADER_STAGE_COMPUTE_BIT;
    hide_push_descriptors = hide_addresses = misalign_address = false;
    pack_buffers = collecting_sources = false;
    source_offsets.clear();
    refuse_groups = refused_groups = false;
    refuse_addresses = refused_addresses = false;
    watched_uploads = VK_NULL_HANDLE;
    measured = VK_NULL_HANDLE;
    texels = groups = 0;
    pushed_sources.clear();
    refuse_large_pools = false;
    refused_pools = 0;
    watched_dispatch = VK_NULL_HANDLE;
    watched_image = VK_NULL_HANDLE;
    image_binds = 0;
    refuse_image_bind = false;
  }
};
}  // namespace

namespace {
struct SourceTestMode {
  SourceTestMode() { vulkan::force_texture_emulation(true); vulkan::force_pageable_texture_sources(true); }
  ~SourceTestMode() {
    vulkan::set_texture_source_worker_hook({});
    vulkan::set_texture_source_copy_hook({});
    HostHooks::allocation_failure = VK_SUCCESS;
    vulkan::force_texture_emulation(false); vulkan::force_pageable_texture_sources(false);
    HostHooks::restore_memory = HostHooks::fail_cached = HostHooks::fail_mapped =
        HostHooks::fail_coherent = HostHooks::noncoherent = HostHooks::lost_idle = false;
    HostHooks::map_failures.clear(); HostHooks::buffer_type_bits = 0;
  }
};
struct SourceWorkerGate {
  std::promise<void> entered, proceed;
  std::shared_future<void> ready = proceed.get_future().share();
  std::atomic<bool> opened{false};
  void open() { if (!opened.exchange(true)) proceed.set_value(); }
};
}
TEST_CASE("Vulkan emulated compressed 3D images upload, copy and read back depth slices") {
  struct ForceEmulation {
    ForceEmulation() { vulkan::force_texture_emulation(true); }
    ~ForceEmulation() { vulkan::force_texture_emulation(false); }
  } force;
  test::VulkanDevice gpu;
  // Puzzling Places (UE 5.4) creates 32x32x32 ASTC 6x6 volume textures with
  // VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT: stacks of 2D blocks, one per slice.
  constexpr auto format = VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
  constexpr auto flags = VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
  VkImageFormatProperties limits{};
  REQUIRE(test::vk_call("vkGetPhysicalDeviceImageFormatProperties", gpu.physical, format, VK_IMAGE_TYPE_3D,
                        VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT, flags, &limits) == VK_SUCCESS);
  CHECK(limits.maxExtent.depth > 1);
  // ASTC UNORM16 void-extent blocks: opaque red, green and blue.
  const std::array<std::uint8_t, 16> red{0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                         0xff, 0xff, 0,    0,    0,    0,    0xff, 0xff};
  auto green = red, blue = red;
  green[8] = green[9] = 0;
  green[10] = green[11] = 255;
  blue[8] = blue[9] = 0;
  blue[12] = blue[13] = 255;
  const std::array<std::uint8_t, 16>* colors[] = {&red, &green, &blue};
  test::VulkanImage a(gpu, format, 8, 4, 2, 1, flags, nullptr, 3), b(gpu, format, 8, 4, 1, 1, flags, nullptr, 3);
  test::VulkanBuffer upload(gpu, 112), readback(gpu, 112);
  const auto storage = vulkan::texture_storage(format, false, {});
  REQUIRE(storage.planes().size() == 1);
  const auto texel_bytes = storage.planes()[0].texel_bytes;
  test::VulkanBuffer decoded(gpu, 8 * 4 * 3 * texel_bytes);
  auto* bytes = static_cast<std::uint8_t*>(upload.mapped);
  for (int z = 0; z < 3; ++z)
    for (int block = 0; block < 2; ++block) std::memcpy(bytes + (z * 2 + block) * 16, colors[z]->data(), 16);
  std::memcpy(bytes + 96, green.data(), 16);  // mip 1: 4x2x1, one block
  gpu.begin();
  a.transition();
  b.transition();
  VkBufferImageCopy uploads[2]{};
  uploads[0].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  uploads[0].imageExtent = {8, 4, 3};
  uploads[1].bufferOffset = 96;
  uploads[1].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, 1};
  uploads[1].imageExtent = {4, 2, 1};
  test::vk_call("vkCmdCopyBufferToImage", gpu.command, upload.buffer, a.image, VK_IMAGE_LAYOUT_GENERAL, 2u,
                uploads);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_READ_BIT);
  // Rotate the slices: b = (blue, red, green).
  VkImageCopy copies[2]{};
  copies[0].srcSubresource = copies[0].dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  copies[0].srcOffset = {0, 0, 2};
  copies[0].extent = {8, 4, 1};
  copies[1].srcSubresource = copies[1].dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  copies[1].dstOffset = {0, 0, 1};
  copies[1].extent = {8, 4, 2};
  test::vk_call("vkCmdCopyImage", gpu.command, a.image, VK_IMAGE_LAYOUT_GENERAL, b.image, VK_IMAGE_LAYOUT_GENERAL,
                2u, copies);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_READ_BIT);
  VkBufferImageCopy reads[2]{};
  reads[0].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  reads[0].imageExtent = {8, 4, 3};
  reads[1].bufferOffset = 96;
  reads[1].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 1, 0, 1};
  reads[1].imageExtent = {4, 2, 1};
  test::vk_call("vkCmdCopyImageToBuffer", gpu.command, b.image, VK_IMAGE_LAYOUT_GENERAL, readback.buffer, 1u,
                &reads[0]);
  test::vk_call("vkCmdCopyImageToBuffer", gpu.command, a.image, VK_IMAGE_LAYOUT_GENERAL, readback.buffer, 1u,
                &reads[1]);
  reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(vulkan::raw_device_proc(gpu.device, "vkCmdCopyImageToBuffer"))(
      gpu.command, b.image, VK_IMAGE_LAYOUT_GENERAL, decoded.buffer, 1, &reads[0]);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  const int order[] = {2, 0, 1};
  auto* raw = static_cast<const std::uint8_t*>(readback.mapped);
  for (int z = 0; z < 3; ++z)
    for (int block = 0; block < 2; ++block) {
      CAPTURE(z);
      CHECK(std::memcmp(raw + (z * 2 + block) * 16, colors[order[z]]->data(), 16) == 0);
    }
  CHECK(std::memcmp(raw + 96, green.data(), 16) == 0);
  // Each host depth slice holds the decode of its own blocks.
  REQUIRE((texel_bytes == 8 || texel_bytes == 4));
  std::size_t mismatches = 0;
  for (int z = 0; z < 3; ++z)
    for (int texel = 0; texel < 32; ++texel)
      for (int c = 0; c < 4; ++c) {
        const bool lit = c == order[z] || c == 3;
        const auto index = (z * 32 + texel) * 4 + c;
        mismatches += texel_bytes == 8
                          ? static_cast<const std::uint8_t*>(decoded.mapped)[index] != (lit ? 255 : 0)
                          : static_cast<const std::uint8_t*>(decoded.mapped)[index] != (lit ? 255 : 0);
      }
  CHECK(mismatches == 0);
  // VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT: a slice viewed as a 2D image.
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = b.image;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = format;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, 1};
  VkImageView view{};
  REQUIRE(test::vk_call("vkCreateImageView", gpu.device, &vi, nullptr, &view) == VK_SUCCESS);
  test::vk_call("vkDestroyImageView", gpu.device, view, nullptr);
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
}

TEST_CASE("Vulkan emulated compressed LINEAR images are created and lay out their raw blocks") {
  struct ForceEmulation {
    ForceEmulation() { vulkan::force_texture_emulation(true); }
    ~ForceEmulation() { vulkan::force_texture_emulation(false); }
  } force;
  test::VulkanDevice gpu;
  // Creed: Rise to Glory (UE4) creates a 128x128 ASTC 8x8 transfer-only LINEAR
  // texture with 8 mips although the query reports linear unsupported, and
  // quits when creation fails.
  constexpr auto format = VK_FORMAT_ASTC_8x8_UNORM_BLOCK;
  constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  VkImageFormatProperties limits{};
  CHECK(static_cast<std::int32_t>(test::vk_call("vkGetPhysicalDeviceImageFormatProperties", gpu.physical, format,
                                                VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, usage, 0u, &limits)) ==
        VK_ERROR_FORMAT_NOT_SUPPORTED);
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.imageType = VK_IMAGE_TYPE_2D;
  ci.format = format;
  ci.extent = {128, 128, 1};
  ci.mipLevels = 8;
  ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.tiling = VK_IMAGE_TILING_LINEAR;
  ci.usage = usage;
  VkImage image{};
  REQUIRE(test::vk_call("vkCreateImage", gpu.device, &ci, nullptr, &image) == VK_SUCCESS);
  VkMemoryRequirements requirements{};
  test::vk_call("vkGetImageMemoryRequirements", gpu.device, image, &requirements);
  // Mip 1 (64x64) follows mip 0's 16x16 blocks; 8 blocks of 16 bytes per row.
  VkImageSubresource sub{VK_IMAGE_ASPECT_COLOR_BIT, 1, 0};
  VkSubresourceLayout layout{};
  test::vk_call("vkGetImageSubresourceLayout", gpu.device, image, &sub, &layout);
  CHECK(layout.offset == 16 * 16 * 16);
  CHECK(layout.rowPitch == 8 * 16);
  CHECK(layout.size == 8 * 8 * 16);
  sub.mipLevel = 7;  // 1x1: one block, the last bytes the image needs
  test::vk_call("vkGetImageSubresourceLayout", gpu.device, image, &sub, &layout);
  CHECK(layout.size == 16);
  CHECK(layout.offset + layout.size <= requirements.size);
  test::vk_call("vkDestroyImage", gpu.device, image, nullptr);
  // An OPTIMAL image's guest memory is never read or written (the blocks live
  // in the private source and decoded image): it reserves one alignment unit,
  // not a second copy of the texture in VRAM.
  ci.tiling = VK_IMAGE_TILING_OPTIMAL;
  ci.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
  REQUIRE(test::vk_call("vkCreateImage", gpu.device, &ci, nullptr, &image) == VK_SUCCESS);
  test::vk_call("vkGetImageMemoryRequirements", gpu.device, image, &requirements);
  CHECK(requirements.size <= std::max<VkDeviceSize>(requirements.alignment, 1));
  CHECK(requirements.size < 16 * 16 * 16);
  test::vk_call("vkDestroyImage", gpu.device, image, nullptr);
}

TEST_CASE("Vulkan maintenance4 and live compressed images report the same guest allocation") {
  struct ForceEmulation {
    ForceEmulation() { vulkan::force_texture_emulation(true); }
    ~ForceEmulation() { vulkan::force_texture_emulation(false); }
  } force;
  test::VulkanDevice gpu(false, false, false, true);
  for (auto tiling : {VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_TILING_LINEAR}) {
    CAPTURE(tiling);
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_ASTC_8x8_UNORM_BLOCK;
    ci.extent = {128, 128, 1};
    ci.mipLevels = 8;
    ci.arrayLayers = 2;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = tiling;
    ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (tiling == VK_IMAGE_TILING_OPTIMAL) {
      VkImageFormatProperties limits{};
      REQUIRE(test::vk_call("vkGetPhysicalDeviceImageFormatProperties", gpu.physical, ci.format, ci.imageType,
                            ci.tiling, ci.usage, ci.flags, &limits) == VK_SUCCESS);
      CHECK(limits.maxExtent.width >= ci.extent.width);
      CHECK(limits.maxMipLevels >= ci.mipLevels);
      CHECK(limits.maxArrayLayers >= ci.arrayLayers);
      CHECK(limits.sampleCounts == VK_SAMPLE_COUNT_1_BIT);
    }
    VkDeviceImageMemoryRequirements query{VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS};
    query.pCreateInfo = &ci;
    VkMemoryDedicatedRequirements dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    dedicated.requiresDedicatedAllocation = dedicated.prefersDedicatedAllocation = VK_TRUE;
    VkMemoryRequirements2 before{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
    before.pNext = &dedicated;
    test::vk_call("vkGetDeviceImageMemoryRequirements", gpu.device, &query, &before);
    CHECK_FALSE(dedicated.requiresDedicatedAllocation);
    CHECK_FALSE(dedicated.prefersDedicatedAllocation);

    VkImage image{};
    REQUIRE(test::vk_call("vkCreateImage", gpu.device, &ci, nullptr, &image) == VK_SUCCESS);
    VkMemoryRequirements after{};
    test::vk_call("vkGetImageMemoryRequirements", gpu.device, image, &after);
    CHECK(before.memoryRequirements.size == after.size);
    CHECK(before.memoryRequirements.alignment == after.alignment);
    CHECK(before.memoryRequirements.memoryTypeBits == after.memoryTypeBits);
    test::vk_call("vkDestroyImage", gpu.device, image, nullptr);
  }
}

TEST_CASE("Vulkan emulated compressed images accept input-attachment usage") {
  struct ForceEmulation {
    ForceEmulation() { vulkan::force_texture_emulation(true); }
    ~ForceEmulation() { vulkan::force_texture_emulation(false); }
  } force;
  test::VulkanDevice gpu;
  // The Climb (CryEngine) creates its ETC2 textures with input-attachment
  // usage and mutable format, and crashes when creation fails.
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  ci.imageType = VK_IMAGE_TYPE_2D;
  ci.format = VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK;
  ci.extent = {32, 32, 1};
  ci.mipLevels = 4;
  ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.tiling = VK_IMAGE_TILING_OPTIMAL;
  ci.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
             VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
  VkImage image{};
  REQUIRE(test::vk_call("vkCreateImage", gpu.device, &ci, nullptr, &image) == VK_SUCCESS);
  test::vk_call("vkDestroyImage", gpu.device, image, nullptr);
}

TEST_CASE("Vulkan views of emulated images created before the guest binds memory") {
  for (int compression : {0, 1}) {
    CAPTURE(compression);
    HostHooks hooks;
    EmulatedTextures force(compression);
    test::VulkanDevice gpu;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK;
    ci.extent = {32, 32, 1};
    ci.mipLevels = 4;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    VkImage image{};
    REQUIRE(test::vk_call("vkCreateImage", gpu.device, &ci, nullptr, &image) == VK_SUCCESS);
    HostHooks::watched_image = image;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = ci.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 4, 0, 1};
    VkImageView view{};
    // A failed private bind must leave the image available for retry.
    HostHooks::refuse_image_bind = true;
    CHECK(static_cast<std::int32_t>(test::vk_call("vkCreateImageView", gpu.device, &vi, nullptr, &view)) ==
          VK_ERROR_OUT_OF_DEVICE_MEMORY);
    HostHooks::refuse_image_bind = false;
    REQUIRE(test::vk_call("vkCreateImageView", gpu.device, &vi, nullptr, &view) == VK_SUCCESS);
    CHECK(HostHooks::image_binds == 1);
    VkMemoryRequirements req{};
    test::vk_call("vkGetImageMemoryRequirements", gpu.device, image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = gpu.memory_type(req.memoryTypeBits, 0);
    VkDeviceMemory memory{};
    REQUIRE(test::vk_call("vkAllocateMemory", gpu.device, &ai, nullptr, &memory) == VK_SUCCESS);
    VkBindImageMemoryInfo bind{VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO};
    bind.image = image;
    bind.memory = memory;
    if (compression)
      CHECK(test::vk_call("vkBindImageMemory2", gpu.device, 1u, &bind) == VK_SUCCESS);
    else
      CHECK(test::vk_call("vkBindImageMemory", gpu.device, image, memory, 0ull) == VK_SUCCESS);
    CHECK(static_cast<std::int32_t>(test::vk_call("vkBindImageMemory", gpu.device, image, memory, 0ull)) ==
          VK_ERROR_VALIDATION_FAILED);
    CHECK(HostHooks::image_binds == 1);
    test::vk_call("vkDestroyImageView", gpu.device, view, nullptr);
    test::vk_call("vkDestroyImage", gpu.device, image, nullptr);
    test::vk_call("vkFreeMemory", gpu.device, memory, nullptr);
  }
}

TEST_CASE("Vulkan views of emulated input-attachment images, decoded and as BC7") {
  for (int compression : {0, 1}) {
    CAPTURE(compression);
    EmulatedTextures force(compression);
    test::VulkanDevice gpu;
    // The Climb then views each texture as its own and its sRGB/UNORM sibling
    // format, and the driver crashed in vkCreateImageView.
    for (auto format : {VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
                        VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK, VK_FORMAT_ASTC_4x4_SRGB_BLOCK}) {
      CAPTURE(int(format));
      test::VulkanImage texture(gpu, format, 32, 32, 4, 1, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, nullptr, 1,
                                VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT);
      const auto info = vulkan::texture_format(format);
      const VkFormat sibling = info.decoded == VK_FORMAT_R8G8B8A8_SRGB ? VkFormat(format - 1) : VkFormat(format + 1);
      for (auto view_format : {format, sibling})
        for (VkImageUsageFlags usage : {VkImageUsageFlags(0), VkImageUsageFlags(VK_IMAGE_USAGE_SAMPLED_BIT),
                                        VkImageUsageFlags(VK_IMAGE_USAGE_SAMPLED_BIT |
                                                          VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT)}) {
          CAPTURE(int(view_format));
          CAPTURE(usage);
          VkImageViewUsageCreateInfo view_usage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, nullptr, usage};
          VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
          vi.pNext = usage ? &view_usage : nullptr;
          vi.image = texture.image;
          vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
          vi.format = view_format;
          vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 4, 0, 1};
          VkImageView view{};
          REQUIRE(test::vk_call("vkCreateImageView", gpu.device, &vi, nullptr, &view) == VK_SUCCESS);
          test::vk_call("vkDestroyImageView", gpu.device, view, nullptr);
        }
    }
  }
}

TEST_CASE("Vulkan texture decode refused memory skips that texture, logs the limit and recovers") {
  struct Force {
    Force() { vulkan::force_texture_emulation(true); vulkan::force_texture_compression(0); }
    ~Force() {
      vulkan::fail_texture_allocations(-1);
      vulkan::force_texture_compression(-1);
      vulkan::force_texture_emulation(false);
    }
  } force;
  test::VulkanDevice gpu;
  constexpr auto format = VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
  // An ASTC UNORM16 void-extent block: opaque red.
  const std::array<std::uint8_t, 16> red{0xfc, 0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                         0xff, 0xff, 0,    0,    0,    0,    0xff, 0xff};
  test::VulkanImage texture(gpu, format, 8, 4);
  test::VulkanBuffer upload(gpu, 32), decoded(gpu, 8 * 4 * 8);
  std::memcpy(upload.mapped, red.data(), 16);
  std::memcpy(static_cast<std::uint8_t*>(upload.mapped) + 16, red.data(), 16);
  VkBufferImageCopy copy{};
  copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  copy.imageExtent = {8, 4, 1};
  // RE4 on an 8 GB card: every pool allocation is refused, in VRAM and in
  // system memory, before and after the spare memory is given back. The
  // upload is left out with a warning; recording and submission succeed.
  alloc_failure::reset_counts();
  vulkan::fail_texture_allocations(1 << 20);
  gpu.begin();
  texture.transition();
  test::vk_call("vkCmdCopyBufferToImage", gpu.command, upload.buffer, texture.image, VK_IMAGE_LAYOUT_GENERAL, 1u,
                &copy);
  gpu.submit();
  CHECK(alloc_failure::counts().reports > 0);
  CHECK(vulkan::texture_memory_refused());
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  // The next upload changes just the left block. Recovery must also
  // restore the red right block from the earlier compressed shadow.
  vulkan::fail_texture_allocations(-1);
  alloc_failure::reset_counts();
  auto green = red;
  green[8] = green[9] = 0;
  green[10] = green[11] = 255;
  std::memcpy(upload.mapped, green.data(), green.size());
  auto update = copy;
  update.imageExtent.width = 4;
  gpu.begin();
  test::vk_call("vkCmdCopyBufferToImage", gpu.command, upload.buffer, texture.image, VK_IMAGE_LAYOUT_GENERAL, 1u,
                &update);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_TRANSFER_READ_BIT);
  reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(vulkan::raw_device_proc(gpu.device, "vkCmdCopyImageToBuffer"))(
      gpu.command, texture.image, VK_IMAGE_LAYOUT_GENERAL, decoded.buffer, 1, &copy);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  CHECK(alloc_failure::counts().reports == 0);
  const auto storage = vulkan::texture_storage(format, false, {});
  REQUIRE(storage.planes().size() == 1);
  if (storage.planes()[0].texel_bytes == 4) {
    const auto* texels = static_cast<const std::uint8_t*>(decoded.mapped);
    for (int texel = 0; texel < 32; ++texel) {
      CAPTURE(texel);
      const bool left = texel % 8 < 4;
      CHECK(texels[texel * 4] == (left ? 0 : 255));
      CHECK(texels[texel * 4 + 1] == (left ? 255 : 0));
      CHECK(texels[texel * 4 + 3] == 255);
    }
  }
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
}

// SwiftShader (the suites' GPU) samples ASTC LDR, as the Steam Frame's Turnip,
// Intel's iGPUs and Android headsets do; desktop NVIDIA and AMD do not.
TEST_CASE("Vulkan native ASTC passes through; an image the host refuses is decoded and copies keep the blocks") {
  test::VulkanDevice gpu;
  if (!native_astc(gpu.physical)) {
    MESSAGE("the host GPU has no native ASTC; the decoded path is covered elsewhere");
    return;
  }
  constexpr auto format = VK_FORMAT_ASTC_8x8_UNORM_BLOCK;
  // The guest sees the host's own format properties and feature.
  VkFormatProperties host{}, guest{};
  reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
      vulkan::raw_physical_proc(gpu.physical, "vkGetPhysicalDeviceFormatProperties"))(gpu.physical, format, &host);
  test::vk_call("vkGetPhysicalDeviceFormatProperties", gpu.physical, format, &guest);
  CHECK(guest.optimalTilingFeatures == host.optimalTilingFeatures);
  CHECK(guest.linearTilingFeatures == host.linearTilingFeatures);
  CHECK(guest.bufferFeatures == host.bufferFeatures);
  VkPhysicalDeviceFeatures features{};
  test::vk_call("vkGetPhysicalDeviceFeatures", gpu.physical, &features);
  CHECK(features.textureCompressionASTC_LDR == VK_TRUE);

  // An optimal sampled image is the host's: no decoded planes.
  test::VulkanImage native(gpu, format, 64, 64);
  CHECK(vulkan::emulated_texture_planes(native.image).empty());

  // A shape the host refuses: LINEAR (Creed: Rise to Glory's transfer-only
  // texture), else a 3D image of 2D blocks.
  auto raw_query = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
      vulkan::raw_physical_proc(gpu.physical, "vkGetPhysicalDeviceImageFormatProperties"));
  constexpr VkImageUsageFlags transfer = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  constexpr VkImageUsageFlags sampled = transfer | VK_IMAGE_USAGE_SAMPLED_BIT;
  VkImageFormatProperties limits{};
  const bool linear_refused = raw_query(gpu.physical, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, transfer, 0,
                                        &limits) != VK_SUCCESS;
  const bool volume_refused = raw_query(gpu.physical, format, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL, sampled, 0,
                                        &limits) != VK_SUCCESS;
  MESSAGE("host refuses LINEAR ASTC: " << linear_refused << ", 3D ASTC: " << volume_refused);
  if (volume_refused) {
    // Answered as the decoder serves it, so the guest may create it.
    CHECK(test::vk_call("vkGetPhysicalDeviceImageFormatProperties", gpu.physical, format, VK_IMAGE_TYPE_3D,
                        VK_IMAGE_TILING_OPTIMAL, sampled, 0u, &limits) == VK_SUCCESS);
    CHECK(limits.sampleCounts == VK_SAMPLE_COUNT_1_BIT);
  }
  // A host that accepts both (SwiftShader) is taken to refuse LINEAR, as most GPUs do.
  struct RefuseLinear {
    bool on;
    explicit RefuseLinear(bool on) : on(on) { if (on) vulkan::force_linear_compressed_refusal(true); }
    ~RefuseLinear() { if (on) vulkan::force_linear_compressed_refusal(false); }
  } refuse_linear(!linear_refused && !volume_refused);
  const bool linear = linear_refused || refuse_linear.on;
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.imageType = linear ? VK_IMAGE_TYPE_2D : VK_IMAGE_TYPE_3D;
  ci.format = format;
  ci.extent = {64, 64, linear ? 1u : 2u};
  ci.mipLevels = 1;
  ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.tiling = linear ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL;
  ci.usage = linear ? transfer : sampled;
  VkImage refused{};
  REQUIRE(test::vk_call("vkCreateImage", gpu.device, &ci, nullptr, &refused) == VK_SUCCESS);
  CHECK(!vulkan::emulated_texture_planes(refused).empty());
  VkMemoryRequirements requirements{};
  test::vk_call("vkGetImageMemoryRequirements", gpu.device, refused, &requirements);
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = requirements.size;
  ai.memoryTypeIndex = gpu.memory_type(requirements.memoryTypeBits, 0);
  VkDeviceMemory memory{};
  REQUIRE(test::vk_call("vkAllocateMemory", gpu.device, &ai, nullptr, &memory) == VK_SUCCESS);
  REQUIRE(test::vk_call("vkBindImageMemory", gpu.device, refused, memory, 0ull) == VK_SUCCESS);

  constexpr VkDeviceSize slice = 8 * 8 * 16;  // 64x64 texels of 8x8 blocks
  test::VulkanBuffer upload(gpu, 2 * slice), readback(gpu, 2 * slice);
  std::mt19937 random(171);
  auto* bytes = static_cast<std::uint8_t*>(upload.mapped);
  for (VkDeviceSize i = 0; i < 2 * slice; ++i) bytes[i] = static_cast<std::uint8_t>(random());
  std::memset(readback.mapped, 0, 2 * slice);

  gpu.begin();
  native.transition();
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = refused;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  test::vk_call("vkCmdPipelineBarrier", gpu.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0u, 0u, nullptr, 0u, nullptr, 1u, &b);
  const auto after_transfer = [&] {
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
  };
  // Slice 0 of the upload goes into the decoded image, then into the native one.
  VkBufferImageCopy to_refused{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {64, 64, 1}};
  test::vk_call("vkCmdCopyBufferToImage", gpu.command, upload.buffer, refused, VK_IMAGE_LAYOUT_GENERAL, 1u,
                &to_refused);
  after_transfer();
  VkImageCopy across{{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                     {0, 0, 0}, {64, 64, 1}};
  test::vk_call("vkCmdCopyImage", gpu.command, refused, VK_IMAGE_LAYOUT_GENERAL, native.image,
                VK_IMAGE_LAYOUT_GENERAL, 1u, &across);
  after_transfer();
  VkBufferImageCopy from_native{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {64, 64, 1}};
  test::vk_call("vkCmdCopyImageToBuffer", gpu.command, native.image, VK_IMAGE_LAYOUT_GENERAL, readback.buffer, 1u,
                &from_native);
  after_transfer();
  // Slice 1 goes into the native image, then into the decoded one (its second
  // depth slice when 3D), and back out of the decoded image's blocks.
  VkBufferImageCopy to_native{slice, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {64, 64, 1}};
  test::vk_call("vkCmdCopyBufferToImage", gpu.command, upload.buffer, native.image, VK_IMAGE_LAYOUT_GENERAL, 1u,
                &to_native);
  after_transfer();
  across.dstOffset.z = linear ? 0 : 1;
  test::vk_call("vkCmdCopyImage", gpu.command, native.image, VK_IMAGE_LAYOUT_GENERAL, refused,
                VK_IMAGE_LAYOUT_GENERAL, 1u, &across);
  after_transfer();
  VkBufferImageCopy from_refused{slice, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, linear ? 0 : 1},
                                 {64, 64, 1}};
  test::vk_call("vkCmdCopyImageToBuffer", gpu.command, refused, VK_IMAGE_LAYOUT_GENERAL, readback.buffer, 1u,
                &from_refused);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  CHECK(std::memcmp(readback.mapped, upload.mapped, slice) == 0);
  CHECK(std::memcmp(static_cast<std::uint8_t*>(readback.mapped) + slice, bytes + slice, slice) == 0);
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  test::vk_call("vkDestroyImage", gpu.device, refused, nullptr);
  test::vk_call("vkFreeMemory", gpu.device, memory, nullptr);
}

TEST_CASE("Vulkan ASTC decode override: forced decoding hides the host's ASTC") {
  test::VulkanDevice gpu;
  if (!native_astc(gpu.physical)) {
    MESSAGE("the host GPU has no native ASTC");
    return;
  }
  struct ForceDecode {
    ForceDecode() { vulkan::force_texture_emulation(true); }
    ~ForceDecode() { vulkan::force_texture_emulation(false); }
  } force;
  constexpr auto format = VK_FORMAT_ASTC_8x8_UNORM_BLOCK;
  VkFormatProperties guest{};
  test::vk_call("vkGetPhysicalDeviceFormatProperties", gpu.physical, format, &guest);
  CHECK(guest.linearTilingFeatures == 0);
  CHECK(guest.bufferFeatures == 0);
  test::VulkanImage decoded(gpu, format, 64, 64);
  CHECK(!vulkan::emulated_texture_planes(decoded.image).empty());
}

TEST_SUITE_END();

TEST_CASE("VENTURE_NATIVE_ASTC: off values force decoding, anything else keeps the host's ASTC") {
  CHECK(gfx::native_astc_setting(nullptr));
  CHECK(gfx::native_astc_setting(""));
  CHECK(gfx::native_astc_setting("1"));
  CHECK(gfx::native_astc_setting("on"));
  for (const char* off : {"0", "off", "false", "never"}) CHECK_FALSE(gfx::native_astc_setting(off));
}


TEST_CASE("Vulkan companion filter keeps every aligned image until the registry empties") {
  vulkan::CompanionFilter filter;
  const auto image = [](std::uintptr_t i) { return reinterpret_cast<VkImage>(i << 12); };
  CHECK(filter.empty());
  for (unsigned i = 1; i <= 1024; ++i) filter.add(image(i));
  CHECK_FALSE(filter.empty());
  for (unsigned i = 1; i <= 1024; ++i) CHECK(filter.may_contain(image(i)));
  filter.clear();
  CHECK(filter.empty());
  for (unsigned i = 1; i <= 1024; ++i) CHECK_FALSE(filter.may_contain(image(i)));
  filter.add(image(1));
  CHECK(filter.may_contain(image(1)));
  CHECK_FALSE(filter.may_contain(image(2)));
}

TEST_CASE("Vulkan barriers on a null image are dropped; the rest of the barrier still records") {
  // The Climb transitions the foveation image VrApi answered with no image, in
  // an all-commands barrier: the NVIDIA driver faulted on the null handle.
  test::VulkanDevice gpu(true);
  gpu.begin();
  VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
  memory.srcAccessMask = memory.dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
  VkImageMemoryBarrier null_image{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  null_image.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  null_image.newLayout = VK_IMAGE_LAYOUT_FRAGMENT_DENSITY_MAP_OPTIMAL_EXT;
  null_image.srcQueueFamilyIndex = null_image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  null_image.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2};
  test::vk_call("vkCmdPipelineBarrier", gpu.command, VkPipelineStageFlags(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT),
                VkPipelineStageFlags(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT), VkDependencyFlags(0), 1u, &memory, 0u,
                static_cast<const VkBufferMemoryBarrier*>(nullptr), 1u, &null_image);
  VkImageMemoryBarrier2 null_image2{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  null_image2.srcStageMask = null_image2.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  null_image2.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  null_image2.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  null_image2.srcQueueFamilyIndex = null_image2.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  null_image2.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  dependency.imageMemoryBarrierCount = 1;
  dependency.pImageMemoryBarriers = &null_image2;
  test::vk_call("vkCmdPipelineBarrier2", gpu.command, &dependency);
  gpu.submit();
}
TEST_CASE("Vulkan synchronization2 retains buffer dependencies when filtering a later event's image") {
  test::VulkanDevice gpu(true);
  test::VulkanBuffer input(gpu, 16), middle(gpu, 16), output(gpu, 16);
  VkEventCreateInfo create{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
  VkEvent events[2]{};
  for (auto& event : events)
    REQUIRE(test::vk_call("vkCreateEvent", gpu.device, &create, nullptr, &event) == VK_SUCCESS);
  VkBufferMemoryBarrier2 buffer{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
  buffer.srcStageMask = buffer.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  buffer.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  buffer.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
  buffer.srcQueueFamilyIndex = buffer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  buffer.buffer = input.buffer;
  buffer.size = 16;
  VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  info.bufferMemoryBarrierCount = 1;
  info.pBufferMemoryBarriers = &buffer;
  gpu.begin();
  test::vk_call("vkCmdFillBuffer", gpu.command, input.buffer, 0ull, 16ull, 0x715ac37bu);
  test::vk_call("vkCmdPipelineBarrier2", gpu.command, &info);
  VkBufferCopy copy{0, 0, 16};
  test::vk_call("vkCmdCopyBuffer", gpu.command, input.buffer, middle.buffer, 1u, &copy);

  buffer.buffer = middle.buffer;
  buffer.size = 8;
  auto second = buffer;
  second.offset = 8;
  VkDependencyInfo waits[]{info, info};
  waits[1].pBufferMemoryBarriers = &second;
  VkImageMemoryBarrier2 absent{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  absent.srcStageMask = absent.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
  absent.srcQueueFamilyIndex = absent.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  absent.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  absent.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  waits[1].imageMemoryBarrierCount = 1;
  waits[1].pImageMemoryBarriers = &absent;
  for (unsigned i = 0; i < 2; ++i)
    test::vk_call("vkCmdSetEvent2", gpu.command, events[i], &waits[i]);
  test::vk_call("vkCmdWaitEvents2", gpu.command, 2u, events, waits);
  test::vk_call("vkCmdCopyBuffer", gpu.command, middle.buffer, output.buffer, 1u, &copy);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  for (unsigned i = 0; i < 4; ++i) CHECK(static_cast<std::uint32_t*>(output.mapped)[i] == 0x715ac37bu);
  for (auto event : events) test::vk_call("vkDestroyEvent", gpu.device, event, nullptr);
}
TEST_CASE("Vulkan density views of a null image get a full-density image; other null views are refused") {
  test::VulkanDevice gpu;
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = VK_NULL_HANDLE;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  vi.format = VK_FORMAT_R8G8_UNORM;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2};
  VkImageView view{};
  REQUIRE(test::vk_call("vkCreateImageView", gpu.device, &vi, nullptr, &view) == VK_SUCCESS);
  CHECK(view != VK_NULL_HANDLE);
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, 1};
  VkImageView second{};
  REQUIRE(test::vk_call("vkCreateImageView", gpu.device, &vi, nullptr, &second) == VK_SUCCESS);
  test::vk_call("vkDestroyImageView", gpu.device, second, nullptr);
  test::vk_call("vkDestroyImageView", gpu.device, view, nullptr);
  vi.format = VK_FORMAT_R8G8B8A8_UNORM;
  VkImageView refused{};
  CHECK(test::vk_call("vkCreateImageView", gpu.device, &vi, nullptr, &refused) == VK_ERROR_INITIALIZATION_FAILED);
  CHECK(refused == VK_NULL_HANDLE);
}
namespace guest_compute {
#include "vulkan_texture_guest_compute.comp.inc"
}
namespace {
// Texture decodes and BC7 encodes recorded so far, and the passes in submissions the driver accepted,
// from the device-fault census.
struct PassCensus {
  unsigned long long decodes = 0, encodes = 0, submitted = 0;
};
PassCensus recorded_texture_passes() {
  const auto census = vulkan::texture_pass_census();
  PassCensus counts;
  const auto at = census.find("recorded ");
  REQUIRE(at != std::string::npos);
  REQUIRE(std::sscanf(census.c_str() + at, "recorded %llu texture decodes, %llu BC7 encodes", &counts.decodes,
                      &counts.encodes) == 2);
  const auto submitted = census.find("; ", at);
  REQUIRE(submitted != std::string::npos);
  REQUIRE(std::sscanf(census.c_str() + submitted, "; %llu in submissions the driver accepted", &counts.submitted) == 1);
  return counts;
}
}  // namespace
TEST_CASE("Vulkan tags private AMD texture pipelines by the enabled host layout") {
  HostHooks hooks;
  HostHooks::watch_layout = HostHooks::simulate_navi48 = true;
  std::vector<const char*> names;
  std::optional<std::uint32_t> expected = 0;
  SUBCASE("Base layout also excludes untagged cache entries") {}
  SUBCASE("Optional host libraries count if the device accepted them") {
    HostHooks::allow_libraries = true;
  }
  SUBCASE("A pipeline library dependency alone does not shift inputs") {
    names = {VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME};
  }
  SUBCASE("Dynamic vertex input on the descriptor path") {
    HostHooks::hide_addresses = true;
    names = {VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME};
    expected = 1;
  }
  SUBCASE("Graphics pipeline library on AMDVLK with the original workgroups") {
    HostHooks::driver = VK_DRIVER_ID_AMD_OPEN_SOURCE;
    names = {VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME, VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME};
    expected = 1;
  }
  SUBCASE("Both extensions reserve one word") {
    names = {VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME, VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME,
             VK_EXT_GRAPHICS_PIPELINE_LIBRARY_EXTENSION_NAME};
    expected = 1;
  }
  SUBCASE("Transform feedback reserves a separate word") {
    names = {VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME};
    expected = 2;
  }
  SUBCASE("Transform feedback with dynamic vertex input") {
    names = {VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME, VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME};
    expected = 3;
  }
  SUBCASE("Other AMD devices with the original workgroups also need a key") {
    HostHooks::device_id = 0x744c;
    names = {VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME};
    expected = 1;
  }
  SUBCASE("RADV keeps its original key") {
    HostHooks::driver = VK_DRIVER_ID_MESA_RADV;
    names = {VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME};
    expected.reset();
  }
  test::VulkanDevice gpu(false, false, false, false, VK_API_VERSION_1_1, false, names);
  if (HostHooks::allow_libraries && gfx::pipeline_libraries_enabled(gpu.device)) expected = 1;
  VkPhysicalDeviceProperties props{};
  test::vk_call("vkGetPhysicalDeviceProperties", gpu.physical, &props);
  if (props.apiVersion < VK_API_VERSION_1_3) expected.reset();
  const auto pipeline = vulkan::wait_texture_pipeline(gpu.device);
  REQUIRE(pipeline != VK_NULL_HANDLE);
  REQUIRE(HostHooks::observed_pipeline == pipeline);
  CHECK(HostHooks::layout_tag == expected);
}

TEST_CASE("Vulkan selects 32-thread texture workgroups per device and covers all 64 ASTC weights") {
  HostHooks hooks;
  HostHooks::simulate_navi48 = true;
  bool enabled = true;
  std::uint32_t api = VK_API_VERSION_1_1;
  SUBCASE("32-thread groups") {}
  SUBCASE("No compute support") { HostHooks::subgroup_stages = VK_SHADER_STAGE_FRAGMENT_BIT; enabled = false; }
  SUBCASE("64-only device") { HostHooks::min_subgroup = 64; enabled = false; }
  SUBCASE("Different GPU") { HostHooks::device_id = 0x744c; enabled = false; }
  SUBCASE("Different driver") { HostHooks::driver = VK_DRIVER_ID_MESA_RADV; enabled = false; }
  SUBCASE("Vulkan 1.0 instance") { api = VK_API_VERSION_1_0; enabled = false; }
  test::VulkanDevice gpu(false, false, false, false, api);
  VkPhysicalDeviceProperties props{};
  test::vk_call("vkGetPhysicalDeviceProperties", gpu.physical, &props);
  enabled = enabled && props.apiVersion >= VK_API_VERSION_1_3;
  REQUIRE(vulkan::texture_pipeline_options(gpu.device).small_groups == enabled);
  if (!enabled) return;
  // Mode 0x544 has an 8x8 grid of one-bit weights and one partition.
  // Distinct upper/lower halves expose missing or repeated second trips.
  // The 12x12 case also needs five trips through the texel loop.
  const std::vector<std::uint8_t> block{
      0x44, 0x05, 0, 0xfe, 1, 0, 0, 0, 0xfa, 0x03, 0xff, 0xa3, 0x51, 0x77, 0x02, 0x1e};
  astc_mismatches(gpu, vulkan::texture_format(VK_FORMAT_ASTC_8x8_UNORM_BLOCK), ASTCENC_PRF_LDR, block, 8, 8);
  astc_mismatches(gpu, vulkan::texture_format(VK_FORMAT_ASTC_12x12_SFLOAT_BLOCK), ASTCENC_PRF_HDR, block, 11, 12);
}

TEST_CASE("Vulkan standalone BC7 dispatch covers a clipped second row of 32-thread workgroups") {
  HostHooks hooks;
  HostHooks::simulate_navi48 = true;
  test::VulkanDevice gpu;
  constexpr unsigned width = 33, height = 17, blocks = 9 * 5;
  test::VulkanBuffer source(gpu, width * height * 4), encoded(gpu, blocks * 16);
  std::memset(source.mapped, 255, source.size);
  std::memset(encoded.mapped, 0, encoded.size);
  gpu.begin();
  auto resources = vulkan::record_encode_bc7(gpu.device, gpu.command, source.buffer, source.size, encoded.buffer,
                                             encoded.size, width, height);
  gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  for (unsigned block = 0; block < blocks; ++block) {
    CAPTURE(block);
    const auto texels = decode_bc7_mode6(static_cast<const std::uint8_t*>(encoded.mapped) + block * 16);
    CHECK(std::ranges::all_of(texels, [](auto c) { return c == 255; }));
  }
}

TEST_CASE("Vulkan partial texture updates cover whole source and BC7 blocks for every ASTC footprint") {
  for (int value = VK_FORMAT_ASTC_4x4_UNORM_BLOCK; value <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK; ++value) {
    const auto format = vulkan::texture_format(static_cast<VkFormat>(value));
    REQUIRE(format);
    constexpr VkExtent3D mip{137, 67, 1};
    CAPTURE(value);
    for (auto y = 0u; y < mip.height; y += format.height) {
      for (auto x = 0u; x < mip.width; x += format.width) {
        const VkExtent3D change{std::min(format.width, mip.width - x), std::min(format.height, mip.height - y), 1};
        const VkOffset3D origin{int(x), int(y), 0};
        auto pixels = vulkan::decode_window(format, false, mip, origin, change);
        CHECK(pixels.offset.x == origin.x);
        CHECK(pixels.offset.y == origin.y);
        CHECK(pixels.extent.width == change.width);
        CHECK(pixels.extent.height == change.height);
        auto bc = vulkan::decode_window(format, true, mip, origin, change);
        auto axis = [](unsigned first, unsigned length, unsigned update, unsigned size, unsigned block, unsigned end) {
          const auto last = first + length;
          return first <= update && first % block == 0 && first % 4 == 0 && last >= update + size &&
                 (last == end || (last < end && last % block == 0 && last % 4 == 0)) && length <= 20;
        };
        CHECK(axis(bc.offset.x, bc.extent.width, x, change.width, format.width, mip.width));
        CHECK(axis(bc.offset.y, bc.extent.height, y, change.height, format.height, mip.height));
      }
    }
  }
}

TEST_CASE("Vulkan partial texture updates match whole ASTC decodes at interior and clipped BC7 edges") {
  HostHooks hooks;
  SUBCASE("Default upload bindings") {}
  SUBCASE("Navi 48") { HostHooks::simulate_navi48 = true; }
  SUBCASE("Pooled descriptors") { HostHooks::hide_addresses = HostHooks::hide_push_descriptors = true; }
  test::VulkanDevice gpu;
  const auto* value = std::getenv("VENTURE_VK_PARTIAL_DECODE");
  const bool partial = !value || std::string_view(value) != "0";
  constexpr unsigned width = 131, height = 77, cols = 22, rows = 13, bytes = cols * rows * 16;
  constexpr unsigned full = width * height;
  const auto format = vulkan::texture_format(VK_FORMAT_ASTC_6x6_UNORM_BLOCK);
  // Adjacent changes straddle the same BC7 block. Include right/bottom
  // clipped blocks and an image-to-image copy into the final corner.
  constexpr unsigned updates[][2]{{0, 0}, {1, 0}, {6, 4}, {7, 4}, {11, 5}, {19, 6}, {3, 11}, {0, 12},
                                  {13, 7}, {18, 2}, {20, 3}, {21, 2}, {14, 12}, {21, 11}, {20, 12}, {21, 12}};
  test::VulkanBuffer input(gpu, bytes * 2), output(gpu, full * 4), reference(gpu, full * 4), raw(gpu, bytes);
  auto* original = static_cast<std::uint8_t*>(input.mapped);
  auto* final = original + bytes;
  auto block = [](std::uint8_t* dst, unsigned color) {
    std::uint8_t bits[16]{0xfc, 0xfd, 255, 255, 255, 255, 255, 255, 0, 0, 0, 0, 0, 0, 255, 255};
    bits[8 + color * 2] = bits[9 + color * 2] = 255;
    std::memcpy(dst, bits, 16);
  };
  for (unsigned i = 0; i < cols * rows; ++i) block(original + i * 16, i % 2);
  std::memcpy(final, original, bytes);
  for (auto [x, y] : updates) block(final + (x + cols * y) * 16, 2);
  auto read = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(vulkan::raw_device_proc(gpu.device, "vkCmdCopyImageToBuffer"));
  REQUIRE(read);
  for (int compression : {0, 1}) {
    CAPTURE(compression);
    EmulatedTextures force(compression);
    test::VulkanImage incremental(gpu, format.compressed, width, height);
    test::VulkanImage complete(gpu, format.compressed, width, height);
    VkBufferImageCopy whole{};
    whole.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    whole.imageExtent = {width, height, 1};
    const auto upload = [&](VkImage image, const VkBufferImageCopy& copy) {
      test::vk_call("vkCmdCopyBufferToImage", gpu.command, input.buffer, image, VK_IMAGE_LAYOUT_GENERAL, 1u, &copy);
    };
    auto reset = [&] { REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS); };
    gpu.begin();
    incremental.transition();
    complete.transition();
    upload(incremental.image, whole);
    auto ref = whole;
    ref.bufferOffset = bytes;
    HostHooks::measured = gpu.command;
    HostHooks::groups = HostHooks::texels = 0;
    upload(complete.image, ref);
    HostHooks::measured = VK_NULL_HANDLE;
    const auto full_groups = HostHooks::groups;
    REQUIRE(HostHooks::texels == full);
    const bool bc7 = full_groups > cols * rows;
    const unsigned tile_height = vulkan::texture_pipeline_options(gpu.device).small_groups ? 16 : 32;
    CHECK(full_groups == cols * rows + (bc7 ? 5 * ((height + tile_height - 1) / tile_height) : 0));
    if (!compression) CHECK_FALSE(bc7);
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    gpu.submit();
    reset();

    std::uint64_t expected_texels{}, expected_groups{};
    gpu.begin();
    HostHooks::measured = gpu.command;
    HostHooks::groups = HostHooks::texels = 0;
    for (auto [x, y] : updates) {
      VkBufferImageCopy copy = whole;
      copy.bufferOffset = bytes + (x + y * cols) * 16;
      copy.imageOffset = {int(x * 6), int(y * 6), 0};
      copy.imageExtent = {std::min(6u, width - x * 6), std::min(6u, height - y * 6), 1};
      if (x == cols - 1 && y == rows - 1) {
        VkImageCopy image{copy.imageSubresource, copy.imageOffset, copy.imageSubresource, copy.imageOffset, copy.imageExtent};
        test::vk_call("vkCmdCopyImage", gpu.command, complete.image, VK_IMAGE_LAYOUT_GENERAL, incremental.image,
                      VK_IMAGE_LAYOUT_GENERAL, 1u, &image);
      } else upload(incremental.image, copy);
      // Independent reference. One 6x6 source block, or the enclosing
      // 2x2 group of source blocks for a BC7 destination.
      const unsigned w = !partial ? width : bc7 ? std::min(12u, width - x / 2 * 12) : copy.imageExtent.width;
      const unsigned h = !partial ? height : bc7 ? std::min(12u, height - y / 2 * 12) : copy.imageExtent.height;
      expected_texels += w * h;
      expected_groups += ((w + 5) / 6) * ((h + 5) / 6);
      if (bc7) expected_groups += ((w + 31) / 32) * ((h + tile_height - 1) / tile_height);
    }
    HostHooks::measured = VK_NULL_HANDLE;
    const auto start = std::chrono::steady_clock::now();
    gpu.submit();
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
    reset();
    MESSAGE("16 updates, ", std::string(bc7 ? "BC7" : "RGBA8"), std::string(partial ? " partial" : " full"), ", ",
            HostHooks::groups, " compute groups, ", HostHooks::texels, " copied texels, submit to idle ", us.count(), " us");
    CHECK(HostHooks::groups == expected_groups);
    CHECK(HostHooks::texels == expected_texels);
    if (partial) CHECK(HostHooks::texels < std::size(updates) * full / 50);

    std::memset(output.mapped, 0, output.size);
    std::memset(reference.mapped, 0, reference.size);
    gpu.begin();
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_TRANSFER_READ_BIT);
    read(gpu.command, incremental.image, VK_IMAGE_LAYOUT_GENERAL, output.buffer, 1, &whole);
    read(gpu.command, complete.image, VK_IMAGE_LAYOUT_GENERAL, reference.buffer, 1, &whole);
    test::vk_call("vkCmdCopyImageToBuffer", gpu.command, incremental.image, VK_IMAGE_LAYOUT_GENERAL, raw.buffer, 1u, &whole);
    gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                VK_ACCESS_HOST_READ_BIT);
    gpu.submit();
    reset();
    CHECK(std::memcmp(output.mapped, reference.mapped, output.size) == 0);
    CHECK(std::memcmp(raw.mapped, final, bytes) == 0);
  }
}

TEST_CASE("Vulkan paired texture passes keep each mip's input, RGBA scratch and BC7 output distinct") {
  HostHooks hooks;
  SUBCASE("Device default") {}
  SUBCASE("Allocated descriptor sets") { HostHooks::hide_push_descriptors = true; }
  test::VulkanDevice gpu;
  constexpr unsigned width = 256, height = 128, stride = width * height;
  test::VulkanBuffer source(gpu, 43 * 22 * 16 + 16), scratch(gpu, stride * 4), blocks(gpu, stride);
  // A solid red band, then a red/green checkerboard. The 6x6 boundaries
  // cut through 4x4 BC7 blocks. The tiny mip at a nonzero offset is blue.
  auto channel = [](unsigned x, unsigned y) { return y < 4 ? 0u : (x + y) % 2; };
  auto* input = static_cast<std::uint8_t*>(source.mapped);
  for (unsigned i = 0; i <= 43 * 22; ++i) {
    std::uint8_t color[16] = {0xfc, 0xfd, 255, 255, 255, 255, 255, 255, 0, 0, 0, 0, 0, 0, 255, 255};
    const auto offset = 8 + 2 * (i == 43 * 22 ? 2u : channel(i % 43, i / 43));
    color[offset] = color[offset + 1] = 255;
    std::memcpy(input + 16 * i, color, 16);
  }
  gpu.begin();
  const auto format = vulkan::texture_format(VK_FORMAT_ASTC_6x6_UNORM_BLOCK);
  auto large = vulkan::record_decode(gpu.device, gpu.command, source.buffer, source.size, scratch.buffer,
      scratch.size, {format, width, height, 43, 0}, {}, {blocks.buffer, 0, stride});
  gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
  test::VulkanBuffer tail(gpu, 16);
  auto small = vulkan::record_decode(gpu.device, gpu.command, source.buffer, source.size, scratch.buffer,
      scratch.size, {format, 3, 2, 1, 43 * 22 * 4}, {}, {tail.buffer, 0, tail.size});
  gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  const auto* bytes = static_cast<const std::uint8_t*>(blocks.mapped);
  CHECK(std::memcmp(bytes, bytes + 16, width * 24 - 16) == 0);
  int worst = 0;
  for (unsigned by = 0; by < height / 4; ++by)
    for (unsigned bx = 0; bx < width / 4; ++bx) {
      const auto pixels = decode_bc7_mode6(bytes + (by * (width / 4) + bx) * 16);
      for (unsigned i = 0; i < 16; ++i) {
        const auto color = channel((bx * 4 + i % 4) / 6, (by * 4 + i / 4) / 6);
        for (unsigned c = 0; c < 4; ++c) {
          const int expected = c == color || c == 3 ? 255 : 0;
          worst = std::max(worst, std::abs(pixels[i * 4 + c] - expected));
        }
      }
    }
  CHECK(worst <= 1);
  const auto blue = decode_bc7_mode6(static_cast<const std::uint8_t*>(tail.mapped));
  for (unsigned i = 0; i < blue.size(); ++i)
    REQUIRE(std::abs(blue[i] - (i % 4 >= 2 ? 255 : 0)) <= 1);
}

TEST_CASE("Vulkan private texture extensions preserve a 1.0 guest's query commands") {
  HostHooks hooks;
  auto queries = [](bool refuse) {
    HostHooks::refuse_groups = refuse;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    VkInstance instance{};
    REQUIRE(test::vk_call("vkCreateInstance", &info, nullptr, &instance) == VK_SUCCESS);
    const std::array visible{
        test::vk_call("vkGetInstanceProcAddr", instance, "vkGetPhysicalDeviceMemoryProperties2KHR") != 0,
        test::vk_call("vkGetInstanceProcAddr", instance, "vkGetPhysicalDeviceSparseImageFormatProperties2KHR") != 0};
    test::vk_call("vkDestroyInstance", instance, nullptr);
    return visible;
  };
  const auto previous = queries(true);
  CHECK(queries(false) == previous);
}

TEST_CASE("Vulkan packs addressable texture sources at block boundaries after an eight-byte EAC block") {
  HostHooks hooks;
  HostHooks::pack_buffers = true;
  SUBCASE("Normal device") {}
  SUBCASE("Descriptors only") { HostHooks::hide_addresses = true; }
  EmulatedTextures force(0);
  test::VulkanDevice gpu;
  HostHooks::collecting_sources = true;
  // Allocate only the compressed sources. Binding the guest images would
  // interleave the decoded storage on hosts with one memory type.
  VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ci.imageType = VK_IMAGE_TYPE_2D;
  ci.extent = {4, 4, 1};
  ci.mipLevels = ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  constexpr VkFormat formats[] = {VK_FORMAT_EAC_R11_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK,
                                  VK_FORMAT_ASTC_6x6_UNORM_BLOCK};
  VkImage images[std::size(formats)]{};
  for (unsigned i = 0; i < std::size(images); ++i) {
    ci.format = formats[i];
    REQUIRE(test::vk_call("vkCreateImage", gpu.device, &ci, nullptr, images + i) == VK_SUCCESS);
  }
  HostHooks::collecting_sources = false;
  for (auto image : images) test::vk_call("vkDestroyImage", gpu.device, image, nullptr);
  const auto& offsets = HostHooks::source_offsets;
  REQUIRE(offsets.size() == 3);
  CHECK(offsets[0] == 0);
  const unsigned next = vulkan::texture_buffer_address(gpu.device) ? 16 : 8;
  CHECK(offsets[1] == next);
  CHECK(offsets[2] == next + 16);
}
TEST_CASE("Vulkan starts a fresh recording with a full HDR cube, ETC2 uploads and a second ASTC chain") {
  HostHooks hooks;
  bool bc7 = true;
  std::uint32_t api = VK_API_VERSION_1_2;
  SUBCASE("BC7") {}
  SUBCASE("Uncompressed") { bc7 = false; }
  SUBCASE("Vulkan 1.1") { api = VK_API_VERSION_1_1; }
  SUBCASE("Navi 48") {
    HostHooks::simulate_navi48 = true;
    api = VK_API_VERSION_1_1;
    SUBCASE("Default bindings") {}
    SUBCASE("Descriptor fallback") { HostHooks::hide_addresses = true; }
  }
  SUBCASE("Vulkan 1.0") {
    api = VK_API_VERSION_1_0;
    SUBCASE("Extension dependencies") {}
    SUBCASE("Instance extension refused") { HostHooks::refuse_groups = true; }
    SUBCASE("Device extension feature refused") { HostHooks::refuse_addresses = true; }
  }
  SUBCASE("Driver refuses optional feature") { HostHooks::refuse_addresses = true; }
  SUBCASE("Descriptor fallback") { HostHooks::hide_addresses = true; }
  SUBCASE("Unaligned addresses") { HostHooks::misalign_address = true; }
  EmulatedTextures force(bc7);
  test::VulkanDevice gpu(false, false, false, false, api);
  VkPhysicalDeviceFeatures features{};
  test::vk_call("vkGetPhysicalDeviceFeatures", gpu.physical, &features);
  if (bc7 && !features.textureCompressionBC) return;

  // Check the choice independently, so always using descriptors cannot pass.
  VkPhysicalDeviceProperties properties{};
  test::vk_call("vkGetPhysicalDeviceProperties", gpu.physical, &properties);
  bool supported = std::min(api, properties.apiVersion) >= VK_API_VERSION_1_2;
  if (!supported && properties.apiVersion >= VK_API_VERSION_1_1) {
    std::uint32_t count{};
    test::vk_call("vkEnumerateDeviceExtensionProperties", gpu.physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> extensions(count);
    test::vk_call("vkEnumerateDeviceExtensionProperties", gpu.physical, nullptr, &count, extensions.data());
    const auto has = [&](std::string_view name) {
      return std::ranges::any_of(extensions, [&](const auto& e) { return e.extensionName == name; });
    };
    supported = has(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) &&
        (api >= VK_API_VERSION_1_1 || has(VK_KHR_DEVICE_GROUP_EXTENSION_NAME));
  }
  VkPhysicalDeviceBufferDeviceAddressFeatures bda{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
  VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &bda};
  if (api >= VK_API_VERSION_1_1) {
    if (supported) test::vk_call("vkGetPhysicalDeviceFeatures2", gpu.physical, &query);
  } else {
    // Use the host aliases here. The test guest requested neither instance extension.
    CHECK(test::vk_call("vkGetDeviceProcAddr", gpu.device, "vkCmdSetDeviceMaskKHR") == 0);
    const auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2KHR>(
        HostHooks::gipa(gpu.instance, "vkGetPhysicalDeviceFeatures2KHR"));
    if (supported && get && HostHooks::gipa(gpu.instance, "vkEnumeratePhysicalDeviceGroupsKHR"))
      get(gpu.physical, &query);
    if (HostHooks::refused_groups) CHECK_FALSE(bda.bufferDeviceAddress);
  }
  const bool requested = bda.bufferDeviceAddress && !std::getenv("VENTURE_TEXTURE_PUSH_DESCRIPTORS");
  CHECK(HostHooks::refused_addresses == (requested && HostHooks::refuse_addresses));
  const bool direct = requested && !HostHooks::hide_addresses && !HostHooks::refuse_addresses;
  CHECK((vulkan::texture_buffer_address(gpu.device) != nullptr) == direct);
  // A private host extension must not leak into the game's procedure table.
  CHECK(test::vk_call("vkGetDeviceProcAddr", gpu.device, "vkGetBufferDeviceAddressKHR") == 0);

  // Before any guest compute state: six faces at each of eight levels,
  // a change of codec with scratch growth, then sRGB mips down to 1x1.
  // Every subresource has a distinct color. The shadow is layer-major.
  constexpr auto hdr = VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK;
  constexpr auto etc = VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK;
  constexpr auto ldr = VK_FORMAT_ASTC_8x8_SRGB_BLOCK;
  struct Shape { VkFormat format; unsigned width, height, levels, layers; };
  constexpr Shape shapes[] = {{hdr, 128, 128, 8, 6}, {etc, 128, 128, 1, 1}, {etc, 32, 32, 1, 1},
                              {etc, 128, 128, 1, 1}, {etc, 32, 32, 1, 1}, {etc, 32, 32, 1, 1},
                              {etc, 2048, 128, 1, 1}, {ldr, 128, 128, 8, 1}};
  constexpr unsigned hdr_count = shapes[0].levels * shapes[0].layers;
  std::vector<std::unique_ptr<test::VulkanImage>> images;
  std::vector<std::uint8_t> data(16);
  std::vector<std::array<std::uint8_t, 8>> colors;
  std::vector<std::vector<VkBufferImageCopy>> uploads, reads;
  for (auto [format, width, height, levels, layers] : shapes) {
    images.push_back(std::make_unique<test::VulkanImage>(gpu, format, width, height, levels, layers,
        layers == 6 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0));
    auto& writes = uploads.emplace_back();
    auto& samples = reads.emplace_back();
    const auto f = vulkan::texture_format(format);
    for (unsigned level = 0; level < levels; ++level) {
      const auto w = std::max(1u, width >> level), h = std::max(1u, height >> level);
      auto& copy = writes.emplace_back();
      copy.bufferOffset = data.size();
      copy.imageExtent = {w, h, 1};
      copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, layers};
      for (unsigned layer = 0; layer < layers; ++layer) {
        auto& read = samples.emplace_back();
        read.bufferOffset = colors.size() * 128;
        read.imageExtent = {std::min(w, 4u), std::min(h, 4u), 1};
        read.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1};
        const auto tag = std::uint8_t(2 * colors.size() + 1);
        std::uint8_t block[16]{0xfc, 0xff, 255, 255, 255, 255, 255, 255, tag, 0x38, 0, 0x40, 0, 0x48, 0, 0x3c};
        auto& color = colors.emplace_back();
        if (format == hdr) {
          std::memcpy(color.data(), block + 8, 8);
        } else if (format == etc) {
          std::memset(block, 0, sizeof(block));
          block[0] = tag;
          block[8] = 0x11; block[9] = 0x33; block[10] = 0x55;
          color = {19, 53, 87, tag};
        } else {
          block[1] = 0xfd;
          color = {tag, 31, 191, 255};
          for (unsigned c = 0; c < 4; ++c) block[8 + 2 * c] = block[9 + 2 * c] = color[c];
        }
        const auto count = ((w + f.width - 1) / f.width) * ((h + f.height - 1) / f.height);
        for (unsigned b = 0; b < count; ++b) data.insert(data.end(), std::begin(block), std::end(block));
      }
    }
  }
  test::VulkanBuffer input(gpu, data.size()), result(gpu, colors.size() * 128);
  std::memcpy(input.mapped, data.data(), data.size());
  const auto before = recorded_texture_passes();
  const auto sets = HostHooks::sets_allocated;
  HostHooks::watched_uploads = gpu.command;
  gpu.begin();
  for (unsigned i = 0; i < images.size(); ++i) {
    images[i]->transition();
    test::vk_call("vkCmdCopyBufferToImage", gpu.command, input.buffer, images[i]->image,
                  VK_IMAGE_LAYOUT_GENERAL, unsigned(uploads[i].size()), uploads[i].data());
  }
  gpu.submit();
  const auto after = recorded_texture_passes();
  CHECK(after.decodes - before.decodes == colors.size());
  CHECK(after.encodes - before.encodes == (bc7 ? colors.size() - hdr_count : 0));
  if (direct && HostHooks::misalign_address) {
    CHECK(HostHooks::sets_allocated > sets);
  } else if (direct) {
    CHECK(HostHooks::sets_allocated == sets);
    CHECK(HostHooks::pushed_sources.empty());
  }
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  gpu.begin();
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
  const auto read = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(
      vulkan::raw_device_proc(gpu.device, "vkCmdCopyImageToBuffer"));
  REQUIRE(read);
  for (unsigned i = 0; i < images.size(); ++i)
    read(gpu.command, images[i]->image, VK_IMAGE_LAYOUT_GENERAL, result.buffer,
         unsigned(reads[i].size()), reads[i].data());
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  for (unsigned i = 0; i < colors.size(); ++i) {
    CAPTURE(i);
    const auto* raw = static_cast<const std::uint8_t*>(result.mapped) + 128 * i;
    if (bc7 && i >= hdr_count) {
      const auto decoded = decode_bc7_mode6(raw);
      CHECK(std::memcmp(decoded.data(), colors[i].data(), 4) == 0);
    } else {
      CHECK(std::memcmp(raw, colors[i].data(), i < hdr_count ? 8 : 4) == 0);
    }
  }
}

TEST_CASE("Vulkan texture uploads switch between LDR and HDR ASTC with one decoder") {
  HostHooks hooks;
  // Start before any guest compute bindings. Upload mip zero with the
  // original buffer sizes, including any trailing mips and cube faces.
  struct Upload {
    VkFormat format;
    unsigned width, height, levels, layers;
    VkDeviceSize bytes;
  };
  Upload ldr{VK_FORMAT_ASTC_6x6_UNORM_BLOCK, 256, 128, 1, 1, 15136};
  Upload fp16{VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK, 128, 128, 8, 6, 63072};
  bool bc7 = true;
  bool hdr_first = false;
  SUBCASE("RGBA8") { bc7 = false; }
  SUBCASE("BC7") {}
  SUBCASE("Navi 48 with 256x128 LDR and 128x128 HDR") {
    HostHooks::simulate_navi48 = true;
    SUBCASE("LDR first") {}
    SUBCASE("HDR first") { hdr_first = true; }
  }
  SUBCASE("256x256 sRGB mip chain") {
    ldr = {VK_FORMAT_ASTC_6x6_SRGB_BLOCK, 256, 256, 9, 1, 40096};
    SUBCASE("RGBA8") { bc7 = false; }
    SUBCASE("BC7") {}
  }
  SUBCASE("Batman 8x8 sRGB mip chain and 6x6 HDR cube") {
    ldr = {VK_FORMAT_ASTC_8x8_SRGB_BLOCK, 128, 128, 8, 1, 5504};
    hdr_first = true;
    SUBCASE("RGBA8") { bc7 = false; }
    SUBCASE("BC7") {}
  }
  SUBCASE("H3VR2 4x4 HDR between 6x6 LDR uploads") {
    fp16 = {VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK, 128, 128, 1, 1, 16384};
    SUBCASE("RGBA8") { bc7 = false; }
    SUBCASE("BC7") {}
  }
  SUBCASE("Only single-set pools fit") {
    HostHooks::hide_addresses = HostHooks::hide_push_descriptors = HostHooks::refuse_large_pools = true;
    bc7 = false;
  }
  EmulatedTextures force(bc7 ? 1 : 0);
  test::VulkanDevice gpu;
  VkPhysicalDeviceFeatures features{};
  test::vk_call("vkGetPhysicalDeviceFeatures", gpu.physical, &features);
  if (bc7 && !features.textureCompressionBC) {
    MESSAGE("host has no BC textures");
    return;
  }
  const unsigned width = ldr.width, height = ldr.height;
  test::VulkanImage texture(gpu, ldr.format, width, height, ldr.levels, ldr.layers);
  test::VulkanImage hdr(gpu, fp16.format, fp16.width, fp16.height, fp16.levels, fp16.layers,
                        fp16.layers == 6 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0);
  test::VulkanBuffer upload(gpu, ldr.bytes), result(gpu, width * height * 4);
  const auto hdr_block = vulkan::texture_format(fp16.format);
  const auto face_bytes = ((fp16.width + hdr_block.width - 1) / hdr_block.width) *
                          ((fp16.height + hdr_block.height - 1) / hdr_block.height) * hdr_block.block_bytes;
  test::VulkanBuffer face(gpu, face_bytes), hdr_result(gpu, fp16.width * fp16.height * 8);
  const std::uint8_t solid[16]{0xfc, 0xff, 255, 255, 255, 255, 255, 255, 0, 0x40, 0, 0x38, 0, 0x48, 0, 0x3c};
  for (unsigned i = 0; i < face_bytes; i += sizeof(solid))
    std::memcpy(static_cast<std::uint8_t*>(face.mapped) + i, solid, sizeof(solid));
  // Two adjacent blocks of the same color keep the BC7 blocks solid,
  // including at the right and bottom edges. All components are odd.
  const auto block_size = vulkan::texture_format(ldr.format).width;
  const auto cols = (width + block_size - 1) / block_size;
  const auto rows = (height + block_size - 1) / block_size;
  auto red = [tile = block_size * 2](unsigned x, unsigned y) {
    return std::uint8_t(1 + 2 * (x / tile + 22 * (y / tile)));
  };
  for (unsigned i = 0; i < cols * rows; ++i) {
    const auto r = red((i % cols) * block_size, (i / cols) * block_size);
    const std::uint8_t block[16]{0xfc, 0xfd, 255, 255, 255, 255, 255, 255, r, r, 31, 31, 191, 191, 255, 255};
    std::memcpy(static_cast<std::uint8_t*>(upload.mapped) + 16 * i, block, sizeof(block));
  }
  const bool can_push = vulkan::raw_device_proc(gpu.device, "vkCmdPushDescriptorSetKHR") != nullptr;
  const auto* setting = std::getenv("VENTURE_TEXTURE_PUSH_DESCRIPTORS");
  const bool push = can_push && setting && std::strcmp(setting, "0") != 0;
  const auto before = recorded_texture_passes();
  gpu.begin();
  texture.transition();
  hdr.transition();
  HostHooks::watched_uploads = gpu.command;
  const auto pools = HostHooks::pools_created;
  std::vector<VkDeviceSize> expected_pushes;
  unsigned expected_encodes{};
  for (bool is_hdr : {hdr_first, !hdr_first, hdr_first}) {
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const auto& shape = is_hdr ? fp16 : ldr;
    copy.imageExtent = {shape.width, shape.height, 1};
    test::vk_call("vkCmdCopyBufferToImage", gpu.command, is_hdr ? face.buffer : upload.buffer,
                  is_hdr ? hdr.image : texture.image,
                  VK_IMAGE_LAYOUT_GENERAL, 1u, &copy);
    if (push) expected_pushes.push_back(shape.bytes);
    if (bc7 && !is_hdr) ++expected_encodes;
  }
  const bool addresses = vulkan::texture_buffer_address(gpu.device) != nullptr;
  if (!HostHooks::refuse_large_pools) CHECK(HostHooks::pools_created - pools == (push || addresses ? 0 : 1));
  gpu.submit();
  CHECK(HostHooks::pushed_sources == expected_pushes);
  const auto after = recorded_texture_passes();
  CHECK(after.decodes - before.decodes == 3);
  CHECK(after.encodes - before.encodes == expected_encodes); // HDR must never inherit the encoder.
  if (HostHooks::refuse_large_pools) CHECK(HostHooks::refused_pools > 0);
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  gpu.begin();
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
  VkBufferImageCopy read{};
  read.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  read.imageExtent = {width, height, 1};
  const auto read_back = reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(
      vulkan::raw_device_proc(gpu.device, "vkCmdCopyImageToBuffer"));
  read_back(gpu.command, texture.image, VK_IMAGE_LAYOUT_GENERAL, result.buffer, 1, &read);
  read.imageExtent = {fp16.width, fp16.height, 1};
  read_back(gpu.command, hdr.image, VK_IMAGE_LAYOUT_GENERAL, hdr_result.buffer, 1, &read);
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  const auto* hdr_bytes = static_cast<const std::uint8_t*>(hdr_result.mapped);
  unsigned hdr_mismatches = 0;
  for (unsigned i = 0; i < fp16.width * fp16.height; ++i)
    hdr_mismatches += std::memcmp(hdr_bytes + 8 * i, solid + 8, 8) != 0;
  CHECK(hdr_mismatches == 0);
  const auto* bytes = static_cast<const std::uint8_t*>(result.mapped);
  unsigned mismatches = 0;
  for (unsigned y = 0; y < height; y += 4) {
    for (unsigned x = 0; x < width; x += 4) {
      const auto pixels = bc7 ? decode_bc7_mode6(bytes + y * width + x * 4) : std::array<std::uint8_t, 64>{};
      for (unsigned i = 0; i < 16; ++i) {
        const auto* p = bc7 ? pixels.data() + 4 * i : bytes + 4 * ((y + i / 4) * width + x + i % 4);
        mismatches += p[0] != red(x, y) || p[1] != 31 || p[2] != 191 || p[3] != 255;
      }
    }
  }
  CHECK(mismatches == 0);
}

// RUMBLE on an RX 9060 XT lost the device in its first texture uploads, stored as BC7, before it had any
// descriptor set layout of its own. Venture's decode and BC7 passes in a guest command buffer bind every
// descriptor their shaders use and give the guest its compute state back: the guest's pipeline, both its
// sets and its push constants reach its dispatches between more than 1500 passes of mixed formats and sizes.
// Run under VK_LAYER_KHRONOS_validation (GPU-assisted) this also checks every pass's descriptors.
TEST_CASE("Vulkan texture decodes and BC7 encodes inside a guest command buffer bind their own descriptors and keep the guest's") {
  HostHooks hooks;
  bool bc7 = true;
  SUBCASE("MonkRot launch uploads without BC7 (#235)") { bc7 = false; }
  SUBCASE("RUMBLE launch uploads with BC7") { bc7 = true; }
  SUBCASE("Driver without addresses or push descriptors") {
    HostHooks::hide_addresses = HostHooks::hide_push_descriptors = true;
  }
  EmulatedTextures force(bc7 ? 1 : 0);
  test::VulkanDevice gpu;
  const auto push_descriptors = vulkan::raw_device_proc(gpu.device, "vkCmdPushDescriptorSetKHR");
  const bool addresses = vulkan::texture_buffer_address(gpu.device) != nullptr;
  if (HostHooks::hide_push_descriptors) CHECK_FALSE(push_descriptors);
  VkPhysicalDeviceFeatures features{};
  test::vk_call("vkGetPhysicalDeviceFeatures", gpu.physical, &features);
  if (bc7 && !features.textureCompressionBC) {
    MESSAGE("host has no BC textures");
    return;
  }
  // The guest's compute pass: set 0 the totals, set 1 the input, push constants the slot and addend.
  VkShaderModuleCreateInfo shader_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  shader_info.codeSize = sizeof(guest_compute::decode_shader);
  shader_info.pCode = guest_compute::decode_shader;
  VkShaderModule shader{};
  REQUIRE(test::vk_call("vkCreateShaderModule", gpu.device, &shader_info, nullptr, &shader) == VK_SUCCESS);
  const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT,
                                             nullptr};
  VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  set_info.bindingCount = 1;
  set_info.pBindings = &binding;
  VkDescriptorSetLayout set_layouts[2]{};
  for (auto& l : set_layouts)
    REQUIRE(test::vk_call("vkCreateDescriptorSetLayout", gpu.device, &set_info, nullptr, &l) == VK_SUCCESS);
  const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
  VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layout_info.setLayoutCount = 2;
  layout_info.pSetLayouts = set_layouts;
  layout_info.pushConstantRangeCount = 1;
  layout_info.pPushConstantRanges = &range;
  VkPipelineLayout layout{};
  REQUIRE(test::vk_call("vkCreatePipelineLayout", gpu.device, &layout_info, nullptr, &layout) == VK_SUCCESS);
  VkComputePipelineCreateInfo pipeline_info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  pipeline_info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                         shader, "main", nullptr};
  pipeline_info.layout = layout;
  VkPipeline pipeline{};
  REQUIRE(test::vk_call("vkCreateComputePipelines", gpu.device, VK_NULL_HANDLE, 1u, &pipeline_info, nullptr,
                        &pipeline) == VK_SUCCESS);
  const VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
  VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pool_info.maxSets = 2;
  pool_info.poolSizeCount = 1;
  pool_info.pPoolSizes = &pool_size;
  VkDescriptorPool pool{};
  REQUIRE(test::vk_call("vkCreateDescriptorPool", gpu.device, &pool_info, nullptr, &pool) == VK_SUCCESS);
  VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  alloc.descriptorPool = pool;
  alloc.descriptorSetCount = 2;
  alloc.pSetLayouts = set_layouts;
  VkDescriptorSet sets[2]{};
  REQUIRE(test::vk_call("vkAllocateDescriptorSets", gpu.device, &alloc, sets) == VK_SUCCESS);
  test::VulkanBuffer totals(gpu, 16), input(gpu, 4);
  std::memset(totals.mapped, 0, 16);
  *static_cast<std::uint32_t*>(input.mapped) = 40;
  const VkDescriptorBufferInfo buffers[] = {{totals.buffer, 0, 16}, {input.buffer, 0, 4}};
  VkWriteDescriptorSet writes[2]{};
  for (std::uint32_t i = 0; i < 2; ++i) {
    writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    writes[i].dstSet = sets[i];
    writes[i].descriptorCount = 1;
    writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[i].pBufferInfo = &buffers[i];
  }
  test::vk_call("vkUpdateDescriptorSets", gpu.device, 2u, writes, 0u, static_cast<const VkCopyDescriptorSet*>(nullptr));

  // Emulated textures of mixed formats and sizes, 512x512 among them, with every mip.
  struct Shape {
    VkFormat format;
    std::uint32_t width, height, levels;
  };
  std::vector<Shape> shapes;
  const VkFormat formats[] = {VK_FORMAT_ASTC_4x4_SRGB_BLOCK, VK_FORMAT_ASTC_6x6_UNORM_BLOCK,
                              VK_FORMAT_ASTC_8x8_SRGB_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
                              VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK};
  const VkExtent2D sizes[] = {{512, 512}, {256, 256}, {61, 37}, {128, 64}, {64, 64}, {32, 128}, {16, 16}, {4, 4}};
  for (std::size_t i = 0; i < std::size(formats) * std::size(sizes); ++i) {
    const auto size = sizes[i % std::size(sizes)];
    const auto levels = 1 + std::uint32_t(std::log2(std::max(size.width, size.height)));
    shapes.push_back({formats[i % std::size(formats)], size.width, size.height, levels});
  }
  shapes.push_back({VK_FORMAT_ASTC_6x6_SRGB_BLOCK, 256, 256, 9});
  shapes.push_back({VK_FORMAT_ASTC_6x6_UNORM_BLOCK, 256, 128, 9});
  std::vector<std::unique_ptr<test::VulkanImage>> images;
  std::vector<std::vector<VkBufferImageCopy>> copies;
  VkDeviceSize upload_bytes = 0;
  for (const auto& s : shapes) {
    images.push_back(std::make_unique<test::VulkanImage>(gpu, s.format, s.width, s.height, s.levels));
    const auto info = vulkan::texture_format(s.format);
    auto& regions = copies.emplace_back();
    for (std::uint32_t mip = 0; mip < s.levels; ++mip) {
      const auto w = std::max(1u, s.width >> mip), h = std::max(1u, s.height >> mip);
      VkBufferImageCopy copy{};
      copy.bufferOffset = upload_bytes;
      copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
      copy.imageExtent = {w, h, 1};
      regions.push_back(copy);
      upload_bytes += VkDeviceSize((w + info.width - 1) / info.width) * ((h + info.height - 1) / info.height) *
                      info.block_bytes;
    }
  }
  // Random blocks: valid, error and void-extent encodings alike decode to some color.
  test::VulkanBuffer upload(gpu, upload_bytes);
  std::mt19937 random(9060);
  for (VkDeviceSize i = 0; i < upload_bytes / 4; ++i) static_cast<std::uint32_t*>(upload.mapped)[i] = random();

  // Tag the first ASTC block of every mip of the last texture. These
  // opaque colors have odd components, exactly representable by mode 6.
  auto reads = copies.back();
  test::VulkanBuffer result(gpu, reads.size() * 64);
  for (unsigned mip = 0; mip < reads.size(); ++mip) {
    auto& r = reads[mip];
    const auto red = std::uint8_t(25 + 24 * mip);
    const std::uint8_t tag[16]{0xfc, 0xfd, 255, 255, 255, 255, 255, 255, red, red, 31, 31, 191, 191, 255, 255};
    std::memcpy(static_cast<std::uint8_t*>(upload.mapped) + r.bufferOffset, tag, sizeof(tag));
    r.bufferOffset = mip * 64;
    r.imageExtent.width = std::min(4u, r.imageExtent.width);
    r.imageExtent.height = std::min(4u, r.imageExtent.height);
  }

  const auto before = recorded_texture_passes();
  std::uint64_t uploaded = 0;
  std::uint64_t pooled_images = 0, pooled_uploads = 0, pushed_mips = 0;
  const auto* push_setting = std::getenv("VENTURE_TEXTURE_PUSH_DESCRIPTORS");
  gpu.begin();
  for (auto& image : images) image->transition();
  test::vk_call("vkCmdBindPipeline", gpu.command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
  test::vk_call("vkCmdBindDescriptorSets", gpu.command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0u, 2u, sets, 0u,
                static_cast<const std::uint32_t*>(nullptr));
  std::uint32_t push[2] = {0, 1};
  test::vk_call("vkCmdPushConstants", gpu.command, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0u, 8u,
                static_cast<const void*>(push));
  std::uint32_t expected[4]{};
  auto dispatch = [&] {
    gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    test::vk_call("vkCmdDispatch", gpu.command, 1u, 1u, 1u);
    expected[push[0]] += 40 + push[1];
  };
  // The first guest dispatch can lazily allocate a pool. Start counting
  // when it reaches the host, even if recording waits until vkEndCommandBuffer.
  HostHooks::watched_dispatch = gpu.command;
  HostHooks::watched_uploads = gpu.command;
  dispatch();
  for (std::uint32_t round = 0; uploaded < 1536; ++round) {
    for (std::size_t i = 0; i < images.size(); ++i) {
      test::vk_call("vkCmdCopyBufferToImage", gpu.command, upload.buffer, images[i]->image, VK_IMAGE_LAYOUT_GENERAL,
                    std::uint32_t(copies[i].size()), copies[i].data());
      uploaded += copies[i].size();
      const bool etc2 = shapes[i].format == VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK ||
                        shapes[i].format == VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK;
      if (!addresses && push_descriptors && (push_setting ? std::strcmp(push_setting, "0") != 0 : etc2)) {
        pushed_mips += copies[i].size();
      } else if (!addresses) {
        if (!round) ++pooled_images;
        ++pooled_uploads;
      }
      // Between uploads the guest dispatches with the state it bound before them.
      if (i % 16 == 15) dispatch();
    }
    if (round == 0) {
      push[0] = 1;
      push[1] = 2;
      test::vk_call("vkCmdPushConstants", gpu.command, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0u, 8u,
                    static_cast<const void*>(push));
    }
  }
  dispatch();
  gpu.barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
              VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_HOST_READ_BIT);
  REQUIRE(test::vk_call("vkEndCommandBuffer", gpu.command) == VK_SUCCESS);
  const auto recorded = recorded_texture_passes();
  CHECK(uploaded >= 1536);
  CHECK(recorded.decodes - before.decodes == uploaded);
  CHECK(recorded.encodes - before.encodes == (bc7 ? uploaded : 0));
  const auto passes = bc7 ? 2 * uploaded : uploaded;
  CHECK(HostHooks::watched_dispatch == VK_NULL_HANDLE);
  CHECK(HostHooks::pushed_sources.size() == pushed_mips);
  if (!pooled_uploads) {
    CHECK(HostHooks::pools_created == 0);
    CHECK(HostHooks::sets_allocated == 0);
  } else {
    // The same buffers cover a complete mip chain and both passes. New
    // images need independent sets, but not independent pools (#235).
    CHECK(HostHooks::sets_allocated >= pooled_images);
    CHECK(HostHooks::sets_allocated <= pooled_uploads);
    CHECK(HostHooks::pools_created > 0);
    CHECK(HostHooks::pools_created < pooled_uploads / 8);
  }
  // The census tells passes that reached the driver from passes only recorded.
  CHECK(recorded.submitted == before.submitted);
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &gpu.command;
  REQUIRE(test::vk_call("vkQueueSubmit", gpu.queue, 1u, &submit, VkFence{}) == VK_SUCCESS);
  REQUIRE(test::vk_call("vkQueueWaitIdle", gpu.queue) == VK_SUCCESS);
  CHECK(recorded_texture_passes().submitted - before.submitted == passes);
  // Native readback bypasses guest command recording. Finish the guest
  // submission first so a deferred upload cannot follow the raw copy.
  // Guest readback would return the original ASTC blocks.
  REQUIRE(test::vk_call("vkResetCommandBuffer", gpu.command, 0u) == VK_SUCCESS);
  gpu.begin();
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
  reinterpret_cast<PFN_vkCmdCopyImageToBuffer>(vulkan::raw_device_proc(gpu.device, "vkCmdCopyImageToBuffer"))(
      gpu.command, images.back()->image, VK_IMAGE_LAYOUT_GENERAL, result.buffer, unsigned(reads.size()), reads.data());
  gpu.barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
  gpu.submit();
  for (unsigned mip = 0; mip < reads.size(); ++mip) {
    CAPTURE(mip);
    const auto* data = static_cast<const std::uint8_t*>(result.mapped) + reads[mip].bufferOffset;
    const auto decoded = bc7 ? decode_bc7_mode6(data) : std::array<std::uint8_t, 64>{};
    const auto* pixel = bc7 ? decoded.data() : data;
    CHECK(pixel[0] == 25 + 24 * mip);
    CHECK(pixel[1] == 31);
    CHECK(pixel[2] == 191);
    CHECK(pixel[3] == 255);
  }
  const auto* got = static_cast<const std::uint32_t*>(totals.mapped);
  for (int i = 0; i < 4; ++i) {
    CAPTURE(i);
    CHECK(got[i] == expected[i]);
  }

  images.clear();
  test::vk_call("vkDestroyDescriptorPool", gpu.device, pool, nullptr);
  test::vk_call("vkDestroyPipeline", gpu.device, pipeline, nullptr);
  test::vk_call("vkDestroyPipelineLayout", gpu.device, layout, nullptr);
  for (auto l : set_layouts) test::vk_call("vkDestroyDescriptorSetLayout", gpu.device, l, nullptr);
  test::vk_call("vkDestroyShaderModule", gpu.device, shader, nullptr);
}
// Quest's driver keeps what a title frees until the GPU retires the work using it, so a title may reset or
// free a command buffer, or reset or destroy its pool, while that work still runs. Venture's decode and BC7
// passes in a secondary command buffer, run from two primaries, keep their descriptor pools, scratch and
// sources until that work completes when the command buffers are released right after the submit, with the
// work held behind a timeline value the host signals only afterwards. Under VK_LAYER_KHRONOS_validation no descriptor
// pool, buffer or image of Venture's is destroyed in use (VUID-vkDestroyDescriptorPool-descriptorPool-00303).
TEST_CASE("Vulkan texture passes keep their descriptor pools, scratch and sources while a released command buffer still runs") {
  HostHooks hooks;
  EmulatedTextures force(1);
  test::VulkanDevice gpu(false, false, true);  // timeline semaphores
  VkPhysicalDeviceFeatures features{};
  test::vk_call("vkGetPhysicalDeviceFeatures", gpu.physical, &features);
  if (!features.textureCompressionBC) {
    MESSAGE("host has no BC textures");
    return;
  }
  const VkFormat formats[] = {VK_FORMAT_ASTC_4x4_SRGB_BLOCK, VK_FORMAT_ASTC_6x6_UNORM_BLOCK,
                              VK_FORMAT_ASTC_8x8_SRGB_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
                              VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK};
  const VkExtent2D sizes[] = {{512, 512}, {256, 256}, {61, 37}, {128, 64}, {64, 64}, {32, 128}, {16, 16}, {4, 4}};
  std::vector<std::unique_ptr<test::VulkanImage>> images;
  std::vector<std::vector<VkBufferImageCopy>> copies;
  VkDeviceSize upload_bytes = 0;
  std::uint64_t uploaded = 0;
  for (std::size_t i = 0; i < std::size(formats) * std::size(sizes); ++i) {
    const auto format = formats[i % std::size(formats)];
    const auto size = sizes[i % std::size(sizes)];
    const auto levels = 1 + std::uint32_t(std::log2(std::max(size.width, size.height)));
    images.push_back(std::make_unique<test::VulkanImage>(gpu, format, size.width, size.height, levels));
    const auto info = vulkan::texture_format(format);
    auto& regions = copies.emplace_back();
    for (std::uint32_t mip = 0; mip < levels; ++mip) {
      const auto w = std::max(1u, size.width >> mip), h = std::max(1u, size.height >> mip);
      VkBufferImageCopy copy{};
      copy.bufferOffset = upload_bytes;
      copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
      copy.imageExtent = {w, h, 1};
      regions.push_back(copy);
      upload_bytes += VkDeviceSize((w + info.width - 1) / info.width) * ((h + info.height - 1) / info.height) *
                      info.block_bytes;
      ++uploaded;
    }
  }
  auto upload = std::make_unique<test::VulkanBuffer>(gpu, upload_bytes);
  std::mt19937 random(9061);
  for (VkDeviceSize i = 0; i < upload_bytes / 4; ++i) static_cast<std::uint32_t*>(upload->mapped)[i] = random();
  gpu.begin();
  for (auto& image : images) image->transition();
  gpu.submit();

  VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pool_info.queueFamilyIndex = gpu.family;
  VkCommandPool pool{};
  REQUIRE(test::vk_call("vkCreateCommandPool", gpu.device, &pool_info, nullptr, &pool) == VK_SUCCESS);
  VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  alloc.commandPool = pool;
  alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  alloc.commandBufferCount = 2;
  VkCommandBuffer primaries[2]{};
  REQUIRE(test::vk_call("vkAllocateCommandBuffers", gpu.device, &alloc, primaries) == VK_SUCCESS);
  VkCommandBuffer probes[2]{};
  REQUIRE(test::vk_call("vkAllocateCommandBuffers", gpu.device, &alloc, probes) == VK_SUCCESS);
  alloc.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
  alloc.commandBufferCount = 1;
  VkCommandBuffer secondary{};
  REQUIRE(test::vk_call("vkAllocateCommandBuffers", gpu.device, &alloc, &secondary) == VK_SUCCESS);

  const auto before = recorded_texture_passes();
  VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;  // pending in both primaries at once
  begin.pInheritanceInfo = &inheritance;
  const auto previous_sets = HostHooks::sets_allocated;
  REQUIRE(test::vk_call("vkBeginCommandBuffer", secondary, &begin) == VK_SUCCESS);
  for (std::size_t i = 0; i < images.size(); ++i)
    test::vk_call("vkCmdCopyBufferToImage", secondary, upload->buffer, images[i]->image, VK_IMAGE_LAYOUT_GENERAL,
                  std::uint32_t(copies[i].size()), copies[i].data());
  REQUIRE(test::vk_call("vkEndCommandBuffer", secondary) == VK_SUCCESS);
  CHECK(recorded_texture_passes().decodes - before.decodes == uploaded);
  const bool pooled = HostHooks::sets_allocated > previous_sets;

  // The work waits on a timeline value the host signals only after the release.
  VkSemaphoreTypeCreateInfo timeline{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
  timeline.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &timeline};
  VkSemaphore gate{};
  REQUIRE(test::vk_call("vkCreateSemaphore", gpu.device, &semaphore_info, nullptr, &gate) == VK_SUCCESS);
  VkCommandBufferBeginInfo primary_begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  primary_begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  for (auto primary : primaries) {
    REQUIRE(test::vk_call("vkBeginCommandBuffer", primary, &primary_begin) == VK_SUCCESS);
    if (primary == primaries[1]) {
      // The guest overwrites the very same regions on the second execution.
      // Both primaries are still pending behind the timeline semaphore.
      VkMemoryBarrier writes{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
      writes.srcAccessMask = writes.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      test::vk_call("vkCmdPipelineBarrier", primary, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, 0u, 1u, &writes, 0u, nullptr, 0u, nullptr);
    }
    test::vk_call("vkCmdExecuteCommands", primary, 1u, &secondary);
    REQUIRE(test::vk_call("vkEndCommandBuffer", primary) == VK_SUCCESS);
  }
  const std::uint64_t open = 1;
  VkTimelineSemaphoreSubmitInfo wait_value{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
  wait_value.waitSemaphoreValueCount = 1;
  wait_value.pWaitSemaphoreValues = &open;
  const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, &wait_value};
  submit.waitSemaphoreCount = 1;
  submit.pWaitSemaphores = &gate;
  submit.pWaitDstStageMask = &wait_stage;
  submit.commandBufferCount = 2;
  submit.pCommandBuffers = primaries;
  REQUIRE(test::vk_call("vkQueueSubmit", gpu.queue, 1u, &submit, VkFence{}) == VK_SUCCESS);
  // Each primary carries the secondary's passes.
  CHECK(recorded_texture_passes().submitted - before.submitted == 4 * uploaded);

  // While the work waits on the semaphore, Venture releases the command buffers as a guest reset, free or
  // pool reset or destroy releases them (vkResetCommandBuffer, vkBeginCommandBuffer, vkFreeCommandBuffers,
  // vkResetCommandPool and vkDestroyCommandPool all end in release_texture_commands). The host command
  // buffers themselves stay alive here: a host driver that runs them from their own memory (SwiftShader)
  // cannot have them freed under it.
  const auto held = vulkan::deferred_free_pending(gpu.device);
  for (auto command : {secondary, primaries[0], primaries[1]}) vulkan::release_texture_commands(gpu.device, command);
  // The secondary holds the passes; the primaries only count them.
  CHECK(vulkan::texture_commands_retiring(gpu.device) == 1);
  CHECK(vulkan::deferred_free_pending(gpu.device) == held + 1);
  // The same command pool records another upload while the GPU still owns
  // the secondary's sets. Keep this probe alive across the signal, so only
  // the retired secondary can supply a reusable set to the second probe.
  auto probe = [&](VkCommandBuffer cmd) {
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(test::vk_call("vkBeginCommandBuffer", cmd, &info) == VK_SUCCESS);
    const auto allocated = HostHooks::sets_allocated;
    test::vk_call("vkCmdCopyBufferToImage", cmd, upload->buffer, images[0]->image, VK_IMAGE_LAYOUT_GENERAL,
                  1u, copies[0].data());
    CHECK(test::vk_call("vkEndCommandBuffer", cmd) == VK_SUCCESS);
    return HostHooks::sets_allocated - allocated;
  };
  CHECK(probe(probes[0]) == unsigned(pooled));
  VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
  signal.semaphore = gate;
  signal.value = open;
  REQUIRE(test::vk_call("vkSignalSemaphore", gpu.device, &signal) == VK_SUCCESS);
  REQUIRE(test::vk_call("vkQueueWaitIdle", gpu.queue) == VK_SUCCESS);
  CHECK(vulkan::deferred_free_pending(gpu.device) == 0);
  CHECK(vulkan::texture_commands_retiring(gpu.device) == 0);
  CHECK(probe(probes[1]) == 0);
  // The guest's own frees, now that the work is done.
  REQUIRE(test::vk_call("vkResetCommandBuffer", primaries[1], 0u) == VK_SUCCESS);
  test::vk_call("vkFreeCommandBuffers", gpu.device, pool, 1u, &secondary);
  REQUIRE(test::vk_call("vkResetCommandPool", gpu.device, pool, 0u) == VK_SUCCESS);
  test::vk_call("vkDestroyCommandPool", gpu.device, pool, nullptr);
  test::vk_call("vkDestroySemaphore", gpu.device, gate, nullptr);
  // The usual case: the guest re-records a command buffer whose work has completed. Its passes' objects
  // return at once.
  gpu.begin();
  test::vk_call("vkCmdCopyBufferToImage", gpu.command, upload->buffer, images[0]->image, VK_IMAGE_LAYOUT_GENERAL,
                std::uint32_t(copies[0].size()), copies[0].data());
  gpu.submit();  // waits for the queue
  gpu.begin();
  CHECK(vulkan::texture_commands_retiring(gpu.device) == 0);
  CHECK(vulkan::deferred_free_pending(gpu.device) == 0);
  REQUIRE(test::vk_call("vkEndCommandBuffer", gpu.command) == VK_SUCCESS);
  upload.reset();
  images.clear();
}
