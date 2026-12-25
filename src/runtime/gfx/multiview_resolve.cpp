// Multiview resolves that skip views, made explicit (multiview_resolve.h).
#include "gfx/multiview_resolve.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/environment.h"
#include "common/log.h"
#include "common/paths.h"
#include "gfx/foveation_vulkan.h"

namespace venture::gfx::multiview_resolve {
namespace {
// Version 1 could cache a result from a device without multiview enabled.
constexpr int probe_version = 2;

struct View {
  VkImage image{};
  std::uint32_t mip = 0, base_layer = 0;
};
// A color resolve taken out of a multiview subpass: attachment indices and final layouts.
struct Resolve {
  std::uint32_t color = 0, target = 0, view_mask = 0;
  VkImageLayout color_layout{}, target_layout{};
};
// A resolve to record when the pass recorded into a command buffer ends.
struct Pending {
  VkImage color{}, target{};
  std::uint32_t color_mip = 0, color_layer = 0, target_mip = 0, target_layer = 0, view_mask = 0;
  VkImageLayout color_layout{}, target_layout{};
  VkRect2D area{};
};

struct Device {
  VkDevice device{};
  // The next functions (foveation's hook, else the driver's) and the driver's own.
  PFN_vkCreateImage create_image{};
  PFN_vkCreateImageView create_view{};
  PFN_vkDestroyImageView destroy_view{};
  PFN_vkCreateFramebuffer create_framebuffer{};
  PFN_vkDestroyFramebuffer destroy_framebuffer{};
  PFN_vkCreateRenderPass create_pass{};
  PFN_vkCreateRenderPass2 create_pass2{};
  PFN_vkDestroyRenderPass destroy_pass{};
  PFN_vkCmdBeginRenderPass begin_pass{};
  PFN_vkCmdBeginRenderPass2 begin_pass2{};
  PFN_vkCmdEndRenderPass end_pass{};
  PFN_vkCmdEndRenderPass2 end_pass2{};
  PFN_vkCmdBeginRendering begin_rendering{};
  PFN_vkCmdEndRendering end_rendering{};
  PFN_vkCmdResolveImage resolve_image{};
  PFN_vkCmdPipelineBarrier barrier{};
  std::mutex mutex;
  std::unordered_map<VkImageView, View> views;
  std::unordered_map<VkFramebuffer, std::vector<VkImageView>> framebuffers;
  std::unordered_map<VkRenderPass, std::vector<Resolve>> passes;
  std::unordered_map<VkCommandBuffer, std::vector<Pending>> recording;
  bool logged_pass = false, logged_rendering = false;
};

std::mutex registry_mutex;
// By the loader's dispatch key, the first pointer of every dispatchable handle:
// a device and its command buffers share it.
std::unordered_map<void*, std::shared_ptr<Device>> devices;
std::atomic<int> device_count{0};
// For devices that resolve every view, once the hooks are in place: the next function by name.
PFN_vkGetInstanceProcAddr fallback_gipa = nullptr;
VkInstance fallback_instance = VK_NULL_HANDLE;
template <class F> F forward(const char* name) {
  if (auto f = foveation::proc(name)) return reinterpret_cast<F>(f);
  return fallback_gipa ? reinterpret_cast<F>(fallback_gipa(fallback_instance, name)) : nullptr;
}

void* dispatch_key(const void* handle) { return handle ? *static_cast<void* const*>(handle) : nullptr; }
std::shared_ptr<Device> find(const void* dispatchable) {
  if (!device_count.load(std::memory_order_acquire)) return nullptr;
  std::lock_guard lock(registry_mutex);
  const auto it = devices.find(dispatch_key(dispatchable));
  return it == devices.end() ? nullptr : it->second;
}

// ---- Self-test ----------------------------------------------------------------------------

// One render pass with views 0 and 1: a 4x multisampled color attachment cleared to red,
// resolved in the subpass into a two-layer image whose layers are then read back. A driver
// that resolves every view gives red in both layers.
struct Probe {
  VkDevice device{};
  PFN_vkGetDeviceProcAddr raw{};
  VkPhysicalDeviceMemoryProperties memory_properties{};
  bool idle = true;  // false when submitted work did not finish: nothing is destroyed
  std::array<VkImage, 2> images{};
  std::array<VkImageView, 2> views{};
  std::vector<VkDeviceMemory> memory;
  VkBuffer buffer{};
  VkRenderPass pass{};
  VkFramebuffer framebuffer{};
  VkCommandPool commands{};
  VkFence fence{};

