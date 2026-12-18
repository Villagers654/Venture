#include "common/environment.h"
#include "common/injected_modules.h"
#include "gfx/angle.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "common/log.h"
#include "core/os_quit.h"
#include "core/thread_runtime.h"
#include "gfx/angle_callbacks.h"
#include "gfx/blob_cache.h"
#include "gfx/gpu_device_internal.h"
#include "platform/gfx_library.h"
#include "xr/host_xr.h"

namespace venture::gfx {
namespace {
std::mutex config_lock;
std::filesystem::path angle_directory;
bool started = false, shared = false;
bool general_layout = false;
constexpr char kInitShaderVariables[] = "forceInitShaderVariables";
std::string_view shader_options;
void* egl_library = nullptr;
void* gles_library = nullptr;
EGLDisplay display = EGL_NO_DISPLAY;
std::string failure;
std::once_flag libraries_once, display_once;
PFNEGLGETPROCADDRESSPROC get_proc = nullptr;
using QueueLock = void (*)(EGLDisplay);
QueueLock queue_lock = nullptr, queue_unlock = nullptr;
void load_libraries() {
  std::lock_guard lock(config_lock);
  started = true;
  if (angle_directory.empty()) {
    if (const auto* path = venture::environment::getenv("VENTURE_ANGLE_DIR"))
      angle_directory = std::filesystem::absolute(path);
  }
  egl_library = platform::open_graphics_library(angle_directory /
                                                platform::egl_library_name());
  gles_library = platform::open_graphics_library(angle_directory /
                                                 platform::gles_library_name());
  get_proc = reinterpret_cast<PFNEGLGETPROCADDRESSPROC>(
      platform::graphics_symbol(egl_library, "eglGetProcAddress"));
  if (!egl_library || !gles_library || !get_proc)
    failure =
        "ANGLE libraries unavailable; set VENTURE_ANGLE_DIR to the pinned ANGLE "
        "directory";
}
// Record the active compiler override for guest program caches. Keep the
// shader and framebuffer features in one [facts] line for debug reports.
void query_angle_features(EGLDisplay egl) {
  using QueryStringi = const char* (*)(EGLDisplay, EGLint, EGLint);
  using QueryAttrib = EGLBoolean (*)(EGLDisplay, EGLint, EGLAttrib*);
  const auto name_at = reinterpret_cast<QueryStringi>(angle_proc("eglQueryStringiANGLE"));
  const auto attribute = reinterpret_cast<QueryAttrib>(angle_proc("eglQueryDisplayAttribANGLE"));
  if (!name_at || !attribute) return;
  constexpr EGLint feature_name = 0x3460, feature_status = 0x3464, feature_count = 0x3465;
  static constexpr std::string_view wanted[] = {
      "supportsMultisampledRenderToSingleSampled", "enableMultisampledRenderToTexture",
      "supportsMultiviewMultisampleRenderToTexture", "preferMSRTSSFlagByDefault", "supportsDepthStencilResolve",
      "supportsMultiview", "bresenhamLineRasterization", "preferDynamicRendering",
      "supportsDynamicRenderingLocalRead", "supportsShaderFramebufferFetch",
      "supportsRasterizationOrderAttachmentAccess", "supportsShaderFramebufferFetchDepthStencil",
      "permanentlySwitchToFramebufferFetchMode", "supportsLegacyDithering", "supportsImageCompressionControl",
      "useVkEventForImageBarrier", "exposeES32ForTesting", kInitShaderVariables};
  EGLAttrib count = 0;
  if (!attribute(egl, feature_count, &count) || count <= 0) return;
  std::string on, off;
  for (EGLint i = 0; i < EGLint(count); ++i) {
    const char* name = name_at(egl, feature_name, i);
    const char* status = name_at(egl, feature_status, i);
    if (!name || !status) continue;
    const bool enabled = std::string_view(status) == "enabled";
    if (enabled && std::string_view(name) == kInitShaderVariables) shader_options = kInitShaderVariables;
    if (std::ranges::find(wanted, std::string_view(name)) == std::end(wanted)) continue;
    auto& list = enabled ? on : off;
    list += list.empty() ? "" : " ";
    list += name;
  }
  log::info("facts", "ANGLE paths: on: {}; off: {}", on.empty() ? "none" : on, off.empty() ? "none" : off);
}
void init_display() {
  std::call_once(libraries_once, load_libraries);
  if (!failure.empty()) {
    log::warn("gfx", "{}", failure);
    return;
  }
  auto query_string = angle_function<PFNEGLQUERYSTRINGPROC>("eglQueryString");
  const char* client_extensions =
      query_string ? query_string(EGL_NO_DISPLAY, EGL_EXTENSIONS) : nullptr;
  // ANGLE advertises feature control on the client. The feature values
  // themselves belong to the initialized display.
  const bool feature_control =
      client_extensions && has_extension(client_extensions, "EGL_ANGLE_feature_control");
  const bool branded_callbacks =
      client_extensions &&
      has_extension(client_extensions,
                    "EGL_VENTURE_vulkan_creation_callbacks");
  // The verified pre-rebrand ANGLE build has the identical numeric/layout ABI.
  constexpr auto legacy_callbacks_extension = "EGL_QUESTPORT_vulkan_creation_callbacks"; // rebrand: legacy ANGLE ABI
  const bool callbacks = branded_callbacks || (client_extensions &&
      has_extension(client_extensions, legacy_callbacks_extension));
  if (xr::host_xr().available && !callbacks) {
    failure =
        "XR requires ANGLE's Venture Vulkan creation callbacks; stock ANGLE "
        "is flat-only";
    log::error("gfx", "{}", failure);
    return;
  }
  auto get_display =
      angle_function<PFNEGLGETPLATFORMDISPLAYPROC>("eglGetPlatformDisplay");
  auto init = angle_function<PFNEGLINITIALIZEPROC>("eglInitialize");
  if (!get_display || !init) {
    failure = "ANGLE EGL platform entry points unavailable";
    return;
  }
  // EGL_ANGLE_platform_angle: explicitly Vulkan, never the Windows D3D default.
  constexpr EGLint platform_angle = 0x3202, type = 0x3203, vulkan = 0x3450;
  // The private callback pointer needs EGLAttrib-sized entries. EXT's EGLint
  // list truncates a host pointer on both supported 64-bit platforms.
  std::vector<EGLAttrib> attributes{type, vulkan};
  if (callbacks) {
    attributes.push_back(kAngleVulkanCallbacksAttribute);
    attributes.push_back(reinterpret_cast<EGLAttrib>(&angle_vulkan_callbacks()));
  }
  // ANGLE's Vulkan backend implements EXT_multisampled_render_to_texture with
  // transient multisample attachments and resolves. Its default emulation
  // policy selects mobile GPUs. Permit that implementation on desktop too,
  // retaining ANGLE's Vulkan depth/stencil resolve capability checks.
  // EGL_ANGLE_feature_control uses a null-terminated array of feature names.
  // Every Quest offers GLES 3.2. ANGLE caps a GPU missing any one of 3.2's
  // extensions at 3.1 and refuses 3.2 contexts outright; games then crash on
  // the null context (Simpsons Hit & Run, Pinball FX on AMD, issue 22). A 3.2
  // context instead lacks only that extension, which few games use.
  // Some Quest shaders rely on zeroed locals. The hyperspace effect in Tales
  // from the Galaxy's Edge increments three uninitialized signed counters up
  // to four. Starting far below zero can hang the GPU when the shutters open.
  // ANGLE disables framebuffer fetch on desktop Intel because Vulkan WSI
  // images may lack input-attachment usage. Venture uses pbuffers and
  // offscreen textures. Skybox requires fetch for its startup shader.
  static const char* feature_overrides[]{"supportsShaderFramebufferFetch",
                                         "allowMultisampledRenderToTextureEmulation",
                                         "exposeES32ForTesting", kInitShaderVariables, nullptr};
  // warmUpPipelineCacheAtLink builds placeholder pipelines after every link,
  // and saving a program binary waits for them. Engines that save each
  // program (UE4's binary cache) then serialize that work on their render
  // thread. Pipelines are created at first use instead; the driver keeps
  // its own pipeline cache on the desktop GPUs where ANGLE skips its own.
  static const char* disabled_features[]{"warmUpPipelineCacheAtLink", nullptr};
  if (feature_control) {
    attributes.push_back(0x3466 /* EGL_FEATURE_OVERRIDES_ENABLED_ANGLE */);
    attributes.push_back(reinterpret_cast<EGLAttrib>(feature_overrides));
    attributes.push_back(0x3467 /* EGL_FEATURE_OVERRIDES_DISABLED_ANGLE */);
    attributes.push_back(reinterpret_cast<EGLAttrib>(disabled_features));
  }
#if defined(__linux__)
  // Linux ANGLE's default headless display needs VK_EXT_headless_surface,
  // which some drivers (NVIDIA's) lack. Venture only creates pbuffers, so the
  // surfaceless display, which needs no WSI extension, works the same there.
  if (!host_vulkan_instance_extension("VK_EXT_headless_surface")) {
    constexpr EGLint native_platform_type = 0x348F, surfaceless = 0x31DD;
    log::info("gfx", "Host Vulkan lacks VK_EXT_headless_surface; using ANGLE's surfaceless display");
    attributes.push_back(native_platform_type);
    attributes.push_back(surfaceless);
  }
#endif
  attributes.push_back(EGL_NONE);
  auto candidate = get_display(platform_angle, EGL_DEFAULT_DISPLAY, attributes.data());
  EGLint major{}, minor{};
  if (!candidate || !init(candidate, &major, &minor)) {
    auto error = angle_function<PFNEGLGETERRORPROC>("eglGetError")();
    failure =
        std::format("ANGLE Vulkan initialization failed (EGL 0x{:x})", error);
    if (callbacks) discard_angle_device();
    log::error("gfx", "{}", failure);
    return;
  }
  display = candidate;
  queue_lock = angle_function<QueueLock>("eglLockVulkanQueueANGLE");
  queue_unlock = angle_function<QueueLock>("eglUnlockVulkanQueueANGLE");
  if (callbacks)
    shared = gpu_device_state().device && gpu_device_state().queue;
  else {
    auto query_display = angle_function<PFNEGLQUERYDISPLAYATTRIBEXTPROC>(
        "eglQueryDisplayAttribEXT");
    auto query_device = angle_function<PFNEGLQUERYDEVICEATTRIBEXTPROC>(
        "eglQueryDeviceAttribEXT");
    EGLAttrib device = 0;
    if (query_display && query_device &&
        query_display(display, EGL_DEVICE_EXT, &device)) {
      EGLAttrib values[9]{};
      // EGL_ANGLE_device_vulkan, including the original FAMILIY spelling.
      const EGLint keys[] = {0x34A9, 0x34AB, 0x34AC, 0x34AF, 0x34D0,
                             0x34D1, 0x34A8, 0x34AA, 0x34AD};
      bool valid = true;
      for (int n = 0; n < 9; ++n)
        valid &= query_device(reinterpret_cast<EGLDeviceEXT>(device), keys[n],
                              &values[n]) != EGL_FALSE;
      if (valid)
        shared = borrow_angle_device(
            reinterpret_cast<VkInstance>(values[0]),
            reinterpret_cast<VkPhysicalDevice>(values[1]),
            reinterpret_cast<VkDevice>(values[2]),
            reinterpret_cast<VkQueue>(values[3]),
            static_cast<std::uint32_t>(values[4]),
            reinterpret_cast<PFN_vkGetInstanceProcAddr>(values[5]),
            static_cast<std::uint32_t>(values[6]),
            reinterpret_cast<const char* const*>(values[7]),
            reinterpret_cast<const char* const*>(values[8]));
    }
  }
  if (!shared) {
    failure = "ANGLE did not provide a compatible shared device and queue";
    angle_function<PFNEGLTERMINATEPROC>("eglTerminate")(display);
    display = EGL_NO_DISPLAY;
    if (callbacks) discard_angle_device();
    log::error("gfx", "{}", failure);
    return;
  }
  auto query_display = angle_function<PFNEGLQUERYDISPLAYATTRIBEXTPROC>(
      "eglQueryDisplayAttribEXT");
  auto query_device =
      angle_function<PFNEGLQUERYDEVICEATTRIBEXTPROC>("eglQueryDeviceAttribEXT");
  EGLAttrib device{}, features{};
  if (callbacks) general_layout = gpu_unified_image_layouts_enabled();
  else if (query_display && query_device &&
      query_display(display, EGL_DEVICE_EXT, &device) &&
      query_device(reinterpret_cast<EGLDeviceEXT>(device),
                   0x34AE /* EGL_VULKAN_FEATURES_ANGLE */, &features)) {
    // The extension specifies VkPhysicalDeviceFeatures2 plus its enabled chain.
    for (auto* node = reinterpret_cast<const VkBaseInStructure*>(features);
         node; node = node->pNext)
      if (node->sType ==
          VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR)
        general_layout =
            reinterpret_cast<
                const VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR*>(node)
                ->unifiedImageLayouts;
  }
  log::info("gfx", "ANGLE Vulkan EGL {}.{}, shared device {}", major, minor,
            shared);
  if (feature_control) query_angle_features(display);
  install_blob_cache(display);
}
std::atomic<bool> context_lost{false};
std::atomic<unsigned> out_of_memory_reports{0};
}  // namespace
void note_angle_gl_failure(GLenum error, std::string_view where) {
  if (error == GL_OUT_OF_MEMORY) {
    // The game may keep retrying the allocation; the first reports identify it.
    if (out_of_memory_reports.fetch_add(1, std::memory_order_relaxed) < 8)
      log::error("gfx", "ANGLE: GL_OUT_OF_MEMORY ({})", where);
    return;
  }
  if (error != GL_CONTEXT_LOST || context_lost.exchange(true)) return;
  // As vulkan::end_app_after_device_loss for the guest's own Vulkan devices.
  // ANGLE loses every context with the Vulkan device and never recovers it:
  // Bait! with 8x MSAA at PCVR sizes submitted no frame after the loss and
  // then hung until OS quit failed (124). OS quit already accepts a loss.
  if (os_quit::requested() || !terminal_guest_process_exit()) {
    log::error("gfx", "ANGLE: GL_CONTEXT_LOST ({}); the GPU device was lost", where);
    return;
  }
  injected_modules::log_loaded(true);
  log::error("gfx", "ANGLE: GL_CONTEXT_LOST ({}); the GPU device was lost, ending the app as a fatal error", where);
  record_guest_process_failure(1);
  exit_guest_process(1);
}
bool configure_angle(const std::filesystem::path& directory) {
  std::lock_guard lock(config_lock);
  if (started) return false;
  angle_directory = std::filesystem::absolute(directory);
  return true;
}
std::atomic<bool> display_ready{false};
bool initialize_angle() {
  std::call_once(display_once, init_display);
  if (display == EGL_NO_DISPLAY) return false;
  display_ready.store(true, std::memory_order_release);
  return true;
}
bool angle_initialized() { return display_ready.load(std::memory_order_acquire); }
EGLDisplay angle_display() {
  return initialize_angle() ? display : EGL_NO_DISPLAY;
}
bool release_thread_for_os_quit() noexcept {
  if (display == EGL_NO_DISPLAY) return true;
  try {
    auto release = angle_function<PFNEGLRELEASETHREADPROC>("eglReleaseThread");
    return release && release() != EGL_FALSE;
  } catch (...) { return false; }
}
bool terminate_for_os_quit() {
  if (display == EGL_NO_DISPLAY) return true;
  auto terminate = angle_function<PFNEGLTERMINATEPROC>("eglTerminate");
  if (!terminate || terminate(display) == EGL_FALSE) return false;
  display = EGL_NO_DISPLAY;
  return true;
}
void* angle_proc(const char* name) {
  std::call_once(libraries_once, load_libraries);
  if (!name) return nullptr;
  // HLE handlers resolve their entry points on every call, and an export
  // lookup costs microseconds (more when it fails), so resolve each name once.
  // Results never change after the libraries load.
  struct Hash {
    using is_transparent = void;
    std::size_t operator()(std::string_view text) const { return std::hash<std::string_view>{}(text); }
  };
  static std::shared_mutex lock;
  static std::unordered_map<std::string, void*, Hash, std::equal_to<>> procs;
  {
    std::shared_lock read(lock);
    if (auto it = procs.find(std::string_view(name)); it != procs.end()) return it->second;
  }
  // EGL names are libEGL exports and GL names libGLESv2 exports; look there first.
  const bool egl = std::string_view(name).starts_with("egl");
  void* p = platform::graphics_symbol(egl ? egl_library : gles_library, name);
  if (!p) p = platform::graphics_symbol(egl ? gles_library : egl_library, name);
  if (!p && get_proc) p = reinterpret_cast<void*>(get_proc(name));
  std::unique_lock write(lock);
  procs.emplace(name, p);
  return p;
}
bool has_extension(std::string_view list, std::string_view name) {
  if (name.empty() || name.find(' ') != name.npos) return false;
  for (std::size_t at = list.find(name); at != list.npos;
       at = list.find(name, at + name.size()))
    if ((at == 0 || list[at - 1] == ' ') &&
        (at + name.size() == list.size() || list[at + name.size()] == ' '))
      return true;
  return false;
}
const std::string& angle_error() { return failure; }
bool angle_shared_device() { return initialize_angle() && shared; }
std::string_view angle_shader_options() {
  return initialize_angle() ? shader_options : std::string_view{};
}
bool angle_uses_general_layout() {
  return initialize_angle() && general_layout;
}
bool lock_angle_queue() {
  if (!queue_lock || !queue_unlock) return false;
  queue_lock(display);
  return true;
}
void unlock_angle_queue() {
  if (queue_unlock) queue_unlock(display);
}
}  // namespace venture::gfx
