// The host XR trace's view of every call to the OpenXR loader, through the
// linker: venture-runtime links with --wrap=<function> for each function here
// (VENTURE_XR_TRACE_BUILD, Linux), so any call site's reference reaches
// __wrap_<function>, which calls the loader's __real_<function> and writes the
// call to the trace (xr/host_trace.h). Calls through function pointers the
// runtime looked up itself (extensions) are not seen.
#include "xr/host_trace.h"

#include <openxr/openxr.h>

#include <cmath>
#include <cstdint>
#include <format>
#include <string>

namespace {
using namespace venture::xr;

std::uint64_t handle(auto h) { return reinterpret_cast<std::uint64_t>(h); }

bool finite_pose(const XrPosef& p) {
  const auto& q = p.orientation;
  const auto& v = p.position;
  for (float f : {q.x, q.y, q.z, q.w, v.x, v.y, v.z})
    if (!std::isfinite(f)) return false;
  const float length = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
  return std::fabs(length - 1.0f) < 0.02f;
}

std::string pose_text(const XrPosef& p, std::string& bad) {
  if (!finite_pose(p)) bad += " pose";
  return std::format("pos=({:.3f},{:.3f},{:.3f}) rot=({:.3f},{:.3f},{:.3f},{:.3f})", p.position.x, p.position.y,
                     p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w);
}

std::string sub_image_text(const XrSwapchainSubImage& s, std::string& bad) {
  const auto& r = s.imageRect;
  if (r.extent.width <= 0 || r.extent.height <= 0) bad += " rect";
  if (const auto problem = host_trace::swapchain_problem(handle(s.swapchain)); !problem.empty())
    bad += std::format(" ({} {:#x})", problem, handle(s.swapchain));
  return std::format("sc={:#x} rect={},{} {}x{} slice={}", handle(s.swapchain), r.offset.x, r.offset.y, r.extent.width,
                     r.extent.height, s.imageArrayIndex);
}

// The structures chained to a layer (depth, color scale, settings...), by type number.
std::string chain_text(const void* next) {
  std::string out;
  for (auto* s = static_cast<const XrBaseInStructure*>(next); s && out.size() < 120; s = s->next)
    out += std::format("{}{}", out.empty() ? " next=" : ",", int(s->type));
  return out;
}

std::string layer_text(const XrCompositionLayerBaseHeader* layer, std::string& bad) {
  if (!layer) {
    bad += " null-layer";
    return "null";
  }
  const auto common = std::format("space={:#x} flags={:#x}{}", handle(layer->space), layer->layerFlags,
                                  chain_text(layer->next));
  switch (layer->type) {
  case XR_TYPE_COMPOSITION_LAYER_PROJECTION: {
    const auto* p = reinterpret_cast<const XrCompositionLayerProjection*>(layer);
    std::string out = std::format("projection {} views={}", common, p->viewCount);
    for (std::uint32_t i = 0; i < p->viewCount && p->views; ++i) {
      const auto& v = p->views[i];
      out += std::format(" [{} {} fov=({:.3f},{:.3f},{:.3f},{:.3f}){}]", sub_image_text(v.subImage, bad),
                         pose_text(v.pose, bad), v.fov.angleLeft, v.fov.angleRight, v.fov.angleUp, v.fov.angleDown,
                         chain_text(v.next));
      if (!std::isfinite(v.fov.angleLeft) || !std::isfinite(v.fov.angleRight) || !std::isfinite(v.fov.angleUp) ||
          !std::isfinite(v.fov.angleDown) || v.fov.angleLeft >= v.fov.angleRight || v.fov.angleDown >= v.fov.angleUp)
        bad += " fov";
    }
    if (p->viewCount && !p->views) bad += " no-views";
    return out;
  }
  case XR_TYPE_COMPOSITION_LAYER_QUAD: {
    const auto* q = reinterpret_cast<const XrCompositionLayerQuad*>(layer);
    if (!std::isfinite(q->size.width) || !std::isfinite(q->size.height) || q->size.width <= 0 || q->size.height <= 0)
      bad += " size";
    return std::format("quad {} eye={} {} {} size={:.3f}x{:.3f}", common, int(q->eyeVisibility),
                       sub_image_text(q->subImage, bad), pose_text(q->pose, bad), q->size.width, q->size.height);
  }
  case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR: {
    const auto* c = reinterpret_cast<const XrCompositionLayerCylinderKHR*>(layer);
    if (!std::isfinite(c->radius) || c->radius <= 0 || !std::isfinite(c->centralAngle) || c->centralAngle <= 0 ||
        !std::isfinite(c->aspectRatio) || c->aspectRatio <= 0)
      bad += " shape";
    return std::format("cylinder {} eye={} {} {} radius={:.3f} angle={:.3f} aspect={:.3f}", common,
                       int(c->eyeVisibility), sub_image_text(c->subImage, bad), pose_text(c->pose, bad), c->radius,
                       c->centralAngle, c->aspectRatio);
  }
  case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR: {
    const auto* e = reinterpret_cast<const XrCompositionLayerEquirect2KHR*>(layer);
    return std::format("equirect2 {} eye={} {} {} radius={:.3f}", common, int(e->eyeVisibility),
                       sub_image_text(e->subImage, bad), pose_text(e->pose, bad), e->radius);
  }
  case XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR: {
    const auto* e = reinterpret_cast<const XrCompositionLayerEquirectKHR*>(layer);
    return std::format("equirect {} eye={} {} {} radius={:.3f}", common, int(e->eyeVisibility),
                       sub_image_text(e->subImage, bad), pose_text(e->pose, bad), e->radius);
  }
  case XR_TYPE_COMPOSITION_LAYER_CUBE_KHR: {
    const auto* c = reinterpret_cast<const XrCompositionLayerCubeKHR*>(layer);
    if (const auto problem = host_trace::swapchain_problem(handle(c->swapchain)); !problem.empty())
      bad += std::format(" ({} {:#x})", problem, handle(c->swapchain));
    return std::format("cube {} eye={} sc={:#x} slice={}", common, int(c->eyeVisibility), handle(c->swapchain),
                       c->imageArrayIndex);
  }
  default:
    return std::format("type {} {}", int(layer->type), common);
  }
}

const char* state_name(XrSessionState s) {
  switch (s) {
  case XR_SESSION_STATE_IDLE: return "IDLE";
  case XR_SESSION_STATE_READY: return "READY";
  case XR_SESSION_STATE_SYNCHRONIZED: return "SYNCHRONIZED";
  case XR_SESSION_STATE_VISIBLE: return "VISIBLE";
  case XR_SESSION_STATE_FOCUSED: return "FOCUSED";
  case XR_SESSION_STATE_STOPPING: return "STOPPING";
  case XR_SESSION_STATE_LOSS_PENDING: return "LOSS_PENDING";
  case XR_SESSION_STATE_EXITING: return "EXITING";
  default: return "UNKNOWN";
  }
}

std::string event_text(const XrEventDataBuffer* e) {
  switch (e->type) {
  case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
    const auto* s = reinterpret_cast<const XrEventDataSessionStateChanged*>(e);
    return std::format("EVENT session_state={} session={:#x} time={}", state_name(s->state), handle(s->session),
                       s->time);
  }
  case XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED:
    return std::format("EVENT interaction_profile_changed session={:#x}",
                       handle(reinterpret_cast<const XrEventDataInteractionProfileChanged*>(e)->session));
  case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING: {
    const auto* r = reinterpret_cast<const XrEventDataReferenceSpaceChangePending*>(e);
    return std::format("EVENT reference_space_change space_type={} pose_valid={} time={}", int(r->referenceSpaceType),
                       int(r->poseValid), r->changeTime);
  }
  case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
    return std::format("EVENT instance_loss_pending time={}",
                       reinterpret_cast<const XrEventDataInstanceLossPending*>(e)->lossTime);
  case XR_TYPE_EVENT_DATA_EVENTS_LOST:
    return std::format("EVENT events_lost count={}", reinterpret_cast<const XrEventDataEventsLost*>(e)->lostEventCount);
  default:
    return std::format("EVENT type={}", int(e->type));
  }
}