  template <class F> F vk(const char* name) const {
    auto f = reinterpret_cast<F>(raw(device, name));
    if (!f) throw std::runtime_error(std::string("no ") + name);
    return f;
  }
  static void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::format("{} returned {}", what, int(r)));
  }
  ~Probe() {
    if (!idle) return;
    auto destroy = [&](auto handle, const char* name) {
      using Handle = decltype(handle);
      if (handle) reinterpret_cast<void (*)(VkDevice, Handle, const VkAllocationCallbacks*)>(raw(device, name))(
                      device, handle, nullptr);
    };
    destroy(fence, "vkDestroyFence");
    destroy(commands, "vkDestroyCommandPool");
    destroy(framebuffer, "vkDestroyFramebuffer");
    destroy(pass, "vkDestroyRenderPass");
    for (auto v : views) destroy(v, "vkDestroyImageView");
    for (auto i : images) destroy(i, "vkDestroyImage");
    destroy(buffer, "vkDestroyBuffer");
    for (auto m : memory) destroy(m, "vkFreeMemory");
  }
  VkDeviceMemory bind(const VkMemoryRequirements& requirements, VkMemoryPropertyFlags wanted) {
    std::uint32_t type = memory_properties.memoryTypeCount;
    for (auto required : {wanted, VkMemoryPropertyFlags{}}) {
      for (std::uint32_t i = 0; i < memory_properties.memoryTypeCount && type == memory_properties.memoryTypeCount;
           ++i) {
        const auto flags = memory_properties.memoryTypes[i].propertyFlags;
        if ((requirements.memoryTypeBits & (1u << i)) && (flags & required) == required &&
            !(flags & (VK_MEMORY_PROPERTY_PROTECTED_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT)))
          type = i;
      }
      if (type != memory_properties.memoryTypeCount || wanted & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) break;
    }
    if (type == memory_properties.memoryTypeCount) throw std::runtime_error("no memory type");
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, requirements.size, type};
    VkDeviceMemory m{};
    check(vk<PFN_vkAllocateMemory>("vkAllocateMemory")(device, &allocate, nullptr, &m), "vkAllocateMemory");
    memory.push_back(m);
    return m;
  }

  // The red channel of the first pixel of each layer.
  std::array<std::uint8_t, 2> run(std::uint32_t family, std::uint32_t index) {
    constexpr std::uint32_t size = 16;
    constexpr VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    for (std::uint32_t i = 0; i < 2; ++i) {
      VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
      info.imageType = VK_IMAGE_TYPE_2D;
      info.format = format;
      info.extent = {size, size, 1};
      info.mipLevels = 1;
      info.arrayLayers = 2;
      info.samples = i == 0 ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
      info.tiling = VK_IMAGE_TILING_OPTIMAL;
      info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
      check(vk<PFN_vkCreateImage>("vkCreateImage")(device, &info, nullptr, &images[i]), "vkCreateImage");
      VkMemoryRequirements requirements{};
      vk<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(device, images[i], &requirements);
      check(vk<PFN_vkBindImageMemory>("vkBindImageMemory")(
                device, images[i], bind(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), 0),
            "vkBindImageMemory");
      VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      view.image = images[i];
      view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
      view.format = format;
      view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2};
      check(vk<PFN_vkCreateImageView>("vkCreateImageView")(device, &view, nullptr, &views[i]), "vkCreateImageView");
    }
    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = VkDeviceSize(size) * size * 4 * 2;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    check(vk<PFN_vkCreateBuffer>("vkCreateBuffer")(device, &buffer_info, nullptr, &buffer), "vkCreateBuffer");
    VkMemoryRequirements requirements{};
    vk<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(device, buffer, &requirements);
    const auto host = bind(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    check(vk<PFN_vkBindBufferMemory>("vkBindBufferMemory")(device, buffer, host, 0), "vkBindBufferMemory");
    void* mapped = nullptr;
    check(vk<PFN_vkMapMemory>("vkMapMemory")(device, host, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
    std::memset(mapped, 0, buffer_info.size);

    std::array<VkAttachmentDescription, 2> attachments{};
    for (std::uint32_t i = 0; i < 2; ++i) {
      auto& a = attachments[i];
      a.format = format;
      a.samples = i == 0 ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
      a.loadOp = i == 0 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      a.storeOp = i == 0 ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
      a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
      a.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      a.finalLayout = i == 0 ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }
    const VkAttachmentReference drawn{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference resolved{1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &drawn;
    subpass.pResolveAttachments = &resolved;
    const VkSubpassDependency dependency{0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                         VK_ACCESS_TRANSFER_READ_BIT, 0};
    const std::uint32_t mask = 0b11;
    VkRenderPassMultiviewCreateInfo multiview{VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO};
    multiview.subpassCount = 1;
    multiview.pViewMasks = &mask;
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, &multiview};
    pass_info.attachmentCount = 2;
    pass_info.pAttachments = attachments.data();
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 1;
    pass_info.pDependencies = &dependency;
    check(vk<PFN_vkCreateRenderPass>("vkCreateRenderPass")(device, &pass_info, nullptr, &pass), "vkCreateRenderPass");
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = pass;
    framebuffer_info.attachmentCount = 2;
    framebuffer_info.pAttachments = views.data();
    framebuffer_info.width = framebuffer_info.height = size;
    framebuffer_info.layers = 1;
    check(vk<PFN_vkCreateFramebuffer>("vkCreateFramebuffer")(device, &framebuffer_info, nullptr, &framebuffer),
          "vkCreateFramebuffer");

    VkCommandPoolCreateInfo command_pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    command_pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    command_pool.queueFamilyIndex = family;
    check(vk<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device, &command_pool, nullptr, &commands),
          "vkCreateCommandPool");
    VkCommandBufferAllocateInfo command_allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, commands,
                                                 VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer command{};
    check(vk<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device, &command_allocate, &command),
          "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vk<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(command, &begin), "vkBeginCommandBuffer");
    VkClearValue clear{};
    clear.color = {{1.f, 0.f, 0.f, 1.f}};
    VkRenderPassBeginInfo pass_begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    pass_begin.renderPass = pass;
    pass_begin.framebuffer = framebuffer;
    pass_begin.renderArea = {{0, 0}, {size, size}};
    pass_begin.clearValueCount = 1;
    pass_begin.pClearValues = &clear;
    vk<PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass")(command, &pass_begin, VK_SUBPASS_CONTENTS_INLINE);
    vk<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass")(command);
    std::array<VkBufferImageCopy, 2> copies{};
    for (std::uint32_t layer = 0; layer < 2; ++layer) {
      copies[layer].bufferOffset = VkDeviceSize(layer) * size * size * 4;
      copies[layer].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, layer, 1};
      copies[layer].imageExtent = {size, size, 1};
    }
    vk<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(command, images[1], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                               buffer, 2, copies.data());
    VkMemoryBarrier to_host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT,
                            VK_ACCESS_HOST_READ_BIT};
    vk<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                                         VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &to_host, 0, nullptr, 0,
                                                         nullptr);
    check(vk<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(command), "vkEndCommandBuffer");
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    check(vk<PFN_vkCreateFence>("vkCreateFence")(device, &fence_info, nullptr, &fence), "vkCreateFence");
    VkQueue queue{};
    vk<PFN_vkGetDeviceQueue>("vkGetDeviceQueue")(device, family, index, &queue);
    if (!queue) throw std::runtime_error("no queue");
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    // The device was created a moment ago and nothing else has its queues yet.
    // No queue lock: gfx::queue_mutex reaches gpu_device(), whose one-time
    // initializer is what creates the shared device, and waited on itself.
    check(vk<PFN_vkQueueSubmit>("vkQueueSubmit")(queue, 1, &submit, fence), "vkQueueSubmit");
    idle = false;
    check(vk<PFN_vkWaitForFences>("vkWaitForFences")(device, 1, &fence, VK_TRUE, 1'000'000'000), "vkWaitForFences");
    idle = true;
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, host, 0, VK_WHOLE_SIZE};
    check(vk<PFN_vkInvalidateMappedMemoryRanges>("vkInvalidateMappedMemoryRanges")(device, 1, &range),
          "vkInvalidateMappedMemoryRanges");
    const auto* pixels = static_cast<const std::uint8_t*>(mapped);
    return {pixels[0], pixels[std::size_t(size) * size * 4]};
  }
};

