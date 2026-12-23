#include "common/environment.h"
#include "common/log.h"
#include "xr/xr_images.h"

#if defined(VENTURE_XR_HAS_ANGLE)
#include "core/wait.h"
#include "gfx/angle.h"
#include "gfx/gpu_device.h"
#include "gfx/xr_images.h"
#include "hle/gles/gles_state.h"
#include "hle/vulkan/timing.h"
#include "platform/profile.h"
#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <bit>
#include <map>
#include <set>
#include <tuple>

namespace venture::xr {
namespace {
class AngleImages final : public XrImages {
  using Key = std::pair<const gfx::TextureGroup *, std::uint32_t>;
  // VENTURE_VULKAN_GPU_TIMING: the last copy into a destination is reported once
  // its bridge fence has been waited, at the destination's next acquire.
  struct Pending {
    std::uint64_t frame = 0;
    std::int64_t cpu_ns = 0, release_cpu_ns = 0, wait_ns = 0, thread_cpu_ns = -1;
    GLuint queries[2]{};  // GL timestamps before/after the GLES copy
    bool valid = false;
  };
  struct Destination {
    const gfx::TextureGroup *group;
    std::unique_ptr<gfx::XrImageBridge> bridge;
    Pending pending;
    bool direct_source = false;
    std::uint32_t source_texture = 0;
  };
  static bool timer_queries() {
    static const bool available = [] {
      auto *text = gfx::angle_function<PFNGLGETSTRINGPROC>("glGetString")(GL_EXTENSIONS);
      return text && gfx::has_extension(reinterpret_cast<const char *>(text),
                                        "GL_EXT_disjoint_timer_query");
    }();
    return available;
  }
  static void report(Destination &d) {
    auto &p = d.pending;
    if (!p.valid) return;
    p.valid = false;
    vulkan::XrCopySample s{"gles", p.frame, p.cpu_ns, p.release_cpu_ns, p.wait_ns, 0, 0, 0, 0};
    s.thread_cpu_ns = p.thread_cpu_ns;
    s.gpu_ownership = d.bridge->gpu_ownership();
    if (p.queries[0]) {
      auto get = gfx::angle_function<PFNGLGETQUERYOBJECTUI64VEXTPROC>("glGetQueryObjectui64vEXT");
      GLuint64 ready[2]{};
      get(p.queries[0], GL_QUERY_RESULT_AVAILABLE_EXT, &ready[0]);
      get(p.queries[1], GL_QUERY_RESULT_AVAILABLE_EXT, &ready[1]);
      if (ready[0] && ready[1]) {
        get(p.queries[0], GL_QUERY_RESULT_EXT, &s.gl_begin_ns);
        get(p.queries[1], GL_QUERY_RESULT_EXT, &s.gl_after_ns);
      }
    }
    d.bridge->take_gpu_span(0, s.vk_begin_ns, s.vk_end_ns);
    vulkan::timing_xr_copy(s);
  }
  std::map<Key, ImageDesc> owned;
  // Application textures accepted as copy sources (adopt_texture); never deleted here.
  // owns_texture checks them on use; erased on a mismatch.
  mutable std::map<Key, ImageDesc> adopted;
  // Adopted with no storage yet (engines allocate after handing the name over): checked on first use.
  mutable std::set<Key> unchecked;
  std::map<VkImage, Destination> targets;
  // Exported per-layer staging of OpenXR GLES slots (create_staging).
  struct Staging {
    const gfx::TextureGroup *group = nullptr;
    std::vector<GLuint> textures;
    std::vector<EGLImageKHR> siblings;
  };
  std::map<const StagedImage *, Staging> staging;
  using ExportImage = EGLBoolean (*)(EGLDisplay, EGLImageKHR, void *, void *);
  using TransferTextures = void (*)(GLuint, const GLuint *, GLenum *);
  using AcquireTextures = void (*)(GLuint, const GLuint *, const GLenum *);
  // Drains GL errors raised by Venture's own calls; returns the first.
  static GLenum own_gl_error() {
    auto get = gfx::angle_function<PFNGLGETERRORPROC>("glGetError");
    GLenum first = GL_NO_ERROR;
    for (GLenum e; (e = get()) != GL_NO_ERROR;) {
      gfx::note_angle_gl_error(e, "XR image handoff");
      if (first == GL_NO_ERROR) first = e;
    }
    return first;
  }
  static PFNGLCOPYIMAGESUBDATAPROC copy_image() {
    auto copy = reinterpret_cast<PFNGLCOPYIMAGESUBDATAPROC>(gfx::angle_proc("glCopyImageSubDataEXT"));
    return copy ? copy : reinterpret_cast<PFNGLCOPYIMAGESUBDATAPROC>(gfx::angle_proc("glCopyImageSubData"));
  }
  // EXT_external_objects layout of a Vulkan layout, for glAcquireTexturesANGLE.
  static GLenum gl_layout(VkImageLayout layout) {
    switch (layout) {
      case VK_IMAGE_LAYOUT_GENERAL: return GL_LAYOUT_GENERAL_EXT;
      case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return GL_LAYOUT_COLOR_ATTACHMENT_EXT;
      case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: return GL_LAYOUT_SHADER_READ_ONLY_EXT;
      case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return GL_LAYOUT_TRANSFER_SRC_EXT;
      case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return GL_LAYOUT_TRANSFER_DST_EXT;
      default: return GL_NONE;
    }
  }
  static auto group() {
    auto context = gfx::current_gl_state();
    return context ? context->textures : std::shared_ptr<gfx::TextureGroup>{};
  }
  // A cube chain is a cube map (one cube; GLES 3.1 has no cube arrays without an extension).
  static GLenum target(const ImageDesc &d) {
    return d.face_count == 6 ? GL_TEXTURE_CUBE_MAP : d.layers > 1 ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
  }
  static GLenum binding(GLenum type) {
    return type == GL_TEXTURE_2D ? GL_TEXTURE_BINDING_2D
         : type == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_BINDING_CUBE_MAP : GL_TEXTURE_BINDING_2D_ARRAY;
  }
  // The images a chain image stages to: one per layer and face.
  static std::uint32_t staged_images(const ImageDesc &d) { return d.layers * d.face_count; }
  struct Level {
    bool bound = false;
    GLint width = 0, height = 0, depth = 0, format = 0;
    bool fits(const ImageDesc &d) const {
      return std::uint32_t(width) == d.width && std::uint32_t(height) == d.height &&
             std::uint32_t(depth) == d.layers && format == d.gl_format;
    }
    void warn(std::uint32_t name, const ImageDesc &d) const {
      log::warn("xr-angle", "Application texture {} ({}x{}x{}, format {:#x}) does not match its {}x{}x{} {:#x} swap chain",
                name, width, height, depth, format, d.width, d.height, d.layers, d.gl_format);
    }
  };
  // The base level of an application texture (copies read only that level), with its binding restored.
  static Level base_level(std::uint32_t name, const ImageDesc &d) {
    const auto type = target(d);
    GLint previous = 0;
    gfx::angle_function<PFNGLGETINTEGERVPROC>("glGetIntegerv")(
        binding(type), &previous);
    auto bind = gfx::angle_function<PFNGLBINDTEXTUREPROC>("glBindTexture");
    auto query = gfx::angle_function<PFNGLGETTEXLEVELPARAMETERIVPROC>("glGetTexLevelParameteriv");
    Level level;
    bind(type, name);
    // A texture of another target fails the bind; the queries would then read the previous binding.
    level.bound = own_gl_error() == GL_NO_ERROR;
    if (level.bound) {
      const auto face = type == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X : type;
      query(face, 0, GL_TEXTURE_WIDTH, &level.width);
      query(face, 0, GL_TEXTURE_HEIGHT, &level.height);
      query(face, 0, GL_TEXTURE_DEPTH, &level.depth);
      query(face, 0, GL_TEXTURE_INTERNAL_FORMAT, &level.format);
      // An unsized RGBA texture (glTexImage2D with GL_RGBA, GL_UNSIGNED_BYTE: Esper) is RGBA8,
      // which copies to and from RGBA8 images.
      if (level.format == GL_RGBA) level.format = GL_RGBA8;
    }
    bind(type, GLuint(previous));
    level.bound = own_gl_error() == GL_NO_ERROR && level.bound;
    return level;
  }
  // An adopted texture that had no storage is checked once it has some; until then it is not a source.
  bool storage_fits(const Key &key, const ImageDesc &d) const {
    if (!unchecked.contains(key)) return true;
    gfx::preserve_gl_errors();
    const auto level = base_level(key.second, d);
    if (level.bound && level.width == 0 && level.height == 0) return false;
    unchecked.erase(key);
    if (level.bound && level.fits(d)) return true;
    adopted.erase(key);
    level.warn(key.second, d);
    return false;
  }
  static XrResult error(const char *operation) {
    log::warn("xr-angle", "{}", operation);
    return XR_ERROR_RUNTIME_FAILURE;
  }

public:
  XrResult update_sampler(std::span<const std::uint32_t> names, const ImageDesc& d,
                          const SamplerOpenGLES& s) override {
    auto current = group();
    if (!current) return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    for (auto name : names)
      if (!owned.contains({current.get(), name})) return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    const auto* text = gfx::angle_function<PFNGLGETSTRINGPROC>("glGetString")(GL_EXTENSIONS);
    const std::string_view extensions = text ? reinterpret_cast<const char*>(text) : "";
    const bool border = gfx::has_extension(extensions, "GL_EXT_texture_border_clamp") ||
                        gfx::has_extension(extensions, "GL_OES_texture_border_clamp");
    const bool anisotropy = gfx::has_extension(extensions, "GL_EXT_texture_filter_anisotropic");
    if (((s.minFilter >= 0x9139 && s.minFilter <= 0x913b) || s.magFilter == 0x9139) &&
        !gfx::has_extension(extensions, "GL_IMG_texture_filter_cubic")) return XR_ERROR_FEATURE_UNSUPPORTED;
    if (!border && (s.wrapModeS == 0x812d || s.wrapModeT == 0x812d)) return XR_ERROR_FEATURE_UNSUPPORTED;
    if (!anisotropy && s.maxAnisotropy > 1) return XR_ERROR_FEATURE_UNSUPPORTED;
    if (anisotropy) {
      GLfloat maximum = 1;
      gfx::angle_function<PFNGLGETFLOATVPROC>("glGetFloatv")(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &maximum);
      if (s.maxAnisotropy > maximum) return XR_ERROR_FEATURE_UNSUPPORTED;
    }
    gfx::preserve_gl_errors();
    const auto type = target(d);
    auto bind = gfx::angle_function<PFNGLBINDTEXTUREPROC>("glBindTexture");
    auto param = gfx::angle_function<PFNGLTEXPARAMETERIPROC>("glTexParameteri");
    GLint previous = 0;
    gfx::angle_function<PFNGLGETINTEGERVPROC>("glGetIntegerv")(
        binding(type), &previous);
    for (auto name : names) {
      bind(type, name);
      param(type, GL_TEXTURE_MIN_FILTER, s.minFilter);
      param(type, GL_TEXTURE_MAG_FILTER, s.magFilter);
      param(type, GL_TEXTURE_WRAP_S, s.wrapModeS);
      param(type, GL_TEXTURE_WRAP_T, s.wrapModeT);
      param(type, GL_TEXTURE_SWIZZLE_R, s.swizzleRed);
      param(type, GL_TEXTURE_SWIZZLE_G, s.swizzleGreen);
      param(type, GL_TEXTURE_SWIZZLE_B, s.swizzleBlue);
      param(type, GL_TEXTURE_SWIZZLE_A, s.swizzleAlpha);
      if (anisotropy) gfx::angle_function<PFNGLTEXPARAMETERFPROC>("glTexParameterf")(
          type, GL_TEXTURE_MAX_ANISOTROPY_EXT, s.maxAnisotropy);
      if (border) gfx::angle_function<PFNGLTEXPARAMETERFVPROC>("glTexParameterfv")(
          type, GL_TEXTURE_BORDER_COLOR_EXT, &s.borderColor.r);
    }
    bind(type, previous);
    return gfx::capture_gl_errors() ? XR_SUCCESS : XR_ERROR_RUNTIME_FAILURE;
  }
  bool application_uses_gles() const override { return true; }
  bool begin_handoff_batch() override {
    const char* enabled = venture::environment::getenv("VENTURE_XR_BATCH_HANDOFF");
    return enabled && std::string_view(enabled) == "1" && gfx::XrImageBridge::begin_batch();
  }
  XrResult end_handoff_batch() override {
    const bool timed = vulkan::timing_enabled();
    const auto start = timed ? monotonic_ns() : 0;
    const auto* native = timed ? [] {
      thread_local const auto value = platform::profile_current_thread();
      return &value;
    }() : nullptr;
    std::uint64_t cpu_begin = 0, cpu_end = 0;
    const bool cpu_timed = native && platform::profile_cpu_time(*native, cpu_begin);
    std::string diagnostic;
    std::int64_t wait_ns = 0;
    const bool success = gfx::XrImageBridge::end_batch(&diagnostic, timed ? &wait_ns : nullptr);
    if (timed) {
      vulkan::XrCopySample sample{"batch_submit", vulkan::timing_frame(),
          monotonic_ns() - start, 0, wait_ns, 0, 0, 0, 0};
      sample.gpu_transfer = false;
      if (cpu_timed && platform::profile_cpu_time(*native, cpu_end) && cpu_end >= cpu_begin)
        sample.thread_cpu_ns = std::int64_t(cpu_end - cpu_begin);
      vulkan::timing_xr_copy(sample);
    }
    return success ? XR_SUCCESS : error(diagnostic.c_str());
  }
  bool external_queue_active() const override { return gfx::angle_shared_device(); }
  bool lock_external_queue() override { return gfx::lock_angle_queue(); }
  void unlock_external_queue() override { gfx::unlock_angle_queue(); }
  XrResult wait_producer_sync(std::uint64_t fence) override {
    if (!fence) return XR_SUCCESS;
    std::lock_guard queue(gfx::gpu_device().queue_lock);
    auto wait = gfx::angle_function<PFNEGLWAITSYNCKHRPROC>("eglWaitSyncKHR");
    return wait && wait(gfx::angle_display(),
        reinterpret_cast<EGLSyncKHR>(std::uintptr_t(fence)), 0)
        ? XR_SUCCESS : error("VrApi completion fence wait failed");
  }
  XrResult create_ring(const ImageDesc &d, std::span<std::uint32_t> names) override {
    auto current = group();
    if (!current || !gfx::angle_shared_device())
      return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    if (!d.width || !d.height || !d.layers || !d.mip_count ||
        d.mip_count > std::uint32_t(std::bit_width(std::max(d.width, d.height))))
      return XR_ERROR_VALIDATION_FAILURE;
    if (d.samples != 1 || (d.face_count != 1 && (d.face_count != 6 || d.layers != 1 || d.width != d.height)) ||
        (d.gl_format != GL_RGBA8 && d.gl_format != GL_SRGB8_ALPHA8 && d.gl_format != GL_RGBA16F &&
         d.gl_format != GL_RGB10_A2))
      return XR_ERROR_FEATURE_UNSUPPORTED;
    gfx::preserve_gl_errors();
    const auto type = target(d);
    GLint previous = 0;
    gfx::angle_function<PFNGLGETINTEGERVPROC>("glGetIntegerv")(
        binding(type), &previous);
    auto bind = gfx::angle_function<PFNGLBINDTEXTUREPROC>("glBindTexture");
    gfx::angle_function<PFNGLGENTEXTURESPROC>("glGenTextures")(GLsizei(names.size()), names.data());
    for (auto name : names) {
      bind(type, name);
      if (type != GL_TEXTURE_2D_ARRAY)
        gfx::angle_function<PFNGLTEXSTORAGE2DPROC>("glTexStorage2D")(type, d.mip_count, GLenum(d.gl_format),
                                                                     d.width, d.height);
      else
        gfx::angle_function<PFNGLTEXSTORAGE3DPROC>("glTexStorage3D")(type, d.mip_count, GLenum(d.gl_format),
                                                                     d.width, d.height, d.layers);
      owned[{current.get(), name}] = d;
    }
    bind(type, GLuint(previous));
    // Venture's own allocation errors stay out of the guest's GL error state.
    if (const auto failed = own_gl_error()) {
      log::warn("xr-angle", "Allocating the {}x{}x{} XR texture ring failed: GL error {:#x}", d.width,
                d.height, d.layers, failed);
      return failed == GL_OUT_OF_MEMORY ? XR_ERROR_OUT_OF_MEMORY : XR_ERROR_RUNTIME_FAILURE;
    }
    return XR_SUCCESS;
  }
  XrResult create_staging(const ImageDesc &d, std::span<const std::uint32_t> names,
                          std::span<StagedImage> out) override {
    auto current = group();
    if (!current || !gfx::angle_shared_device())
      return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    if (names.size() != out.size()) return XR_ERROR_VALIDATION_FAILURE;
    for (auto name : names)
      if (!owns_texture(name, d)) return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    const auto *text = gfx::angle_function<PFNGLGETSTRINGPROC>("glGetString")(GL_EXTENSIONS);
    if (!text || !gfx::has_extension(reinterpret_cast<const char *>(text), "GL_ANGLE_vulkan_image") ||
        !gfx::angle_proc("eglExportVkImageANGLE") || !copy_image())
      return XR_ERROR_FEATURE_UNSUPPORTED;
    gfx::preserve_gl_errors();
    GLint previous = 0;
    gfx::angle_function<PFNGLGETINTEGERVPROC>("glGetIntegerv")(GL_TEXTURE_BINDING_2D, &previous);
    auto bind = gfx::angle_function<PFNGLBINDTEXTUREPROC>("glBindTexture");
    const auto context = gfx::angle_function<PFNEGLGETCURRENTCONTEXTPROC>("eglGetCurrentContext")();
    XrResult result = XR_SUCCESS;
    for (auto &slot : out) {
      if (XR_FAILED(result)) break;
      auto &record = staging[&slot];
      record.group = current.get();
      record.textures.resize(staged_images(d));
      gfx::angle_function<PFNGLGENTEXTURESPROC>("glGenTextures")(GLsizei(record.textures.size()), record.textures.data());
      for (auto texture : record.textures) {
        bind(GL_TEXTURE_2D, texture);
        gfx::angle_function<PFNGLTEXSTORAGE2DPROC>("glTexStorage2D")(GL_TEXTURE_2D, 1, GLenum(d.gl_format),
                                                                     d.width, d.height);
        if (const auto failed = own_gl_error()) {
          log::warn("xr-angle", "XR staging {}x{} failed: GL error {:#x}", d.width, d.height, failed);
          result = failed == GL_OUT_OF_MEMORY ? XR_ERROR_OUT_OF_MEMORY : XR_ERROR_RUNTIME_FAILURE;
          break;
        }
        const EGLint attributes[]{EGL_GL_TEXTURE_LEVEL_KHR, 0, EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
        auto sibling = gfx::angle_function<PFNEGLCREATEIMAGEKHRPROC>("eglCreateImageKHR")(
            gfx::angle_display(), context, EGL_GL_TEXTURE_2D_KHR,
            reinterpret_cast<EGLClientBuffer>(std::uintptr_t(texture)), attributes);
        if (!sibling) {
          // ANGLE allocates the image here; EGL_BAD_ALLOC is a full device.
          const auto egl = gfx::angle_function<PFNEGLGETERRORPROC>("eglGetError")();
          own_gl_error();
          log::warn("xr-angle", "XR staging {}x{} EGLImage failed: EGL error {:#x}", d.width, d.height, egl);
          result = egl == EGL_BAD_ALLOC ? XR_ERROR_OUT_OF_MEMORY : XR_ERROR_RUNTIME_FAILURE;
          break;
        }
        record.siblings.push_back(sibling);
        VkImage image{};
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        if (!gfx::angle_function<ExportImage>("eglExportVkImageANGLE")(gfx::angle_display(), sibling, &image, &info) ||
            !image || info.format != d.vk_format || info.arrayLayers != 1 || info.mipLevels != 1 ||
            info.samples != VK_SAMPLE_COUNT_1_BIT || info.extent.width != d.width ||
            info.extent.height != d.height || !(info.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
          log::warn("xr-angle", "XR staging export is incompatible; using private images");
          result = XR_ERROR_FEATURE_UNSUPPORTED;
          break;
        }
        slot.layers.push_back(image);
      }
      slot.layouts.assign(slot.layers.size(), VK_IMAGE_LAYOUT_UNDEFINED);
      slot.idle_layout = gfx::angle_uses_general_layout() ? VK_IMAGE_LAYOUT_GENERAL
                                                          : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      slot.staged = false;
    }
    bind(GL_TEXTURE_2D, GLuint(previous));
    own_gl_error();
    if (XR_FAILED(result)) destroy_staging(out);
    return result;
  }
  XrResult stage(std::uint32_t name, StagedImage &slot, const ImageDesc &d) override {
    if (vulkan::timing_enabled())
      for (const auto& sample : gfx::end_gl_render_timing(vulkan::timing_frame()))
        vulkan::timing_gles_render(sample.frame, sample.begin_ns, sample.end_ns, sample.valid);
    const auto start = vulkan::timing_enabled() ? monotonic_ns() : 0;
    std::unique_lock queue(gfx::gpu_device().queue_lock);
    auto current = group();
    auto it = staging.find(&slot);
    if (!current || it == staging.end() || it->second.group != current.get() || !owns_texture(name, d) ||
        it->second.textures.size() != staged_images(d) || slot.layers.size() != staged_images(d))
      return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    auto &textures = it->second.textures;
    gfx::preserve_gl_errors();
    try {
      std::vector<GLenum> layouts(textures.size());
      if (slot.staged) {
        for (std::size_t layer = 0; layer < layouts.size(); ++layer) layouts[layer] = gl_layout(slot.layouts[layer]);
        gfx::angle_function<AcquireTextures>("glAcquireTexturesANGLE")(GLuint(textures.size()), textures.data(),
                                                                       layouts.data());
        slot.staged = false;
      }
      // The base level, all layers (a cube's faces, +X to -Z); host presentation has one level.
      for (std::uint32_t layer = 0; layer < staged_images(d); ++layer)
        copy_image()(name, target(d), 0, 0, 0, staged_images(d) > 1 ? GLint(layer) : 0, textures[layer],
                     GL_TEXTURE_2D, 0, 0, 0, 0, GLsizei(d.width), GLsizei(d.height), 1);
      gfx::angle_function<TransferTextures>("glReleaseTexturesANGLE")(GLuint(textures.size()), textures.data(),
                                                                      layouts.data());
      for (std::size_t layer = 0; layer < layouts.size(); ++layer)
        slot.layouts[layer] = gfx::xr_released_layout(layouts[layer]);
      slot.staged = true;
    } catch (const std::exception &e) {
      own_gl_error();
      return error(e.what());
    }
    if (const auto failed = own_gl_error()) {
      log::warn("xr-angle", "Staging the guest XR texture failed: GL error {:#x}", failed);
      return XR_ERROR_RUNTIME_FAILURE;
    }
    if (start) {
      vulkan::XrCopySample sample{"gles-stage", vulkan::timing_frame(), monotonic_ns() - start, 0, 0, 0, 0, 0, 0};
      vulkan::timing_xr_copy(sample);
    }
    return XR_SUCCESS;
  }
  void destroy_staging(std::span<StagedImage> slots) override {
    auto current = group();
    for (auto &slot : slots) {
      auto it = staging.find(&slot);
      if (it == staging.end()) continue;
      auto &record = it->second;
      if (!current || record.group != current.get()) {
        error("Destroying XR staging requires its GLES share group current");
        continue;
      }
      // Deleting a texture Vulkan still owns needs it back first, as a bridge does.
      if (slot.staged && record.textures.size() == slot.layouts.size()) {
        std::vector<GLenum> layouts(slot.layouts.size());
        for (std::size_t layer = 0; layer < layouts.size(); ++layer)
          layouts[layer] = gl_layout(slot.layouts[layer]);
        try {
          gfx::angle_function<AcquireTextures>("glAcquireTexturesANGLE")(GLuint(record.textures.size()),
                                                                         record.textures.data(), layouts.data());
        } catch (const std::exception &e) {
          error(e.what());
        }
      }
      for (auto sibling : record.siblings)
        gfx::angle_function<PFNEGLDESTROYIMAGEKHRPROC>("eglDestroyImageKHR")(gfx::angle_display(), sibling);
      gfx::angle_function<PFNGLDELETETEXTURESPROC>("glDeleteTextures")(GLsizei(record.textures.size()),
                                                                       record.textures.data());
      staging.erase(it);
      slot = {};
    }
    own_gl_error();
  }
  void destroy_ring(std::span<const std::uint32_t> names) override {
    auto current = group();
    if (!current) {
      error("Destroying XR ring requires its GLES share group current");
      return;
    }
    std::vector<GLuint> textures;
    for (auto name : names)
      if (owned.erase({current.get(), name}))
        textures.push_back(name);
    gfx::angle_function<PFNGLDELETETEXTURESPROC>("glDeleteTextures")(GLsizei(textures.size()),
                                                                     textures.data());
  }
  bool owns_texture(std::uint32_t name, const ImageDesc &d) const override {
    auto current = group();
    if (!current)
      return false;
    auto matches = [&](const std::map<Key, ImageDesc> &records) {
      auto it = records.find({current.get(), name});
      return it != records.end() && it->second.width == d.width && it->second.height == d.height &&
             it->second.layers == d.layers && it->second.gl_format == d.gl_format &&
             it->second.mip_count == d.mip_count && it->second.samples == d.samples &&
             it->second.face_count == d.face_count && it->second.vk_format == d.vk_format;
    };
    return matches(owned) || (matches(adopted) && storage_fits({current.get(), name}, d));
  }
  bool texture_size(std::uint32_t name, const ImageDesc &d, std::uint32_t &width, std::uint32_t &height,
                    std::int64_t &gl_format) override {
    if (!group() || !name || d.samples != 1 || d.face_count != 1) return false;
    gfx::preserve_gl_errors();
    if (!gfx::angle_function<PFNGLISTEXTUREPROC>("glIsTexture")(name)) {
      own_gl_error();
      return false;
    }
    const auto level = base_level(name, d);
    if (!level.bound || level.width <= 0 || level.height <= 0 || std::uint32_t(level.depth) != d.layers ||
        level.format <= 0)
      return false;
    width = std::uint32_t(level.width);
    height = std::uint32_t(level.height);
    gl_format = level.format;
    return true;
  }
  bool blit_format(std::int64_t format) const override {
    return format == GL_RGB565 || format == GL_RGB8 || format == GL_RGBA4 || format == GL_RGB5_A1;
  }
  bool can_blit(std::uint32_t name, const ImageDesc &d) override {
    if (!group() || !name || d.samples != 1 || d.face_count != 1 || d.mip_count != 1) return false;
    gfx::preserve_gl_errors();
    if (!gfx::angle_function<PFNGLISTEXTUREPROC>("glIsTexture")(name)) {
      own_gl_error();
      return false;
    }
    const auto level = base_level(name, d);
    return level.bound && std::uint32_t(level.width) == d.width && std::uint32_t(level.height) == d.height &&
           std::uint32_t(level.depth) == d.layers && blit_format(level.format);
  }
  bool blit_texture(std::uint32_t source, std::uint32_t target, const ImageDesc &d) override {
    std::unique_lock queue(gfx::gpu_device().queue_lock);
    if (!group() || !source || !target) return false;
    gfx::preserve_gl_errors();
    auto get = gfx::angle_function<PFNGLGETINTEGERVPROC>("glGetIntegerv");
    auto bind = gfx::angle_function<PFNGLBINDFRAMEBUFFERPROC>("glBindFramebuffer");
    auto layer_attach = gfx::angle_function<PFNGLFRAMEBUFFERTEXTURELAYERPROC>("glFramebufferTextureLayer");
    auto attach = gfx::angle_function<PFNGLFRAMEBUFFERTEXTURE2DPROC>("glFramebufferTexture2D");
    auto blit = gfx::angle_function<PFNGLBLITFRAMEBUFFERPROC>("glBlitFramebuffer");
    auto enabled = gfx::angle_function<PFNGLISENABLEDPROC>("glIsEnabled");
    auto enable = gfx::angle_function<PFNGLENABLEPROC>("glEnable");
    auto disable = gfx::angle_function<PFNGLDISABLEPROC>("glDisable");
    GLint read = 0, draw = 0;
    get(GL_READ_FRAMEBUFFER_BINDING, &read);
    get(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    // The scissor test and rasterizer discard apply to blits; the application's state stays.
    const bool scissor = enabled(GL_SCISSOR_TEST), discard = enabled(GL_RASTERIZER_DISCARD);
    if (scissor) disable(GL_SCISSOR_TEST);
    if (discard) disable(GL_RASTERIZER_DISCARD);
    GLuint framebuffers[2]{};
    gfx::angle_function<PFNGLGENFRAMEBUFFERSPROC>("glGenFramebuffers")(2, framebuffers);
    bind(GL_READ_FRAMEBUFFER, framebuffers[0]);
    bind(GL_DRAW_FRAMEBUFFER, framebuffers[1]);
    for (std::uint32_t layer = 0; layer < d.layers; ++layer) {
      if (d.layers > 1) {
        layer_attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, source, 0, GLint(layer));
        layer_attach(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, 0, GLint(layer));
      } else {
        attach(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, source, 0);
        attach(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
      }
      blit(0, 0, GLint(d.width), GLint(d.height), 0, 0, GLint(d.width), GLint(d.height), GL_COLOR_BUFFER_BIT,
           GL_NEAREST);
    }
    bind(GL_READ_FRAMEBUFFER, GLuint(read));
    bind(GL_DRAW_FRAMEBUFFER, GLuint(draw));
    gfx::angle_function<PFNGLDELETEFRAMEBUFFERSPROC>("glDeleteFramebuffers")(2, framebuffers);
    if (scissor) enable(GL_SCISSOR_TEST);
    if (discard) enable(GL_RASTERIZER_DISCARD);
    if (const auto failed = own_gl_error()) {
      static std::once_flag reported;
      std::call_once(reported, [&] { log::warn("xr-angle", "Converting an application texture failed: GL error {:#x}", failed); });
      return false;
    }
    return true;
  }
  bool adopt_texture(std::uint32_t name, const ImageDesc &d) override {
    auto current = group();
    if (!current || !name || owned.contains({current.get(), name}) || d.samples != 1 || d.face_count != 1)
      return false;
    const Key key{current.get(), name};
    if (auto it = adopted.find(key); it != adopted.end())
      return it->second.width == d.width && it->second.height == d.height && it->second.layers == d.layers &&
             it->second.vk_format == d.vk_format && (unchecked.contains(key) || owns_texture(name, d));
    gfx::preserve_gl_errors();
    if (!gfx::angle_function<PFNGLISTEXTUREPROC>("glIsTexture")(name)) {
      own_gl_error();
      return false;
    }
    const auto level = base_level(name, d);
    if (!level.bound) {
      log::warn("xr-angle", "Application texture {} is not a {} texture like its swap chain", name,
                d.layers > 1 ? "2D array" : "2D");
      return false;
    }
    adopted[key] = d;
    if (level.width == 0 && level.height == 0) {
      unchecked.insert(key);
      return true;
    }
    if (!level.fits(d)) {
      adopted.erase(key);
      level.warn(name, d);
      return false;
    }
    return true;
  }
  void forget_textures(std::span<const std::uint32_t> names) override {
    auto current = group();
    if (!current) return;
    for (auto name : names) {
      adopted.erase({current.get(), name});
      unchecked.erase({current.get(), name});
    }
  }
  XrResult copy_to_image(std::uint32_t name, VkImage image, const ImageDesc &d,
                         std::uint64_t fence, bool bottom_up) override {
    if (vulkan::timing_enabled())
      for (const auto& sample : gfx::end_gl_render_timing(vulkan::timing_frame()))
        vulkan::timing_gles_render(sample.frame, sample.begin_ns, sample.end_ns, sample.valid);
    std::unique_lock queue(gfx::gpu_device().queue_lock);
    auto current = group();
    if (!current || !owns_texture(name, d))
      return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    if (d.host_mip_count > d.mip_count) return XR_ERROR_VALIDATION_FAILURE;
    gfx::preserve_gl_errors();
    // EGL HLE retains native sync identities (hle/egl/egl.cpp); wait on the
    // producer's sync in the current context before the GPU-side image copy.
    auto sync_result = wait_producer_sync(fence);
    if (XR_FAILED(sync_result)) return sync_result;
    auto copy =
        reinterpret_cast<PFNGLCOPYIMAGESUBDATAPROC>(gfx::angle_proc("glCopyImageSubDataEXT"));
    if (!copy)
      copy = gfx::angle_function<PFNGLCOPYIMAGESUBDATAPROC>("glCopyImageSubData");
    if (!copy)
      return XR_ERROR_FEATURE_UNSUPPORTED;
    std::string diagnostic;
    auto it = targets.find(image);
    if (it != targets.end() && it->second.direct_source && it->second.source_texture != name) {
      queue.unlock();
      if (!it->second.bridge->acquire(0, &diagnostic)) return error(diagnostic.c_str());
      queue.lock();
      auto result = release_images({&image, 1});
      if (XR_FAILED(result)) return result;
      it = targets.end();
    }
    if (it == targets.end()) {
      gfx::XrImageDescription desc;
      desc.width = d.width;
      desc.height = d.height;
      desc.layers = staged_images(d);
      desc.mip_count = d.host_mip_count ? d.host_mip_count : d.mip_count;
      // GL copy_image between RGBA8 and SRGB8_ALPHA8 preserves the bytes.
      // A later flip or scaled blit will then sample them in the right space.
      desc.format = d.copy_format();
      desc.images = std::span(&image, 1);
      desc.external_subresources = staged_images(d) > 1 || d.mip_count > 1;
      if (d.face_count == 6) desc.source_target = GL_TEXTURE_CUBE_MAP;
      if (d.scaled()) {
        desc.target_width = d.host_width;
        desc.target_height = d.host_height;
      }
      const char* direct = venture::environment::getenv("VENTURE_XR_DIRECT_TEXTURES");
      const bool eligible = direct && std::string_view(direct) == "1" && !d.scaled() && desc.format == d.vk_format &&
          d.layers == 1 && d.mip_count == 1 && d.samples == 1 && d.face_count == 1 &&
          owned.contains(Key{current.get(), name});
      if (eligible) {
        desc.source_texture = name;
        desc.source_group = reinterpret_cast<std::uintptr_t>(current.get());
      }
      auto bridge = gfx::XrImageBridge::create(desc, &diagnostic);
      bool exported = bridge && eligible;
      if (!bridge && eligible) {
        static std::once_flag reported;
        std::call_once(reported, [&] { log::warn("xr-angle", "Direct XR export unavailable: {}; using bridge copy", diagnostic); });
        desc.source_texture = 0;
        bridge = gfx::XrImageBridge::create(desc, &diagnostic);
      }
      if (!bridge) return error(diagnostic.c_str());
      it = targets.emplace(image, Destination{current.get(), std::move(bridge), {}, exported, exported ? name : 0}).first;
    }
    if (it->second.group != current.get())
      return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    auto &bridge = *it->second.bridge;
    const bool timed = vulkan::timing_enabled();
    const auto start = timed ? monotonic_ns() : 0;
    // Reuse one handle per submitting thread; acquire's fence wait is part of
    // wall time but must not be counted as render-thread CPU work.
    const auto *native = timed ? [] {
      thread_local const auto value = platform::profile_current_thread();
      return &value;
    }() : nullptr;
    std::uint64_t cpu_begin = 0;
    const bool cpu_timed = native && platform::profile_cpu_time(*native, cpu_begin);
    std::int64_t wait_ns = 0;
    queue.unlock();
    if (!bridge.acquire(0, &diagnostic, timed ? &wait_ns : nullptr))
      return error(diagnostic.c_str());
    queue.lock();
    auto &pending = it->second.pending;
    const bool queries = timed && timer_queries();
    if (timed) {
      report(it->second);
      if (queries && !pending.queries[0])
        gfx::angle_function<PFNGLGENQUERIESEXTPROC>("glGenQueriesEXT")(2, pending.queries);
      if (queries && !bridge.gpu_ownership())
        gfx::angle_function<PFNGLQUERYCOUNTEREXTPROC>("glQueryCounterEXT")(pending.queries[0],
                                                                           GL_TIMESTAMP_EXT);
    }
    // Persistent VrApi slots are unrelated to the host acquisition index.
    // Preserve authored mip contents, including levels rendered independently
    // by the application; generating them from level zero would lose data.
    const bool direct_subresources = staged_images(d) > 1 || d.mip_count > 1;
    // The bridge extracts array layers and mip levels into exported 2D
    // images. Read the guest texture directly instead of first duplicating
    // its entire array/mip chain into the bridge's intermediate texture.
    if (!direct_subresources && !it->second.direct_source)
      copy(name, target(d), 0, 0, 0, 0, bridge.textures()[0], target(d), 0, 0, 0, 0,
           d.width, d.height, 1);
    bool copy_failed = !gfx::capture_gl_errors();
    const auto copied = timed ? monotonic_ns() : 0;
    std::int64_t ownership_wait_ns = 0;
    queue.unlock();
    if (!bridge.release(0, &diagnostic, bottom_up, direct_subresources ? name : 0,
                         queries ? pending.queries[1] : 0, timed ? &ownership_wait_ns : nullptr,
                         queries && bridge.gpu_ownership() ? pending.queries[0] : 0))
      return error(diagnostic.c_str());
    queue.lock();
    if (timed) {
      const auto end = monotonic_ns();
      pending.frame = vulkan::timing_frame();
      std::uint64_t cpu_end = 0;
      pending.thread_cpu_ns = cpu_timed && platform::profile_cpu_time(*native, cpu_end) &&
          cpu_end >= cpu_begin ? std::int64_t(cpu_end - cpu_begin) : -1;
      pending.wait_ns = wait_ns + ownership_wait_ns;
      pending.cpu_ns = end - start;
      pending.release_cpu_ns = end - copied;
      pending.valid = true;
    }
    return copy_failed ? error("Copying the guest XR texture failed") : XR_SUCCESS;
  }
  XrResult release_images(std::span<const VkImage> images) override {
    auto current = group();
    for (auto image : images) {
      auto it = targets.find(image);
      if (it != targets.end() && (!current || it->second.group != current.get()))
        return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    }
    for (auto image : images) {
      auto it = targets.find(image);
      if (it == targets.end()) continue;
      if (it->second.pending.queries[0])
        gfx::angle_function<PFNGLDELETEQUERIESEXTPROC>("glDeleteQueriesEXT")(
            2, it->second.pending.queries);
      targets.erase(it);
    }
    return XR_SUCCESS;
  }
};
} // namespace
bool install_angle_xr_images() {
  // Explicit swapchain teardown clears all GL objects while a context is
  // current. The process-owned provider itself outlives EGL static teardown.
  static auto *provider = new AngleImages;
  if (!xr_images())
    install_xr_images(provider);
  return true;
}
} // namespace venture::xr
#else
namespace venture::xr {
bool install_angle_xr_images() { return false; }
} // namespace venture::xr
#endif