// One wrapped call: times it, marks it in progress for the stall check, and
// writes it with `detail` (built after the call returns).
template <class Call, class Detail> XrResult traced(const char* name, bool quiet, Call&& call, Detail&& detail) {
  if (!host_trace::enabled()) return call();
  const auto begin = host_trace::now();
  const int slot = host_trace::started(name, begin);
  const XrResult result = call();
  const auto end = host_trace::now();
  host_trace::finished(slot);
  if (quiet) host_trace::quiet_call(name, result, begin, end);
  else host_trace::call(name, result, begin, end, detail(result));
  return result;
}
auto none = [](XrResult) { return std::string(); };
}  // namespace

extern "C" {
XrResult __real_xrCreateInstance(const XrInstanceCreateInfo*, XrInstance*);
XrResult __wrap_xrCreateInstance(const XrInstanceCreateInfo* info, XrInstance* out) {
  return traced("xrCreateInstance", false, [&] { return __real_xrCreateInstance(info, out); }, [&](XrResult r) {
    std::string extensions;
    for (std::uint32_t i = 0; info && i < info->enabledExtensionCount; ++i)
      extensions += std::string(i ? "," : "") + info->enabledExtensionNames[i];
    return std::format("instance={:#x} extensions={}", XR_SUCCEEDED(r) && out ? handle(*out) : 0, extensions);
  });
}
XrResult __real_xrDestroyInstance(XrInstance);
XrResult __wrap_xrDestroyInstance(XrInstance instance) {
  return traced("xrDestroyInstance", false, [&] { return __real_xrDestroyInstance(instance); },
                [&](XrResult) { return std::format("instance={:#x}", handle(instance)); });
}
XrResult __real_xrCreateSession(XrInstance, const XrSessionCreateInfo*, XrSession*);
XrResult __wrap_xrCreateSession(XrInstance instance, const XrSessionCreateInfo* info, XrSession* out) {
  return traced("xrCreateSession", false, [&] { return __real_xrCreateSession(instance, info, out); },
                [&](XrResult r) {
                  return std::format("session={:#x}{}", XR_SUCCEEDED(r) && out ? handle(*out) : 0,
                                     info ? chain_text(info->next) : std::string());
                });
}
XrResult __real_xrDestroySession(XrSession);
XrResult __wrap_xrDestroySession(XrSession session) {
  return traced("xrDestroySession", false, [&] { return __real_xrDestroySession(session); },
                [&](XrResult) { return std::format("session={:#x}", handle(session)); });
}
XrResult __real_xrBeginSession(XrSession, const XrSessionBeginInfo*);
XrResult __wrap_xrBeginSession(XrSession session, const XrSessionBeginInfo* info) {
  return traced("xrBeginSession", false, [&] { return __real_xrBeginSession(session, info); }, [&](XrResult) {
    return std::format("session={:#x} view_configuration={}", handle(session),
                       info ? int(info->primaryViewConfigurationType) : -1);
  });
}
XrResult __real_xrEndSession(XrSession);
XrResult __wrap_xrEndSession(XrSession session) {
  return traced("xrEndSession", false, [&] { return __real_xrEndSession(session); },
                [&](XrResult) { return std::format("session={:#x}", handle(session)); });
}
XrResult __real_xrRequestExitSession(XrSession);
XrResult __wrap_xrRequestExitSession(XrSession session) {
  return traced("xrRequestExitSession", false, [&] { return __real_xrRequestExitSession(session); },
                [&](XrResult) { return std::format("session={:#x}", handle(session)); });
}
XrResult __real_xrPollEvent(XrInstance, XrEventDataBuffer*);
XrResult __wrap_xrPollEvent(XrInstance instance, XrEventDataBuffer* buffer) {
  if (!host_trace::enabled()) return __real_xrPollEvent(instance, buffer);
  const auto begin = host_trace::now();
  const auto result = __real_xrPollEvent(instance, buffer);
  const auto end = host_trace::now();
  // An empty queue, asked every frame, is only counted.
  if (result == XR_EVENT_UNAVAILABLE) host_trace::quiet_call("xrPollEvent(empty)", 0, begin, end);
  else host_trace::call("xrPollEvent", result, begin, end, result == XR_SUCCESS && buffer ? event_text(buffer) : "");
  return result;
}
XrResult __real_xrWaitFrame(XrSession, const XrFrameWaitInfo*, XrFrameState*);
XrResult __wrap_xrWaitFrame(XrSession session, const XrFrameWaitInfo* info, XrFrameState* state) {
  return traced("xrWaitFrame", false, [&] { return __real_xrWaitFrame(session, info, state); }, [&](XrResult r) {
    if (!XR_SUCCEEDED(r) || !state) return std::format("session={:#x}", handle(session));
    return std::format("session={:#x} predicted={} period={} render={}", handle(session), state->predictedDisplayTime,
                       state->predictedDisplayPeriod, int(state->shouldRender));
  });
}
XrResult __real_xrBeginFrame(XrSession, const XrFrameBeginInfo*);
XrResult __wrap_xrBeginFrame(XrSession session, const XrFrameBeginInfo* info) {
  return traced("xrBeginFrame", false, [&] { return __real_xrBeginFrame(session, info); },
                [&](XrResult) { return std::format("session={:#x}", handle(session)); });
}
XrResult __real_xrEndFrame(XrSession, const XrFrameEndInfo*);
XrResult __wrap_xrEndFrame(XrSession session, const XrFrameEndInfo* info) {
  // Described before the call: the layers are the caller's and stay valid, but
  // the swapchain checks must see the state the runtime was given.
  std::string text, bad;
  if (host_trace::enabled() && info) {
    text = std::format("session={:#x} display={} blend={} layers={}{}", handle(session), info->displayTime,
                       int(info->environmentBlendMode), info->layerCount, chain_text(info->next));
    for (std::uint32_t i = 0; i < info->layerCount && info->layers; ++i)
      text += std::format(" | L{} {}", i, layer_text(info->layers[i], bad));
    if (info->layerCount && !info->layers) bad += " no-layers";
    if (!bad.empty()) text = "BAD(" + bad.substr(1) + ") " + text;
  }
  return traced("xrEndFrame", false, [&] { return __real_xrEndFrame(session, info); },
                [&](XrResult) { return text; });
}
XrResult __real_xrCreateSwapchain(XrSession, const XrSwapchainCreateInfo*, XrSwapchain*);
XrResult __wrap_xrCreateSwapchain(XrSession session, const XrSwapchainCreateInfo* info, XrSwapchain* out) {
  return traced("xrCreateSwapchain", false, [&] { return __real_xrCreateSwapchain(session, info, out); },
                [&](XrResult r) {
                  if (!info) return std::string("no info");
                  auto text = std::format("format={} {}x{} samples={} faces={} slices={} mips={} usage={:#x} "
                                          "flags={:#x}{}",
                                          info->format, info->width, info->height, info->sampleCount, info->faceCount,
                                          info->arraySize, info->mipCount, info->usageFlags, info->createFlags,
                                          chain_text(info->next));
                  if (XR_SUCCEEDED(r) && out) host_trace::swapchain_created(handle(*out), text);
                  return std::format("sc={:#x} {}", XR_SUCCEEDED(r) && out ? handle(*out) : 0, text);
                });
}
XrResult __real_xrDestroySwapchain(XrSwapchain);
XrResult __wrap_xrDestroySwapchain(XrSwapchain swapchain) {
  return traced("xrDestroySwapchain", false, [&] { return __real_xrDestroySwapchain(swapchain); }, [&](XrResult r) {
    if (XR_SUCCEEDED(r)) host_trace::swapchain_destroyed(handle(swapchain));
    return std::format("sc={:#x}", handle(swapchain));
  });
}
XrResult __real_xrEnumerateSwapchainImages(XrSwapchain, uint32_t, uint32_t*, XrSwapchainImageBaseHeader*);
XrResult __wrap_xrEnumerateSwapchainImages(XrSwapchain swapchain, uint32_t capacity, uint32_t* count,
                                           XrSwapchainImageBaseHeader* images) {
  return traced("xrEnumerateSwapchainImages", false,
                [&] { return __real_xrEnumerateSwapchainImages(swapchain, capacity, count, images); },
                [&](XrResult) {
                  return std::format("sc={:#x} capacity={} count={}", handle(swapchain), capacity, count ? *count : 0);
                });
}
XrResult __real_xrAcquireSwapchainImage(XrSwapchain, const XrSwapchainImageAcquireInfo*, uint32_t*);
XrResult __wrap_xrAcquireSwapchainImage(XrSwapchain swapchain, const XrSwapchainImageAcquireInfo* info,
                                        uint32_t* index) {
  return traced("xrAcquireSwapchainImage", false,
                [&] { return __real_xrAcquireSwapchainImage(swapchain, info, index); }, [&](XrResult r) {
                  return std::format("sc={:#x} index={}", handle(swapchain),
                                     XR_SUCCEEDED(r) && index ? int(*index) : -1);
                });
}
XrResult __real_xrWaitSwapchainImage(XrSwapchain, const XrSwapchainImageWaitInfo*);
XrResult __wrap_xrWaitSwapchainImage(XrSwapchain swapchain, const XrSwapchainImageWaitInfo* info) {
  return traced("xrWaitSwapchainImage", false, [&] { return __real_xrWaitSwapchainImage(swapchain, info); },
                [&](XrResult) {
                  return std::format("sc={:#x} timeout={}", handle(swapchain), info ? info->timeout : 0);
                });
}
XrResult __real_xrReleaseSwapchainImage(XrSwapchain, const XrSwapchainImageReleaseInfo*);
XrResult __wrap_xrReleaseSwapchainImage(XrSwapchain swapchain, const XrSwapchainImageReleaseInfo* info) {
  return traced("xrReleaseSwapchainImage", false, [&] { return __real_xrReleaseSwapchainImage(swapchain, info); },
                [&](XrResult r) {
                  if (XR_SUCCEEDED(r)) host_trace::swapchain_released(handle(swapchain));
                  return std::format("sc={:#x}", handle(swapchain));
                });
}
XrResult __real_xrCreateReferenceSpace(XrSession, const XrReferenceSpaceCreateInfo*, XrSpace*);
XrResult __wrap_xrCreateReferenceSpace(XrSession session, const XrReferenceSpaceCreateInfo* info, XrSpace* out) {
  return traced("xrCreateReferenceSpace", false, [&] { return __real_xrCreateReferenceSpace(session, info, out); },
                [&](XrResult r) {
                  std::string bad;
                  auto text = std::format("space={:#x} type={} {}", XR_SUCCEEDED(r) && out ? handle(*out) : 0,
                                          info ? int(info->referenceSpaceType) : -1,
                                          info ? pose_text(info->poseInReferenceSpace, bad) : std::string());
                  return bad.empty() ? text : "BAD(pose) " + text;
                });
}
XrResult __real_xrCreateActionSpace(XrSession, const XrActionSpaceCreateInfo*, XrSpace*);
XrResult __wrap_xrCreateActionSpace(XrSession session, const XrActionSpaceCreateInfo* info, XrSpace* out) {
  return traced("xrCreateActionSpace", false, [&] { return __real_xrCreateActionSpace(session, info, out); },
                [&](XrResult r) {
                  return std::format("space={:#x} subaction={}", XR_SUCCEEDED(r) && out ? handle(*out) : 0,
                                     info ? info->subactionPath : 0);
                });
}
XrResult __real_xrDestroySpace(XrSpace);
XrResult __wrap_xrDestroySpace(XrSpace space) {
  return traced("xrDestroySpace", false, [&] { return __real_xrDestroySpace(space); },
                [&](XrResult) { return std::format("space={:#x}", handle(space)); });
}
XrResult __real_xrAttachSessionActionSets(XrSession, const XrSessionActionSetsAttachInfo*);
XrResult __wrap_xrAttachSessionActionSets(XrSession session, const XrSessionActionSetsAttachInfo* info) {
  return traced("xrAttachSessionActionSets", false, [&] { return __real_xrAttachSessionActionSets(session, info); },
                [&](XrResult) { return std::format("sets={}", info ? info->countActionSets : 0); });
}
XrResult __real_xrSuggestInteractionProfileBindings(XrInstance, const XrInteractionProfileSuggestedBinding*);
XrResult __wrap_xrSuggestInteractionProfileBindings(XrInstance instance,
                                                    const XrInteractionProfileSuggestedBinding* info) {
  return traced("xrSuggestInteractionProfileBindings", false,
                [&] { return __real_xrSuggestInteractionProfileBindings(instance, info); }, [&](XrResult) {
                  return std::format("profile={} bindings={}", info ? info->interactionProfile : 0,
                                     info ? info->countSuggestedBindings : 0);
                });
}

// Frequent calls: counted once a second, written only when they fail.
XrResult __real_xrLocateViews(XrSession, const XrViewLocateInfo*, XrViewState*, uint32_t, uint32_t*, XrView*);
XrResult __wrap_xrLocateViews(XrSession session, const XrViewLocateInfo* info, XrViewState* state, uint32_t capacity,
                              uint32_t* count, XrView* views) {
  return traced("xrLocateViews", true,
                [&] { return __real_xrLocateViews(session, info, state, capacity, count, views); }, none);
}
XrResult __real_xrLocateSpace(XrSpace, XrSpace, XrTime, XrSpaceLocation*);
XrResult __wrap_xrLocateSpace(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* location) {
  return traced("xrLocateSpace", true, [&] { return __real_xrLocateSpace(space, base, time, location); }, none);
}
XrResult __real_xrSyncActions(XrSession, const XrActionsSyncInfo*);
XrResult __wrap_xrSyncActions(XrSession session, const XrActionsSyncInfo* info) {
  return traced("xrSyncActions", true, [&] { return __real_xrSyncActions(session, info); }, none);
}
XrResult __real_xrGetActionStateBoolean(XrSession, const XrActionStateGetInfo*, XrActionStateBoolean*);
XrResult __wrap_xrGetActionStateBoolean(XrSession session, const XrActionStateGetInfo* info,
                                        XrActionStateBoolean* state) {
  return traced("xrGetActionStateBoolean", true, [&] { return __real_xrGetActionStateBoolean(session, info, state); },
                none);
}
XrResult __real_xrGetActionStateFloat(XrSession, const XrActionStateGetInfo*, XrActionStateFloat*);
XrResult __wrap_xrGetActionStateFloat(XrSession session, const XrActionStateGetInfo* info, XrActionStateFloat* state) {
  return traced("xrGetActionStateFloat", true, [&] { return __real_xrGetActionStateFloat(session, info, state); },
                none);
}
XrResult __real_xrGetActionStateVector2f(XrSession, const XrActionStateGetInfo*, XrActionStateVector2f*);
XrResult __wrap_xrGetActionStateVector2f(XrSession session, const XrActionStateGetInfo* info,
                                         XrActionStateVector2f* state) {
  return traced("xrGetActionStateVector2f", true,
                [&] { return __real_xrGetActionStateVector2f(session, info, state); }, none);
}
XrResult __real_xrGetActionStatePose(XrSession, const XrActionStateGetInfo*, XrActionStatePose*);
XrResult __wrap_xrGetActionStatePose(XrSession session, const XrActionStateGetInfo* info, XrActionStatePose* state) {
  return traced("xrGetActionStatePose", true, [&] { return __real_xrGetActionStatePose(session, info, state); },
                none);
}
XrResult __real_xrApplyHapticFeedback(XrSession, const XrHapticActionInfo*, const XrHapticBaseHeader*);
XrResult __wrap_xrApplyHapticFeedback(XrSession session, const XrHapticActionInfo* info,
                                      const XrHapticBaseHeader* haptic) {
  return traced("xrApplyHapticFeedback", true, [&] { return __real_xrApplyHapticFeedback(session, info, haptic); },
                none);
}
XrResult __real_xrGetCurrentInteractionProfile(XrSession, XrPath, XrInteractionProfileState*);
XrResult __wrap_xrGetCurrentInteractionProfile(XrSession session, XrPath user, XrInteractionProfileState* state) {
  return traced("xrGetCurrentInteractionProfile", true,
                [&] { return __real_xrGetCurrentInteractionProfile(session, user, state); }, none);
}
}  // extern "C"