enum class Outcome { unavailable, every_view, view_0_only };

std::filesystem::path probe_file(const VkPhysicalDeviceProperties& p) {
  try {
    const auto data = paths::data_dir();
    if (data.empty()) return {};
    return data / "cache" / "gpu-probes" /
           std::format("multiview-resolve-v{}-{:04x}-{:04x}-{:08x}.txt", probe_version, p.vendorID, p.deviceID,
                       p.driverVersion);
  } catch (...) {
    return {};
  }
}
Outcome cached(const std::filesystem::path& file) {
  try {
    std::error_code ec;
    if (file.empty() || !std::filesystem::is_regular_file(file, ec)) return Outcome::unavailable;
    const auto text = paths::read(file, 64);
    if (text.starts_with("every-view")) return Outcome::every_view;
    if (text.starts_with("view-0-only")) return Outcome::view_0_only;
  } catch (...) {
  }
  return Outcome::unavailable;
}
void keep(const std::filesystem::path& file, Outcome outcome) {
  if (file.empty() || outcome == Outcome::unavailable) return;
  try {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    paths::atomic_write(file, outcome == Outcome::every_view ? "every-view\n" : "view-0-only\n");
  } catch (...) {
  }
}
Outcome run_probe(VkDevice device, VkPhysicalDevice physical, PFN_vkGetInstanceProcAddr gipa, VkInstance instance,
                  PFN_vkGetDeviceProcAddr raw, std::span<const VkDeviceQueueCreateInfo> queues) {
  try {
    auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    if (!families) throw std::runtime_error("no queue family query");
    std::uint32_t count = 0;
    families(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> properties(count);
    families(physical, &count, properties.data());
    std::optional<std::uint32_t> family;
    for (const auto& q : queues)
      if (!family && !q.flags && q.queueCount && q.queueFamilyIndex < count &&
          (properties[q.queueFamilyIndex].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        family = q.queueFamilyIndex;
    if (!family) throw std::runtime_error("no graphics queue");
    Probe probe{device, raw};
    reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(instance, "vkGetPhysicalDeviceMemoryProperties"))(
        physical, &probe.memory_properties);
    const auto red = probe.run(*family, 0);
    if (red[0] != 255) {
      log::warn("gfx", "Multiview resolve self-test: view 0 read red {} instead of 255", red[0]);
      return Outcome::unavailable;
    }
    return red[1] == 255 ? Outcome::every_view : Outcome::view_0_only;
  } catch (const std::exception& e) {
    log::warn("gfx", "Multiview resolve self-test could not run: {}", e.what());
  } catch (...) {
    log::warn("gfx", "Multiview resolve self-test could not run");
  }
  return Outcome::unavailable;
}

// ---- Hooks --------------------------------------------------------------------------------

constexpr bool unused(std::uint32_t attachment) { return attachment == VK_ATTACHMENT_UNUSED; }
// Whether `attachment` is read or written by any subpass from `first` on.
template <class Subpass, class Reference>
bool used_from(std::span<const Subpass> subpasses, std::size_t first, std::uint32_t attachment) {
  auto in = [&](const Reference* references, std::uint32_t n) {
    for (std::uint32_t i = 0; references && i < n; ++i)
      if (references[i].attachment == attachment) return true;
    return false;
  };
  for (auto s = first; s < subpasses.size(); ++s) {
    const auto& p = subpasses[s];
    if (in(p.pInputAttachments, p.inputAttachmentCount) || in(p.pColorAttachments, p.colorAttachmentCount) ||
        in(p.pResolveAttachments, p.colorAttachmentCount) ||
        (p.pDepthStencilAttachment && p.pDepthStencilAttachment->attachment == attachment))
      return true;
  }
  return false;
}
// Takes the color resolves out of multiview subpasses in copies of the pass description.
// `masks` gives each subpass's view mask. Fills `resolves`; `references` keeps the edited
// resolve arrays alive.
template <class Info, class Attachment, class Subpass, class Reference>
void take_resolves(Info& info, std::vector<Attachment>& attachments, std::vector<Subpass>& subpasses,
                   std::vector<std::vector<Reference>>& references, std::span<const std::uint32_t> masks,
                   std::vector<Resolve>& resolves) {
  attachments.assign(info.pAttachments, info.pAttachments + info.attachmentCount);
  subpasses.assign(info.pSubpasses, info.pSubpasses + info.subpassCount);
  references.resize(subpasses.size());
  for (std::size_t s = 0; s < subpasses.size(); ++s) {
    auto& p = subpasses[s];
    const auto mask = s < masks.size() ? masks[s] : 0;
    if (!mask || !p.pResolveAttachments) continue;
    auto& edited = references[s];
    edited.assign(p.pResolveAttachments, p.pResolveAttachments + p.colorAttachmentCount);
    bool kept = false, taken = false;
    for (std::uint32_t c = 0; c < p.colorAttachmentCount; ++c) {
      const auto color = p.pColorAttachments[c].attachment, target = edited[c].attachment;
      if (unused(target)) continue;
      // Resolved in this subpass and read by a later one: only a resolve in the pass serves that.
      if (unused(color) || color >= attachments.size() || target >= attachments.size() ||
          used_from<Subpass, Reference>(subpasses, s + 1, color) ||
          used_from<Subpass, Reference>(subpasses, s + 1, target)) {
        kept = true;
        continue;
      }
      auto& a = attachments[color];
      if (a.storeOp != VK_ATTACHMENT_STORE_OP_STORE) a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      resolves.push_back({color, target, mask, a.finalLayout, attachments[target].finalLayout});
      edited[c].attachment = VK_ATTACHMENT_UNUSED;
      taken = true;
    }
    if (taken) p.pResolveAttachments = kept ? edited.data() : nullptr;
  }
  if (!resolves.empty()) {
    info.pAttachments = attachments.data();
    info.pSubpasses = subpasses.data();
  }
}
void remember_pass(Device& d, VkRenderPass pass, std::vector<Resolve> resolves) {
  std::lock_guard lock(d.mutex);
  if (!d.logged_pass) {
    d.logged_pass = true;
    log::info("gfx", "Multiview resolve: a render pass resolves its views after the pass ({} attachment{})",
              resolves.size(), resolves.size() == 1 ? "" : "s");
  }
  d.passes[pass] = std::move(resolves);
}

VkResult VKAPI_CALL create_render_pass(VkDevice device, const VkRenderPassCreateInfo* info,
                                       const VkAllocationCallbacks* alloc, VkRenderPass* out) {
  const auto d = find(device);
  if (!d) return forward<PFN_vkCreateRenderPass>("vkCreateRenderPass")(device, info, alloc, out);
  const VkRenderPassMultiviewCreateInfo* multiview = nullptr;
  for (auto* p = static_cast<const VkBaseInStructure*>(info->pNext); p; p = p->pNext)
    if (p->sType == VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO)
      multiview = reinterpret_cast<const VkRenderPassMultiviewCreateInfo*>(p);
  if (!multiview || !multiview->subpassCount) return d->create_pass(device, info, alloc, out);
  auto copy = *info;
  std::vector<VkAttachmentDescription> attachments;
  std::vector<VkSubpassDescription> subpasses;
  std::vector<std::vector<VkAttachmentReference>> references;
  std::vector<Resolve> resolves;
  take_resolves(copy, attachments, subpasses, references,
                std::span(multiview->pViewMasks, multiview->subpassCount), resolves);
  const auto result = d->create_pass(device, &copy, alloc, out);
  if (result == VK_SUCCESS && !resolves.empty()) remember_pass(*d, *out, std::move(resolves));
  return result;
}
VkResult VKAPI_CALL create_render_pass2(VkDevice device, const VkRenderPassCreateInfo2* info,
                                        const VkAllocationCallbacks* alloc, VkRenderPass* out) {
  const auto d = find(device);
  if (!d) return forward<PFN_vkCreateRenderPass2>("vkCreateRenderPass2")(device, info, alloc, out);
  std::vector<std::uint32_t> masks(info->subpassCount);
  bool any = false;
  for (std::uint32_t s = 0; s < info->subpassCount; ++s) any |= (masks[s] = info->pSubpasses[s].viewMask) != 0;
  if (!any) return d->create_pass2(device, info, alloc, out);
  auto copy = *info;
  std::vector<VkAttachmentDescription2> attachments;
  std::vector<VkSubpassDescription2> subpasses;
  std::vector<std::vector<VkAttachmentReference2>> references;
  std::vector<Resolve> resolves;
  take_resolves(copy, attachments, subpasses, references, masks, resolves);
  const auto result = d->create_pass2(device, &copy, alloc, out);
  if (result == VK_SUCCESS && !resolves.empty()) remember_pass(*d, *out, std::move(resolves));
  return result;
}
void VKAPI_CALL destroy_render_pass(VkDevice device, VkRenderPass pass, const VkAllocationCallbacks* alloc) {
  const auto d = find(device);
  if (!d) return forward<PFN_vkDestroyRenderPass>("vkDestroyRenderPass")(device, pass, alloc);
  {
    std::lock_guard lock(d->mutex);
    d->passes.erase(pass);
  }
  d->destroy_pass(device, pass, alloc);
}

bool external_memory(const void* next) {
  for (auto* p = static_cast<const VkBaseInStructure*>(next); p; p = p->pNext)
    if (p->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO) return true;
  return false;
}
VkResult VKAPI_CALL create_image(VkDevice device, const VkImageCreateInfo* info, const VkAllocationCallbacks* alloc,
                                 VkImage* out) {
  const auto d = find(device);
  if (!d) return forward<PFN_vkCreateImage>("vkCreateImage")(device, info, alloc, out);
  // The explicit resolve copies from multisampled color images into array color images.
  if (!(info->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || external_memory(info->pNext))
    return d->create_image(device, info, alloc, out);
  auto copy = *info;
  if (copy.samples != VK_SAMPLE_COUNT_1_BIT) {
    copy.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    copy.usage &= ~VkImageUsageFlags(VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT);
  } else if (copy.arrayLayers > 1) {
    copy.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  }
  return d->create_image(device, &copy, alloc, out);
}
VkResult VKAPI_CALL create_image_view(VkDevice device, const VkImageViewCreateInfo* info,
                                      const VkAllocationCallbacks* alloc, VkImageView* out) {
  const auto d = find(device);
  if (!d) return forward<PFN_vkCreateImageView>("vkCreateImageView")(device, info, alloc, out);
  const auto result = d->create_view(device, info, alloc, out);
  if (result == VK_SUCCESS && (info->subresourceRange.aspectMask & VK_IMAGE_ASPECT_COLOR_BIT)) {
    std::lock_guard lock(d->mutex);
    d->views[*out] = {info->image, info->subresourceRange.baseMipLevel, info->subresourceRange.baseArrayLayer};
  }
  return result;
}
void VKAPI_CALL destroy_image_view(VkDevice device, VkImageView view, const VkAllocationCallbacks* alloc) {
  const auto d = find(device);
  if (!d) return forward<PFN_vkDestroyImageView>("vkDestroyImageView")(device, view, alloc);
  {
    std::lock_guard lock(d->mutex);
    d->views.erase(view);
  }
  d->destroy_view(device, view, alloc);
}
VkResult VKAPI_CALL create_framebuffer(VkDevice device, const VkFramebufferCreateInfo* info,
                                       const VkAllocationCallbacks* alloc, VkFramebuffer* out) {
  const auto d = find(device);
  if (!d) return forward<PFN_vkCreateFramebuffer>("vkCreateFramebuffer")(device, info, alloc, out);
  const auto result = d->create_framebuffer(device, info, alloc, out);
  if (result == VK_SUCCESS && !(info->flags & VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT) && info->pAttachments) {
    std::lock_guard lock(d->mutex);
    if (!d->passes.empty())  // a pass begun with it may be another compatible one
      d->framebuffers[*out].assign(info->pAttachments, info->pAttachments + info->attachmentCount);
  }
  return result;
}
void VKAPI_CALL destroy_framebuffer(VkDevice device, VkFramebuffer framebuffer, const VkAllocationCallbacks* alloc) {
  const auto d = find(device);
  if (!d) return forward<PFN_vkDestroyFramebuffer>("vkDestroyFramebuffer")(device, framebuffer, alloc);
  {
    std::lock_guard lock(d->mutex);
    d->framebuffers.erase(framebuffer);
  }
  d->destroy_framebuffer(device, framebuffer, alloc);
}

// The resolves a pass begun with `info` will need, with the device's mutex held.
std::vector<Pending> pending_for(Device& d, const VkRenderPassBeginInfo& info) {
  std::vector<Pending> out;
  const auto pass = d.passes.find(info.renderPass);
  if (pass == d.passes.end()) return out;
  const VkImageView* views = nullptr;
  std::size_t count = 0;
  for (auto* p = static_cast<const VkBaseInStructure*>(info.pNext); p; p = p->pNext)
    if (p->sType == VK_STRUCTURE_TYPE_RENDER_PASS_ATTACHMENT_BEGIN_INFO) {
      const auto* attachments = reinterpret_cast<const VkRenderPassAttachmentBeginInfo*>(p);
      views = attachments->pAttachments;
      count = attachments->attachmentCount;
    }
  if (!views) {
    const auto framebuffer = d.framebuffers.find(info.framebuffer);
    if (framebuffer == d.framebuffers.end()) return out;
    views = framebuffer->second.data();
    count = framebuffer->second.size();
  }
  for (const auto& r : pass->second) {
    if (r.color >= count || r.target >= count) continue;
    const auto color = d.views.find(views[r.color]), target = d.views.find(views[r.target]);
    if (color == d.views.end() || target == d.views.end()) continue;
    out.push_back({color->second.image, target->second.image, color->second.mip, color->second.base_layer,
                   target->second.mip, target->second.base_layer, r.view_mask, r.color_layout, r.target_layout,
                   info.renderArea});
  }
  return out;
}
void begin_pass(Device& d, VkCommandBuffer command, const VkRenderPassBeginInfo* info) {
  std::lock_guard lock(d.mutex);
  if (d.passes.empty()) return;
  auto pending = pending_for(d, *info);
  if (pending.empty()) d.recording.erase(command);
  else d.recording[command] = std::move(pending);
}
// Each view of each pending resolve, by vkCmdResolveImage, from and back to the layouts the pass left.
void record_resolves(Device& d, VkCommandBuffer command, const std::vector<Pending>& pending) {
  std::vector<VkImageMemoryBarrier> before, after;
  for (const auto& p : pending) {
    if (p.color_layout == VK_IMAGE_LAYOUT_UNDEFINED || p.target_layout == VK_IMAGE_LAYOUT_UNDEFINED) continue;
    const auto layers = std::uint32_t(std::bit_width(p.view_mask));
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.image = p.color;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, p.color_mip, 1, p.color_layer, layers};
    b.oldLayout = p.color_layout;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    before.push_back(b);
    std::swap(b.oldLayout, b.newLayout);
    b.srcAccessMask = 0;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    after.push_back(b);
    b.image = p.target;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, p.target_mip, 1, p.target_layer, layers};
    b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = p.target_layout;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    before.push_back(b);
    std::swap(b.oldLayout, b.newLayout);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    after.push_back(b);
  }
  if (before.empty()) return;
  d.barrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
            std::uint32_t(before.size()), before.data());
  for (const auto& p : pending) {
    if (p.color_layout == VK_IMAGE_LAYOUT_UNDEFINED || p.target_layout == VK_IMAGE_LAYOUT_UNDEFINED) continue;
    std::vector<VkImageResolve> regions;
    for (std::uint32_t view = 0; view < 32; ++view) {
      if (!(p.view_mask & (1u << view))) continue;
      VkImageResolve r{};
      r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, p.color_mip, p.color_layer + view, 1};
      r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, p.target_mip, p.target_layer + view, 1};
      r.srcOffset = r.dstOffset = {p.area.offset.x, p.area.offset.y, 0};
      r.extent = {p.area.extent.width, p.area.extent.height, 1};
      regions.push_back(r);
    }
    d.resolve_image(command, p.color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p.target,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, std::uint32_t(regions.size()), regions.data());
  }
  d.barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr,
            std::uint32_t(after.size()), after.data());
}
std::vector<Pending> take_pending(Device& d, VkCommandBuffer command) {
  std::lock_guard lock(d.mutex);
  const auto it = d.recording.find(command);
  if (it == d.recording.end()) return {};
  auto out = std::move(it->second);
  d.recording.erase(it);
  return out;
}

