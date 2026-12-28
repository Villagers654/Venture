#include <set>
#include "common/environment.h"
#include "xr/dev_dump.h"
#include "common/log.h"
#include "core/wait.h"
#include "gfx/gpu_device.h"
#include "gfx/xr_images.h"
#include "hle/openxr/state.h"
#include "hle/vrapi/drawn_layers.h"
#include "hle/vrapi/layers.h"
#include "hle/vrapi/remote_emulation.h"
#include "hle/vrapi/state.h"
#include "hle/vrapi/submit.h"
#include "hle/vrapi/vulkan_images.h"
#include "xr/queue.h"
#include "xr/desktop_mirror.h"
#include "xr/display_override.h"
#include "xr/eye_scale.h"
#include "xr/presentation.h"
#include "hle/vulkan/timing.h"
#include "core/wait.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <utility>
#if defined(VENTURE_XR_HAS_ANGLE)
#include "gfx/angle.h"
#include "hle/gles/gles_state.h"
#endif

namespace venture::hle::vrapi {
XrResult destroy_host_chains() {
  std::unique_lock queue(gfx::gpu_device().queue_lock, std::defer_lock);
  if (state().init.graphics_api != vulkan_api) queue.lock();
  auto guest_queue = vulkan_submission_lock();
  if (auto drawn = destroy_drawn_layers(); XR_FAILED(drawn)) return drawn;
  for (auto &[token, ring] : state().rings)
    for (auto &h : ring->host) {
      std::vector<VkImage> images;
      for (auto image : h.images)
        images.push_back(image.image);
      auto released = xr_images()->release_images(images);
      if (XR_FAILED(released))
        return released;
      if (h.handle) {
        HostQueueLock host_queue(session().uses_shared_gpu);
        if (!host_queue)
          return XR_ERROR_RUNTIME_FAILURE;
        auto destroyed = venture::xr::dev_destroy_swapchain(h.handle);
        if (XR_FAILED(destroyed))
          return destroyed;
      }
      h.handle = {};
      h.images.clear();
      h.sampler_current = false;
    }
  return XR_SUCCESS;
}
namespace {
bool fit_ring_to_texture(Ring &ring, std::uint32_t handle);
XrResult apply_gles_sampler(const Ring &ring, const TextureSamplerState &s) {
#if defined(VENTURE_XR_HAS_ANGLE)
  // VrApi.h also updates the application's GLES textures. The Vulkan-only
  // image provider has no application GL sampler state.
  if (!xr_images()->application_uses_gles()) return XR_SUCCESS;
  if (!gfx::current_gl_state()) return XR_ERROR_GRAPHICS_DEVICE_INVALID;
  gfx::preserve_gl_errors();
  auto get = gfx::angle_function<PFNGLGETINTEGERVPROC>("glGetIntegerv");
  auto bind = gfx::angle_function<PFNGLBINDTEXTUREPROC>("glBindTexture");
  auto param = gfx::angle_function<PFNGLTEXPARAMETERIPROC>("glTexParameteri");
  const auto *text = gfx::angle_function<PFNGLGETSTRINGPROC>("glGetString")(GL_EXTENSIONS);
  const std::string_view extensions = text ? reinterpret_cast<const char *>(text) : "";
  const bool border = gfx::has_extension(extensions, "GL_EXT_texture_border_clamp") ||
                      gfx::has_extension(extensions, "GL_OES_texture_border_clamp");
  if (!border && (s.wrap_s == TextureWrap::clamp_border || s.wrap_t == TextureWrap::clamp_border))
    return XR_ERROR_FEATURE_UNSUPPORTED;
  constexpr GLint filters[]{GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_LINEAR,
      GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_LINEAR,
      GL_LINEAR, GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_LINEAR};
  if (s.min_filter >= TextureFilter::cubic || s.mag_filter == TextureFilter::cubic) {
    static std::once_flag warning;
    std::call_once(warning, [] {
      log::warn("vrapi", "Cubic sampler hint retained; ANGLE application textures use linear filtering");
    });
  }
  constexpr GLint wraps[]{GL_REPEAT, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_BORDER_EXT};
  // A cube ring is a cube map (Unity's Gear VR integration makes a 1x1 one): binding it
  // to GL_TEXTURE_2D fails, and the chain with it.
  const GLenum target = ring.desc.face_count == 6 ? GL_TEXTURE_CUBE_MAP
                        : ring.desc.layers > 1   ? GL_TEXTURE_2D_ARRAY
                                                 : GL_TEXTURE_2D;
  GLint previous = 0;
  get(target == GL_TEXTURE_2D         ? GL_TEXTURE_BINDING_2D
      : target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_BINDING_CUBE_MAP
                                      : GL_TEXTURE_BINDING_2D_ARRAY,
      &previous);
  const bool anisotropy = gfx::has_extension(extensions, "GL_EXT_texture_filter_anisotropic");
  GLfloat max_anisotropy = 1;
  if (anisotropy)
    gfx::angle_function<PFNGLGETFLOATVPROC>("glGetFloatv")(
        GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &max_anisotropy);
  for (auto texture : ring.textures) {
    bind(target, texture);
    param(target, GL_TEXTURE_MIN_FILTER, filters[int(s.min_filter)]);
    param(target, GL_TEXTURE_MAG_FILTER, filters[int(s.mag_filter)]);
    param(target, GL_TEXTURE_WRAP_S, wraps[int(s.wrap_s)]);
    param(target, GL_TEXTURE_WRAP_T, wraps[int(s.wrap_t)]);
    if (border)
      gfx::angle_function<PFNGLTEXPARAMETERFVPROC>("glTexParameterfv")(
          target, GL_TEXTURE_BORDER_COLOR_EXT, s.border_color);
    if (anisotropy)
      gfx::angle_function<PFNGLTEXPARAMETERFPROC>("glTexParameterf")(
          target, GL_TEXTURE_MAX_ANISOTROPY_EXT, std::min(s.max_anisotropy, max_anisotropy));
  }
  bind(target, GLuint(previous));
  if (!gfx::capture_gl_errors()) return XR_ERROR_RUNTIME_FAILURE;
#endif
  return XR_SUCCESS;
}
XrResult apply_host_sampler(HostChain &h, const TextureSamplerState &s) {
  if (h.sampler_current)
    return XR_SUCCESS;
  // Share GLES enum conversion with guest OpenXR. VrApi additionally has
  // cubic filters, which must remain VK_EXT_filter_cubic on the host.
  constexpr std::uint32_t filters[]{0x2600, 0x2601, 0x2702, 0x2701, 0x2703,
                                   0x2601, 0x2701, 0x2703};
  constexpr std::uint32_t wraps[]{0x2901, 0x812f, 0x812d};
  SamplerOpenGLES gl;
  gl.minFilter = filters[int(s.min_filter)];
  gl.magFilter = filters[int(s.mag_filter)];
  gl.wrapModeS = wraps[int(s.wrap_s)];
  gl.wrapModeT = wraps[int(s.wrap_t)];
  gl.maxAnisotropy = s.max_anisotropy;
  gl.borderColor = {s.border_color[0], s.border_color[1], s.border_color[2], s.border_color[3]};
  XrSwapchainStateSamplerVulkanFB sampler{};
  if (!gles_sampler(gl, sampler)) return XR_ERROR_VALIDATION_FAILURE;
  // VrApi has no swizzle fields: Vulkan identity preserves the existing ABI.
  sampler.swizzleRed = sampler.swizzleGreen = sampler.swizzleBlue = sampler.swizzleAlpha = VK_COMPONENT_SWIZZLE_IDENTITY;
  if (s.min_filter >= TextureFilter::cubic) sampler.minFilter = VK_FILTER_CUBIC_EXT;
  if (s.mag_filter == TextureFilter::cubic) sampler.magFilter = VK_FILTER_CUBIC_EXT;
  auto r = update_host_sampler(h.handle, sampler);
  if (XR_SUCCEEDED(r)) h.sampler_current = true;
  return r;
}
// The displayed host chains' size for a ring first shown in `rect` (texture
// fractions). A projection eye past the eye size the game was told presents
// through a host image of that size (xr/presentation.h eye_presentation_extent):
// the host's recommendation already includes its supersampling, so a game
// multiplier on top only adds pixels the compositor scales away. Everything
// else, and formats the copy cannot scale with filtering, stays 1:1.
static VkExtent2D presentation_size(const Ring &ring, Rect rect, bool projection) {
  const VkExtent2D full{ring.desc.width, ring.desc.height};
  if (!projection || ring.desc.face_count != 1) return full;
  const VkExtent2D eye{std::uint32_t(std::lround(rect.width * float(full.width))),
                       std::uint32_t(std::lround(rect.height * float(full.height)))};
  // The game's eye against the size it was told teaches its multiplier.
  const auto reported = venture::xr::reported_eye();
  venture::xr::eye_scale::observe(reported.told, reported.target, eye);
  const auto size = venture::xr::eye_presentation_extent(full, eye, reported.target);
  if ((size.width == full.width && size.height == full.height) || ring.desc.samples != 1 ||
      !gfx::supports_filtered_blit(ring.desc.vk_format))
    return full;
  log::info("vrapi", "eye swapchain {}x{} (eye rect {}x{}) exceeds the eye size {}x{}; presenting "
            "through {}x{}", full.width, full.height, eye.width, eye.height, reported.target.width,
            reported.target.height, size.width, size.height);
  return size;
}
// `chain` is an index from Ring::host_chain.
XrResult ensure_host_chain(Ring &ring, std::size_t chain) {
  HostQueueLock host_queue(session().uses_shared_gpu);
  if (!host_queue)
    return XR_ERROR_RUNTIME_FAILURE;
  auto &h = ring.host[chain];
  if (h.handle)
    return apply_host_sampler(h, ring.sampler);
  XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
  // The desktop blit reads the resolved host image, including for MSAA guest rings.
  if (!(chain & Ring::sampled) && venture::xr::mirror_mode() != venture::xr::MirrorMode::off)
    ci.usageFlags |= XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
  if (chain & Ring::sampled) ci.usageFlags |= XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
  // Drawn layers sample the whole ring; displayed chains take its presentation size.
  const bool sized = !(chain & Ring::sampled) && ring.present.width && ring.present.height;
  ci.width = sized ? ring.present.width : ring.desc.width;
  ci.height = sized ? ring.present.height : ring.desc.height;
  ci.sampleCount = 1;
  ci.arraySize = ring.desc.layers;
  ci.faceCount = ring.desc.face_count;
  // Guest rings remain fully mipmapped. The host compositor owns filtering;
  // use a single-level presentation image instead of depending on host support
  // for mipmapped swapchains (some hosts accept the count but allocate one).
  ci.mipCount = 1;
  // Inhibit sRGB writes means the guest already encoded the color. Give
  // those bytes an sRGB host interpretation so the compositor decodes them
  // before its final display conversion. Leave the guest texture untouched.
  h.encoded_srgb = (chain & Ring::encoded) != 0;
  ci.format = h.encoded_srgb ? ring.desc.srgb_format() : ring.desc.vk_format;
  auto r = venture::xr::create_host_swapchain(session().handle, ci, &h.handle);
  if (XR_FAILED(r))
    return r;
  h.sampler_current = false;
  h.format = static_cast<VkFormat>(ci.format);
  if (!(chain & Ring::sampled)) {
    // Keep the application's and the compositor's transfer functions visible
    // in reports without logging once per frame or per swapchain slot.
    static std::set<std::tuple<VkFormat, VkFormat, bool>> reported;
    if (reported.emplace(ring.desc.vk_format, h.format, h.encoded_srgb).second)
      log::info("vrapi", "Presentation formats: guest VkFormat={} host VkFormat={} encoded_srgb={} samples={} mirror={}",
                int(ring.desc.vk_format), int(h.format), h.encoded_srgb, ring.desc.samples,
                venture::xr::mirror_mode() != venture::xr::MirrorMode::off);
  }
  h.width = ci.width;
  h.height = ci.height;
  std::uint32_t count = 0;
  r = ::xrEnumerateSwapchainImages(h.handle, 0, &count, nullptr);
  if (XR_SUCCEEDED(r)) {
    h.images.assign(count, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
    r = ::xrEnumerateSwapchainImages(
        h.handle, count, &count, reinterpret_cast<XrSwapchainImageBaseHeader *>(h.images.data()));
  }
  if (XR_SUCCEEDED(r)) r = apply_host_sampler(h, ring.sampler);
  if (XR_FAILED(r)) {
    venture::xr::dev_destroy_swapchain(h.handle);
    h.handle = {};
    h.images.clear();
  }
  return r;
}
struct Submission {
  venture::xr::MirrorSource pending_mirror{};
  bool batched = xr_images()->begin_handoff_batch();
  struct Release { XrSwapchain chain; VkImage image; };
  std::vector<Release> releases;
  // `before_release` runs once the copies are submitted, while the images
  // they filled are still held (drawn layers sample them).
  XrResult finish(const std::function<XrResult()> &before_release = {}) {
    XrResult result = XR_SUCCESS;
    if (batched) {
      batched = false;
      result = xr_images()->end_handoff_batch();
      // The eye is ready now and still acquired until the release loop below.
      if (XR_SUCCEEDED(result) && pending_mirror.image)
        venture::xr::mirror_capture(session().binding, session().uses_shared_gpu, pending_mirror);
    }
    if (before_release) {
      const auto drawn = before_release();
      if (XR_SUCCEEDED(result) && XR_FAILED(drawn)) result = drawn;
    }
    if (releases.empty()) return result;
    HostQueueLock queue(session().uses_shared_gpu);
    if (!queue) return XR_ERROR_RUNTIME_FAILURE;
    XrSwapchainImageReleaseInfo info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    for (auto& release : releases) {
      auto next = venture::xr::dev_release_swapchain(release.chain, &info, release.image);
      if (XR_SUCCEEDED(result) && XR_FAILED(next)) result = next;
    }
    releases.clear();
    return result;
  }
  ~Submission() { if (batched || !releases.empty()) finish(); }
  std::set<XrSwapchain> copied;
  std::map<std::pair<TextureSwapChain *, std::size_t>, DrawnLayers::Source> sampled;
  const FenceMap *fences = nullptr;
  // The desktop mirror shows the first projection layer's chosen eye.
  bool mirror_layer = false, mirrored = false;
  // The layer being translated is a projection: its rings may present scaled (presentation_size).
  bool projection = false;
  bool inhibit_srgb = false;
  int mirror_eye = 0;
  XrFovf mirror_fov{};
  // Acquires and waits one of `h`'s images (the result), then copies the
  // slot into it (`copied`; the image is held either way).
  XrResult fill(Ring &ring, HostChain &h, TextureSwapChain *token, int slot, bool bottom_up, std::uint64_t fence,
                std::uint32_t &acquired, XrResult &copied) {
    XrResult r;
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    {
      HostQueueLock host_queue(session().uses_shared_gpu);
      if (!host_queue)
        return XR_ERROR_RUNTIME_FAILURE;
      r = ::xrAcquireSwapchainImage(h.handle, &ai, &acquired);
    }
    if (XR_FAILED(r))
      return r;
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    const auto wait_start = vulkan::timing_enabled() ? monotonic_ns() : 0;
    r = ::xrWaitSwapchainImage(h.handle, &wi);
    if (wait_start) vulkan::timing_host_wait("xr_image", monotonic_ns() - wait_start);
    if (XR_FAILED(r))
      return r;
    if (acquired >= h.images.size())
      return XR_ERROR_RUNTIME_FAILURE;
    auto copy_desc = ring.desc;
    copy_desc.host_mip_count = 1;
    copy_desc.encoded_srgb = h.encoded_srgb;
    if (h.format != copy_desc.copy_format()) copy_desc.host_format = h.format;
    if (h.width != ring.desc.width || h.height != ring.desc.height) {
      copy_desc.host_width = h.width;
      copy_desc.host_height = h.height;
    }
    const auto fence_key = std::make_pair(token, slot);
    if (ring.converted[slot] && !xr_images()->blit_texture(ring.converted[slot], ring.textures[slot], ring.desc)) {
      copied = XR_ERROR_RUNTIME_FAILURE;
      return XR_SUCCESS;
    }
    if (fences && fences->contains(fence_key)) {
      // Consume all producers, then transfer this slot only once.
      for (auto completion : fences->at(fence_key)) {
        r = xr_images()->wait_producer_sync(completion);
        if (XR_FAILED(r)) break;
      }
      if (XR_SUCCEEDED(r))
        r = xr_images()->copy_to_image(ring.textures[slot], h.images[acquired].image,
                                       copy_desc, 0, bottom_up);
    } else
      r = xr_images()->copy_to_image(ring.textures[slot], h.images[acquired].image, copy_desc,
                                     fence, bottom_up);
    copied = r;
    return XR_SUCCESS;
  }
  // A drawn layer's source: the slot in memory row order, in a sampled host
  // image held until finish().
  XrResult source(TextureSwapChain *token, int slot, bool encoded, std::uint64_t fence, DrawnLayers::Source &out) {
    if (reinterpret_cast<std::uintptr_t>(token) <= 2) return XR_ERROR_FEATURE_UNSUPPORTED;
    auto it = state().rings.find(token);
    if (it == state().rings.end())
      return XR_ERROR_HANDLE_INVALID;
    auto &ring = *it->second;
    if (slot < 0 || std::size_t(slot) >= ring.textures.size())
      return XR_ERROR_INDEX_OUT_OF_RANGE;
    if (ring.desc.samples != 1) return XR_ERROR_FEATURE_UNSUPPORTED;
    const auto chain = ring.host_chain(slot, false, true, encoded);
    if (auto held = sampled.find({token, chain}); held != sampled.end()) {
      out = held->second;
      return XR_SUCCESS;
    }
    auto r = ensure_host_chain(ring, chain);
    if (XR_FAILED(r))
      return r;
    auto &h = ring.host[chain];
    std::uint32_t acquired = 0;
    XrResult copied_result = XR_SUCCESS;
    r = fill(ring, h, token, slot, false, fence, acquired, copied_result);
    if (XR_FAILED(r)) return r;
    r = copied_result;
    // Released in finish(), after drawing.
    releases.push_back({h.handle, h.images[acquired].image});
    if (XR_FAILED(r)) return r;
    out = {h.images[acquired].image, h.format, ring.desc.layers * ring.desc.face_count};
    sampled[{token, chain}] = out;
    return XR_SUCCESS;
  }
  XrResult image(TextureSwapChain *token, int slot, Rect rect, int eye, bool bottom_up,
                 std::uint64_t fence, XrSwapchainSubImage &out) {
    // VrApi 1/2 are default/loader sentinel values, never heap objects. These
    // require authored content; don't reinterpret them as ring pointers.
    if (reinterpret_cast<std::uintptr_t>(token) <= 2) {
      static std::once_flag reported;
      std::call_once(reported, [&] {
        log::warn("vrapi", "Built-in texture swapchain unavailable: kind={}", reinterpret_cast<std::uintptr_t>(token));
      });
      return XR_ERROR_FEATURE_UNSUPPORTED;
    }
    auto it = state().rings.find(token);
    if (it == state().rings.end())
      return XR_ERROR_HANDLE_INVALID;
    auto &ring = *it->second;
    if (slot < 0 || std::size_t(slot) >= ring.textures.size())
      return XR_ERROR_INDEX_OUT_OF_RANGE;
    if (!std::isfinite(rect.x) || !std::isfinite(rect.y) || !std::isfinite(rect.width) ||
        !std::isfinite(rect.height) || rect.x < 0 || rect.y < 0 || rect.width <= 0 ||
        rect.height <= 0 || rect.x + rect.width > 1.00001f || rect.y + rect.height > 1.00001f)
      return XR_ERROR_SWAPCHAIN_RECT_INVALID;
    if (!ring.present.width) {
      // A texture handed over before it had storage is sized only now (Cerevrum's 1024x1024 RGBA8
      // eye textures in a 1x1 sRGB ring): the ring takes its size before reaching the host.
      if (state().init.graphics_api != vulkan_api)
        for (std::size_t i = 0; i < ring.textures.size(); ++i)
          if (ring.adopted[i] && !xr_images()->owns_texture(ring.textures[i], ring.desc)) {
            std::unique_lock queue(gfx::gpu_device().queue_lock);
            fit_ring_to_texture(ring, ring.textures[i]);
            break;
          }
      ring.present = presentation_size(ring, rect, projection);
    }
    const auto chain = ring.host_chain(slot, bottom_up, false, inhibit_srgb);
    auto r = ensure_host_chain(ring, chain);
    if (XR_FAILED(r))
      return r;
    auto &h = ring.host[chain];
    out.swapchain = h.handle;
    out.imageArrayIndex = ring.desc.layers > 1 ? eye : 0;
    // VrApi texture rects count rows from memory row 0; reversed rows move it.
    const float top = bottom_up ? 1 - rect.y - rect.height : rect.y;
    // Round both edges, so the span stays inside the image and keeps a pixel.
    auto span = [](float begin, float size, std::uint32_t pixels) {
      const long first = std::clamp(std::lround(begin * float(pixels)), 0L, long(pixels) - 1);
      const long last = std::clamp(std::lround((begin + size) * float(pixels)), first + 1, long(pixels));
      return std::pair{int(first), int(last - first)};
    };
    const auto [x, width] = span(rect.x, rect.width, h.width);
    const auto [y, height] = span(top, rect.height, h.height);
    out.imageRect = {{x, y}, {width, height}};
    if (!copied.contains(h.handle)) {
      std::uint32_t acquired = 0;
      XrResult copied_result = XR_SUCCESS;
      r = fill(ring, h, token, slot, bottom_up, fence, acquired, copied_result);
      if (XR_FAILED(r)) return r;
      r = copied_result;
      // Before the image goes back to the runtime; a batched copy is not submitted yet.
      if (XR_SUCCEEDED(r) && mirror_layer && eye == mirror_eye && !mirrored &&
          venture::xr::mirror_ready()) {
        mirrored = true;
        venture::xr::MirrorSource source{h.images[acquired].image, h.format, out.imageArrayIndex, out.imageRect};
        venture::xr::mirror_axis(mirror_fov, source.axis_x, source.axis_y);
        if (batched) pending_mirror = source;
        else venture::xr::mirror_capture(session().binding, session().uses_shared_gpu, source);
      }
      XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
      XrResult released;
      if (batched) {
        releases.push_back({h.handle, h.images[acquired].image});
        released = XR_SUCCESS;
      } else {
        HostQueueLock host_queue(session().uses_shared_gpu);
        if (!host_queue) return XR_ERROR_RUNTIME_FAILURE;
        released = venture::xr::dev_release_swapchain(h.handle, &ri, h.images[acquired].image);
      }
      if (XR_FAILED(r))
        return r;
      if (XR_FAILED(released))
        return released;
      copied.insert(h.handle);
    }
    return XR_SUCCESS;
  }
};
// The PC runtime's images for one submission (hle/vrapi/submit.h): ring
// slots copied into host chains through Venture's renderer, drawn layers on
// the shared GPU, and the desktop mirror's eye.
class PcImages {
 public:
  PcImages(const Submit &frame, const FenceMap *fences) : completion_fence_(frame.completion_fence) {
    // ANGLE image operations lock the queue locally, after destination waits.
    prepared_ = prepare_vulkan_submission();
    if (XR_FAILED(prepared_)) return;
    guest_queue_ = vulkan_submission_lock();
    submission_.emplace();
    submission_->fences = fences;
  }
  XrResult ready() const { return prepared_; }
  int begin_layer(const LayerHeader &header, const XrView *eyes) {
    submission_->mirror_layer = header.type == 1;
    submission_->projection = header.type == 1;
    submission_->inhibit_srgb = inhibit_srgb_write(header, state().srgb_front_buffer);
    submission_->mirror_eye = venture::xr::mirror_mode() == venture::xr::MirrorMode::off ? 0 : int(venture::xr::mirror_eye());
    submission_->mirror_fov = eyes[submission_->mirror_eye].fov;
    return submission_->mirror_eye;
  }
  XrResult image(TextureSwapChain *token, int slot, Rect rect, int eye, bool bottom_up, XrSwapchainSubImage &out) {
    return submission_->image(token, slot, rect, eye, bottom_up, completion_fence_, out);
  }
  DrawnLayers *drawn() { return &drawn_; }
  XrResult gather(std::vector<const XrCompositionLayerBaseHeader *> &layers) {
    if (drawn_.empty()) return XR_SUCCESS;
    return drawn_.gather([&](TextureSwapChain *token, int slot, bool encoded, DrawnLayers::Source &out) {
      return submission_->source(token, slot, encoded, completion_fence_, out);
    }, layers);
  }
  XrResult finish(std::vector<const XrCompositionLayerBaseHeader *> &layers) {
    return submission_->finish([&] { return drawn_.present(layers); });
  }
  // After finish(), with no queue lock held: the GPU work the frame's End must
  // wait for. A runtime may show a GLES frame (drawn through ANGLE) before that
  // work has completed: earlier image content at the new pose. Vulkan frames
  // were not seen to.
  XrResult completion(std::function<void()> &out) {
    if (!xr_images()->application_uses_gles()) return XR_SUCCESS;
    try {
      out = [marker = gfx::QueueMarker::submit()] { marker->wait(); };
    } catch (const std::exception &e) {
      log::warn("vrapi", "Frame completion marker failed: {}", e.what());
      return XR_ERROR_RUNTIME_FAILURE;
    }
    return XR_SUCCESS;
  }
  // What the frame's layers point into besides the caller's storage: the drawn
  // runs, moved out (their elements stay where they are).
  std::shared_ptr<const void> retained() { return std::make_shared<const DrawnLayers>(std::move(drawn_)); }

 private:
  std::uint64_t completion_fence_;
  XrResult prepared_ = XR_SUCCESS;
  std::unique_lock<std::recursive_mutex> guest_queue_;
  std::optional<Submission> submission_;
  DrawnLayers drawn_;
};
// An adopted application texture leaving `slot`: XrImages stops copying from
// it unless another slot still holds it.
void forget_adopted(std::uint32_t texture, const Ring *ring, int slot) {
  for (const auto &[token, other] : state().rings)
    for (std::size_t i = 0; i < other->textures.size(); ++i)
      if ((other.get() != ring || int(i) != slot) && other->adopted[i] && other->textures[i] == texture)
        return;
  xr_images()->forget_textures(std::span(&texture, 1));
}
// VrApi takes a texture of any size and format in SetTextureSwapChainHandle: Unity's Gear VR
// integration (VrApi 1.0) creates 1x1 rings and hands over its eye textures, which Unity 5.4
// makes RGBA8 for an sRGB ring (Cerevrum). Before the ring reaches the host, it takes the
// texture's size and format: its own slots are made again, and the application's textures in
// other slots are adopted again at the new size. The caller holds the GPU queue lock.
bool fit_ring_to_texture(Ring &ring, std::uint32_t handle) {
  if (ring.present.width ||
      std::any_of(ring.host.begin(), ring.host.end(), [](const HostChain &h) { return h.handle != XR_NULL_HANDLE; }))
    return false;
  std::uint32_t width = 0, height = 0;
  std::int64_t gl_format = 0;
  if (!xr_images()->texture_size(handle, ring.desc, width, height, gl_format)) return false;
  auto vk_format = hle::openxr::gl_to_vk(gl_format);
  // A format no host image takes is converted into an RGBA8 ring by a blit each frame.
  if (vk_format == VK_FORMAT_UNDEFINED && xr_images()->blit_format(gl_format)) {
    gl_format = 0x8058;  // GL_RGBA8
    vk_format = VK_FORMAT_R8G8B8A8_UNORM;
  }
  if (vk_format == VK_FORMAT_UNDEFINED ||
      (width == ring.desc.width && height == ring.desc.height && gl_format == ring.desc.gl_format))
    return false;
  auto desc = ring.desc;
  desc.width = width;
  desc.height = height;
  desc.mip_count = 1;
  desc.gl_format = gl_format;
  desc.vk_format = vk_format;
  std::vector<std::uint32_t> fresh(ring.textures.size());
  if (XR_FAILED(xr_images()->create_ring(desc, fresh))) return false;
  log::info("vrapi", "Swap chain {}x{} {:#x} takes the size and format of the application's texture: {}x{} {:#x}",
            ring.desc.width, ring.desc.height, ring.desc.gl_format, width, height, gl_format);
  for (std::size_t i = 0; i < ring.textures.size(); ++i) {
    if (ring.owned[i]) {
      xr_images()->destroy_ring(std::span(&ring.textures[i], 1));
      ring.textures[i] = std::exchange(fresh[i], 0u);
    } else if (ring.adopted[i]) {
      forget_adopted(ring.textures[i], &ring, std::int32_t(i));
      if (!xr_images()->adopt_texture(ring.textures[i], desc)) {
        ring.textures[i] = std::exchange(fresh[i], 0u);
        ring.owned[i] = true;
        ring.adopted[i] = false;
      }
    }
  }
  std::erase(fresh, 0u);
  xr_images()->destroy_ring(fresh);
  ring.desc = desc;
  apply_gles_sampler(ring, ring.sampler);
  return true;
}
} // namespace
namespace guest {
TextureSwapChain *vrapi_CreateTextureSwapChain4(const SwapChainCreate *ci) {
  std::lock_guard lock(state().mutex);
  if (!state().initialized || !ci || !xr_images()) {
    failure("CreateTextureSwapChain4", not_initialized);
    return nullptr;
  }
  const auto normalized = normalized_swapchain_create(*ci);
  if (!valid_swapchain_create(normalized)) {
    failure("CreateTextureSwapChain4", invalid);
    return nullptr;
  }
  ci = &normalized;
  const bool vulkan = state().init.graphics_api == vulkan_api;
  auto format = vulkan ? (ci->format > 0 && ci->format <= std::numeric_limits<std::int32_t>::max()
        ? static_cast<VkFormat>(ci->format) : VK_FORMAT_UNDEFINED) : hle::openxr::gl_to_vk(ci->format);
  if (format == VK_FORMAT_UNDEFINED) {
    failure("CreateTextureSwapChain4 format", unsupported);
    return nullptr;
  }
  auto ring = std::make_unique<Ring>();
  ring->desc = {ci->format,
                format,
                std::uint32_t(ci->width),
                std::uint32_t(ci->height),
                std::uint32_t(ci->array_size),
                1,
                std::uint32_t(ci->levels),
                std::uint32_t(ci->faces)};
  ring->textures.resize(ci->count);
  ring->owned.assign(ci->count, true);
  ring->adopted.assign(ci->count, false);
  ring->converted.assign(ci->count, 0);
  ring->host.resize(Ring::chains_per_slot * std::size_t(ci->count));
  std::unique_lock queue(gfx::gpu_device().queue_lock, std::defer_lock);
  if (state().init.graphics_api != vulkan_api) queue.lock();
  auto r = xr_images()->create_ring(ring->desc, ring->textures);
  if (XR_SUCCEEDED(r)) r = apply_gles_sampler(*ring, ring->sampler);
  if (XR_FAILED(r)) {
    xr_images()->destroy_ring(ring->textures);
    log::warn("vrapi", "CreateTextureSwapChain4 images failed: {} (format={:#x}, {}x{}, layers={}, levels={}, faces={}, count={})",
              int(r), ci->format, ci->width, ci->height, ci->array_size, ci->levels, ci->faces, ci->count);
    return nullptr;
  }
  auto token = reinterpret_cast<TextureSwapChain *>(++state().generation);
  state().rings[token] = std::move(ring);
  return token;
}
void vrapi_DestroyTextureSwapChain(TextureSwapChain *token) {
  std::lock_guard lock(state().mutex);
  auto it = state().rings.find(token);
  if (it == state().rings.end()) {
    failure("DestroyTextureSwapChain", invalid);
    return;
  }
  session().finish_host_end();  // an End in flight may still use its host chains
  std::unique_lock queue(gfx::gpu_device().queue_lock, std::defer_lock);
  if (state().init.graphics_api != vulkan_api) queue.lock();
  auto guest_queue = vulkan_submission_lock();
  for (auto &h : it->second->host)
    if (h.handle) {
      std::vector<VkImage> images;
      for (auto image : h.images)
        images.push_back(image.image);
      forget_drawn_sources(images);
      auto released = xr_images()->release_images(images);
      if (XR_FAILED(released)) {
        failure("DestroyTextureSwapChain bridge", released);
        return;
      }
      HostQueueLock host_queue(session().uses_shared_gpu);
      if (!host_queue) {
        failure("DestroyTextureSwapChain queue", XR_ERROR_RUNTIME_FAILURE);
        return;
      }
      auto destroyed = venture::xr::dev_destroy_swapchain(h.handle);
      if (XR_FAILED(destroyed)) {
        failure("DestroyTextureSwapChain host", destroyed);
        return;
      }
      h.handle = {};
      h.images.clear();
    }
  std::vector<std::uint32_t> owned;
  for (std::size_t i = 0; i < it->second->textures.size(); ++i)
    if (it->second->owned[i])
      owned.push_back(it->second->textures[i]);
    else if (it->second->adopted[i])
      forget_adopted(it->second->textures[i], it->second.get(), int(i));
  xr_images()->destroy_ring(owned);
  state().rings.erase(it);
}
std::int32_t vrapi_GetTextureSwapChainLength(TextureSwapChain *token) {
  std::lock_guard lock(state().mutex);
  auto it = state().rings.find(token);
  if (it == state().rings.end()) {
    failure("GetTextureSwapChainLength", invalid);
    return 0;
  }
  return std::int32_t(it->second->textures.size());
}
std::uint32_t vrapi_GetTextureSwapChainHandle(TextureSwapChain *token, std::int32_t index) {
  std::lock_guard lock(state().mutex);
  if (state().init.graphics_api == vulkan_api) {
    failure("GetTextureSwapChainHandle GLES handle", unsupported);
    return 0;
  }
  auto it = state().rings.find(token);
  if (it == state().rings.end() || index < 0 || std::size_t(index) >= it->second->textures.size()) {
    failure("GetTextureSwapChainHandle", invalid);
    return 0;
  }
  return it->second->textures[index];
}
void vrapi_SetTextureSwapChainHandle(TextureSwapChain *token, std::int32_t index,
                                     std::uint32_t handle) {
  std::lock_guard lock(state().mutex);
  if (state().init.graphics_api == vulkan_api) {
    failure("SetTextureSwapChainHandle GLES handle", unsupported);
    return;
  }
  auto it = state().rings.find(token);
  if (it == state().rings.end() || index < 0 || std::size_t(index) >= it->second->textures.size()) {
    failure(it == state().rings.end() ? "SetTextureSwapChainHandle chain" : "SetTextureSwapChainHandle index", invalid);
    return;
  }
  auto &ring = *it->second;
  if (ring.textures[index] == handle || ring.converted[index] == handle)
    return;
  // Texture 0 takes the slot's image away (Unity's Gear VR integration clears the slots it does not
  // draw): the slot keeps its own image, which nothing draws into.
  if (!handle)
    return;
  std::unique_lock queue(gfx::gpu_device().queue_lock);
  // Gear VR era integrations render into their own GL textures and hand them
  // over here; each frame copies from the texture like from a ring texture.
  bool ring_texture = false;
  for (const auto &[other_token, other] : state().rings)
    for (std::size_t i = 0; i < other->textures.size(); ++i)
      ring_texture = ring_texture || (other->owned[i] && other->textures[i] == handle);
  if (!ring_texture && !xr_images()->owns_texture(handle, ring.desc))
    fit_ring_to_texture(ring, handle);
  const bool adopted = !ring_texture && (xr_images()->owns_texture(handle, ring.desc) ||
                                         xr_images()->adopt_texture(handle, ring.desc));
  if (!adopted && !ring_texture && xr_images()->can_blit(handle, ring.desc)) {
    // The slot keeps (or gets back) a ring texture of its own, converted into each frame.
    if (!ring.owned[index]) {
      std::uint32_t own = 0;
      if (XR_FAILED(xr_images()->create_ring(ring.desc, std::span(&own, 1)))) {
        failure("SetTextureSwapChainHandle converted texture", invalid);
        return;
      }
      if (ring.adopted[index]) forget_adopted(ring.textures[index], &ring, index);
      ring.textures[index] = own;
      ring.owned[index] = true;
      ring.adopted[index] = false;
      apply_gles_sampler(ring, ring.sampler);
    }
    ring.converted[index] = handle;
    static std::once_flag logged;
    std::call_once(logged, [] { log::info("vrapi", "Application textures in a format no host image takes are converted to RGBA8 each frame"); });
    return;
  }
  if (!adopted && !(ring_texture && xr_images()->owns_texture(handle, ring.desc))) {
    failure(ring_texture ? "SetTextureSwapChainHandle ring texture" : "SetTextureSwapChainHandle texture", invalid);
    return;
  }
  if (ring.owned[index])
    xr_images()->destroy_ring(std::span(&ring.textures[index], 1));
  else if (ring.adopted[index])
    forget_adopted(ring.textures[index], &ring, index);
  ring.textures[index] = handle;
  ring.owned[index] = false;
  ring.adopted[index] = adopted;
  ring.converted[index] = 0;
}
std::int32_t vrapi_GetTextureSwapChainSamplerState(TextureSwapChain *token,
                                                 TextureSamplerState *out) {
  std::lock_guard lock(state().mutex);
  auto it = state().rings.find(token);
  if (it == state().rings.end() || !out) {
    failure("GetTextureSwapChainSamplerState", invalid);
    return invalid;
  }
  *out = it->second->sampler;
  return success;
}
std::int32_t vrapi_SetTextureSwapChainSamplerState(TextureSwapChain *token,
                                                 const TextureSamplerState *sampler) {
  std::lock_guard lock(state().mutex);
  std::lock_guard sl(session().mutex);
  auto it = state().rings.find(token);
  if (it == state().rings.end() || !sampler || !valid_sampler(*sampler)) {
    failure("SetTextureSwapChainSamplerState", invalid);
    return invalid;
  }
  auto &ring = *it->second;
  const auto previous = ring.sampler;
  std::unique_lock queue(gfx::gpu_device().queue_lock, std::defer_lock);
  if (state().init.graphics_api != vulkan_api) queue.lock();
  auto applied = apply_gles_sampler(ring, *sampler);
  if (XR_FAILED(applied))
    return result(applied, "SetTextureSwapChainSamplerState GLES");
  ring.sampler = *sampler;
  for (auto &h : ring.host) h.sampler_current = false;
  {
    HostQueueLock host_queue(session().uses_shared_gpu);
    applied = host_queue ? XR_SUCCESS : XR_ERROR_RUNTIME_FAILURE;
    for (auto &h : ring.host) {
      if (XR_FAILED(applied)) break;
      if (!h.handle) continue; // Applied when this slot first obtains a host chain.
      applied = apply_host_sampler(h, ring.sampler);
    }
  }
  if (XR_FAILED(applied)) {
    ring.sampler = previous;
    for (auto &restore : ring.host) restore.sampler_current = false;
    auto restored = apply_gles_sampler(ring, previous);
    if (XR_FAILED(restored)) failure("SetTextureSwapChainSamplerState restore", restored);
    return result(applied, "SetTextureSwapChainSamplerState host");
  }
  return success;
}
std::int32_t vrapi_SubmitFrame2(Mobile *mobile, const Submit *frame) {
  remote_emulation::frame(mobile);
  return submit_frame<PcImages>(mobile, frame, nullptr);
}
void vrapi_SubmitFrame(Mobile *mobile, const LegacyFrame *legacy) {
  remote_emulation::frame(mobile);
  submit_legacy_frame<PcImages>(mobile, legacy);
}
} // namespace guest
} // namespace venture::hle::vrapi
