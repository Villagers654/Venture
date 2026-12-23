#include "quest_layer/layer.h"

#include "quest_layer/anchors.h"
#include "quest_layer/frame_timing.h"
#include "quest_layer/haptics.h"
#include "quest_layer/stereo_images.h"
#include "quest_layer/records.h"
#ifdef __ANDROID__
#include "quest_layer/android_overlay.h"
#endif
#include "common/android/pico_scene.h"
#include "common/controls.h"
#include "runtime/core/device_identity.h"
#include "runtime/xr/display_size.h"
#include "runtime/xr/layer_resolution.h"
#include "runtime/xr/performance_metrics.h"
#if __has_include(<vulkan/vulkan.h>)
#include "runtime/xr/sampler_types.h"
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace venture::quest_layer {
namespace {
constexpr Extension kEmulated[] = {
#include "quest_layer/extensions.inc"
};

// XR_KHR_android_thread_settings is declared under XR_USE_PLATFORM_ANDROID;
// the layer answers it on every platform, so its one function is spelled out.
using PFN_setAndroidThread = XrResult(XRAPI_PTR*)(XrSession, std::int32_t, std::uint32_t);

struct Instance {
  XrInstance handle = XR_NULL_HANDLE;
  PFN_xrGetInstanceProcAddr next = nullptr;
  std::set<std::string, std::less<>> emulated;  // enabled by the game, answered here
  bool lowered = false;                          // runtime refused 1.1; created at 1.0
  std::atomic<bool> simple_bindings{false};
  std::mutex profile_mutex;
  std::unordered_map<XrPath, XrPath> translated_profiles;
  std::set<XrPath> native_profiles;
  controls::Config mappings;
  std::string preferred_profile;
  xr::DisplayOverride display;
  xr::LayerBudget budget;  // Fixed for the session's stereo system.
  std::atomic<XrTime> predicted_time{0};
#ifdef __ANDROID__
  bool show_stats = false;
  std::unique_ptr<AndroidOverlay> stats;
#endif
  std::vector<const controls::Profile*> host_profiles;
  const DeviceIdentity* device = &native_device_identity();
  bool runtime_local_floor = false;              // XR_EXT_local_floor enabled downstream
  bool runtime_refresh = false;                  // the runtime's XR_FB_display_refresh_rate is in use
  bool runtime_foveation = false;
  std::mutex metric_mutex;
  std::vector<XrPath> metric_paths;  // Interned by this instance's runtime.
  PFN_xrDestroySwapchain destroy_chain = nullptr;
  PFN_xrUpdateSwapchainFB update_chain = nullptr;
  PFN_xrGetSwapchainStateFB read_chain = nullptr;
  bool runtime_space_warp = false;
  std::atomic<bool> stereo_target_created{false};
  anchors::Runtime spatial{};
  PFN_xrPollEvent poll = nullptr;
  std::atomic<std::int64_t> display_period{0};   // from xrWaitFrame, for the emulated refresh rate
  std::atomic<std::uint32_t> refresh_fallbacks{0};
  PFN_xrDestroyInstance destroy_instance = nullptr;
  PFN_xrCreateSession create_session = nullptr;
  PFN_xrDestroySession destroy_session = nullptr;
  PFN_xrWaitFrame wait_frame = nullptr;
  PFN_xrEndFrame end_frame = nullptr;
  std::unique_ptr<FrameTiming> timing;  // the session's frame timing (frame_timing.h)
  XrSession timing_session = XR_NULL_HANDLE;
  PFN_xrLocateSpace locate_space = nullptr;
  PFN_xrLocateSpaces locate_many = nullptr;
  bool batch_core = false, batch_khr = false;
  PFN_xrCreateReferenceSpace create_reference_space = nullptr;
  PFN_xrDestroySpace destroy_space = nullptr;
  std::atomic<unsigned> retired_spaces{0};
  PFN_xrEnumerateReferenceSpaces enumerate_reference_spaces = nullptr;
  PFN_xrEnumerateDisplayRefreshRatesFB enumerate_refresh_rates = nullptr;
  PFN_xrRequestDisplayRefreshRateFB request_refresh_rate = nullptr;
  Haptics haptics;
  bool emulates(std::string_view name) const { return emulated.find(name) != emulated.end(); }
};

std::mutex mutex;
std::unordered_map<XrInstance, std::unique_ptr<Instance>> instances;
std::unordered_map<XrSession, Instance*> sessions;
std::set<XrSession> collecting_metrics;  // protected by mutex, cleared in forget_session
// Where the compositor lacks foveation, keep profile state for the game
// and render ordinary full-resolution images. A native sampler update
// extension on the same device can still process its own update types.
struct Profile {
  XrSession session;
};
struct Chain {
  Instance* instance;
  XrSession session;
  std::uint32_t width, height;
  XrFoveationProfileFB profile = XR_NULL_HANDLE;
#ifdef XR_USE_GRAPHICS_API_VULKAN
  xr::SamplerOpenGLES gles{};
  XrSwapchainStateSamplerVulkanFB vulkan = xr::default_sampler();
#endif
};
std::unordered_map<XrFoveationProfileFB, std::unique_ptr<Profile>> profiles;
std::unordered_map<XrSwapchain, Chain> chains;

// Unity's main thread can recenter while the render thread is finishing
// a frame on the old origin. As on the desktop path, retain that actual
// reference space until a submitted frame no longer uses it.
struct Reference {
  Instance* instance;
  XrSession session;
  bool retired = false;
};
std::unordered_map<XrSpace, Reference> references;

void forget_session(XrSession session) {
  anchors::finish(session);
  collecting_metrics.erase(session);
  std::erase_if(references, [&](const auto& entry) {
    if (entry.second.session != session) return false;
    if (entry.second.retired) --entry.second.instance->retired_spaces;
    return true;
  });
  std::erase_if(profiles, [&](const auto& entry) { return entry.second->session == session; });
  std::erase_if(chains, [&](const auto& entry) { return entry.second.session == session; });
}

Instance* newest = nullptr;
// Space-only calls have no session parameter. The loader has one active runtime.
std::atomic<PFN_xrLocateSpace> next_locate{nullptr};
// The next link of the latest xrCreateApiLayerInstance, for calls without an
// instance (global functions).
std::atomic<PFN_xrGetInstanceProcAddr> global_next{nullptr};
// The newest session and its instance, for the frame loop's calls without the
// lock (frame_instance).
std::atomic<XrSession> hot_session{XR_NULL_HANDLE};
std::atomic<Instance*> hot_instance{nullptr};
std::atomic<std::uint32_t> session_count{0};

Instance* find_instance(XrInstance handle) {
  std::lock_guard lock(mutex);
  const auto found = instances.find(handle);
  return found == instances.end() ? nullptr : found->second.get();
}
Instance* find_session(XrSession handle) {
  std::lock_guard lock(mutex);
  const auto found = sessions.find(handle);
  return found == sessions.end() ? nullptr : found->second;
}

template <typename T>
XrResult enumerate(std::uint32_t capacity, std::uint32_t* count, T* out, const std::vector<T>& values) {
  if (!count) return XR_ERROR_VALIDATION_FAILURE;
  *count = static_cast<std::uint32_t>(values.size());
  if (!capacity) return XR_SUCCESS;
  if (capacity < values.size()) return XR_ERROR_SIZE_INSUFFICIENT;
  if (!out) return XR_ERROR_VALIDATION_FAILURE;
  std::copy(values.begin(), values.end(), out);
  return XR_SUCCESS;
}

template <typename F>
F resolve(PFN_xrGetInstanceProcAddr next, XrInstance instance, const char* name) {
  PFN_xrVoidFunction function = nullptr;
  if (XR_FAILED(next(instance, name, &function))) return nullptr;
  return reinterpret_cast<F>(function);
}

std::set<std::string, std::less<>> runtime_extensions(PFN_xrGetInstanceProcAddr next) {
  std::set<std::string, std::less<>> names;
  const auto list = resolve<PFN_xrEnumerateInstanceExtensionProperties>(
      next, XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties");
  std::uint32_t count = 0;
  if (!list || XR_FAILED(list(nullptr, 0, &count, nullptr))) return names;
  std::vector<XrExtensionProperties> properties(count, {XR_TYPE_EXTENSION_PROPERTIES});
  if (XR_FAILED(list(nullptr, count, &count, properties.data()))) return names;
  for (std::uint32_t i = 0; i < count; ++i) names.emplace(properties[i].extensionName);
  return names;
}

const Extension* emulated_extension(std::string_view name) {
  for (const auto& extension : kEmulated)
    if (name == extension.name) return &extension;
  return nullptr;
}

// The rate a Quest game sees on a runtime without XR_FB_display_refresh_rate:
// use the period reported in xrWaitFrame. Before that, use the display
// hosting the Android activity if available, with 90 Hz as a fallback.
float display_rate(const Instance& instance) {
  const auto period = instance.display_period.load(std::memory_order_relaxed);
  if (period <= 0) return 90.0f;
  return std::round(1e11f / static_cast<float>(period)) / 100.0f;
}

std::string version_text(XrVersion version) {
  return std::to_string(XR_VERSION_MAJOR(version)) + "." + std::to_string(XR_VERSION_MINOR(version)) + "." +
         std::to_string(XR_VERSION_PATCH(version));
}

std::string joined(const auto& names) {
  std::string out;
  for (const auto& name : names) {
    if (!out.empty()) out += ", ";
    out += name;
  }
  return out.empty() ? "none" : out;
}

std::string rate_text(float rate) {
  char text[32];
  std::snprintf(text, sizeof text, "%.2f Hz", rate);
  return text;
}

// --- Functions answered here ----------------------------------------------

XRAPI_ATTR XrResult XRAPI_CALL destroy_instance(XrInstance handle) {
  std::unique_ptr<Instance> owned;
  bool last = false;
  {
    std::lock_guard lock(mutex);
    const auto found = instances.find(handle);
    if (found == instances.end()) return XR_ERROR_HANDLE_INVALID;
    owned = std::move(found->second);
    instances.erase(found);
    std::erase_if(sessions, [&](const auto& entry) {
      if (entry.second != owned.get()) return false;
      anchors::stop(entry.first);
      forget_session(entry.first);
      return true;
    });
    if (newest == owned.get()) {
      newest = instances.empty() ? nullptr : instances.begin()->second.get();
      next_locate.store(newest ? newest->locate_space : nullptr, std::memory_order_release);
    }
    if (hot_instance.load(std::memory_order_relaxed) == owned.get()) hot_session.store(XR_NULL_HANDLE);
    last = instances.empty();
  }
#ifdef __ANDROID__
  owned->stats.reset();
#endif
  const auto result = owned->destroy_instance(handle);
  owned->timing.reset();  // its final summary
  records::summary(last);
  records::write("instance destroyed");
  return result;
}

// Use the host's recommended eye size and Venture's display settings,
// never the largest image the GPU could allocate. Query once per session.
xr::LayerBudget layer_budget(const Instance& instance, XrSystemId system) {
  const auto views = resolve<PFN_xrEnumerateViewConfigurationViews>(
      instance.next, instance.handle, "xrEnumerateViewConfigurationViews");
  const auto properties = resolve<PFN_xrGetSystemProperties>(instance.next, instance.handle, "xrGetSystemProperties");
  XrViewConfigurationView stereo[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
  XrSystemProperties props{XR_TYPE_SYSTEM_PROPERTIES};
  std::uint32_t count{};
  if (!views || !properties ||
      XR_FAILED(views(instance.handle, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &count, stereo)) ||
      count != 2 || XR_FAILED(properties(instance.handle, system, &props))) return {};
  xr::LayerBudget budget{};
  for (const auto& view : stereo) {
    const auto size = xr::override_view_size(instance.display, view);
    if (size.width <= 0 || size.height <= 0) return {};
    budget.width = std::max(budget.width, std::uint32_t(size.width));
    budget.height = std::max(budget.height, std::uint32_t(size.height));
  }
  budget.max_width = props.graphicsProperties.maxSwapchainImageWidth;
  budget.max_height = props.graphicsProperties.maxSwapchainImageHeight;
  return budget;
}

XRAPI_ATTR XrResult XRAPI_CALL create_session(XrInstance handle, const XrSessionCreateInfo* info, XrSession* session) {
  auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto result = instance->create_session(handle, info, session);
#ifdef VENTURE_TEST_XR_FALLBACKS
  records::write("Test xrCreateSession result=" + std::to_string(result));
#endif
  if (XR_SUCCEEDED(result)) {
    // An instance has one session at a time; its frame timing starts here.
    if (instance->spatial.active()) anchors::start(*session, instance->spatial);
    instance->stereo_target_created.store(false, std::memory_order_relaxed);
    if (info && instance->emulates("XR_META_recommended_layer_resolution")) {
      instance->budget = layer_budget(*instance, info->systemId);
      instance->predicted_time.store(0, std::memory_order_relaxed);
    }
    auto timing = std::make_unique<FrameTiming>(session_count.fetch_add(1, std::memory_order_relaxed) + 1);
    std::unique_ptr<FrameTiming> previous;
    {
      std::lock_guard lock(mutex);
      sessions[*session] = instance;
      previous = std::move(instance->timing);
      instance->timing = std::move(timing);
      instance->timing_session = *session;
      hot_instance.store(instance, std::memory_order_release);
      hot_session.store(*session, std::memory_order_release);
    }
#ifdef __ANDROID__
    if (instance->show_stats && info)
      instance->stats.reset(new (std::nothrow) AndroidOverlay(handle, instance->next, *session, *info));
#endif
    if (instance->runtime_refresh && instance->display.rate > 0 &&
        XR_FAILED(instance->request_refresh_rate(*session, instance->display.rate)))
      records::write("Requested refresh rate unavailable, keeping the runtime rate");
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_session(XrSession session) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
#ifdef __ANDROID__
  if (session == instance->timing_session) instance->stats.reset();
#endif
  anchors::stop(session);
  const auto result = instance->destroy_session(session);
  if (XR_SUCCEEDED(result)) {
    instance->haptics.forget(session);
    std::unique_ptr<FrameTiming> timing;  // its final summary, outside the lock
    std::lock_guard lock(mutex);
    forget_session(session);
    sessions.erase(session);
    if (hot_session.load(std::memory_order_relaxed) == session) hot_session.store(XR_NULL_HANDLE);
    if (instance->timing_session == session) {
      timing = std::move(instance->timing);
      instance->timing_session = XR_NULL_HANDLE;
    }
  }
  return result;
}

// The instance of a session in the frame loop: the newest session's without a
// lock, the others' through the map.
Instance* frame_instance(XrSession session) {
  if (session != XR_NULL_HANDLE && session == hot_session.load(std::memory_order_acquire))
    return hot_instance.load(std::memory_order_acquire);
  return find_session(session);
}

XRAPI_ATTR XrResult XRAPI_CALL wait_frame(XrSession session, const XrFrameWaitInfo* info, XrFrameState* state) {
  auto* instance = frame_instance(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto result = instance->wait_frame(session, info, state);
#ifdef VENTURE_TEST_XR_FALLBACKS
  VENTURE_QUEST_RECORD_ONCE("Test xrWaitFrame result=" + std::to_string(result));
#endif
  if (XR_SUCCEEDED(result) && state && state->predictedDisplayPeriod > 0) {
    instance->display_period.store(state->predictedDisplayPeriod, std::memory_order_relaxed);
    instance->predicted_time.store(state->predictedDisplayTime, std::memory_order_relaxed);
    if (auto* timing = instance->timing.get()) timing->waited(state->predictedDisplayPeriod);
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_space(XrSpace space) {
  std::unique_lock lock(mutex);
  if (auto found = references.find(space); found != references.end()) {
    auto& ref = found->second;
    if (ref.retired) return XR_ERROR_HANDLE_INVALID;
    ref.retired = true;
    ++ref.instance->retired_spaces;
    return XR_SUCCESS;
  }
  // Action and extension spaces go straight to the runtime. The Android
  // loader has one active runtime for the process.
  const auto destroy = newest ? newest->destroy_space : nullptr;
  lock.unlock();
  if (!destroy) return XR_ERROR_HANDLE_INVALID;
  const auto result = destroy(space);
  if (XR_SUCCEEDED(result)) anchors::destroyed(space);
  return result;
}

void collect_spaces(Instance& instance, XrSession session, const XrFrameEndInfo& info) {
  std::vector<XrSpace> finished;
  {
    std::lock_guard lock(mutex);
    std::erase_if(references, [&](const auto& entry) {
      const auto& [space, ref] = entry;
      if (!ref.retired || ref.session != session) return false;
      for (std::uint32_t i = 0; i < info.layerCount; ++i) {
        if (info.layers[i] && info.layers[i]->space == space) {
          VENTURE_QUEST_RECORD_ONCE(std::string("shim: retained the previous tracking origin for a pending frame"));
          return false;
        }
      }
      finished.push_back(space);
      --instance.retired_spaces;
      return true;
    });
  }
  for (auto space : finished) instance.destroy_space(space);
}

XRAPI_ATTR XrResult XRAPI_CALL end_frame(XrSession session, const XrFrameEndInfo* info) {
  auto* instance = frame_instance(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (instance->retired_spaces.load(std::memory_order_relaxed) && info && (!info->layerCount || info->layers))
    collect_spaces(*instance, session, *info);
#ifdef __ANDROID__
  if (instance->stats && session == instance->timing_session)
    info = instance->stats->append(info, display_rate(*instance));
#endif
  const auto result = instance->end_frame(session, info);
#ifdef VENTURE_TEST_XR_FALLBACKS
  VENTURE_QUEST_RECORD_ONCE("Test xrEndFrame result=" + std::to_string(result));
  if (XR_FAILED(result)) {
    VENTURE_QUEST_RECORD_ONCE("Test xrEndFrame failure=" + std::to_string(result));
  }
#endif
  if (XR_SUCCEEDED(result))
    if (auto* timing = instance->timing.get()) timing->ended();
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL locate_space(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* out) {
  const auto locate = next_locate.load(std::memory_order_acquire);
  if (!locate) return XR_ERROR_HANDLE_INVALID;
  const auto result = locate(space, base, time, out);
  if (XR_SUCCEEDED(result) && out && (!anchors::locatable(space) || !anchors::locatable(base))) {
    out->locationFlags = 0;
    for (auto* item = static_cast<XrBaseOutStructure*>(out->next); item; item = item->next)
      if (item->type == XR_TYPE_SPACE_VELOCITY) reinterpret_cast<XrSpaceVelocity*>(item)->velocityFlags = 0;
  }
  return result;
}

// xrLocateSpaces (1.1 core) and xrLocateSpacesKHR. Use the native batch
// when available and honor the LOCATABLE component for local anchors.
XRAPI_ATTR XrResult XRAPI_CALL locate_spaces(XrSession session, const XrSpacesLocateInfo* info,
                                             XrSpaceLocations* locations) {
  auto* instance = frame_instance(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!info || !locations || info->type != XR_TYPE_SPACES_LOCATE_INFO || locations->type != XR_TYPE_SPACE_LOCATIONS ||
      info->spaceCount != locations->locationCount || (info->spaceCount && (!info->spaces || !locations->locations)))
    return XR_ERROR_VALIDATION_FAILURE;
  XrSpaceVelocities* velocities = nullptr;
  for (auto* next = static_cast<XrBaseOutStructure*>(locations->next); next; next = next->next)
    if (next->type == XR_TYPE_SPACE_VELOCITIES) velocities = reinterpret_cast<XrSpaceVelocities*>(next);
  if (velocities && (velocities->velocityCount != info->spaceCount || (info->spaceCount && !velocities->velocities)))
    return XR_ERROR_VALIDATION_FAILURE;
  if (instance->locate_many) {
    const auto result = instance->locate_many(session, info, locations);
    // A runtime can expose a dispatch stub for a missing batch operation.
    if (result != XR_ERROR_FUNCTION_UNSUPPORTED) {
      if (XR_SUCCEEDED(result))
        for (std::uint32_t i = 0; i < info->spaceCount; ++i)
          if (!anchors::locatable(info->spaces[i]) || !anchors::locatable(info->baseSpace)) {
            locations->locations[i].locationFlags = 0;
            if (velocities) velocities->velocities[i].velocityFlags = 0;
          }
      return result;
    }
  }
  VENTURE_QUEST_RECORD_ONCE(std::string("shim: xrLocateSpaces answered with one xrLocateSpace per space"));
  for (std::uint32_t i = 0; i < info->spaceCount; ++i) {
    XrSpaceVelocity velocity{XR_TYPE_SPACE_VELOCITY};
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION, velocities ? &velocity : nullptr};
    const auto result = locate_space(info->spaces[i], info->baseSpace, info->time, &location);
    if (XR_FAILED(result)) return result;
    locations->locations[i] = {location.locationFlags, location.pose};
    if (velocities)
      velocities->velocities[i] = {velocity.velocityFlags, velocity.linearVelocity, velocity.angularVelocity};
  }
  return XR_SUCCESS;
}

// LOCAL_FLOOR (1.1 core) on a 1.0 runtime: the runtime's XR_EXT_local_floor
// space where it has one (the same enum value), otherwise its STAGE space,
// which is also floor-level.
XRAPI_ATTR XrResult XRAPI_CALL create_reference_space(XrSession session, const XrReferenceSpaceCreateInfo* info,
                                                      XrSpace* space) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  auto make = [&](const XrReferenceSpaceCreateInfo* adjusted) {
    const auto result = instance->create_reference_space(session, adjusted, space);
    if (XR_SUCCEEDED(result) && space && instance->destroy_space) {
      std::lock_guard lock(mutex);
      references[*space] = {instance, session};
    }
    return result;
  };
  // Legacy OVRPlugin creates private raw and floor spaces even without
  // enabling the extension. Match the guest types used by the OpenXR HLE.
  if (info && (int(info->referenceSpaceType) == 1000043000 || int(info->referenceSpaceType) == 1000043001)) {
    auto host = *info;
    host.referenceSpaceType = int(info->referenceSpaceType) == 1000043001 && instance->runtime_local_floor
                                  ? XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR : XR_REFERENCE_SPACE_TYPE_STAGE;
    VENTURE_QUEST_RECORD_ONCE(std::string("shim: mapped legacy raw and floor reference spaces"));
    return make(&host);
  }
  if (instance->lowered && info && info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR && !instance->runtime_local_floor) {
    VENTURE_QUEST_RECORD_ONCE(std::string("shim: the LOCAL_FLOOR space is the runtime's STAGE space"));
    auto stage = *info;
    stage.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    return make(&stage);
  }
  return make(info);
}

XRAPI_ATTR XrResult XRAPI_CALL enumerate_reference_spaces(XrSession session, std::uint32_t capacity,
                                                          std::uint32_t* count, XrReferenceSpaceType* spaces) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  std::uint32_t available = 0;
  auto result = instance->enumerate_reference_spaces(session, 0, &available, nullptr);
  if (XR_FAILED(result)) return result;
  std::vector<XrReferenceSpaceType> values(available);
  result = instance->enumerate_reference_spaces(session, available, &available, values.data());
  if (XR_FAILED(result)) return result;
  values.resize(available);
  const bool floor = std::ranges::find(values, XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR) != values.end();
  const bool stage = std::ranges::find(values, XR_REFERENCE_SPACE_TYPE_STAGE) != values.end();
  if (!floor && stage) {
    VENTURE_QUEST_RECORD_ONCE(std::string("shim: LOCAL_FLOOR added to the runtime's reference spaces"));
    values.push_back(XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR);
  }
  return enumerate(capacity, count, spaces, values);
}

XRAPI_ATTR XrResult XRAPI_CALL enumerate_refresh_rates(XrSession session, std::uint32_t capacity,
                                                       std::uint32_t* count, float* rates) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const float rate = display_rate(*instance);
  VENTURE_QUEST_RECORD_ONCE("shim: refresh rates emulated; the game sees the display rate, " + rate_text(rate));
  return enumerate(capacity, count, rates, std::vector<float>{rate});
}

XRAPI_ATTR XrResult XRAPI_CALL get_refresh_rate(XrSession session, float* rate) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!rate) return XR_ERROR_VALIDATION_FAILURE;
  *rate = display_rate(*instance);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL request_refresh_rate(XrSession session, float rate) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
#ifdef VENTURE_TEST_XR_FALLBACKS
  records::write("Test xrRequestDisplayRefreshRateFB rate=" + std::to_string(rate));
#endif
  if (!instance->runtime_refresh) {
    // Emulated: the one listed rate, or 0 (the runtime's choice).
    if (rate == 0.0f || std::fabs(rate - display_rate(*instance)) < 0.5f) return XR_SUCCESS;
    return XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB;
  }
  if (instance->display.rate > 0 && XR_SUCCEEDED(instance->request_refresh_rate(session, instance->display.rate)))
    return XR_SUCCESS;
  const auto result = instance->request_refresh_rate(session, rate);
  if (result != XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB && result != XR_ERROR_FEATURE_UNSUPPORTED) return result;
  // The runtime lists the rate but will not switch to it: a Quest game treats
  // a listed rate as granted, so the request succeeds at the runtime's rate.
  std::uint32_t count = 0;
  if (XR_FAILED(instance->enumerate_refresh_rates(session, 0, &count, nullptr))) return result;
  std::vector<float> listed(count);
  if (XR_FAILED(instance->enumerate_refresh_rates(session, count, &count, listed.data()))) return result;
  if (std::ranges::none_of(listed, [&](float value) { return std::fabs(value - rate) < 0.5f; })) return result;
  instance->refresh_fallbacks.fetch_add(1, std::memory_order_relaxed);
  records::write("shim: xrRequestDisplayRefreshRateFB(" + rate_text(rate) + "): the runtime lists the rate but returned " +
                 records::result_name(result) + "; the request succeeds at the runtime's rate");
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL enumerate_color_spaces(XrSession session, std::uint32_t capacity, std::uint32_t* count,
                                                      XrColorSpaceFB* spaces) {
  if (!find_session(session)) return XR_ERROR_HANDLE_INVALID;
  // The runtime presents in the display's own color space.
  return enumerate(capacity, count, spaces, std::vector<XrColorSpaceFB>{XR_COLOR_SPACE_UNMANAGED_FB});
}

XRAPI_ATTR XrResult XRAPI_CALL set_color_space(XrSession session, XrColorSpaceFB space) {
  if (!find_session(session)) return XR_ERROR_HANDLE_INVALID;
  // Quest games set the space they were mastered for and treat a refusal as
  // fatal; the display keeps its own space either way.
  if (space < XR_COLOR_SPACE_UNMANAGED_FB || space > XR_COLOR_SPACE_ADOBE_RGB_FB) return XR_ERROR_VALIDATION_FAILURE;
  VENTURE_QUEST_RECORD_ONCE("shim: xrSetColorSpaceFB(" + std::to_string(space) +
                            ") accepted; the display keeps its own color space");
  return XR_SUCCESS;
}

// These fallbacks are only installed when the host lacks the respective
// extension. Leave native performance policy and telemetry with the runtime.
XRAPI_ATTR XrResult XRAPI_CALL set_performance_level(XrSession session, XrPerfSettingsDomainEXT domain,
                                                     XrPerfSettingsLevelEXT level) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_EXT_performance_settings")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!xr::valid_performance_hint(domain, level)) return XR_ERROR_VALIDATION_FAILURE;
  VENTURE_QUEST_RECORD_ONCE(std::string("shim: performance hint accepted, runtime controls CPU and GPU levels"));
  return XR_SUCCESS;
}

XrResult metric_paths(Instance& instance) {
  std::lock_guard lock(instance.metric_mutex);
  if (!instance.metric_paths.empty()) return XR_SUCCESS;
  const auto path = resolve<PFN_xrStringToPath>(instance.next, instance.handle, "xrStringToPath");
  if (!path) return XR_ERROR_FUNCTION_UNSUPPORTED;
  std::vector<XrPath> values;
  values.reserve(std::size(xr::kPerformanceCounters));
  for (const auto* name : xr::kPerformanceCounters) {
    XrPath value{};
    const auto result = path(instance.handle, name, &value);
    if (XR_FAILED(result)) return result;
    values.push_back(value);
  }
  instance.metric_paths = std::move(values);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL list_metric_paths(XrInstance handle, std::uint32_t capacity,
                                                std::uint32_t* count, XrPath* paths) {
  auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_META_performance_metrics")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!count || (capacity && !paths)) return XR_ERROR_VALIDATION_FAILURE;
  if (const auto result = metric_paths(*instance); XR_FAILED(result)) return result;
  return enumerate(capacity, count, paths, instance->metric_paths);
}

XRAPI_ATTR XrResult XRAPI_CALL set_metrics(XrSession session, const XrPerformanceMetricsStateMETA* state) {
  std::lock_guard lock(mutex);
  const auto it = sessions.find(session);
  if (it == sessions.end()) return XR_ERROR_HANDLE_INVALID;
  if (!it->second->emulates("XR_META_performance_metrics")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!state || state->type != XR_TYPE_PERFORMANCE_METRICS_STATE_META ||
      (state->enabled != XR_FALSE && state->enabled != XR_TRUE)) return XR_ERROR_VALIDATION_FAILURE;
  if (state->enabled) collecting_metrics.insert(session);
  else collecting_metrics.erase(session);
  VENTURE_QUEST_RECORD_ONCE(std::string("shim: using performance metrics fallback, no host samples"));
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL get_metrics(XrSession session, XrPerformanceMetricsStateMETA* state) {
  std::lock_guard lock(mutex);
  const auto it = sessions.find(session);
  if (it == sessions.end()) return XR_ERROR_HANDLE_INVALID;
  if (!it->second->emulates("XR_META_performance_metrics")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!state || state->type != XR_TYPE_PERFORMANCE_METRICS_STATE_META) return XR_ERROR_VALIDATION_FAILURE;
  state->enabled = collecting_metrics.contains(session) ? XR_TRUE : XR_FALSE;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL query_metric(XrSession session, XrPath path, XrPerformanceMetricsCounterMETA* out) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_META_performance_metrics")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!out || out->type != XR_TYPE_PERFORMANCE_METRICS_COUNTER_META) return XR_ERROR_VALIDATION_FAILURE;
  {
    std::lock_guard lock(mutex);
    if (!collecting_metrics.contains(session)) return XR_ERROR_VALIDATION_FAILURE;
  }
  if (const auto result = metric_paths(*instance); XR_FAILED(result)) return result;
  if (std::ranges::find(instance->metric_paths, path) == instance->metric_paths.end())
    return XR_ERROR_PATH_UNSUPPORTED;
  xr::unavailable_counter(*out);
  return XR_SUCCESS;
}

// A host without the visibility extension keeps sole control of its
// boundary. Match the desktop runtime and decline every suppression request.
XRAPI_ATTR XrResult XRAPI_CALL request_boundary_visibility(XrSession session, XrBoundaryVisibilityMETA visibility) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_META_boundary_visibility")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (visibility == XR_BOUNDARY_VISIBILITY_NOT_SUPPRESSED_META) return XR_SUCCESS;
  if (visibility == XR_BOUNDARY_VISIBILITY_SUPPRESSED_META)
    return XR_BOUNDARY_VISIBILITY_SUPPRESSION_NOT_ALLOWED_META;
  return XR_ERROR_VALIDATION_FAILURE;
}

XRAPI_ATTR XrResult XRAPI_CALL set_android_thread(XrSession session, std::int32_t, std::uint32_t) {
  // Thread hints for the runtime's scheduler; without the extension there is
  // nothing to tell it.
  if (!find_session(session)) return XR_ERROR_HANDLE_INVALID;
  VENTURE_QUEST_RECORD_ONCE(std::string("shim: xrSetAndroidApplicationThreadKHR accepted; the runtime takes no thread hints"));
  return XR_SUCCESS;
}

// Unity's Oculus XR Plugin can reject a runtime by name after successful
// instance creation. Give the guest the same compatibility identity as
// Venture's OpenXR HLE. Diagnostics below still query the host directly.
XRAPI_ATTR XrResult XRAPI_CALL instance_properties(XrInstance handle, XrInstanceProperties* properties) {
  auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto get = resolve<PFN_xrGetInstanceProperties>(instance->next, handle, "xrGetInstanceProperties");
  if (!get) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = get(handle, properties);
  if (XR_SUCCEEDED(result) && properties) std::strcpy(properties->runtimeName, "Oculus");
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL create_profile(XrSession session, const XrFoveationProfileCreateInfoFB* info,
                                               XrFoveationProfileFB* out) {
  std::lock_guard lock(mutex);
  auto found = sessions.find(session);
  if (found == sessions.end()) return XR_ERROR_HANDLE_INVALID;
  auto& instance = *found->second;
  if (!instance.emulates("XR_FB_foveation")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info || !out || info->type != XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB) return XR_ERROR_VALIDATION_FAILURE;
  *out = XR_NULL_HANDLE;
  if (instance.emulates("XR_FB_foveation_configuration")) {
    unsigned count = 0;
    for (auto* p = static_cast<const XrBaseInStructure*>(info->next); p; p = p->next) {
      if (++count > 64) return XR_ERROR_VALIDATION_FAILURE;
      if (p->type != XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB) continue;
      const auto& level = *reinterpret_cast<const XrFoveationLevelProfileCreateInfoFB*>(p);
      if (level.level < XR_FOVEATION_LEVEL_NONE_FB || level.level > XR_FOVEATION_LEVEL_HIGH_FB ||
          !std::isfinite(level.verticalOffset) || level.dynamic < XR_FOVEATION_DYNAMIC_DISABLED_FB ||
          level.dynamic > XR_FOVEATION_DYNAMIC_LEVEL_ENABLED_FB) return XR_ERROR_VALIDATION_FAILURE;
      break;
    }
  }
  auto profile = std::make_unique<Profile>(session);
  *out = reinterpret_cast<XrFoveationProfileFB>(profile.get());
  profiles.emplace(*out, std::move(profile));
  VENTURE_QUEST_RECORD_ONCE(std::string("shim: using full-resolution images for foveation profiles"));
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_profile(XrFoveationProfileFB profile) {
  std::lock_guard lock(mutex);
  if (!profiles.erase(profile)) return XR_ERROR_HANDLE_INVALID;
  for (auto& [_, chain] : chains)
    if (chain.profile == profile) chain.profile = XR_NULL_HANDLE;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_swapchain(XrSwapchain swapchain) {
  std::unique_lock lock(mutex);
  auto found = chains.find(swapchain);
  if (found == chains.end()) return XR_ERROR_HANDLE_INVALID;
  auto destroy = found->second.instance->destroy_chain;
  auto chain = chains.extract(found);
  lock.unlock();
  const auto result = destroy(swapchain);
  if (XR_FAILED(result)) {
    lock.lock();
    chains.insert(std::move(chain));
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL update_swapchain(XrSwapchain swapchain, const XrSwapchainStateBaseHeaderFB* state) {
  std::unique_lock lock(mutex);
  auto found = chains.find(swapchain);
  if (found == chains.end()) return XR_ERROR_HANDLE_INVALID;
  auto& chain = found->second;
  if (!state) return XR_ERROR_VALIDATION_FAILURE;
  if (state->type != XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB ||
      !chain.instance->emulates("XR_FB_foveation")) {
    // OVRPlugin updates its sampler even with only the base extension
    // enabled. Retain the requested settings on a compositor that chooses
    // its own filtering. Forward native sampler updates unmodified.
#ifdef XR_USE_GRAPHICS_API_VULKAN
    if (!chain.instance->update_chain && !state->next) {
      if (state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_OPENGL_ES_FB) {
        const auto& sampler = *reinterpret_cast<const xr::SamplerOpenGLES*>(state);
        XrSwapchainStateSamplerVulkanFB checked{};
        if (!xr::gles_sampler(sampler, checked)) return XR_ERROR_VALIDATION_FAILURE;
        chain.gles = sampler;
        return XR_SUCCESS;
      }
      if (state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB) {
        const auto& sampler = *reinterpret_cast<const XrSwapchainStateSamplerVulkanFB*>(state);
        if (!xr::valid_sampler(sampler)) return XR_ERROR_VALIDATION_FAILURE;
        chain.vulkan = sampler;
        return XR_SUCCESS;
      }
    }
#endif
    auto update = chain.instance->update_chain;
    lock.unlock();
    return update ? update(swapchain, state) : XR_ERROR_VALIDATION_FAILURE;
  }
  auto& request = *reinterpret_cast<const XrSwapchainStateFoveationFB*>(state);
  if (request.flags) return XR_ERROR_VALIDATION_FAILURE;
  if (request.profile) {
    auto it = profiles.find(request.profile);
    if (it == profiles.end() || it->second->session != chain.session) return XR_ERROR_HANDLE_INVALID;
  }
  chain.profile = request.profile;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL read_swapchain(XrSwapchain swapchain, XrSwapchainStateBaseHeaderFB* state) {
  std::unique_lock lock(mutex);
  auto found = chains.find(swapchain);
  if (found == chains.end()) return XR_ERROR_HANDLE_INVALID;
  auto& chain = found->second;
  if (!state) return XR_ERROR_VALIDATION_FAILURE;
  if (state->type != XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB ||
      !chain.instance->emulates("XR_FB_foveation")) {
#ifdef XR_USE_GRAPHICS_API_VULKAN
    if (!chain.instance->read_chain && !state->next) {
      if (state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_OPENGL_ES_FB) {
        *reinterpret_cast<xr::SamplerOpenGLES*>(state) = chain.gles;
        return XR_SUCCESS;
      }
      if (state->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB) {
        *reinterpret_cast<XrSwapchainStateSamplerVulkanFB*>(state) = chain.vulkan;
        return XR_SUCCESS;
      }
    }
#endif
    auto read = chain.instance->read_chain;
    lock.unlock();
    return read ? read(swapchain, state) : XR_ERROR_VALIDATION_FAILURE;
  }
  auto& output = *reinterpret_cast<XrSwapchainStateFoveationFB*>(state);
  output.flags = 0;
  output.profile = chain.profile;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL create_swapchain(XrSession session, const XrSwapchainCreateInfo* info, XrSwapchain* out) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto create = resolve<PFN_xrCreateSwapchain>(instance->next, instance->handle, "xrCreateSwapchain");
  if (!create) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info) return XR_ERROR_VALIDATION_FAILURE;
  auto plain = *info;
  // OVRPlugin can prepend this hint even when XR_FB_foveation was never
  // enabled. Preserve the remaining chain and request normal eye images.
  if (!instance->runtime_foveation && info->next) {
    const auto* first = static_cast<const XrBaseInStructure*>(info->next);
    if (first->type == XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB) {
      plain.next = first->next;
      VENTURE_QUEST_RECORD_ONCE(std::string("shim: ignoring disabled foveation hint on swapchain"));
    }
  }
  if (supply_auxiliary_extent(plain, instance->runtime_space_warp,
                              instance->stereo_target_created.load(std::memory_order_relaxed)))
    VENTURE_QUEST_RECORD_ONCE(std::string("shim: supplied storage for an unused stereo attachment"));
  const auto result = create(session, &plain, out);
  if (XR_SUCCEEDED(result) && info->width && info->height && info->arraySize == 2 && info->faceCount == 1 &&
      (info->usageFlags & XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT))
    instance->stereo_target_created.store(true, std::memory_order_relaxed);
  if (XR_SUCCEEDED(result) && instance->destroy_chain && out) {
    std::lock_guard lock(mutex);
    chains[*out] = {instance, session, plain.width, plain.height};
  }
#ifdef VENTURE_TEST_XR_FALLBACKS
  records::write("Test xrCreateSwapchain size=" + std::to_string(plain.width) + "x" + std::to_string(plain.height) +
                 " layers=" + std::to_string(plain.arraySize) + " format=" + std::to_string(plain.format) +
                 " result=" + std::to_string(result));
#endif
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL get_instance_proc_addr(XrInstance handle, const char* name, PFN_xrVoidFunction* function);

XRAPI_ATTR XrResult XRAPI_CALL enumerate_views(XrInstance handle, XrSystemId system, XrViewConfigurationType type,
                                              uint32_t capacity, uint32_t* count, XrViewConfigurationView* views) {
  auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  auto next = resolve<PFN_xrEnumerateViewConfigurationViews>(instance->next, handle, "xrEnumerateViewConfigurationViews");
  if (!next) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = next(handle, system, type, capacity, count, views);
  if (XR_SUCCEEDED(result) && views && count && capacity >= *count &&
      (type == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO || type == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_MONO)) {
    for (uint32_t i = 0; i < *count; ++i) {
      const auto size = xr::override_view_size(instance->display, views[i]);
      views[i].recommendedImageRectWidth = size.width;
      views[i].recommendedImageRectHeight = size.height;
    }
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL recommended_resolution(XrSession session,
    const XrRecommendedLayerResolutionGetInfoMETA* info, XrRecommendedLayerResolutionMETA* out) {
  std::lock_guard lock(mutex);
  const auto it = sessions.find(session);
  if (it == sessions.end()) return XR_ERROR_HANDLE_INVALID;
  const auto& instance = *it->second;
  if (!instance.emulates("XR_META_recommended_layer_resolution")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info || info->type != XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_GET_INFO_META ||
      !out || out->type != XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META || !info->layer)
    return XR_ERROR_VALIDATION_FAILURE;
  if (info->predictedDisplayTime <= 0 ||
      info->predictedDisplayTime < instance.predicted_time.load(std::memory_order_relaxed))
    return XR_ERROR_TIME_INVALID;
  const auto* layer = info->layer;
  xr::LayerResolution query;
  const auto result = query.inspect(layer);
  if (XR_FAILED(result)) return result;
  if (query.count) {
    if (!layer->space) return XR_ERROR_HANDLE_INVALID;
    if (auto ref = references.find(layer->space); ref != references.end() &&
        (ref->second.session != session || ref->second.retired)) return XR_ERROR_HANDLE_INVALID;
  }
  for (auto image : query.swapchains()) {
    if (!image) { query.unbounded = true; continue; }
    const auto chain = chains.find(image);
    if (chain == chains.end() || chain->second.session != session) return XR_ERROR_HANDLE_INVALID;
    query.constrain(chain->second.width, chain->second.height);
  }
  query.recommend(instance.budget, out);
  VENTURE_QUEST_RECORD_ONCE("shim: queried recommended layer resolution");
  return XR_SUCCESS;
}

// Report the profile for which the game supplied bindings when Venture
// translated them. Never turn an unavailable controller into an active one.
XRAPI_ATTR XrResult XRAPI_CALL current_profile(XrSession session, XrPath user, XrInteractionProfileState* out) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  auto get = resolve<PFN_xrGetCurrentInteractionProfile>(
      instance->next, instance->handle, "xrGetCurrentInteractionProfile");
  if (!get) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = get(session, user, out);
  if (XR_SUCCEEDED(result) && out && out->interactionProfile != XR_NULL_PATH) {
    std::lock_guard lock(instance->profile_mutex);
    if (auto it = instance->translated_profiles.find(out->interactionProfile);
        it != instance->translated_profiles.end() && !instance->native_profiles.contains(it->first)) {
      out->interactionProfile = it->second;
      VENTURE_QUEST_RECORD_ONCE("shim: reported translated controller profile");
    }
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL suggest_simple(XrInstance handle, const XrInteractionProfileSuggestedBinding* info) {
  auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!info) return XR_ERROR_VALIDATION_FAILURE;
  const auto path = resolve<PFN_xrStringToPath>(instance->next, handle, "xrStringToPath");
  const auto suggest = resolve<PFN_xrSuggestInteractionProfileBindings>(
      instance->next, handle, "xrSuggestInteractionProfileBindings");
  if (!path || !suggest) return XR_ERROR_FUNCTION_UNSUPPORTED;
  XrPath simple = XR_NULL_PATH;
  const auto result = path(handle, "/interaction_profiles/khr/simple_controller", &simple);
  if (XR_FAILED(result)) return result;
  if (info->interactionProfile == simple) {
    const auto direct = suggest(handle, info);
    if (XR_SUCCEEDED(direct)) {
      instance->simple_bindings = true;
      std::lock_guard lock(instance->profile_mutex);
      instance->native_profiles.insert(simple);
    }
    return direct;
  }
  // Quest games normally suggest Touch paths only. Offer the runtime
  // bindings for each supported controller, keeping its native suggestions.
  // The runtime chooses the actual device, including after a hot swap.
  const auto to_text = resolve<PFN_xrPathToString>(instance->next, handle, "xrPathToString");
  auto describe = [&](XrPath id) -> std::string {
    char buf[XR_MAX_PATH_LENGTH];
    uint32_t size = 0;
    if (to_text && XR_SUCCEEDED(to_text(handle, id, sizeof(buf), &size, buf)) && size && size <= sizeof(buf))
      return std::string(buf, size - 1);
    return {};
  };
  const auto source = describe(info->interactionProfile);
  // Prefer a selected Touch variant only if the game actually supplied its
  // bindings. Never replace bindings it supplied for a native host profile.
  bool translated = false;
  auto preferred = [&](XrPath target) {
    const auto it = instance->translated_profiles.find(target);
    return it != instance->translated_profiles.end() && !instance->preferred_profile.empty() &&
           describe(it->second) == instance->preferred_profile && source != instance->preferred_profile;
  };
#if !defined(VENTURE_TEST_XR_FALLBACKS) || defined(VENTURE_TEST_FIXED_POSE)
  auto translate = [&](const controls::Profile& profile, bool same) -> XrResult {
    if (!info->suggestedBindings || !info->countSuggestedBindings) return XR_ERROR_PATH_UNSUPPORTED;
    const auto it = instance->mappings.find(profile.path);
    const auto choice = controls::resolve(profile, it == instance->mappings.end() ? nullptr : &it->second);
    XrPath target{};
    if (XR_FAILED(path(handle, std::string(profile.path).c_str(), &target))) return XR_ERROR_PATH_UNSUPPORTED;
    if (!same) {
      std::lock_guard lock(instance->profile_mutex);
      if (instance->native_profiles.contains(target) || preferred(target)) return XR_SUCCESS;
    }
    std::vector<XrActionSuggestedBinding> bindings;
    for (uint32_t i = 0; i < info->countSuggestedBindings; ++i) {
      const auto& original = info->suggestedBindings[i];
      auto component = describe(original.binding);
      auto mapped = controls::host_bindings(component, profile, choice, false);
      if (same && mapped.empty() &&
          controls::host_bindings(component, profile, controls::resolve(profile, nullptr), false).empty())
        bindings.push_back(original);
      for (const auto& name : mapped) {
        XrPath id{};
        if (XR_SUCCEEDED(path(handle, name.c_str(), &id))) bindings.push_back({original.action, id});
      }
    }
    if (bindings.empty()) return XR_ERROR_PATH_UNSUPPORTED;
    XrInteractionProfileSuggestedBinding alternate{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr, target,
                                                   static_cast<uint32_t>(bindings.size()), bindings.data()};
    const auto accepted = suggest(handle, &alternate);
    if (XR_SUCCEEDED(accepted)) {
      std::lock_guard lock(instance->profile_mutex);
      if (same) instance->native_profiles.insert(target);
      else instance->translated_profiles[target] = info->interactionProfile;
    }
    if (XR_SUCCEEDED(accepted))
      records::write("shim: mapped " + std::to_string(bindings.size()) + " bindings to " + std::string(profile.path));
    return accepted;
  };
  const bool emulated_variant =
      (source == controls::kTouchPlusProfilePath && instance->emulates("XR_META_touch_controller_plus")) ||
      (source == controls::kTouchProProfilePath && instance->emulates("XR_FB_touch_controller_pro"));
  if (controls::is_touch(source) && !info->next) {
    for (const auto* profile : instance->host_profiles)
      if (XR_SUCCEEDED(translate(*profile, false))) translated = true;
    // A runtime can still accept the base Touch layout when it doesn't
    // support the guest variant. Unmapped variant-only sensors stay unbound.
    if (emulated_variant)
      if (const auto* basic = controls::find_profile(controls::kTouchProfilePath); basic && XR_SUCCEEDED(translate(*basic, false)))
        translated = true;
  }
  if (!emulated_variant && !info->next && instance->mappings.contains(source))
    if (const auto* profile = controls::find_profile(source); profile && XR_SUCCEEDED(translate(*profile, true)))
      return XR_SUCCESS;
  const auto direct = emulated_variant && !info->next ? XR_ERROR_PATH_UNSUPPORTED : suggest(handle, info);
  if (XR_SUCCEEDED(direct)) {
    std::lock_guard lock(instance->profile_mutex);
    instance->native_profiles.insert(info->interactionProfile);
  }
  if (direct != XR_ERROR_PATH_UNSUPPORTED || info->next) return direct;
#endif
  // Some games terminate on the first unsupported controller. Keep the
  // game's own simple bindings when present, otherwise translate common
  // poses, haptics and buttons without inventing axes or touch sensors.
  if (!info->suggestedBindings || !info->countSuggestedBindings) return XR_ERROR_VALIDATION_FAILURE;
  const auto text = resolve<PFN_xrPathToString>(instance->next, handle, "xrPathToString");
  if (!text) return XR_ERROR_FUNCTION_UNSUPPORTED;
  std::vector<XrActionSuggestedBinding> mapped;
  for (uint32_t i = 0; i < info->countSuggestedBindings; ++i) {
    auto binding = info->suggestedBindings[i];
    char buffer[XR_MAX_PATH_LENGTH];
    uint32_t size = 0;
    if (XR_FAILED(text(handle, binding.binding, sizeof buffer, &size, buffer))) return XR_ERROR_PATH_INVALID;
    const std::string_view source(buffer);
    for (std::string_view hand : {"/user/hand/left", "/user/hand/right"}) {
      if (!source.starts_with(hand)) continue;
      auto component = source.substr(hand.size());
      if (component == "/input/trigger/value" || component == "/input/trigger/click")
        component = "/input/select/click";
      else if (component != "/input/aim/pose" && component != "/input/grip/pose" && component != "/output/haptic" &&
               component != "/input/menu/click" && component != "/input/select/click") continue;
      const auto target = std::string(hand) + std::string(component);
      if (XR_SUCCEEDED(path(handle, target.c_str(), &binding.binding))) mapped.push_back(binding);
    }
  }
  if (mapped.empty()) return translated ? XR_SUCCESS : XR_ERROR_PATH_UNSUPPORTED;
  if (instance->simple_bindings) {
    std::lock_guard lock(instance->profile_mutex);
    if (instance->native_profiles.contains(simple) || source != instance->preferred_profile || preferred(simple))
      return XR_SUCCESS;
  }
  XrInteractionProfileSuggestedBinding fallback{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr, simple,
                                                static_cast<uint32_t>(mapped.size()), mapped.data()};
  const auto accepted = suggest(handle, &fallback);
  if (XR_SUCCEEDED(accepted)) {
    instance->simple_bindings = true;
    {
      std::lock_guard lock(instance->profile_mutex);
      instance->translated_profiles[simple] = info->interactionProfile;
    }
    records::write("shim: mapped " + std::to_string(mapped.size()) + " bindings to the simple controller");
  }
  // Recognizing one profile doesn't guarantee that it will become
  // active, so offer the basic controller as well. An unavailable fallback
  // must not invalidate a successful translation to the real controller.
  return translated && accepted == XR_ERROR_PATH_UNSUPPORTED ? XR_SUCCESS : accepted;
}

// A model UUID, shared with the desktop OpenXR implementation. No device
// serial number or platform account information is queried.
XRAPI_ATTR XrResult XRAPI_CALL system_properties(XrInstance handle, XrSystemId system, XrSystemProperties* out) {
  const auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto get = resolve<PFN_xrGetSystemProperties>(instance->next, handle, "xrGetSystemProperties");
  if (!get) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = get(handle, system, out);
  if (XR_SUCCEEDED(result) && out) {
    // Older engines identify the selected headset by system name, even
    // without XR_META_headset_id. Leave real display limits and tracking intact.
    const auto name = instance->device->system_name;
    out->vendorId = 0x2833;
    std::snprintf(out->systemName, sizeof(out->systemName), "%.*s", int(name.size()), name.data());
    for (auto* item = static_cast<XrBaseOutStructure*>(out->next); item; item = item->next) {
      if (item->type == XR_TYPE_SYSTEM_SPATIAL_ENTITY_PROPERTIES_FB && instance->spatial.entities)
        reinterpret_cast<XrSystemSpatialEntityPropertiesFB*>(item)->supportsSpatialEntity = XR_TRUE;
      if (item->type == XR_TYPE_SYSTEM_SPACE_DISCOVERY_PROPERTIES_META &&
          instance->emulates("XR_META_spatial_entity_discovery"))
        reinterpret_cast<XrSystemSpaceDiscoveryPropertiesMETA*>(item)->supportsSpaceDiscovery = XR_TRUE;
      if (item->type == XR_TYPE_SYSTEM_BOUNDARY_VISIBILITY_PROPERTIES_META &&
          instance->emulates("XR_META_boundary_visibility"))
        reinterpret_cast<XrSystemBoundaryVisibilityPropertiesMETA*>(item)->supportsBoundaryVisibility = XR_TRUE;
      if (item->type == XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB && instance->emulates("XR_FB_color_space"))
        reinterpret_cast<XrSystemColorSpacePropertiesFB*>(item)->colorSpace = XR_COLOR_SPACE_UNMANAGED_FB;
      if (item->type == XR_TYPE_SYSTEM_HEADSET_ID_PROPERTIES_META && instance->emulates("XR_META_headset_id")) {
        const auto& id = instance->device->headset_id;
        std::memcpy(reinterpret_cast<XrSystemHeadsetIdPropertiesMETA*>(item)->id.data, id.data(), id.size());
      }
    }
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL sample_rate(XrSession session, const XrHapticActionInfo* info,
                                          XrDevicePcmSampleRateStateFB* rate) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_FB_haptic_pcm")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info || info->type != XR_TYPE_HAPTIC_ACTION_INFO || !rate || rate->type != XR_TYPE_DEVICE_PCM_SAMPLE_RATE_STATE_FB)
    return XR_ERROR_VALIDATION_FAILURE;
  if (!info->action) return XR_ERROR_HANDLE_INVALID;
  // Some engines cache this at startup, before the first session focus event.
  rate->sampleRate = 250.0f;  // Same fallback rate as the PC bridge.
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL apply_haptics(XrSession session, const XrHapticActionInfo* action,
                                            const XrHapticBaseHeader* payload) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  return instance->haptics.apply(session, action, payload);
}

XRAPI_ATTR XrResult XRAPI_CALL stop_haptics(XrSession session, const XrHapticActionInfo* action) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  return instance->haptics.stop(session, action);
}

XRAPI_ATTR XrResult XRAPI_CALL poll_event(XrInstance handle, XrEventDataBuffer* out) {
  auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!out || out->type != XR_TYPE_EVENT_DATA_BUFFER) {
#ifdef VENTURE_TEST_XR_FALLBACKS
    VENTURE_QUEST_RECORD_ONCE("Test xrPollEvent invalid type=" + std::to_string(out ? out->type : 0));
#endif
    return XR_ERROR_VALIDATION_FAILURE;
  }
  auto result = instance->poll(handle, out);
  while (result == XR_SUCCESS && anchors::internal_event(handle, *out)) {
    out->type = XR_TYPE_EVENT_DATA_BUFFER;
    out->next = nullptr;
    result = instance->poll(handle, out);
  }
  return result == XR_EVENT_UNAVAILABLE ? anchors::poll(handle, out) : result;
}

PFN_xrVoidFunction intercept(const Instance& instance, std::string_view name) {
  const auto fn = [](auto pointer) { return reinterpret_cast<PFN_xrVoidFunction>(pointer); };
  if (name == "xrEnumerateViewConfigurationViews" && instance.display.resizes()) return fn(&enumerate_views);
  if (name == "xrGetCurrentInteractionProfile") return fn(&current_profile);
  if (name == "xrSuggestInteractionProfileBindings") return fn(&suggest_simple);
  if (name == "xrGetInstanceProcAddr") return fn(&get_instance_proc_addr);
  if (name == "xrGetInstanceProperties") return fn(&instance_properties);
  if (name == "xrGetSystemProperties") return fn(&system_properties);
  if (name == "xrGetDeviceSampleRateFB" && instance.haptics.pcm) return fn(&sample_rate);
  if (name == "xrApplyHapticFeedback" && instance.haptics.vibrate) return fn(&apply_haptics);
  if (name == "xrStopHapticFeedback" && instance.haptics.cancel) return fn(&stop_haptics);
  if (instance.poll && instance.spatial.active()) {
    if (name == "xrPollEvent") return fn(&poll_event);
    if (auto handler = anchors::function(instance.spatial, name)) return handler;
  }
  if (name == "xrDestroyInstance") return fn(&destroy_instance);
  if (name == "xrCreateSession") return fn(&create_session);
  if (name == "xrCreateSwapchain") return fn(&create_swapchain);
  if (instance.destroy_chain && name == "xrDestroySwapchain") return fn(&destroy_swapchain);
  if (name == "xrGetRecommendedLayerResolutionMETA" && instance.emulates("XR_META_recommended_layer_resolution"))
    return fn(&recommended_resolution);
  if (instance.destroy_chain && (instance.emulates("XR_FB_foveation") ||
                                 instance.emulates("XR_FB_swapchain_update_state"))) {
    if (name == "xrUpdateSwapchainFB") return fn(&update_swapchain);
    if (name == "xrGetSwapchainStateFB") return fn(&read_swapchain);
  }
  if (instance.emulates("XR_FB_foveation")) {
    if (name == "xrCreateFoveationProfileFB") return fn(&create_profile);
    if (name == "xrDestroyFoveationProfileFB") return fn(&destroy_profile);
  }
  if (name == "xrDestroySession") return fn(&destroy_session);
  const bool emulated_refresh = instance.emulates("XR_FB_display_refresh_rate");
  // Every session's frame timing (frame_timing.h), and the display rate an
  // emulated XR_FB_display_refresh_rate reports.
  if (name == "xrWaitFrame") return fn(&wait_frame);
  if (name == "xrEndFrame") return fn(&end_frame);
  if (name == "xrCreateReferenceSpace") return fn(&create_reference_space);
  if (name == "xrDestroySpace" && instance.destroy_space) return fn(&destroy_space);
  if (instance.spatial.entities) {
    if (name == "xrLocateSpace") return fn(&locate_space);
    if (name == "xrLocateSpaces" && instance.batch_core) return fn(&locate_spaces);
    if (name == "xrLocateSpacesKHR" && instance.batch_khr) return fn(&locate_spaces);
  }
  if (instance.lowered) {
    if (name == "xrLocateSpaces") return fn(&locate_spaces);
    if (name == "xrEnumerateReferenceSpaces") return fn(&enumerate_reference_spaces);
  }
  if (name == "xrLocateSpacesKHR" && instance.emulates("XR_KHR_locate_spaces")) return fn(&locate_spaces);
  if (emulated_refresh) {
    if (name == "xrEnumerateDisplayRefreshRatesFB") return fn(&enumerate_refresh_rates);
    if (name == "xrGetDisplayRefreshRateFB") return fn(&get_refresh_rate);
  }
  if (name == "xrRequestDisplayRefreshRateFB" && (emulated_refresh || instance.runtime_refresh))
    return fn(&request_refresh_rate);
  if (instance.emulates("XR_FB_color_space")) {
    if (name == "xrEnumerateColorSpacesFB") return fn(&enumerate_color_spaces);
    if (name == "xrSetColorSpaceFB") return fn(&set_color_space);
  }
  if (name == "xrPerfSettingsSetPerformanceLevelEXT" && instance.emulates("XR_EXT_performance_settings"))
    return fn(&set_performance_level);
  if (instance.emulates("XR_META_performance_metrics")) {
    if (name == "xrEnumeratePerformanceMetricsCounterPathsMETA") return fn(&list_metric_paths);
    if (name == "xrSetPerformanceMetricsStateMETA") return fn(&set_metrics);
    if (name == "xrGetPerformanceMetricsStateMETA") return fn(&get_metrics);
    if (name == "xrQueryPerformanceMetricsCounterMETA") return fn(&query_metric);
  }
  if (name == "xrRequestBoundaryVisibilityMETA" && instance.emulates("XR_META_boundary_visibility"))
    return fn(&request_boundary_visibility);
  if (name == "xrSetAndroidApplicationThreadKHR" && instance.emulates("XR_KHR_android_thread_settings"))
    return fn(static_cast<PFN_setAndroidThread>(&set_android_thread));
  return nullptr;
}

XRAPI_ATTR XrResult XRAPI_CALL get_instance_proc_addr(XrInstance handle, const char* name, PFN_xrVoidFunction* function) {
  if (!name || !function) return XR_ERROR_VALIDATION_FAILURE;
  auto* instance = handle == XR_NULL_HANDLE ? nullptr : find_instance(handle);
  if (!instance) {
    if (handle != XR_NULL_HANDLE) return XR_ERROR_HANDLE_INVALID;
    // Global functions go to the next layer.
    const auto next = global_next.load(std::memory_order_acquire);
    if (!next) return XR_ERROR_FUNCTION_UNSUPPORTED;
    return next(handle, name, function);
  }
  // What the game gets records its error results (records.h).
  if (auto* own = intercept(*instance, name)) {
    *function = records::checked(name, own);
    return XR_SUCCESS;
  }
  const auto result = instance->next(handle, name, function);
  if (XR_SUCCEEDED(result)) *function = records::checked(name, *function);
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL create_api_layer_instance(const XrInstanceCreateInfo* info,
                                                        const XrApiLayerCreateInfo* layer_info, XrInstance* handle) {
  if (!info || !layer_info || !layer_info->nextInfo || !handle) return XR_ERROR_INITIALIZATION_FAILED;
  records::start(*info);
  {
    const auto& app = info->applicationInfo;
    std::vector<std::string_view> asked(info->enabledExtensionNames,
                                        info->enabledExtensionNames + info->enabledExtensionCount);
    records::write(std::string("instance: ") + app.applicationName + " " + std::to_string(app.applicationVersion) +
                   ", engine " + app.engineName + " " + std::to_string(app.engineVersion) + ", OpenXR " +
                   version_text(app.apiVersion) + "; extensions: " + joined(asked));
  }
  const auto* link = layer_info->nextInfo;
  auto state = std::make_unique<Instance>();
  try {
    const auto [file, hz] = records::launch_context(*info);
    if (hz >= 30 && hz <= 240)
      state->display_period.store(std::llround(1e9 / hz), std::memory_order_relaxed);
    if (!file.empty() && std::filesystem::exists(file)) {
      const auto settings = parse_json(paths::read(file, 512 * 1024));
      state->mappings = controls::decode(str(settings, "controls"));
#ifdef __ANDROID__
      state->show_stats = str(settings, "overlay") == "on";
#endif
      const auto controller = str(settings, "controller");
      if (controller == "touch") state->preferred_profile = controls::kTouchProfilePath;
      if (controller == "touch_plus") state->preferred_profile = controls::kTouchPlusProfilePath;
      if (controller == "touch_pro") state->preferred_profile = controls::kTouchProProfilePath;
      if (const auto* selected = named_device_identity(str(settings, "headset"))) state->device = selected;
      records::write("Game settings loaded for " + std::string(state->device->manifest_name));
      state->display = xr::parse_display_override(str(settings, "resolution"), str(settings, "rate"));
    }
  } catch (...) {
    records::write("Could not read game settings, using runtime defaults");
  }
  state->next = link->nextGetInstanceProcAddr;
  global_next.store(state->next, std::memory_order_release);
  auto available = runtime_extensions(state->next);
#ifdef VENTURE_TEST_XR_FALLBACKS
  // Match the test runtime's configured period even for requests made
  // before xrWaitFrame supplies the first frame timestamp.
  state->display_period.store(0, std::memory_order_relaxed);
  if (const auto* value = std::getenv("VENTURE_MOCK_REFRESH_HZ")) {
    const auto hz = std::strtol(value, nullptr, 10);
    if (hz >= 30 && hz <= 240) state->display_period.store(1'000'000'000 / hz, std::memory_order_relaxed);
  }
  // Exercise Venture's implementation even when it is native here.
  for (const auto& extension : kEmulated) available.erase(extension.name);
  records::write("Test build: portable OpenXR with Venture extension fallbacks");
#endif

  // Some Unity clients request the function directly without listing the
  // extension at instance creation. Only answer on hosts without native
  // discovery. Advertise the capability bit only when enabled by the game.
  state->spatial.discovery = !available.contains("XR_META_spatial_entity_discovery");

  // Extensions the runtime has go down; the ones it lacks and this layer
  // answers stay here. Anything else goes down too, for the runtime to refuse.
  const auto requested_extension = [&](std::string_view extension) {
    for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i)
      if (info->enabledExtensionNames[i] == extension) return true;
    return false;
  };
  if (!available.contains("XR_FB_swapchain_update_state") ||
      (requested_extension("XR_FB_foveation_configuration") && !available.contains("XR_FB_foveation_configuration")))
    available.erase("XR_FB_foveation");
  if (!available.contains("XR_FB_foveation")) available.erase("XR_FB_foveation_configuration");
#ifndef VENTURE_TEST_XR_FALLBACKS
  const bool pico = pico_scene::supported([&](const char* name) { return available.contains(name); });
  bool needs_scene = false;
#endif
  std::vector<const char*> names;
  for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
    const std::string_view name = info->enabledExtensionNames[i];
#ifdef VENTURE_TEST_XR_FALLBACKS
    if (!name.starts_with("XR_KHR_") && name != "XR_EXT_local_floor" &&
        !(name == "XR_EXT_hand_tracking" && available.contains(name) && std::getenv("VENTURE_MOCK_TRACKED_HANDS")) &&
        !(name == "XR_BD_controller_interaction" && available.contains(name)) && !emulated_extension(name)) {
      records::write("Test build: refused vendor extension " + std::string(name));
      return XR_ERROR_EXTENSION_NOT_PRESENT;
    }
#else
    if (pico && (name != pico_scene::mesh || available.contains(pico_scene::mesh_provider)) &&
        std::ranges::any_of(pico_scene::extensions, [&](const auto& e) { return name == e.name; })) {
      needs_scene = true;
      state->emulated.emplace(name);
      continue;
    }
#endif
    if (!available.contains(name) && emulated_extension(name)) state->emulated.emplace(name);
    else names.push_back(info->enabledExtensionNames[i]);
  }
  state->runtime_space_warp = std::ranges::any_of(names, [](const char* name) {
    return std::string_view(name) == "XR_FB_space_warp";
  });
  state->runtime_foveation = std::ranges::any_of(names, [](const char* name) {
    return std::string_view(name) == "XR_FB_foveation";
  });
  state->runtime_refresh = available.contains("XR_FB_display_refresh_rate") &&
      std::ranges::any_of(names, [](const char* name) { return std::string_view(name) == "XR_FB_display_refresh_rate"; });
#if !defined(VENTURE_TEST_XR_FALLBACKS) || defined(VENTURE_TEST_FIXED_POSE)
  auto enable = [&](const char* extension) {
    if (!available.contains(extension)) return false;
    if (std::ranges::none_of(names, [&](const char* name) { return std::string_view(name) == extension; }))
      names.push_back(extension);
    return true;
  };
#ifndef VENTURE_TEST_XR_FALLBACKS
  if (needs_scene)
    for (const auto* extension : pico_scene::required) enable(extension);
  if (state->emulates(pico_scene::mesh)) enable(pico_scene::mesh_provider);
#endif
  for (const auto& profile : controls::kProfiles) {
    if (controls::is_touch(profile.path)) continue;
    if (profile.extension.empty() || enable(profile.extension.data()))
      state->host_profiles.push_back(&profile);
  }
  if (state->display.rate > 0) state->runtime_refresh = enable("XR_FB_display_refresh_rate");
#endif

  XrApiLayerCreateInfo next_info = *layer_info;
  next_info.nextInfo = link->next;
  XrInstanceCreateInfo forwarded = *info;
  forwarded.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
  forwarded.enabledExtensionNames = names.data();
  auto result = link->nextCreateApiLayerInstance(&forwarded, &next_info, handle);

  const auto requested = info->applicationInfo.apiVersion;
  if (result == XR_ERROR_API_VERSION_UNSUPPORTED && XR_VERSION_MAJOR(requested) == 1 && XR_VERSION_MINOR(requested) == 1) {
    // A 1.0 runtime: create the instance at 1.0 and answer the 1.1 core here.
    // Its XR_EXT_local_floor serves LOCAL_FLOOR where it has one.
    state->lowered = true;
    forwarded.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    const bool floor_listed = std::ranges::any_of(names, [](const char* name) {
      return std::string_view(name) == XR_EXT_LOCAL_FLOOR_EXTENSION_NAME;
    });
    if (available.contains(XR_EXT_LOCAL_FLOOR_EXTENSION_NAME)) {
      if (!floor_listed) names.push_back(XR_EXT_LOCAL_FLOOR_EXTENSION_NAME);
      state->runtime_local_floor = true;
    }
    forwarded.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
    forwarded.enabledExtensionNames = names.data();
    result = link->nextCreateApiLayerInstance(&forwarded, &next_info, handle);
  }
  if (XR_FAILED(result)) {
    std::vector<std::string_view> lacking;
    for (const char* name : names)
      if (!available.contains(name)) lacking.push_back(name);
    records::write("instance creation failed: " + records::result_name(result) +
                   "; extensions the runtime lacks: " + joined(lacking));
    return result;
  }

  state->handle = *handle;
  const auto next = state->next;
  state->haptics.pcm = state->emulates("XR_FB_haptic_pcm");
  state->haptics.envelope = state->emulates("XR_FB_haptic_amplitude_envelope");
  if (state->haptics.pcm || state->haptics.envelope) {
    state->haptics.vibrate = resolve<PFN_xrApplyHapticFeedback>(next, *handle, "xrApplyHapticFeedback");
    state->haptics.cancel = resolve<PFN_xrStopHapticFeedback>(next, *handle, "xrStopHapticFeedback");
  }
  if (state->emulates("XR_FB_foveation") || state->emulates("XR_FB_swapchain_update_state") ||
      state->emulates("XR_META_recommended_layer_resolution")) {
    state->destroy_chain = resolve<PFN_xrDestroySwapchain>(next, *handle, "xrDestroySwapchain");
    if (!state->emulates("XR_FB_swapchain_update_state") && requested_extension("XR_FB_swapchain_update_state")) {
      state->update_chain = resolve<PFN_xrUpdateSwapchainFB>(next, *handle, "xrUpdateSwapchainFB");
      state->read_chain = resolve<PFN_xrGetSwapchainStateFB>(next, *handle, "xrGetSwapchainStateFB");
    }
  }
  state->destroy_space = resolve<PFN_xrDestroySpace>(next, *handle, "xrDestroySpace");
  state->destroy_instance = resolve<PFN_xrDestroyInstance>(next, *handle, "xrDestroyInstance");
  state->create_session = resolve<PFN_xrCreateSession>(next, *handle, "xrCreateSession");
  state->destroy_session = resolve<PFN_xrDestroySession>(next, *handle, "xrDestroySession");
  state->poll = resolve<PFN_xrPollEvent>(next, *handle, "xrPollEvent");
  state->wait_frame = resolve<PFN_xrWaitFrame>(next, *handle, "xrWaitFrame");
  state->end_frame = resolve<PFN_xrEndFrame>(next, *handle, "xrEndFrame");
  state->locate_space = resolve<PFN_xrLocateSpace>(next, *handle, "xrLocateSpace");
  state->create_reference_space = resolve<PFN_xrCreateReferenceSpace>(next, *handle, "xrCreateReferenceSpace");
  state->spatial.instance = *handle;
  state->spatial.create = state->create_reference_space;
  state->spatial.locate = state->locate_space;
  state->spatial.destroy = state->destroy_space;
  state->spatial.entities = state->emulates("XR_FB_spatial_entity");
  if (state->spatial.entities) {
    state->batch_core = requested >= XR_MAKE_VERSION(1, 1, 0);
    state->batch_khr = requested_extension("XR_KHR_locate_spaces");
    if (state->batch_core && !state->lowered)
      state->locate_many = resolve<PFN_xrLocateSpaces>(next, *handle, "xrLocateSpaces");
    if (!state->locate_many && state->batch_khr && !state->emulates("XR_KHR_locate_spaces"))
      state->locate_many = resolve<PFN_xrLocateSpaces>(next, *handle, "xrLocateSpacesKHR");
  }
  state->spatial.query = state->emulates("XR_FB_spatial_entity_query");
  state->spatial.storage = state->emulates("XR_FB_spatial_entity_storage");
  state->spatial.next = next;
  state->spatial.scene = state->emulates("XR_FB_scene");
  state->spatial.container = state->emulates("XR_FB_spatial_entity_container");
  state->spatial.capture = state->emulates("XR_FB_scene_capture");
  state->spatial.mesh = state->emulates(pico_scene::mesh);
  state->enumerate_reference_spaces =
      resolve<PFN_xrEnumerateReferenceSpaces>(next, *handle, "xrEnumerateReferenceSpaces");
  if (state->runtime_refresh) {
    state->enumerate_refresh_rates =
        resolve<PFN_xrEnumerateDisplayRefreshRatesFB>(next, *handle, "xrEnumerateDisplayRefreshRatesFB");
    state->request_refresh_rate =
        resolve<PFN_xrRequestDisplayRefreshRateFB>(next, *handle, "xrRequestDisplayRefreshRateFB");
    state->runtime_refresh = state->enumerate_refresh_rates && state->request_refresh_rate;
  }
  if (!state->destroy_instance || !state->create_session || !state->destroy_session || !state->wait_frame ||
      !state->end_frame || ((state->spatial.entities || state->spatial.reads_scene() ||
                             state->spatial.mesh) && !state->destroy_space) ||
      (!state->poll && (state->spatial.entities || state->spatial.query || state->spatial.storage ||
                        state->spatial.capture || state->spatial.reads_scene() || state->spatial.mesh ||
                        state->emulates("XR_META_spatial_entity_discovery"))) ||
      !state->locate_space || !state->create_reference_space || !state->enumerate_reference_spaces) {
    if (state->destroy_instance) state->destroy_instance(*handle);
    records::write("instance creation failed: the runtime lacks a core function the layer calls");
    return XR_ERROR_INITIALIZATION_FAILED;
  }
  {
    std::string line = "created";
    XrInstanceProperties properties{XR_TYPE_INSTANCE_PROPERTIES};
    const auto get_properties = resolve<PFN_xrGetInstanceProperties>(next, *handle, "xrGetInstanceProperties");
    if (get_properties && XR_SUCCEEDED(get_properties(*handle, &properties)))
      line += std::string(" on ") + properties.runtimeName + " " + version_text(properties.runtimeVersion);
    if (state->lowered)
      line += std::string("; at OpenXR 1.0, the runtime's version: the layer answers xrLocateSpaces and LOCAL_FLOOR") +
              (state->runtime_local_floor ? " (with the runtime's XR_EXT_local_floor)" : " (from STAGE)");
    line += "; answered here: " + joined(state->emulated);
    if (state->runtime_refresh) line += "; refresh rates the runtime lists but refuses are granted";
    records::write(line);
  }
  std::lock_guard lock(mutex);
  newest = state.get();
  next_locate.store(newest->locate_space, std::memory_order_release);
  instances[*handle] = std::move(state);
  return XR_SUCCESS;
}
}  // namespace

std::span<const Extension> emulated_extensions() { return kEmulated; }

XrResult negotiate(const XrNegotiateLoaderInfo* loader, const char*, XrNegotiateApiLayerRequest* request) {
  if (!loader || !request || loader->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
      loader->structVersion != XR_LOADER_INFO_STRUCT_VERSION || loader->structSize != sizeof(XrNegotiateLoaderInfo) ||
      request->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST ||
      request->structVersion != XR_API_LAYER_INFO_STRUCT_VERSION ||
      request->structSize != sizeof(XrNegotiateApiLayerRequest) ||
      loader->minInterfaceVersion > XR_CURRENT_LOADER_API_LAYER_VERSION ||
      loader->maxInterfaceVersion < XR_CURRENT_LOADER_API_LAYER_VERSION ||
      XR_VERSION_MAJOR(loader->minApiVersion) > 1 || XR_VERSION_MAJOR(loader->maxApiVersion) < 1)
    return XR_ERROR_INITIALIZATION_FAILED;
  request->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
  request->layerApiVersion = XR_API_VERSION_1_1;
  request->getInstanceProcAddr = &get_instance_proc_addr;
  request->createApiLayerInstance = &create_api_layer_instance;
  return XR_SUCCESS;
}

Report report() {
  std::lock_guard lock(mutex);
  if (!newest) return {};
  Report result{newest->lowered, {}, newest->refresh_fallbacks.load(std::memory_order_relaxed)};
  for (const auto& name : newest->emulated) {
    if (!result.emulated.empty()) result.emulated += ',';
    result.emulated += name;
  }
  return result;
}
}  // namespace venture::quest_layer