void VKAPI_CALL cmd_begin_render_pass(VkCommandBuffer command, const VkRenderPassBeginInfo* info,
                                      VkSubpassContents contents) {
  const auto d = find(command);
  if (!d) return forward<PFN_vkCmdBeginRenderPass>("vkCmdBeginRenderPass")(command, info, contents);
  begin_pass(*d, command, info);
  d->begin_pass(command, info, contents);
}
void VKAPI_CALL cmd_begin_render_pass2(VkCommandBuffer command, const VkRenderPassBeginInfo* info,
                                       const VkSubpassBeginInfo* subpass) {
  const auto d = find(command);
  if (!d) return forward<PFN_vkCmdBeginRenderPass2>("vkCmdBeginRenderPass2")(command, info, subpass);
  begin_pass(*d, command, info);
  d->begin_pass2(command, info, subpass);
}
void VKAPI_CALL cmd_end_render_pass(VkCommandBuffer command) {
  const auto d = find(command);
  if (!d) return forward<PFN_vkCmdEndRenderPass>("vkCmdEndRenderPass")(command);
  d->end_pass(command);
  if (const auto pending = take_pending(*d, command); !pending.empty()) record_resolves(*d, command, pending);
}
void VKAPI_CALL cmd_end_render_pass2(VkCommandBuffer command, const VkSubpassEndInfo* info) {
  const auto d = find(command);
  if (!d) return forward<PFN_vkCmdEndRenderPass2>("vkCmdEndRenderPass2")(command, info);
  d->end_pass2(command, info);
  if (const auto pending = take_pending(*d, command); !pending.empty()) record_resolves(*d, command, pending);
}
// Dynamic rendering: averaged color resolves of a multiview rendering that neither suspends
// nor resumes are taken out and recorded when it ends.
void VKAPI_CALL cmd_begin_rendering(VkCommandBuffer command, const VkRenderingInfo* info) {
  const auto d = find(command);
  if (!d) return forward<PFN_vkCmdBeginRendering>("vkCmdBeginRendering")(command, info);
  if (!info->viewMask || (info->flags & (VK_RENDERING_SUSPENDING_BIT | VK_RENDERING_RESUMING_BIT)))
    return d->begin_rendering(command, info);
  std::vector<VkRenderingAttachmentInfo> colors(info->pColorAttachments,
                                                info->pColorAttachments + info->colorAttachmentCount);
  std::vector<Pending> pending;
  {
    std::lock_guard lock(d->mutex);
    for (auto& c : colors) {
      if (!c.imageView || !c.resolveImageView || c.resolveMode != VK_RESOLVE_MODE_AVERAGE_BIT) continue;
      const auto color = d->views.find(c.imageView), target = d->views.find(c.resolveImageView);
      if (color == d->views.end() || target == d->views.end()) continue;
      pending.push_back({color->second.image, target->second.image, color->second.mip, color->second.base_layer,
                         target->second.mip, target->second.base_layer, info->viewMask, c.imageLayout,
                         c.resolveImageLayout, info->renderArea});
      c.resolveMode = VK_RESOLVE_MODE_NONE;
      c.resolveImageView = VK_NULL_HANDLE;
      c.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    if (pending.empty()) {
      d->recording.erase(command);
    } else {
      if (!d->logged_rendering) {
        d->logged_rendering = true;
        log::info("gfx", "Multiview resolve: dynamic rendering resolves its views when it ends");
      }
      d->recording[command] = pending;
    }
  }
  if (pending.empty()) return d->begin_rendering(command, info);
  auto copy = *info;
  copy.pColorAttachments = colors.data();
  d->begin_rendering(command, &copy);
}
void VKAPI_CALL cmd_end_rendering(VkCommandBuffer command) {
  const auto d = find(command);
  if (!d) return forward<PFN_vkCmdEndRendering>("vkCmdEndRendering")(command);
  d->end_rendering(command);
  if (const auto pending = take_pending(*d, command); !pending.empty()) record_resolves(*d, command, pending);
}

template <class F> F next(PFN_vkGetDeviceProcAddr raw, VkDevice device, const char* name, const char* alias = nullptr) {
  if (auto f = foveation::proc(name)) return reinterpret_cast<F>(f);
  auto f = raw(device, name);
  if (!f && alias) f = raw(device, alias);
  return reinterpret_cast<F>(f);
}
}  // namespace

