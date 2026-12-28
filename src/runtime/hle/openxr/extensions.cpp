#include "common/environment.h"
#include "common/log.h"
#include "core/session_timeline.h"
#include "hle/openxr/state.h"
#include "hle/openxr/passthrough.h"
#include "xr/clock.h"
#include "xr/display_override.h"
#include "xr/performance_metrics.h"
#include "xr/layer_resolution.h"
#include "xr/queue.h"
#include "gfx/gpu_device.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>

namespace venture::hle::openxr {
XrResult refresh_rate(XrSession handle, float *out) {
  return venture::xr::display_refresh_rate(host_session(handle), out);
}
namespace guest {
namespace {
void rejected_swapchain_state(const char* operation, const XrSwapchainStateBaseHeaderFB* header) {
  // Callers hold the guest API mutex. Report each shape once, without turning
  // a repeated sampler probe into per-frame log traffic.
  static std::set<std::tuple<std::string_view, int, bool, bool, bool, bool>> reported;
  const auto type = header ? int(header->type) : 0;
  const bool next = header && header->next;
  const bool gles = enabled("XR_FB_swapchain_update_state_opengl_es");
  const bool vulkan = enabled("XR_FB_swapchain_update_state_vulkan");
  const bool foveation = enabled("XR_FB_foveation");
  if (reported.emplace(operation, type, next, gles, vulkan, foveation).second)
    log::warn("xr", "{} rejected state: type={} next={} sampler_gles_enabled={} sampler_vulkan_enabled={} foveation_enabled={}",
              operation, type, next, gles, vulkan, foveation);
}
}  // namespace
XrResult xrGetRecommendedLayerResolutionMETA(XrSession handle,
    const XrRecommendedLayerResolutionGetInfoMETA* info,
    XrRecommendedLayerResolutionMETA* out) {
  std::lock_guard lock(state().mutex);
  enum class HandleField : unsigned { session, space, swapchain };
  const auto invalid = [](HandleField field, bool null_handle, int layer_type) {
    // Identify the rejected field without logging opaque handles or repeating
    // a diagnostic on every frame. The guest API mutex protects these six bits.
    static unsigned reported = 0;
    constexpr const char* names[]{"session", "space", "swapchain"};
    const auto index = static_cast<unsigned>(field);
    const auto bit = 1u << (2 * index + unsigned(null_handle));
    if (!(reported & bit)) {
      reported |= bit;
      log::warn("xr", "xrGetRecommendedLayerResolutionMETA rejected handle: field={} null={} layer_type={}",
                names[index], null_handle, layer_type);
    }
    return XR_ERROR_HANDLE_INVALID;
  };
  if (!valid_handle(handle, "XrSession")) return invalid(HandleField::session, !handle, 0);
  if (!enabled("XR_META_recommended_layer_resolution")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info || info->type != XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_GET_INFO_META ||
      !out || out->type != XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META || !info->layer)
    return XR_ERROR_VALIDATION_FAILURE;
  auto result = validate_chain(info->next, false, info->type);
  if (XR_FAILED(result)) return result;
  result = validate_chain(out->next, false, out->type);
  if (XR_FAILED(result)) return result;
  {
    std::lock_guard sl(session().mutex);
    // A pipelined xrWaitFrame can already have returned N+1 while the
    // render thread sizes N. Session::frame advances when N is finished.
    if (info->predictedDisplayTime <= 0 || info->predictedDisplayTime < session().frame.predictedDisplayTime)
      return XR_ERROR_TIME_INVALID;
  }
  const auto* layer = info->layer;
  if (layer->type == XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB) {
    result = validate_passthrough_layer(handle, layer);
    if (XR_FAILED(result)) return result;
    out->isValid = XR_FALSE;
    out->recommendedImageDimensions = {0, 0};
    return XR_SUCCESS;
  }
  // Match xrEndFrame when a recenter replaced the render thread's space.
  if (!valid_handle(layer->space, "XrSpace") && !std::ranges::contains(state().retired_spaces, layer->space))
    return invalid(HandleField::space, !layer->space, int(layer->type));
  // The layer is only inspected here. Its own type must be enabled, while its
  // next chain ignores unknown and unenabled nodes (OpenXR Â§2.9.7); OVRPlugin
  // chains XrCompositionLayerImageLayoutFB without enabling that extension.
  XrCompositionLayerBaseHeader header = *layer;
  header.next = nullptr;
  result = validate_chain(&header, false);
  if (XR_SUCCEEDED(result)) result = validate_chain(layer->next, false, layer->type, true);
  if (XR_FAILED(result)) return result;
  xr::LayerResolution query;
  result = query.inspect(layer);
  if (XR_FAILED(result)) return result;
  if (!query.count) {
    query.recommend({}, out);
    return XR_SUCCESS;
  }
  for (auto image : query.swapchains()) {
    if (!image) { query.unbounded = true; continue; }
    auto found = state().swapchains.find(image);
    if (found == state().swapchains.end() || state().objects.at({"XrSwapchain", key(image)}).parent != key(handle))
      return invalid(HandleField::swapchain, false, int(layer->type));
    query.constrain(found->second.info.width, found->second.info.height);
  }
  // Use the real runtime's stereo render target as the initial budget, preserving
  // non-projection aspect ratios. A null swapchain requests allocation sizing;
  // only an entirely allocated layer must fit every existing swapchain.
  // https://registry.khronos.org/OpenXR/specs/1.0/man/html/xrGetRecommendedLayerResolutionMETA.html
  // Both answers are fixed for a host system (OpenXR 1.1 sections 5.4 and 8.2), and titles ask every
  // frame; a host round trip per call is IPC on Monado. The guest API mutex protects the cache.
  struct Budget { XrInstance instance{}; XrSystemId system{}; std::uint64_t generation{}; std::uint32_t width{}, height{},
                  max_width{}, max_height{}; };
  static Budget budget;
  const auto generation = host_procedure_generation();
  if (budget.instance != host_xr().instance || budget.system != host_xr().system || budget.generation != generation ||
      !budget.width) {
    std::uint32_t count{};
    result = host_call<PFN_xrEnumerateViewConfigurationViews, "xrEnumerateViewConfigurationViews">(host_xr().instance, host_xr().system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &count, nullptr);
    if (XR_FAILED(result)) return result;
    std::vector<XrViewConfigurationView> views(count, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    result = host_call<PFN_xrEnumerateViewConfigurationViews, "xrEnumerateViewConfigurationViews">(host_xr().instance, host_xr().system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
        count, &count, views.data());
    if (XR_FAILED(result)) return result;
    // The budget is the target eye size (display_override.h): the views' maximum. A game
    // compensated for its multiplier is told less so its allocation lands on the target,
    // but it renders the budget into that allocation (H3VR2's Automatic Viewport Dynamic
    // Resolution), so the told size would draw 1/1.6 per axis of the target, upscaled.
    xr::apply_display_override(views.data(), count);
    Budget fresh{host_xr().instance, host_xr().system, generation};
    for (const auto& view : views) {
      fresh.width = std::max(fresh.width, view.maxImageRectWidth);
      fresh.height = std::max(fresh.height, view.maxImageRectHeight);
    }
    XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
    result = host_call<PFN_xrGetSystemProperties, "xrGetSystemProperties">(host_xr().instance, host_xr().system, &properties);
    if (XR_FAILED(result)) return result;
    fresh.max_width = properties.graphicsProperties.maxSwapchainImageWidth;
    fresh.max_height = properties.graphicsProperties.maxSwapchainImageHeight;
    budget = fresh;
  }
  query.recommend({budget.width, budget.height, budget.max_width, budget.max_height}, out);
  if (layer->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION && out->isValid) {
    static const bool adaptive = [] {
      const auto* setting = environment::getenv("VENTURE_XR_ADAPTIVE_RESOLUTION");
      return gpu_frames::enabled() && (!setting || std::string_view(setting) != "0");
    }();
    // Never resize allocations, including a mixed null/allocated pair.
    const auto fixed = [](XrSwapchain image) {
      return (state().swapchains.at(image).info.createFlags & XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT) != 0;
    };
    if (adaptive && !query.unbounded && std::ranges::none_of(query.swapchains(), fixed))
      state().adaptive_resolution.recommend(info->predictedDisplayTime, query.swapchains(), out->recommendedImageDimensions);
    session_timeline::recommended_size(out->recommendedImageDimensions.width, out->recommendedImageDimensions.height);
  }
  return XR_SUCCESS;
}
// Venture draws no Guardian boundary of its own; the host runtime keeps its
// chaperone. Answer as a Quest does without passthrough running: the boundary
// stays visible and a suppression request is declined with the success code,
// so visibility never changes and no change event is queued.
XrResult xrRequestBoundaryVisibilityMETA(XrSession handle, XrBoundaryVisibilityMETA visibility) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_META_boundary_visibility"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (visibility == XR_BOUNDARY_VISIBILITY_NOT_SUPPRESSED_META)
    return XR_SUCCESS;
  if (visibility == XR_BOUNDARY_VISIBILITY_SUPPRESSED_META)
    return XR_BOUNDARY_VISIBILITY_SUPPRESSION_NOT_ALLOWED_META;
  return XR_ERROR_VALIDATION_FAILURE;
}
XrResult xrGetDisplayRefreshRateFB(XrSession handle, float *out) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_display_refresh_rate"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  return refresh_rate(handle, out);
}
XrResult xrEnumerateDisplayRefreshRatesFB(XrSession handle, std::uint32_t capacity,
                                          std::uint32_t *count, float *out) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_display_refresh_rate"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!count || (capacity && !out))
    return XR_ERROR_VALIDATION_FAILURE;
  float rate = 0;
  auto result = refresh_rate(handle, &rate);
  if (XR_FAILED(result)) {
    *count = 0;
    return result;
  }
  *count = 1;
  if (capacity)
    out[0] = rate;
  return XR_SUCCESS;
}
XrResult xrRequestDisplayRefreshRateFB(XrSession handle, float rate) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_display_refresh_rate"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!std::isfinite(rate) || rate < 0)
    return XR_ERROR_VALIDATION_FAILURE;
  if (rate == 0)
    return XR_SUCCESS;
  float current = 0;
  auto result = refresh_rate(handle, &current);
  if (XR_FAILED(result))
    return result;
  if (std::abs(current - rate) < 0.01f)
    return XR_SUCCESS;
  log::info("xr", "Guest asked for a {:g} Hz display; the headset runs at {:g} Hz, the only rate listed to it",
            rate, current);
  return XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB;
}
XrResult xrEnumerateColorSpacesFB(XrSession handle, std::uint32_t capacity, std::uint32_t *count,
                                  XrColorSpaceFB *out) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_color_space"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!count || (capacity && !out))
    return XR_ERROR_VALIDATION_FAILURE;
  auto report = [&] {
    if (!state().color_spaces_logged) {
      log::info("xr", "xrEnumerateColorSpacesFB advertised count={}", *count);
      state().color_spaces_logged = true;
    }
  };
  if (host_xr().enabled_extensions.contains("XR_FB_color_space")) {
    auto result = host_call<PFN_xrEnumerateColorSpacesFB, "xrEnumerateColorSpacesFB">(
        host_session(handle), capacity, count, out);
    if (XR_SUCCEEDED(result) || result == XR_ERROR_SIZE_INSUFFICIENT)
      report();
    return result;
  }
  *count = std::uint32_t(color_spaces.size());
  report();
  if (!capacity) return XR_SUCCESS;
  if (capacity < *count) return XR_ERROR_SIZE_INSUFFICIENT;
  std::copy(color_spaces.begin(), color_spaces.end(), out);
  return XR_SUCCESS;
}
XrResult xrSetColorSpaceFB(XrSession handle, XrColorSpaceFB color) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_color_space"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (host_xr().enabled_extensions.contains("XR_FB_color_space")) {
    auto result = host_call<PFN_xrSetColorSpaceFB, "xrSetColorSpaceFB">(host_session(handle), color);
    if (XR_SUCCEEDED(result)) {
      if (!state().color_space_set_logged || state().color_space != color)
        log::info("xr", "xrSetColorSpaceFB color={} source=host", int(color));
      state().color_space_set_logged = true;
      state().color_space = color;
    } else
      log::warn("xr", "xrSetColorSpaceFB returned {} for color={} source=host", int(result), int(color));
    return result;
  }
  if (!valid_color_space(color)) {
    log::warn("xr", "xrSetColorSpaceFB returned {} for color={} source=translation",
              int(XR_ERROR_COLOR_SPACE_UNSUPPORTED_FB), int(color));
    return XR_ERROR_COLOR_SPACE_UNSUPPORTED_FB;
  }
  if (!state().color_space_set_logged || state().color_space != color)
    log::info("xr", "Application color space={} host=Rec709", int(color));
  state().color_space_set_logged = true;
  state().color_space = color;
  return XR_SUCCESS;
}
XrResult xrCreateFoveationProfileFB(XrSession handle, const XrFoveationProfileCreateInfoFB *info,
                                    XrFoveationProfileFB *out) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_foveation"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!out || !info || info->type != XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB)
    return XR_ERROR_VALIDATION_FAILURE;
  *out = XR_NULL_HANDLE;
  auto profile = std::make_unique<Foveation>(
      Foveation{XR_FOVEATION_LEVEL_NONE_FB, 0, XR_FOVEATION_DYNAMIC_DISABLED_FB});
  std::set<const void*> seen;
  std::set<XrStructureType> types;
  for (auto p = static_cast<const XrBaseInStructure*>(info->next); p; p = p->next) {
    if (!seen.insert(p).second || seen.size() > 64) return XR_ERROR_VALIDATION_FAILURE;
    const StructureInfo* metadata = nullptr;
    for (const auto& m : structure_metadata()) if (m.type == p->type) { metadata = &m; break; }
    // OpenXR Valid Usage for Structure Pointer Chains: skip disabled and
    // unknown nodes without reading their payloads, and use the first type.
    if (!metadata || !types.insert(p->type).second) continue;
    if (*metadata->extension && !enabled(metadata->extension)) continue;
    if (!extends_structure(*metadata, XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB))
      return XR_ERROR_VALIDATION_FAILURE;
    if (p->type != XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB) {
      log::warn("xr", "Unsupported enabled foveation structure {}", metadata->name);
      return XR_ERROR_FEATURE_UNSUPPORTED;
    }
    const auto* level = reinterpret_cast<const XrFoveationLevelProfileCreateInfoFB*>(p);
    if (level->level < XR_FOVEATION_LEVEL_NONE_FB || level->level > XR_FOVEATION_LEVEL_HIGH_FB ||
        !std::isfinite(level->verticalOffset) ||
        level->dynamic < XR_FOVEATION_DYNAMIC_DISABLED_FB ||
        level->dynamic > XR_FOVEATION_DYNAMIC_LEVEL_ENABLED_FB)
      return XR_ERROR_VALIDATION_FAILURE;
    *profile = {level->level, level->verticalOffset, level->dynamic};
  }
  *out = reinterpret_cast<XrFoveationProfileFB>(profile.get());
  state().foveation.emplace(*out, std::move(profile));
  track_handle(*out, "XrFoveationProfileFB", handle);
  return XR_SUCCESS;
}
XrResult xrDestroyFoveationProfileFB(XrFoveationProfileFB profile) {
  std::lock_guard lock(state().mutex);
  if (!state().foveation.contains(profile))
    return XR_ERROR_HANDLE_INVALID;
  // Swapchains retain their selected quality state after profile destruction.
  for (auto &[h, chain] : state().swapchains)
    if (chain.profile == profile)
      chain.profile = XR_NULL_HANDLE;
  state().foveation.erase(profile);
  forget_handle(profile);
  return XR_SUCCESS;
}
XrResult xrPerfSettingsSetPerformanceLevelEXT(XrSession session, XrPerfSettingsDomainEXT domain,
                                              XrPerfSettingsLevelEXT level) {
  std::lock_guard lock(state().mutex);
  if (!enabled("XR_EXT_performance_settings"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!valid_handle(session, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (!venture::xr::valid_performance_hint(domain, level)) return XR_ERROR_VALIDATION_FAILURE;
  if (!host_xr().enabled_extensions.contains("XR_EXT_performance_settings"))
    return XR_SUCCESS;
  return host_call<PFN_xrPerfSettingsSetPerformanceLevelEXT, "xrPerfSettingsSetPerformanceLevelEXT">(host_session(session), domain, level);
}
// XR_META_performance_metrics goes to a host that has it. Quest's runtime
// always does, so without one Venture answers: the counters Quest names, the
// enabled state per session, and counters that hold no valid value (an empty
// counterFlags, which the extension allows).
namespace {
using venture::xr::kPerformanceCounters;
bool host_performance_metrics() { return host_xr().enabled_extensions.contains("XR_META_performance_metrics"); }
}  // namespace
XrResult xrEnumeratePerformanceMetricsCounterPathsMETA(XrInstance instance, std::uint32_t capacity,
                                                       std::uint32_t* count, XrPath* paths) {
  std::lock_guard lock(state().mutex);
  if (!enabled("XR_META_performance_metrics")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!valid_handle(instance, "XrInstance")) return XR_ERROR_HANDLE_INVALID;
  if (!count || (capacity && !paths)) return XR_ERROR_VALIDATION_FAILURE;
  if (host_performance_metrics())
    return host_call<PFN_xrEnumeratePerformanceMetricsCounterPathsMETA, "xrEnumeratePerformanceMetricsCounterPathsMETA">(
        instance, capacity, count, paths);
  *count = static_cast<std::uint32_t>(std::size(kPerformanceCounters));
  if (!capacity) return XR_SUCCESS;
  if (capacity < std::size(kPerformanceCounters)) return XR_ERROR_SIZE_INSUFFICIENT;
  for (std::size_t i = 0; i < std::size(kPerformanceCounters); ++i)
    if (auto result = host_call<PFN_xrStringToPath, "xrStringToPath">(instance, kPerformanceCounters[i], &paths[i]);
        XR_FAILED(result))
      return result;
  return XR_SUCCESS;
}
XrResult xrSetPerformanceMetricsStateMETA(XrSession session, const XrPerformanceMetricsStateMETA* metrics) {
  std::lock_guard lock(state().mutex);
  if (!enabled("XR_META_performance_metrics")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!valid_handle(session, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  if (!metrics || XR_FAILED(validate_struct(metrics, XR_TYPE_PERFORMANCE_METRICS_STATE_META)))
    return XR_ERROR_VALIDATION_FAILURE;
  if (host_performance_metrics())
    return host_call<PFN_xrSetPerformanceMetricsStateMETA, "xrSetPerformanceMetricsStateMETA">(host_session(session), metrics);
  state().performance_metrics[session] = metrics->enabled == XR_TRUE;
  return XR_SUCCESS;
}
XrResult xrGetPerformanceMetricsStateMETA(XrSession session, XrPerformanceMetricsStateMETA* metrics) {
  std::lock_guard lock(state().mutex);
  if (!enabled("XR_META_performance_metrics")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!valid_handle(session, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  if (!metrics || XR_FAILED(validate_struct(metrics, XR_TYPE_PERFORMANCE_METRICS_STATE_META)))
    return XR_ERROR_VALIDATION_FAILURE;
  if (host_performance_metrics())
    return host_call<PFN_xrGetPerformanceMetricsStateMETA, "xrGetPerformanceMetricsStateMETA">(host_session(session), metrics);
  auto it = state().performance_metrics.find(session);
  metrics->enabled = it != state().performance_metrics.end() && it->second ? XR_TRUE : XR_FALSE;
  return XR_SUCCESS;
}
XrResult xrQueryPerformanceMetricsCounterMETA(XrSession session, XrPath path, XrPerformanceMetricsCounterMETA* counter) {
  std::lock_guard lock(state().mutex);
  if (!enabled("XR_META_performance_metrics")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!valid_handle(session, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  if (!counter || XR_FAILED(validate_struct(counter, XR_TYPE_PERFORMANCE_METRICS_COUNTER_META)))
    return XR_ERROR_VALIDATION_FAILURE;
  if (host_performance_metrics())
    return host_call<PFN_xrQueryPerformanceMetricsCounterMETA, "xrQueryPerformanceMetricsCounterMETA">(host_session(session), path, counter);
  auto it = state().performance_metrics.find(session);
  if (it == state().performance_metrics.end() || !it->second) return XR_ERROR_VALIDATION_FAILURE;
  bool known = false;
  for (const char* name : kPerformanceCounters) {
    XrPath candidate = XR_NULL_PATH;
    if (XR_SUCCEEDED((host_call<PFN_xrStringToPath, "xrStringToPath">(host_xr().instance, name, &candidate))) &&
        candidate == path)
      known = true;
  }
  if (!known) return XR_ERROR_PATH_UNSUPPORTED;
  venture::xr::unavailable_counter(*counter);
  return XR_SUCCESS;
}
XrResult xrUpdateSwapchainFB(XrSwapchain handle, const XrSwapchainStateBaseHeaderFB *header) {
  std::lock_guard lock(state().mutex);
  auto it = state().swapchains.find(handle);
  if (it == state().swapchains.end())
    return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_swapchain_update_state"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (header && !header->next) {
    const bool vk = header->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB;
    const bool gl = header->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_OPENGL_ES_FB;
    // Reference-runtime applications use these structs with only the base
    // extension enabled. Accept the session's graphics API shape, retaining
    // strict field validation and rejecting the other graphics API's shape.
    if ((vk && !state().gles) || (gl && state().gles)) {
      XrSwapchainStateSamplerVulkanFB sampler{};
      if (vk) {
        sampler = *reinterpret_cast<const XrSwapchainStateSamplerVulkanFB*>(header);
        if (!valid_sampler(sampler)) return XR_ERROR_VALIDATION_FAILURE;
      } else if (!gles_sampler(*reinterpret_cast<const SamplerOpenGLES*>(header), sampler))
        return XR_ERROR_VALIDATION_FAILURE;
      if (gl && xr_images()) {
        auto result = xr_images()->update_sampler(it->second.textures, it->second.desc,
            *reinterpret_cast<const SamplerOpenGLES*>(header));
        if (XR_FAILED(result)) return result;
      }
      XrResult result;
      {
        std::unique_lock queue(gfx::gpu_device().queue_lock, std::defer_lock);
        if (session().uses_shared_gpu) queue.lock();
        HostQueueLock host_queue(session().uses_shared_gpu);
        result = host_queue ? (it->second.host_handle ? update_host_sampler(it->second.host_handle, sampler)
                                                    : XR_SUCCESS) : XR_ERROR_RUNTIME_FAILURE;
        if (XR_SUCCEEDED(result) && it->second.direct_handle)
          result = update_host_sampler(it->second.direct_handle, sampler);
      }
      if (XR_FAILED(result)) {
        if (gl && xr_images())
          xr_images()->update_sampler(it->second.textures, it->second.desc, it->second.sampler_gles);
        return result;
      }
      it->second.sampler_host = sampler;
      it->second.sampler_updated = true;
      if (vk) it->second.sampler_vulkan = sampler;
      else it->second.sampler_gles = *reinterpret_cast<const SamplerOpenGLES*>(header);
      return XR_SUCCESS;
    }
  }
  if (!header || header->type != XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB || header->next ||
      !enabled("XR_FB_foveation")) {
    rejected_swapchain_state("xrUpdateSwapchainFB", header);
    return XR_ERROR_VALIDATION_FAILURE;
  }
  auto f = reinterpret_cast<const XrSwapchainStateFoveationFB *>(header);
  if (f->profile && !state().foveation.contains(f->profile))
    return XR_ERROR_HANDLE_INVALID;
  if (f->flags)
    return XR_ERROR_VALIDATION_FAILURE;
  it->second.profile = f->profile;
  it->second.foveation_flags = f->flags;
  // The level Venture's foveation uses for this chain (gfx/foveation_vulkan.h);
  // it stays when the profile is destroyed. A null profile is no request.
  if (f->profile) it->second.foveation_requested = *state().foveation.at(f->profile);
  else it->second.foveation_requested = {};
  return XR_SUCCESS;
}
XrResult xrGetSwapchainStateFB(XrSwapchain handle, XrSwapchainStateBaseHeaderFB *header) {
  std::lock_guard lock(state().mutex);
  auto it = state().swapchains.find(handle);
  if (it == state().swapchains.end())
    return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_swapchain_update_state"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (header && !header->next) {
    if (header->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB && !state().gles) {
      *reinterpret_cast<XrSwapchainStateSamplerVulkanFB*>(header) = it->second.sampler_vulkan;
      return XR_SUCCESS;
    }
    if (header->type == XR_TYPE_SWAPCHAIN_STATE_SAMPLER_OPENGL_ES_FB && state().gles) {
      *reinterpret_cast<SamplerOpenGLES*>(header) = it->second.sampler_gles;
      return XR_SUCCESS;
    }
  }
  if (!header || header->type != XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB || header->next ||
      !enabled("XR_FB_foveation")) {
    rejected_swapchain_state("xrGetSwapchainStateFB", header);
    return XR_ERROR_VALIDATION_FAILURE;
  }
  auto f = reinterpret_cast<XrSwapchainStateFoveationFB *>(header);
  f->profile = it->second.profile;
  f->flags = it->second.foveation_flags;
  return XR_SUCCESS;
}
// Lock-free when instance is the live instance with the extension enabled;
// otherwise the error code from the locked handle and extension checks.
static XrResult check_timespec_instance(XrInstance instance) {
  if (instance && instance == state().timespec_instance.load(std::memory_order_acquire))
    return XR_SUCCESS;
  std::lock_guard lock(state().mutex);
  if (!valid_handle(instance, "XrInstance"))
    return XR_ERROR_HANDLE_INVALID;
  return enabled("XR_KHR_convert_timespec_time") ? XR_SUCCESS : XR_ERROR_FUNCTION_UNSUPPORTED;
}
XrResult xrConvertTimespecTimeToTimeKHR(XrInstance instance, const Timespec *ts, XrTime *out) {
  if (auto result = check_timespec_instance(instance); XR_FAILED(result))
    return result;
  if (!ts || !out || ts->nsec < 0 || ts->nsec >= 1'000'000'000 || ts->sec < 0 ||
      ts->sec > (std::numeric_limits<std::int64_t>::max() - ts->nsec) / 1'000'000'000)
    return XR_ERROR_TIME_INVALID;
  return monotonic_to_time(ts->sec * 1'000'000'000 + ts->nsec, out);
}
XrResult xrConvertTimeToTimespecTimeKHR(XrInstance instance, XrTime time, Timespec *out) {
  if (auto result = check_timespec_instance(instance); XR_FAILED(result))
    return result;
  if (!out)
    return XR_ERROR_VALIDATION_FAILURE;
  std::int64_t ns = 0;
  auto result = time_to_monotonic(time, &ns);
  if (XR_SUCCEEDED(result)) {
    out->sec = ns / 1'000'000'000;
    out->nsec = ns % 1'000'000'000;
  }
  return result;
}
} // namespace guest
} // namespace venture::hle::openxr
