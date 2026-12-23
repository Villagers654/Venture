// Persistent guest texture rings and destination copies. angle_images.cpp
// adapts gfx/xr_images.h after the GLES merge; tests inject a Vulkan fixture.
// Image content stays on the GPU.
#pragma once
#include "xr/api.h"
#include "xr/sampler.h"
#include <span>
#include <vector>

namespace venture::xr {
struct ImageDesc {
  std::int64_t gl_format;
  VkFormat vk_format;
  std::uint32_t width, height, layers, samples, mip_count, face_count;
  // Format of the copy destination when the host lacks copy_format() (UNDEFINED: same). Copies then convert by value.
  VkFormat host_format = VK_FORMAT_UNDEFINED;
  // Destination mip count when presentation uses fewer levels than the guest
  // texture. Zero preserves the source count; the guest storage is unchanged.
  std::uint32_t host_mip_count = 0;
  // Destination size when presentation uses a smaller host image (a VrApi eye
  // past the reported eye size); zero keeps width x height. Scaled copies
  // filter linearly and write the destination's base level only.
  std::uint32_t host_width = 0, host_height = 0;
  bool scaled() const {
    return host_width && host_height && (host_width != width || host_height != height);
  }
  // A VrApi layer can supply display-encoded bytes in an ordinary UNORM
  // texture. Interpret those bytes as sRGB for presentation only.
  bool encoded_srgb = false;
  VkFormat srgb_format() const {
    if (vk_format == VK_FORMAT_R8G8B8A8_UNORM) return VK_FORMAT_R8G8B8A8_SRGB;
    if (vk_format == VK_FORMAT_B8G8R8A8_UNORM) return VK_FORMAT_B8G8R8A8_SRGB;
    return vk_format;
  }
  VkFormat copy_format() const { return encoded_srgb ? srgb_format() : vk_format; }
};
// Provider storage that holds one OpenXR GLES slot's released contents for
// host presentation, in place of a private Vulkan image plus a bridge copy.
// One single-level 2D Vulkan image per array layer, base level only, rows in
// GLES order (row 0 is the bottom). `layouts` is each image's current Vulkan
// layout: the provider sets it when it hands the images to Vulkan (stage), and
// the Vulkan reader updates it after use; the provider reacquires with it.
struct StagedImage {
  std::vector<VkImage> layers;
  std::vector<VkImageLayout> layouts;
  // The layout a Vulkan reader leaves the images in (the provider's choice).
  VkImageLayout idle_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  bool staged = false;  // holds a released image, owned by Vulkan
};
class XrImages {
public:
  virtual ~XrImages() = default;
  // Optional staging (see StagedImage), allocated when the swapchain is
  // created so that no release allocates. Called on the render thread with the
  // ring's share group current. FEATURE_UNSUPPORTED keeps private images and
  // copy_to_image; OUT_OF_MEMORY fails swapchain creation.
  virtual XrResult create_staging(const ImageDesc &, std::span<const std::uint32_t>,
                                  std::span<StagedImage>) {
    return XR_ERROR_FEATURE_UNSUPPORTED;
  }
  // Copies the guest texture's base level into `slot` and hands it to Vulkan.
  // The caller guarantees no Vulkan work still reads `slot`.
  virtual XrResult stage(std::uint32_t, StagedImage &, const ImageDesc &) {
    return XR_ERROR_FEATURE_UNSUPPORTED;
  }
  // After every Vulkan reader of the slots has completed.
  virtual void destroy_staging(std::span<StagedImage>) {}
  // Persistent guest GL names, independent of OpenXR's acquire order. Called
  // on the render thread with the shared GPU queue lock held.
  virtual XrResult create_ring(const ImageDesc &, std::span<std::uint32_t> textures) = 0;
  virtual void destroy_ring(std::span<const std::uint32_t> textures) = 0;
  // Must order ANGLE rendering (including the supplied VrApi completion fence),
  // copy/resolve every layer and restore XR-required image layout. No host wait
  // is needed if submission uses the shared ordered queue. Success means the
  // destination is ready for xrReleaseSwapchainImage. Destination row 0 is the
  // top of the displayed image (Vulkan/OpenXR). bottom_up says guest memory
  // row 0 is its bottom (the GLES framebuffer convention), so rows reverse.
  virtual XrResult copy_to_image(std::uint32_t texture, VkImage destination, const ImageDesc &,
                                 std::uint64_t completion_fence, bool bottom_up) = 0;
  // Order each producer before a single destination copy. Non-GLES providers
  // reject EGL sync identities rather than silently ignoring them.
  virtual XrResult wait_producer_sync(std::uint64_t fence) {
    return fence ? XR_ERROR_FEATURE_UNSUPPORTED : XR_SUCCESS;
  }
  virtual bool owns_texture(std::uint32_t texture, const ImageDesc &) const = 0;
  // A texture the application allocated itself and hands over for a ring slot
  // (VrApi's SetTextureSwapChainHandle). True when its base level matches `desc`
  // (target, format, size, layers): owns_texture then accepts it as a copy
  // source. The application keeps it; destroy_ring never deletes it. Called on
  // the render thread with the shared GPU queue lock held.
  virtual bool adopt_texture(std::uint32_t, const ImageDesc &) { return false; }
  // The base level size of an application texture of the desc's target and format (VrApi 1.0 era
  // Unity hands 1024x1024 textures to 1x1 rings): false when it is another target or format, or
  // has no storage yet. Render thread, shared GPU queue lock held.
  virtual bool texture_size(std::uint32_t, const ImageDesc &, std::uint32_t &, std::uint32_t &, std::int64_t &) { return false; }
  // A color format no host image takes, which a blit converts to RGBA8 (RGB565, RGB8, RGBA4, RGB5_A1).
  virtual bool blit_format(std::int64_t) const { return false; }
  // Whether `source` (an application texture of a blit_format) matches `desc` in target, size and
  // layers, so that blit_texture can convert it into a ring texture. Render thread, queue lock held.
  virtual bool can_blit(std::uint32_t, const ImageDesc &) { return false; }
  // Converts every layer of `source` into the ring texture `target` with a framebuffer blit.
  virtual bool blit_texture(std::uint32_t, std::uint32_t, const ImageDesc &) { return false; }
  // Stops accepting adopted textures as copy sources, without deleting them.
  virtual void forget_textures(std::span<const std::uint32_t>) {}
  // Vulkan-only providers have no application GLES sampler state to update.
  virtual XrResult update_sampler(std::span<const std::uint32_t>, const ImageDesc&,
                                  const SamplerOpenGLES&) { return XR_SUCCESS; }
  virtual bool application_uses_gles() const { return false; }
  virtual bool begin_handoff_batch() { return false; }
  virtual XrResult end_handoff_batch() { return XR_SUCCESS; }
  // Drop cached bridge objects before the runtime destroys their VkImages.
  // Providers without destination caches have nothing to release.
  virtual XrResult release_images(std::span<const VkImage>) { return XR_SUCCESS; }
  // Native XR calls may submit to ANGLE's shared queue. Take this external
  // queue lock after GpuDevice::queue_lock, and never hold it during GL calls.
  virtual bool external_queue_active() const { return false; }
  virtual bool lock_external_queue() { return true; }
  virtual void unlock_external_queue() {}
};
// Install before guest XR initialization. The provider must outlive all XR
// sessions. nullptr removes it only when no guest session exists.
void install_xr_images(XrImages *provider);
XrImages *xr_images();
// Available automatically in a merged build containing venture_gfx. Installation
// does not create a GL context or GPU device; ring creation uses the caller's
// current GLES share group. Returns false when that backend is not built.
bool install_angle_xr_images();
} // namespace venture::xr