bool enabled(const VkDeviceCreateInfo& info) {
  for (auto* p = static_cast<const VkBaseInStructure*>(info.pNext); p; p = p->pNext) {
    if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES)
      return reinterpret_cast<const VkPhysicalDeviceMultiviewFeatures*>(p)->multiview != VK_FALSE;
    if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES)
      return reinterpret_cast<const VkPhysicalDeviceVulkan11Features*>(p)->multiview != VK_FALSE;
  }
  return false;
}

void register_device(VkDevice device, VkPhysicalDevice physical, PFN_vkGetInstanceProcAddr gipa,
                     VkInstance instance, PFN_vkGetDeviceProcAddr raw, const VkDeviceCreateInfo& info) {
  if (!device || !gipa || !raw) {
    log::warn("gfx", "Multiview resolve: no device or loader to check (device={} gipa={} raw={})",
              device != VK_NULL_HANDLE, gipa != nullptr, raw != nullptr);
    return;
  }
  {
    std::lock_guard lock(registry_mutex);
    fallback_gipa = gipa;
    fallback_instance = instance;
  }
  if (!enabled(info)) return;
  try {
    VkPhysicalDeviceProperties p{};
    reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"))(physical, &p);
    // VENTURE_MULTIVIEW_RESOLVE=explicit or =driver chooses without the self-test.
    const auto* forced = venture::environment::getenv("VENTURE_MULTIVIEW_RESOLVE");
    const std::string_view force = forced ? forced : "";
    const auto file = probe_file(p);
    auto outcome = force == "explicit" ? Outcome::view_0_only
                 : force == "driver"   ? Outcome::every_view
                                       : cached(file);
    const bool known = outcome != Outcome::unavailable;
    double milliseconds = 0;
    if (!known) {
      const auto start = std::chrono::steady_clock::now();
      outcome = run_probe(device, physical, gipa, instance, raw,
                          std::span(info.pQueueCreateInfos, info.queueCreateInfoCount));
      milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
      keep(file, outcome);
    }
    const auto timing = !force.empty() ? std::string("set by VENTURE_MULTIVIEW_RESOLVE")
                      : known          ? std::string("cached")
                                       : std::format("{:.1f} ms", milliseconds);
    if (outcome != Outcome::view_0_only) {
      if (outcome == Outcome::every_view)
        log::info("gfx", "Multiview resolve self-test ({}): {} resolves every view", timing, p.deviceName);
      else
        log::warn("gfx", "Multiview resolve self-test ({}): no result for {}; the driver's resolves are used",
                  timing, p.deviceName);
      return;
    }
    auto d = std::make_shared<Device>();
    d->device = device;
    d->create_image = next<PFN_vkCreateImage>(raw, device, "vkCreateImage");
    d->create_view = next<PFN_vkCreateImageView>(raw, device, "vkCreateImageView");
    d->destroy_view = next<PFN_vkDestroyImageView>(raw, device, "vkDestroyImageView");
    d->create_framebuffer = next<PFN_vkCreateFramebuffer>(raw, device, "vkCreateFramebuffer");
    d->destroy_framebuffer = next<PFN_vkDestroyFramebuffer>(raw, device, "vkDestroyFramebuffer");
    d->create_pass = next<PFN_vkCreateRenderPass>(raw, device, "vkCreateRenderPass");
    d->create_pass2 = next<PFN_vkCreateRenderPass2>(raw, device, "vkCreateRenderPass2", "vkCreateRenderPass2KHR");
    d->destroy_pass = next<PFN_vkDestroyRenderPass>(raw, device, "vkDestroyRenderPass");
    d->begin_pass = next<PFN_vkCmdBeginRenderPass>(raw, device, "vkCmdBeginRenderPass");
    d->begin_pass2 =
        next<PFN_vkCmdBeginRenderPass2>(raw, device, "vkCmdBeginRenderPass2", "vkCmdBeginRenderPass2KHR");
    d->end_pass = next<PFN_vkCmdEndRenderPass>(raw, device, "vkCmdEndRenderPass");
    d->end_pass2 = next<PFN_vkCmdEndRenderPass2>(raw, device, "vkCmdEndRenderPass2", "vkCmdEndRenderPass2KHR");
    d->begin_rendering = next<PFN_vkCmdBeginRendering>(raw, device, "vkCmdBeginRendering", "vkCmdBeginRenderingKHR");
    d->end_rendering = next<PFN_vkCmdEndRendering>(raw, device, "vkCmdEndRendering", "vkCmdEndRenderingKHR");
    d->resolve_image = reinterpret_cast<PFN_vkCmdResolveImage>(raw(device, "vkCmdResolveImage"));
    d->barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(raw(device, "vkCmdPipelineBarrier"));
    if (!d->create_image || !d->create_view || !d->destroy_view || !d->create_framebuffer ||
        !d->destroy_framebuffer || !d->create_pass || !d->destroy_pass || !d->begin_pass || !d->end_pass ||
        !d->resolve_image || !d->barrier) {
      log::warn("gfx", "Multiview resolve: {} resolves only view 0, and its functions could not be hooked",
                p.deviceName);
      return;
    }
    log::info("gfx", "Multiview resolve self-test ({}): {} resolves only view 0; multiview passes resolve each view "
              "with vkCmdResolveImage", timing, p.deviceName);
    std::lock_guard lock(registry_mutex);
    devices[dispatch_key(device)] = std::move(d);
    device_count.store(int(devices.size()), std::memory_order_release);
  } catch (const std::exception& e) {
    log::warn("gfx", "Multiview resolve check failed: {}", e.what());
  } catch (...) {
    log::warn("gfx", "Multiview resolve check failed");
  }
}

