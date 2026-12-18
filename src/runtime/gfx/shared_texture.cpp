#include "gfx/shared_texture.h"

#include <array>
#include <mutex>
#include <stdexcept>

#include "common/log.h"
#include "gfx/gpu_device.h"
#include "gfx/shared_image_export.h"
#include "gfx/shared_image_import.h"

#include "gfx/xr_images.h"
#include "hle/gles/gles_state.h"

namespace venture::gfx {
namespace {
// EGL_ANGLE_vulkan_image tokens absent from the Khronos EGL headers.
#ifndef EGL_VULKAN_IMAGE_ANGLE
constexpr EGLenum EGL_VULKAN_IMAGE_ANGLE = 0x34D3;
constexpr EGLint EGL_VULKAN_IMAGE_CREATE_INFO_HI_ANGLE = 0x34D4;
constexpr EGLint EGL_VULKAN_IMAGE_CREATE_INFO_LO_ANGLE = 0x34D5;
#endif
using ExportImage = EGLBoolean (*)(EGLDisplay, EGLImageKHR, void*, void*);
using TransferTextures = void (*)(GLuint, const GLuint*, GLenum*);
using AcquireTextures = void (*)(GLuint, const GLuint*, const GLenum*);

PFN_vkVoidFunction device_proc(const char* name) {
  auto& gpu = gpu_device();
  static const auto get = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
      gpu.get_instance_proc_addr(gpu.instance, "vkGetDeviceProcAddr"));
  return get ? get(gpu.device, name) : nullptr;
}
template <class T> T vk(const char* name) { return reinterpret_cast<T>(device_proc(name)); }

// ANGLE and image transfers use the same queue. GL can sample immediately
// after the acquire or copy in submission order. Keep the previous picture
// alive until the release fence signals, deferring the CPU wait to command
// buffer reuse, by which time it is usually complete.
struct Copier {
  std::mutex lock;
  SharedImageImports imports;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer command = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  VkSemaphore released = VK_NULL_HANDLE;
  std::shared_ptr<const SharedImage> pending;
  EGLImageKHR destination = EGL_NO_IMAGE_KHR;
  bool ready = false, failed = false;
  bool finish() {
    if (!pending) return true;
    const auto result = vk<PFN_vkWaitForFences>("vkWaitForFences")(
        gpu_device().device, 1, &fence, VK_TRUE, UINT64_MAX);
    pending.reset();
    destination = EGL_NO_IMAGE_KHR;
    if (result != VK_SUCCESS) {
      log::warn("media", "Surface texture copy fence failed: VkResult={}", int(result));
      failed = true;
      ready = false;
      return false;
    }
    return true;
  }
  bool initialize() {
    if (ready || failed) return ready;
    failed = true;
    auto& gpu = gpu_device();
    imports.bind(gpu.device, device_proc);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = gpu.queue_family;
    if (vk<PFN_vkCreateCommandPool>("vkCreateCommandPool")(gpu.device, &pool_info, nullptr, &pool) != VK_SUCCESS)
      return false;
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                         VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    if (vk<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(gpu.device, &allocate, &command) != VK_SUCCESS)
      return false;
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vk<PFN_vkCreateFence>("vkCreateFence")(gpu.device, &fence_info, nullptr, &fence) != VK_SUCCESS) return false;
    VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (vk<PFN_vkCreateSemaphore>("vkCreateSemaphore")(gpu.device, &semaphore_info, nullptr, &released) != VK_SUCCESS)
      return false;
    failed = false;
    return ready = true;
  }
  template<class Record>
  bool submit(Record record, std::string* error) {
    auto& gpu = gpu_device();
    auto fail = [&](const char* what, VkResult result) {
      if (error) *error = std::string(what) + " failed: VkResult=" + std::to_string(int(result));
      return false;
    };
    VkResult result = vk<PFN_vkResetCommandBuffer>("vkResetCommandBuffer")(command, 0);
    if (result != VK_SUCCESS) return fail("vkResetCommandBuffer", result);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    result = vk<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(command, &begin);
    if (result != VK_SUCCESS) return fail("vkBeginCommandBuffer", result);
    record(gpu);
    result = vk<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(command);
    if (result != VK_SUCCESS) return fail("vkEndCommandBuffer", result);
    result = vk<PFN_vkResetFences>("vkResetFences")(gpu.device, 1, &fence);
    if (result != VK_SUCCESS) return fail("vkResetFences", result);
    // glReleaseTexturesANGLE queues the draw, but the external texture
    // can still be in use by that draw. On lavapipe the image barrier
    // alone allowed the next copy to overwrite it during sampling. Signal
    // after ANGLE's submission, then wait on the GPU before touching the
    // image. The copy fence retires the wait before we reuse the semaphore.
    VkPipelineStageFlags stages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo batch[2]{{VK_STRUCTURE_TYPE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SUBMIT_INFO}};
    batch[0].signalSemaphoreCount = 1;
    batch[0].pSignalSemaphores = &released;
    batch[1].waitSemaphoreCount = 1;
    batch[1].pWaitSemaphores = &released;
    batch[1].pWaitDstStageMask = &stages;
    batch[1].commandBufferCount = 1;
    batch[1].pCommandBuffers = &command;
    {
      // ANGLE submits to this queue too (gfx/gpu_device.h).
      std::lock_guard queue(gpu.queue_lock);
      if (!lock_angle_queue()) {
        if (error) *error = "ANGLE queue lock unavailable";
        return false;
      }
      result = vk<PFN_vkQueueSubmit>("vkQueueSubmit")(gpu.queue, 2, batch, fence);
      unlock_angle_queue();
    }
    if (result != VK_SUCCESS) return fail("vkQueueSubmit", result);
    return true;
  }
  // Copy the whole source (released to EXTERNAL in GENERAL) into target.
  bool copy(VkImage source, VkImage target, VkImageLayout to, std::uint32_t width,
            std::uint32_t height, std::string* error) {
    return submit([&](GpuDevice& gpu) {
      VkImageMemoryBarrier barriers[2]{{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}, {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}};
      // Acquire the producer's release.
      barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      barriers[0].oldLayout = barriers[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
      barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
      barriers[0].dstQueueFamilyIndex = gpu.queue_family;
      barriers[0].image = source;
      barriers[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      // The semaphore retires previous reads. Discard the entire target.
      // A new, unwritten ANGLE texture still has UNDEFINED layout even
      // when the device uses GENERAL for all subsequent accesses.
      barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      barriers[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      barriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      barriers[1].srcQueueFamilyIndex = barriers[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barriers[1].image = target;
      barriers[1].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      vk<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);
      VkImageCopy region{};
      region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.extent = {width, height, 1};
      vk<PFN_vkCmdCopyImage>("vkCmdCopyImage")(command, source, VK_IMAGE_LAYOUT_GENERAL, target,
          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
      auto& done = barriers[1];
      barriers[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      barriers[0].dstAccessMask = 0;
      barriers[0].srcQueueFamilyIndex = gpu.queue_family;
      barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
      done.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      done.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      done.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      done.newLayout = to;
      vk<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);
    }, error);
  }
  bool release(VkImage source, VkImageLayout from, std::string* error) {
    return submit([&](GpuDevice& gpu) {
      VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      barrier.oldLayout = from;
      barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
      barrier.srcQueueFamilyIndex = gpu.queue_family;
      barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
      barrier.image = source;
      barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      vk<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
          VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    }, error);
  }
};
Copier& copier() {
  static Copier* instance = new Copier;  // lives with the process-wide device
  return *instance;
}
GLenum gl_layout(VkImageLayout layout) {
  return layout == VK_IMAGE_LAYOUT_GENERAL ? GL_LAYOUT_GENERAL_EXT : GL_LAYOUT_SHADER_READ_ONLY_EXT;
}
}  // namespace

bool gl_imports_shared_images() {
  // Never initializes graphics: a GLES consumer exists only once ANGLE does.
  if (!angle_initialized()) return false;
  static const bool supported = [] {
    if (!angle_shared_device()) return false;
    // gpu_device() publishes the host GPU identity (ANGLE may have created
    // the device through Venture's callbacks without it).
    if (!shared_image_device(gpu_device().device) || !host_gpu()) return false;
    return angle_proc("eglExportVkImageANGLE") && angle_proc("glReleaseTexturesANGLE") &&
           angle_proc("glAcquireTexturesANGLE") && angle_proc("glTexStorage2D");
  }();
  return supported;
}

// An EGLImage made from an application VkImage borrows it. ANGLE holds
// the sibling, but does not own the VkImage or its memory. Keep the lease
// with the GL object, including surviving bindings in shared contexts.
struct ExternalTexture {
  SharedImageImports imports;
  std::shared_ptr<const SharedImage> active;
  VkImage source = VK_NULL_HANDLE;
  EGLImageKHR image = EGL_NO_IMAGE_KHR;
  bool disabled = false;

  ~ExternalTexture() { retire(); }
  void retire() {
    if (!active) return;
    // The last reference was removed by texture deletion, replacement
    // or context teardown. A released EGL context has already flushed.
    // There is no following latch to return this slot to the producer.
    if (angle_function<PFNEGLGETCURRENTCONTEXTPROC, "eglGetCurrentContext">()() != EGL_NO_CONTEXT)
      angle_function<PFNGLFLUSHPROC, "glFlush">()();
    auto& state = copier();
    {
      std::lock_guard lock(state.lock);
      // Discard the previous contents. Each producer overwrites the
      // whole picture. Retire reads before destroying the import.
      if (state.finish() && state.release(source, VK_IMAGE_LAYOUT_UNDEFINED, nullptr)) {
        state.pending = std::move(active);
        state.finish();
      }
    }
    angle_function<PFNEGLDESTROYIMAGEKHRPROC, "eglDestroyImageKHR">()(angle_display(), image);
    image = EGL_NO_IMAGE_KHR;
    source = VK_NULL_HANDLE;
    imports.clear();
    active.reset();
  }

  // GL_TEXTURE_2D is bound to a private, temporary name. Transfer
  // ownership on that sibling without disturbing the external binding.
  bool sample(const std::shared_ptr<const SharedImage>& input, GLuint texture) {
    const auto& picture = *input;
    if (disabled || !(picture.usage & VK_IMAGE_USAGE_SAMPLED_BIT) || picture.allocation.expired()) return false;
    if (active && active->id == picture.id) return true;
    auto& state = copier();
    std::lock_guard lock(state.lock);
    if (!state.initialize() || !state.finish()) return false;
    if (!active) imports.bind(gpu_device().device, device_proc);
    VkImage next = imports.import(picture);
    if (!next) { disabled = true; return false; }
    VkExternalMemoryImageCreateInfo external{};
    const auto info = SharedImageImports::create_info(picture, external);
    const auto display = angle_display();
    const auto ptr = std::uint64_t(reinterpret_cast<std::uintptr_t>(&info));
    const EGLint attributes[]{EGL_VULKAN_IMAGE_CREATE_INFO_HI_ANGLE, EGLint(ptr >> 32),
                              EGL_VULKAN_IMAGE_CREATE_INFO_LO_ANGLE, EGLint(ptr), EGL_NONE};
    auto sibling = angle_function<PFNEGLCREATEIMAGEKHRPROC, "eglCreateImageKHR">()(
        display, EGL_NO_CONTEXT, EGL_VULKAN_IMAGE_ANGLE, &next, attributes);
    if (!sibling) { disabled = true; return false; }
    auto attach = angle_function<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC, "glEGLImageTargetTexture2DOES">();
    auto destroy = angle_function<PFNEGLDESTROYIMAGEKHRPROC, "eglDestroyImageKHR">();
    auto acquire = angle_function<AcquireTextures, "glAcquireTexturesANGLE">();
    GLenum previous = GL_NONE;
    VkImageLayout from = VK_IMAGE_LAYOUT_UNDEFINED;
    if (active) {
      attach(GL_TEXTURE_2D, image);
      angle_function<TransferTextures, "glReleaseTexturesANGLE">()(1, &texture, &previous);
      try {
        from = xr_released_layout(previous);
      } catch (const std::exception&) {
        acquire(1, &texture, &previous);
        destroy(display, sibling);
        disabled = true;
        return false;
      }
    }
    // Both transitions run after ANGLE's last use. The producer can
    // reuse the previous allocation as soon as this submission retires.
    if (!state.submit([&](GpuDevice& gpu) {
      VkImageMemoryBarrier barriers[2]{{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}, {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}};
      auto& b = barriers[0];
      b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
      b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
      b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
      b.dstQueueFamilyIndex = gpu.queue_family;
      b.image = next;
      b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      if (source) {
        auto& old = barriers[1];
        old.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        old.oldLayout = from;
        old.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        old.srcQueueFamilyIndex = gpu.queue_family;
        old.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
        old.image = source;
        old.subresourceRange = b.subresourceRange;
      }
      vk<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier")(state.command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, source ? 2 : 1, barriers);
    }, nullptr)) {
      if (active) acquire(1, &texture, &previous);
      destroy(display, sibling);
      disabled = true;
      return false;
    }
    attach(GL_TEXTURE_2D, sibling);
    const GLenum layout = GL_LAYOUT_GENERAL_EXT;
    acquire(1, &texture, &layout);
    if (!active) log::info("media", "Sampling imported video texture {}x{}", picture.width, picture.height);
    state.pending = active ? std::move(active) : input;
    if (image) destroy(display, image);
    source = next;
    image = sibling;
    active = input;
    return true;
  }
};

std::shared_ptr<ExternalTexture> bind_external_texture(GLuint name) {
  angle_function<PFNGLBINDTEXTUREPROC, "glBindTexture">()(GL_TEXTURE_EXTERNAL_OES, name);
  auto* context = current_gl_dispatch_state();
  if (!context) return {};
  auto get = angle_function<PFNGLGETINTEGERVPROC, "glGetIntegerv">();
  GLint unit{}, bound{};
  get(GL_ACTIVE_TEXTURE, &unit);
  get(GL_TEXTURE_BINDING_EXTERNAL_OES, &bound);
  if (GLuint(bound) != name) return {};  // invalid bind leaves the old object in place
  auto& units = context->external_units;
  if (!name) {
    units.erase(unit);
    return {};
  }
  std::shared_ptr<ExternalTexture> object;
  {
    auto& group = *context->textures;
    std::lock_guard lock(group.lock);
    auto& entry = group.external[name];
    if (!entry) entry = std::make_shared<ExternalTexture>();
    object = entry;
  }
  units[unit] = object;
  return object;
}

void external_textures_deleted(GLsizei n, const GLuint* names) {
  auto* context = current_gl_dispatch_state();
  if (!context || !names || n < 1) return;
  auto& group = *context->textures;
  for (GLsizei i = 0; i < n; ++i) {
    std::shared_ptr<ExternalTexture> removed;
    {
      std::lock_guard lock(group.lock);
      if (group.external.empty()) break;
      auto it = group.external.find(names[i]);
      if (it == group.external.end()) continue;
      removed = std::move(it->second);
      group.external.erase(it);
    }
    std::erase_if(context->external_units, [&](const auto& unit) { return unit.second == removed; });
  }
}

void attach_external_image(const std::shared_ptr<ExternalTexture>& binding, EGLImageKHR image) {
  angle_function<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC, "glEGLImageTargetTexture2DOES">()(GL_TEXTURE_EXTERNAL_OES, image);
  if (binding && binding->image != image) binding->retire();
}

struct SharedTextureStorage {
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLContext context = EGL_NO_CONTEXT;
  EGLImageKHR image = EGL_NO_IMAGE_KHR;
  std::uint32_t width = 0, height = 0;
  ~SharedTextureStorage() {
    if (image == EGL_NO_IMAGE_KHR) return;
    {
      auto& state = copier();
      std::lock_guard lock(state.lock);
      if (state.destination == image) state.finish();
    }
    angle_function<PFNEGLDESTROYIMAGEKHRPROC, "eglDestroyImageKHR">()(display, image);
  }
};

bool shared_image_texture(const std::shared_ptr<const SharedImage>& input,
                          const std::shared_ptr<ExternalTexture>& binding,
                          std::shared_ptr<SharedTextureStorage>& storage, SharedTexture* out, std::string* error) {
  const auto& picture = *input;
  *out = {};
  auto host = host_gpu();
  if (!gl_imports_shared_images() || !host || host->device_uuid != picture.device_uuid ||
      picture.format != VK_FORMAT_R8G8B8A8_UNORM || !picture.width || !picture.height) {
    if (error) *error = "shared image is not importable here";
    return false;
  }
  const auto display = angle_display();
  const auto context = angle_function<PFNEGLGETCURRENTCONTEXTPROC, "eglGetCurrentContext">()();
  if (context == EGL_NO_CONTEXT) {
    if (error) *error = "no current GL context";
    return false;
  }
  auto get = angle_function<PFNGLGETINTEGERVPROC, "glGetIntegerv">();
  auto bind = angle_function<PFNGLBINDTEXTUREPROC, "glBindTexture">();
  auto remove = angle_function<PFNGLDELETETEXTURESPROC, "glDeleteTextures">();
  GLint previous = 0;
  get(GL_TEXTURE_BINDING_2D, &previous);
  GLuint texture = 0;
  angle_function<PFNGLGENTEXTURESPROC, "glGenTextures">()(1, &texture);
  bind(GL_TEXTURE_2D, texture);
  auto parameter = angle_function<PFNGLTEXPARAMETERIPROC, "glTexParameteri">();
  parameter(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  parameter(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  if (binding && binding->sample(input, texture)) {
    bind(GL_TEXTURE_2D, GLuint(previous));
    storage.reset();
    out->texture = texture;
    out->image = binding->image;
    out->direct = true;
    return true;
  }
  if (storage && storage->display == display && storage->context == context &&
      storage->width == picture.width && storage->height == picture.height) {
    angle_function<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC, "glEGLImageTargetTexture2DOES">()(
        GL_TEXTURE_2D, storage->image);
  } else {
    storage = std::make_shared<SharedTextureStorage>();
    storage->display = display;
    storage->context = context;
    storage->width = picture.width;
    storage->height = picture.height;
    angle_function<PFNGLTEXSTORAGE2DPROC, "glTexStorage2D">()(GL_TEXTURE_2D, 1, GL_RGBA8, GLsizei(picture.width),
                                                              GLsizei(picture.height));
    const EGLint attributes[]{EGL_GL_TEXTURE_LEVEL_KHR, 0, EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    storage->image = angle_function<PFNEGLCREATEIMAGEKHRPROC, "eglCreateImageKHR">()(
        display, context, EGL_GL_TEXTURE_2D_KHR, reinterpret_cast<EGLClientBuffer>(std::uintptr_t(texture)), attributes);
  }
  bind(GL_TEXTURE_2D, GLuint(previous));
  const auto image = storage->image;
  auto discard = [&](const std::string& why) {
    storage.reset();
    remove(1, &texture);
    if (error) *error = why;
    return false;
  };
  if (image == EGL_NO_IMAGE_KHR) return discard("texture EGLImage failed");
  VkImage target = VK_NULL_HANDLE;
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  if (!angle_function<ExportImage, "eglExportVkImageANGLE">()(display, image, &target, &info) || !target ||
      info.format != VK_FORMAT_R8G8B8A8_UNORM || info.extent.width != picture.width ||
      info.extent.height != picture.height || info.mipLevels != 1 || info.arrayLayers != 1 ||
      !(info.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
    return discard("ANGLE texture export is incompatible");
  // Vulkan owns the texture between release and acquire (ANGLE_vulkan_image).
  GLenum released = GL_NONE;
  angle_function<TransferTextures, "glReleaseTexturesANGLE">()(1, &texture, &released);
  const auto to = angle_uses_general_layout() ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  bool copied = false;
  std::string failure;
  {
    auto& state = copier();
    std::lock_guard lock(state.lock);
    if (!state.initialize() || !state.finish()) {
      failure = "host copy setup failed";
    } else {
      VkResult import_result = VK_SUCCESS;
      const VkImage source = state.imports.import(picture, &import_result);
      if (!source) failure = "import failed: VkResult=" + std::to_string(int(import_result));
      else copied = state.copy(source, target, to, picture.width, picture.height, &failure);
      if (copied) {
        state.pending = input;
        state.destination = image;
      }
    }
  }
  // Hand the texture back either way; uncopied contents are undefined but the
  // texture is deleted below.
  const GLenum layout = copied ? gl_layout(to) : released;
  angle_function<AcquireTextures, "glAcquireTexturesANGLE">()(1, &texture, &layout);
  if (!copied) return discard(failure);
  out->texture = texture;
  out->image = image;
  return true;
}

// A GLES frame processor (for example Media3) renders into the EGL pbuffer
// behind an Android Surface. XR can be on a different logical device. Wrap
// dedicated, exportable VkImages in EGLImages so glCopyTexSubImage2D is the
// only copy out of the pbuffer, with no readback or staging upload.
struct FramebufferPool {
  struct Frame : SharedImageTarget<> {
    EGLImageKHR sibling = EGL_NO_IMAGE_KHR;
    ~Frame() {
      if (sibling != EGL_NO_IMAGE_KHR)
        angle_function<PFNEGLDESTROYIMAGEKHRPROC, "eglDestroyImageKHR">()(angle_display(), sibling);
    }
    bool create(std::uint32_t width, std::uint32_t height) {
      constexpr auto usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                             VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      if (!allocate(width, height, usage, true)) return false;
      const auto ptr = std::uint64_t(reinterpret_cast<std::uintptr_t>(&info));
      const EGLint attributes[]{EGL_VULKAN_IMAGE_CREATE_INFO_HI_ANGLE, EGLint(ptr >> 32),
                                EGL_VULKAN_IMAGE_CREATE_INFO_LO_ANGLE, EGLint(ptr), EGL_NONE};
      sibling = angle_function<PFNEGLCREATEIMAGEKHRPROC, "eglCreateImageKHR">()(
          angle_display(), EGL_NO_CONTEXT, EGL_VULKAN_IMAGE_ANGLE, &image, attributes);
      return sibling != EGL_NO_IMAGE_KHR;
    }
  };
  std::shared_ptr<SharedImageDevice> context;
  std::array<std::shared_ptr<Frame>, 3> frames;
  bool disabled = false;
  bool initialize() {
    if (!gl_imports_shared_images()) return false;
    auto& gpu = gpu_device();
    auto get = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gpu.get_instance_proc_addr(gpu.instance, "vkGetDeviceProcAddr"));
    auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        gpu.get_instance_proc_addr(gpu.instance, "vkGetPhysicalDeviceMemoryProperties"));
    auto host = host_gpu();
    if (!host || !get || !properties) return false;
    context = std::make_shared<SharedImageDevice>();
    context->device = gpu.device;
    context->device_uuid = host->device_uuid;
    context->driver_uuid = host->driver_uuid;
    properties(gpu.physical_device, &context->memory);
    return context->load_image_functions(get, true) && context->exportable;
  }
};

std::shared_ptr<const SharedImage> share_framebuffer(std::shared_ptr<FramebufferPool>& pool,
                                                    std::uint32_t width, std::uint32_t height) {
  if (!pool) {
    pool = std::make_shared<FramebufferPool>();
    pool->disabled = !pool->initialize();
  }
  if (pool->disabled) return {};
  auto fail = [&](const std::string& why) -> std::shared_ptr<const SharedImage> {
    log::warn("egl", "GPU Surface publication unavailable ({}); using readback", why);
    pool->disabled = true;
    return {};
  };
  // A window may own the most recent frame while XR is reading its
  // predecessor. A reference includes the XR copy and its completion fence.
  for (auto& frame : pool->frames) {
    if (frame && frame.use_count() != 1) continue;
    if (!frame || frame->shared.width != width || frame->shared.height != height) {
      frame = std::make_shared<FramebufferPool::Frame>();
      frame->context = pool->context;
      frame->shared.allocation = frame;
      if (!frame->create(width, height)) return fail("EGL Vulkan image");
    }
    auto bind = angle_function<PFNGLBINDTEXTUREPROC, "glBindTexture">();
    auto error = angle_function<PFNGLGETERRORPROC, "glGetError">();
    GLint previous{};
    angle_function<PFNGLGETINTEGERVPROC, "glGetIntegerv">()(GL_TEXTURE_BINDING_2D, &previous);
    GLuint texture{};
    angle_function<PFNGLGENTEXTURESPROC, "glGenTextures">()(1, &texture);
    bind(GL_TEXTURE_2D, texture);
    angle_function<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC, "glEGLImageTargetTexture2DOES">()(GL_TEXTURE_2D, frame->sibling);
    GLenum released = GL_NONE;
    if (error() == GL_NO_ERROR) {
      // Each copy overwrites the entire image. Discard the previous contents
      // even when the compositor never needed to import that particular frame.
      const GLenum discard = GL_NONE;
      angle_function<AcquireTextures, "glAcquireTexturesANGLE">()(1, &texture, &discard);
      angle_function<PFNGLCOPYTEXSUBIMAGE2DPROC, "glCopyTexSubImage2D">()(
          GL_TEXTURE_2D, 0, 0, 0, 0, 0, GLsizei(width), GLsizei(height));
      angle_function<TransferTextures, "glReleaseTexturesANGLE">()(1, &texture, &released);
    }
    bind(GL_TEXTURE_2D, GLuint(previous));
    angle_function<PFNGLDELETETEXTURESPROC, "glDeleteTextures">()(1, &texture);
    if (error() != GL_NO_ERROR || released == GL_NONE) return fail("GL framebuffer copy");
    VkImageLayout from;
    try {
      from = xr_released_layout(released);
    } catch (const std::exception& e) {
      return fail(e.what());
    }
    std::shared_ptr<const SharedImage> result(frame, &frame->shared);
    auto& state = copier();
    std::lock_guard lock(state.lock);
    std::string failure;
    if (!state.initialize() || !state.finish()) return fail("copy queue");
    if (!state.release(frame->image, from, &failure)) return fail(failure);
    state.pending = result;
    if (!state.finish()) return fail("copy fence");
    return result;
  }
  return {};
}

}  // namespace venture::gfx