void release_device(VkDevice device) {
  if (!device || !device_count.load(std::memory_order_acquire)) return;
  std::lock_guard lock(registry_mutex);
  const auto it = devices.find(dispatch_key(device));
  if (it == devices.end() || it->second->device != device) return;
  devices.erase(it);
  device_count.store(int(devices.size()), std::memory_order_release);
}

PFN_vkVoidFunction proc(std::string_view name) {
  if (!device_count.load(std::memory_order_acquire)) return nullptr;
  auto fn = [](auto f) { return reinterpret_cast<PFN_vkVoidFunction>(f); };
  if (name == "vkCreateImage") return fn(create_image);
  if (name == "vkCreateImageView") return fn(create_image_view);
  if (name == "vkDestroyImageView") return fn(destroy_image_view);
  if (name == "vkCreateFramebuffer") return fn(create_framebuffer);
  if (name == "vkDestroyFramebuffer") return fn(destroy_framebuffer);
  if (name == "vkCreateRenderPass") return fn(create_render_pass);
  if (name == "vkCreateRenderPass2" || name == "vkCreateRenderPass2KHR") return fn(create_render_pass2);
  if (name == "vkDestroyRenderPass") return fn(destroy_render_pass);
  if (name == "vkCmdBeginRenderPass") return fn(cmd_begin_render_pass);
  if (name == "vkCmdBeginRenderPass2" || name == "vkCmdBeginRenderPass2KHR") return fn(cmd_begin_render_pass2);
  if (name == "vkCmdEndRenderPass") return fn(cmd_end_render_pass);
  if (name == "vkCmdEndRenderPass2" || name == "vkCmdEndRenderPass2KHR") return fn(cmd_end_render_pass2);
  if (name == "vkCmdBeginRendering" || name == "vkCmdBeginRenderingKHR") return fn(cmd_begin_rendering);
  if (name == "vkCmdEndRendering" || name == "vkCmdEndRenderingKHR") return fn(cmd_end_rendering);
  return nullptr;
}
}  // namespace venture::gfx::multiview_resolve
