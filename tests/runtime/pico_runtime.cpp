// SPDX-License-Identifier: GPL-3.0-or-later
// A synthetic PICO provider. Game callbacks use the layer's OpenXR entry
// points, while provider tests can call the scene implementation directly.
#include "pico_runtime.h"
#include "quest_layer/surface.h"
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <limits>
#include <set>
#include <string_view>
#include <vector>

namespace pico_test {
using namespace venture::quest_layer;
Host host;

namespace {
const auto snapshot = reinterpret_cast<XrSenseDataSnapshotBD>(std::uintptr_t{44});
const auto starting = reinterpret_cast<XrFutureEXT>(std::uintptr_t{1});
const auto querying = reinterpret_cast<XrFutureEXT>(std::uintptr_t{2});
const auto capturing = reinterpret_cast<XrFutureEXT>(std::uintptr_t{3});

XrResult XRAPI_CALL create_space(XrSession s, const XrReferenceSpaceCreateInfo* info, XrSpace* space) {
  CHECK(s == session);
  CHECK(info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL);
  *space = reinterpret_cast<XrSpace>(++host.space);
  return XR_SUCCESS;
}
XrResult XRAPI_CALL destroy_space(XrSpace) { return XR_SUCCESS; }

XrResult XRAPI_CALL create(XrSession s, const XrSenseDataProviderCreateInfoBD* info, XrSenseDataProviderBD* out) {
  CHECK(s == session);
  host.mesh = info->providerType == XR_SENSE_DATA_PROVIDER_TYPE_MESH_BD;
  if (host.mesh) {
    REQUIRE(info->next != nullptr);
    CHECK(static_cast<const XrSenseDataProviderCreateInfoSpatialMeshBD*>(info->next)->type ==
          XR_TYPE_SENSE_DATA_PROVIDER_CREATE_INFO_SPATIAL_MESH_BD);
  } else {
    CHECK(info->providerType == XR_SENSE_DATA_PROVIDER_TYPE_SCENE_BD);
    CHECK(info->next == nullptr);
  }
  *out = provider;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL state(XrSenseDataProviderBD p, XrSenseDataProviderStateBD* out) {
  CHECK(p == provider);
  *out = host.state;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL start(XrSenseDataProviderBD p, const XrSenseDataProviderStartInfoBD*, XrFutureEXT* future) {
  CHECK(p == provider);
  ++host.starts;
  *future = starting;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL started(XrSession s, XrFutureEXT future, XrFutureCompletionEXT* done) {
  CHECK(s == session);
  CHECK(future == starting);
  done->futureResult = host.allowed;
  if (host.allowed == XR_SUCCESS) host.state = XR_SENSE_DATA_PROVIDER_STATE_RUNNING_BD;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL query(XrSenseDataProviderBD p, const XrSenseDataQueryInfoBD*, XrFutureEXT* future) {
  CHECK(p == provider);
  CHECK(host.state == XR_SENSE_DATA_PROVIDER_STATE_RUNNING_BD);
  ++host.queries;
  *future = querying;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL queried(XrSenseDataProviderBD p, XrFutureEXT future, XrSenseDataQueryCompletionBD* done) {
  CHECK(p == provider);
  CHECK(future == querying);
  done->futureResult = host.query_result;
  if (host.query_result == XR_SUCCESS) done->snapshot = snapshot;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL capture(XrSenseDataProviderBD p, const XrSceneCaptureInfoBD*, XrFutureEXT* future) {
  CHECK(p == provider);
  CHECK(host.state == XR_SENSE_DATA_PROVIDER_STATE_RUNNING_BD);
  ++host.captures;
  *future = capturing;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL captured(XrSenseDataProviderBD p, XrFutureEXT future, XrFutureCompletionEXT* done) {
  CHECK(p == provider);
  CHECK(future == capturing);
  done->futureResult = XR_ERROR_SCENE_CAPTURE_FAILURE_BD;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL poll(XrInstance owner, const XrFuturePollInfoEXT*, XrFuturePollResultEXT* out) {
  CHECK(owner == instance);
  out->state = ++host.polls % 2 ? XR_FUTURE_STATE_PENDING_EXT : XR_FUTURE_STATE_READY_EXT;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL cancel(XrInstance owner, const XrFutureCancelInfoEXT*) {
  CHECK(owner == instance);
  ++host.cancels;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL stop(XrSenseDataProviderBD) {
  ++host.stops;
  if (host.stop_fails) return XR_ERROR_RUNTIME_FAILURE;
  host.state = XR_SENSE_DATA_PROVIDER_STATE_STOPPED_BD;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL destroy(XrSenseDataProviderBD) {
  ++host.destroys;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL release(XrSenseDataSnapshotBD data) {
  CHECK(data == snapshot);
  ++host.releases;
  return XR_SUCCESS;
}

// Exercise the actual layer negotiation as well as the provider below. A
// headset will reject instance creation if even one Quest-only name leaks
// through. The game may already have enabled a dependency such as EXT_future.
auto native_extensions() {
  std::vector<const char*> names{"XR_EXT_future", "XR_BD_spatial_sensing", "XR_BD_spatial_scene",
                                  "XR_BD_spatial_mesh", "XR_FB_passthrough", "XR_KHR_composition_layer_depth",
                                  "XR_FB_space_warp", "XR_KHR_vulkan_enable", "XR_FB_swapchain_update_state",
                                  "XR_FB_swapchain_update_state_vulkan", "XR_KHR_opengl_es_enable",
                                  "XR_FB_composition_layer_image_layout", "XR_KHR_composition_layer_cylinder",
                                  "XR_KHR_composition_layer_equirect", "XR_KHR_composition_layer_equirect2"};
  if (host.surface || host.hands) names.push_back("XR_BD_controller_interaction");
  if (host.partial_graphics) {
    names.push_back("XR_FB_foveation");
    names.push_back("XR_FB_foveation_configuration");
    names.push_back("XR_FB_foveation_vulkan");
    names.push_back("XR_META_foveation_eye_tracked");
    names.push_back("XR_KHR_vulkan_enable2");
    names.push_back("XR_FB_swapchain_update_state_opengl_es");
    names.push_back("XR_FB_swapchain_update_state_android_surface");
  }
  if (host.hands) {
    names.push_back("XR_EXT_hand_tracking");
    if (host.native_aim) names.push_back("XR_FB_hand_tracking_aim");
    if (host.interaction) names.push_back("XR_EXT_hand_interaction");
  }
  if (host.surface) {
    names.push_back("XR_KHR_android_surface_swapchain");
    if (host.native_hints) names.push_back("XR_FB_android_surface_swapchain_create");
  }
  return names;
}

XrResult XRAPI_CALL list_extensions(const char*, std::uint32_t capacity, std::uint32_t* count,
                                   XrExtensionProperties* out) {
  const auto native_names = native_extensions();
  *count = static_cast<std::uint32_t>(native_names.size());
  if (!capacity) return XR_SUCCESS;
  if (capacity < *count) return XR_ERROR_SIZE_INSUFFICIENT;
  for (std::uint32_t i = 0; i < *count; ++i) {
    std::memcpy(out[i].extensionName, native_names[i], std::strlen(native_names[i]) + 1);
    out[i].extensionVersion = 1;
  }
  return XR_SUCCESS;
}
XrResult XRAPI_CALL create_instance(const XrInstanceCreateInfo* info, const XrApiLayerCreateInfo*, XrInstance* out) {
  const auto native_names = native_extensions();
  std::set<std::string_view> native(native_names.begin(), native_names.end());
  std::set<std::string_view> requested;
  for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
    const auto* name = info->enabledExtensionNames[i];
    if (!native.contains(name)) return XR_ERROR_EXTENSION_NOT_PRESENT;
    if (!requested.insert(name).second) return XR_ERROR_VALIDATION_FAILURE;
  }
  // It accepts the advertised extension during creation, then fails
  // when the game asks for the property. Retain the other dependencies.
  if (host.ultra || !host.request_eye_foveation) {
    native.erase("XR_META_foveation_eye_tracked");
    CHECK(requested.erase("XR_META_foveation_eye_tracked") == 0);
  }
  if (host.partial_graphics && requested != native) return XR_ERROR_EXTENSION_DEPENDENCY_NOT_ENABLED;
  CHECK(requested == native);
  *out = instance;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL create_session(XrInstance, const XrSessionCreateInfo*, XrSession* out) {
  *out = session;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL properties(XrInstance, XrInstanceProperties* out) {
  std::memcpy(out->runtimeName, host.runtime_name, std::strlen(host.runtime_name) + 1);
  return XR_SUCCESS;
}
XrResult XRAPI_CALL system_properties(XrInstance, XrSystemId, XrSystemProperties* out) {
  if (!out) return XR_ERROR_VALIDATION_FAILURE;
  for (auto* item = static_cast<XrBaseOutStructure*>(out->next); item; item = item->next) {
    if (item->type == XR_TYPE_SYSTEM_FOVEATION_EYE_TRACKED_PROPERTIES_META) {
      host.saw_eye_foveation = true;
      if (host.ultra || !host.request_eye_foveation) return XR_ERROR_RUNTIME_FAILURE;
      reinterpret_cast<XrSystemFoveationEyeTrackedPropertiesMETA*>(item)->supportsFoveationEyeTracked = XR_TRUE;
    }
    if (item->type == XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT)
      reinterpret_cast<XrSystemHandTrackingPropertiesEXT*>(item)->supportsHandTracking = XR_TRUE;
  }
  return host.system_result;
}
XrResult XRAPI_CALL eye_state(XrSession, XrFoveationEyeTrackedStateMETA*) {
  CHECK_FALSE(host.ultra);
  return XR_SUCCESS;
}
XrResult XRAPI_CALL create_profile(XrSession, const XrFoveationProfileCreateInfoFB* info, XrFoveationProfileFB* out) {
  const auto* level = static_cast<const XrFoveationLevelProfileCreateInfoFB*>(info->next);
  REQUIRE(level);
  CHECK(level->type == XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB);
  CHECK(level->level == XR_FOVEATION_LEVEL_HIGH_FB);
  CHECK(level->verticalOffset == 0.25f);
  CHECK((level->next != nullptr) == !host.ultra);
  *out = reinterpret_cast<XrFoveationProfileFB>(std::uintptr_t{121});
  return XR_SUCCESS;
}
XrResult XRAPI_CALL view_properties(XrInstance, XrSystemId, XrViewConfigurationType type,
                                    XrViewConfigurationProperties* out) {
  CHECK(type == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO);
  out->viewConfigurationType = type;
  out->fovMutable = host.mutable_fov;
  return XR_SUCCESS;
}
const auto camera = reinterpret_cast<XrPassthroughLayerFB>(std::uintptr_t{89});
XrResult XRAPI_CALL create_camera(XrSession, const XrPassthroughLayerCreateInfoFB*, XrPassthroughLayerFB* out) {
  *out = camera;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL destroy_camera(XrPassthroughLayerFB layer) {
  return layer == camera ? XR_SUCCESS : XR_ERROR_HANDLE_INVALID;
}
XrResult XRAPI_CALL style_camera(XrPassthroughLayerFB layer, const XrPassthroughStyleFB*) {
  ++host.styles;
  return layer == camera ? host.style_result : XR_ERROR_HANDLE_INVALID;
}
XrResult XRAPI_CALL no_events(XrInstance, XrEventDataBuffer*) { return XR_EVENT_UNAVAILABLE; }
XrResult XRAPI_CALL destroy_session(XrSession) { return XR_SUCCESS; }
XrResult XRAPI_CALL destroy_instance(XrInstance) { return XR_SUCCESS; }
XrResult XRAPI_CALL no_wait(XrSession, const XrFrameWaitInfo*, XrFrameState*) { return XR_ERROR_SESSION_NOT_RUNNING; }
const auto eye_chain = reinterpret_cast<XrSwapchain>(std::uintptr_t{90});
const auto aux_chain = reinterpret_cast<XrSwapchain>(std::uintptr_t{91});
XrResult XRAPI_CALL create_chain(XrSession, const XrSwapchainCreateInfo* info, XrSwapchain* out) {
  *out = info->width == 6528 ? eye_chain : aux_chain;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL destroy_chain(XrSwapchain) { return XR_SUCCESS; }
const auto layer_set = reinterpret_cast<XrActionSet>(std::uintptr_t{94});
const auto ray = reinterpret_cast<XrAction>(std::uintptr_t{96});
const auto pinch = reinterpret_cast<XrAction>(std::uintptr_t{97});
XrResult XRAPI_CALL input_path(XrInstance, const char* text, XrPath* out) {
  constexpr std::string_view paths[]{"/interaction_profiles/ext/hand_interaction_ext",
                                     "/user/hand/left", "/user/hand/right",
                                     "/user/hand/left/input/aim/pose", "/user/hand/left/input/pinch_ext/value",
                                     "/user/hand/right/input/aim/pose", "/user/hand/right/input/pinch_ext/value"};
  const auto found = std::ranges::find(paths, text);
  if (found == std::end(paths)) return XR_ERROR_PATH_UNSUPPORTED;
  *out = 1 + (found - paths);
  return XR_SUCCESS;
}
XrResult XRAPI_CALL input_set(XrInstance, const XrActionSetCreateInfo*, XrActionSet* out) {
  *out = layer_set;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL input_destroy(XrActionSet set) {
  CHECK(set == layer_set);
  ++host.failed_sets;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL input_action(XrActionSet set, const XrActionCreateInfo* info, XrAction* out) {
  CHECK(set == layer_set);
  REQUIRE(info->countSubactionPaths == 2);
  CHECK(info->subactionPaths[0] == 2);
  CHECK(info->subactionPaths[1] == 3);
  *out = info->actionType == XR_ACTION_TYPE_POSE_INPUT ? ray : pinch;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL input_suggest(XrInstance, const XrInteractionProfileSuggestedBinding* info) {
  ++host.suggestions;
  CHECK(info->interactionProfile == 1);
  REQUIRE(info->countSuggestedBindings == 4);
  for (unsigned i = 0; i < 4; ++i) {
    CHECK(info->suggestedBindings[i].binding == 4 + i);
    CHECK(info->suggestedBindings[i].action == (i % 2 ? pinch : ray));
  }
  return host.reject_profile ? XR_ERROR_PATH_UNSUPPORTED : XR_SUCCESS;
}
XrResult XRAPI_CALL input_attach(XrSession, const XrSessionActionSetsAttachInfo* info) {
  CHECK(info->actionSets[0] == game_set);
  if (info->countActionSets == 2) {
    CHECK(info->actionSets[1] == layer_set);
    if (host.reject_attach) return XR_ERROR_LIMIT_REACHED;
    if (host.deny_attach) return XR_ERROR_PERMISSION_INSUFFICIENT;
  } else CHECK(info->countActionSets == 1);
  return XR_SUCCESS;
}
XrResult XRAPI_CALL input_sync(XrSession, const XrActionsSyncInfo* info) {
  CHECK(info->activeActionSets[0].actionSet == game_set);
  if (info->countActiveActionSets == 2) {
    CHECK(info->activeActionSets[1].actionSet == layer_set);
    if (host.reject_sync) return XR_ERROR_LIMIT_REACHED;
  } else CHECK(info->countActiveActionSets == 1);
  return XR_SUCCESS;
}
XrResult XRAPI_CALL input_space(XrSession, const XrActionSpaceCreateInfo* info, XrSpace* out) {
  CHECK(info->action == ray);
  CHECK(info->poseInActionSpace.orientation.w == 1.f);
  *out = reinterpret_cast<XrSpace>(std::uintptr_t{100} + static_cast<std::uintptr_t>(info->subactionPath));
  return XR_SUCCESS;
}
XrResult XRAPI_CALL input_value(XrSession, const XrActionStateGetInfo* info, XrActionStateFloat* out) {
  ++host.reads;
  CHECK(info->action == pinch);
  CHECK(info->subactionPath == 3);
  out->isActive = XR_TRUE;
  out->currentState = host.pinch;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL input_pose(XrSession, const XrActionStateGetInfo* info, XrActionStatePose* out) {
  CHECK(info->action == ray);
  CHECK(info->subactionPath == 3);
  out->isActive = XR_TRUE;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL input_locate(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* out) {
  CHECK(space == reinterpret_cast<XrSpace>(std::uintptr_t{103}));
  CHECK(base == origin);
  CHECK(time == 12345);
  out->locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  out->pose = {{0, 0, 0, 1}, {0.5f, 1.f, -0.5f}};
  return XR_SUCCESS;
}
XrResult XRAPI_CALL make_hand(XrSession s, const XrHandTrackerCreateInfoEXT*, XrHandTrackerEXT* out) {
  REQUIRE(s == session);
  if (XR_SUCCEEDED(host.hand_result)) *out = tracker;
  return host.hand_result;
}
XrResult XRAPI_CALL destroy_hand(XrHandTrackerEXT hand) {
  REQUIRE(hand == tracker);
  return host.hand_result;
}
XrResult XRAPI_CALL locate_hand(XrHandTrackerEXT hand, const XrHandJointsLocateInfoEXT*, XrHandJointLocationsEXT* out) {
  REQUIRE(hand == tracker);
  auto* node = static_cast<XrBaseOutStructure*>(out->next);
  if (host.native_aim) {
    REQUIRE(node != nullptr);
    REQUIRE(node->type == XR_TYPE_HAND_TRACKING_AIM_STATE_FB);
    reinterpret_cast<XrHandTrackingAimStateFB*>(node)->pinchStrengthIndex = 0.125f;
    node = node->next;
  }
  REQUIRE(node != nullptr);
  REQUIRE(node->type == XR_TYPE_HAND_JOINT_VELOCITIES_EXT);
  CHECK(node->next == host.velocity_tail);
  if (XR_FAILED(host.hand_result)) return host.hand_result;
  out->isActive = host.tracked;
  if (!host.tracked) return XR_SUCCESS;
  for (std::uint32_t n = 0; n < out->jointCount; ++n) {
    auto& j = out->jointLocations[n];
    j.locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    j.pose = {{0, 0, 0, 1}, {n * 0.01f, 0.1f, -0.2f}};
    j.radius = 0.005f;
  }
  out->jointLocations[XR_HAND_JOINT_INDEX_TIP_EXT].pose.position =
      out->jointLocations[XR_HAND_JOINT_THUMB_TIP_EXT].pose.position;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL make_surface(XrSession s, const XrSwapchainCreateInfo* info, XrSwapchain* out, SurfaceHandle* window) {
  ++host.surface_calls;
  CHECK(s == session);
  CHECK(info->next == host.surface_next);
  CHECK(info->width == 6528);
  if (XR_FAILED(host.surface_result)) return host.surface_result;
  *window = reinterpret_cast<SurfaceHandle>(std::uintptr_t{39});
  *out = eye_chain;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL update_chain(XrSwapchain chain, const XrSwapchainStateBaseHeaderFB*) {
  if (chain != eye_chain) return XR_ERROR_HANDLE_INVALID;
  ++host.native_updates;
  return host.update_result;
}
XrResult XRAPI_CALL read_chain(XrSwapchain chain, XrSwapchainStateBaseHeaderFB*) {
  if (chain != eye_chain) return XR_ERROR_HANDLE_INVALID;
  ++host.native_reads;
  return XR_ERROR_FEATURE_UNSUPPORTED;
}

// Model a strict compositor. Test the actual layer entry points without a GPU.
XrResult XRAPI_CALL end_frame(XrSession, const XrFrameEndInfo* info) {
  ++host.submissions;
  CHECK((info == host.original) == host.expect_original);
  if (host.inspect) {
    host.inspect(*info);
    return XR_SUCCESS;
  }
  REQUIRE(info->layerCount == 2);
  CHECK(info->layers[0] == host.original->layers[0]);
  CHECK(info->displayTime == host.original->displayTime);
  const auto& projection = *reinterpret_cast<const XrCompositionLayerProjection*>(info->layers[1]);
  REQUIRE(projection.viewCount == 2);
  for (unsigned i = 0; i < 2; ++i) {
    const auto& image = projection.views[i].subImage;
    CHECK(image.imageArrayIndex == i);
    if (image.swapchain != eye_chain) return XR_ERROR_HANDLE_INVALID;
    const auto& [offset, size] = image.imageRect;
    if (offset.x < 0 || offset.y < 0 || size.width <= 0 || size.height <= 0 ||
        std::int64_t(offset.x) + size.width > 6528 || std::int64_t(offset.y) + size.height > 4992)
      return XR_ERROR_SWAPCHAIN_RECT_INVALID;
  }
  CHECK(projection.views[0].subImage.imageRect.extent.width == 6528);
  CHECK(projection.views[1].subImage.imageRect.extent.width == 6526);
  CHECK(projection.views[1].subImage.imageRect.extent.height == 4991);
  if (host.tail) {
    const auto* depth = static_cast<const XrCompositionLayerDepthInfoKHR*>(projection.views[0].next);
    REQUIRE(depth);
    REQUIRE(depth->type == XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR);
    CHECK(depth->subImage.imageRect.extent.width == 32);
    CHECK(depth->subImage.imageRect.extent.height == 64);
    const auto* warp = static_cast<const XrCompositionLayerSpaceWarpInfoFB*>(depth->next);
    REQUIRE(warp);
    REQUIRE(warp->type == XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB);
    CHECK(warp->motionVectorSubImage.imageRect.extent.width == 31);
    CHECK(warp->depthSubImage.imageRect.extent.height == 63);
    CHECK(warp->next == host.tail);
  }
  return XR_SUCCESS;
}
XrResult XRAPI_CALL no_locate(XrSpace, XrSpace, XrTime, XrSpaceLocation*) { return XR_ERROR_HANDLE_INVALID; }
XrResult XRAPI_CALL no_spaces(XrSession, std::uint32_t, std::uint32_t*, XrReferenceSpaceType*) {
  return XR_ERROR_FUNCTION_UNSUPPORTED;
}

XrResult XRAPI_CALL enumerate(XrSenseDataSnapshotBD data, XrQueriedSenseDataGetInfoBD*, XrQueriedSenseDataBD* out) {
  CHECK(data == snapshot);
  out->stateCountOutput = host.queries <= host.empty_snapshots ? 0 : host.mesh ? 1 : 4;
  if (!out->stateCapacityInput) return XR_SUCCESS;
  REQUIRE(out->stateCapacityInput == out->stateCountOutput);
  for (std::uint32_t i = 0; i < out->stateCountOutput; ++i) {
    CHECK(out->states[i].type == XR_TYPE_SPATIAL_ENTITY_STATE_BD);
    out->states[i].entityId = i + 1;
    out->states[i].uuid.data[0] = static_cast<std::uint8_t>(i + 1);
  }
  return XR_SUCCESS;
}

XrResult XRAPI_CALL types(XrSenseDataSnapshotBD, XrSpatialEntityIdBD id, std::uint32_t capacity,
                          std::uint32_t* count, XrSpatialEntityComponentTypeBD* out) {
  const bool polygon = (host.polygon_only && id != 4) || (host.pico_room && id < 3);
  const bool rectangle = host.rectangle_only || (host.pico_room && id == 3);
  *count = host.mesh ? 2 : (id == 4 || polygon || rectangle) ? 3 : 4;
  if (!capacity) return XR_SUCCESS;
  REQUIRE(capacity >= *count);
  out[0] = XR_SPATIAL_ENTITY_COMPONENT_TYPE_LOCATION_BD;
  if (host.mesh) {
    out[1] = XR_SPATIAL_ENTITY_COMPONENT_TYPE_TRIANGLE_MESH_BD;
    return XR_SUCCESS;
  }
  out[1] = XR_SPATIAL_ENTITY_COMPONENT_TYPE_SEMANTIC_BD;
  out[2] = id == 4 ? XR_SPATIAL_ENTITY_COMPONENT_TYPE_BOUNDING_BOX_3D_BD :
                     XR_SPATIAL_ENTITY_COMPONENT_TYPE_BOUNDING_BOX_2D_BD;
  if (polygon) out[2] = XR_SPATIAL_ENTITY_COMPONENT_TYPE_POLYGON_BD;
  if (*count == 4) out[3] = XR_SPATIAL_ENTITY_COMPONENT_TYPE_POLYGON_BD;
  return XR_SUCCESS;
}

XrResult XRAPI_CALL get(XrSenseDataSnapshotBD data, const XrSpatialEntityComponentGetInfoBD* info,
                        XrSpatialEntityComponentDataBaseHeaderBD* out) {
  CHECK(data == snapshot);
  const auto id = info->entityId;
  if (info->componentType == XR_SPATIAL_ENTITY_COMPONENT_TYPE_LOCATION_BD) {
    REQUIRE(info->next != nullptr);
    const auto& relative = *static_cast<const XrSpatialEntityLocationGetInfoBD*>(info->next);
    CHECK(relative.type == XR_TYPE_SPATIAL_ENTITY_LOCATION_GET_INFO_BD);
    CHECK(relative.baseSpace != XR_NULL_HANDLE);
    auto& where = reinterpret_cast<XrSpatialEntityComponentDataLocationBD*>(out)->location;
    if (host.missing_ceiling && id == 2) return XR_SUCCESS;
    where.locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    where.pose.orientation.w = 1;
  } else if (info->componentType == XR_SPATIAL_ENTITY_COMPONENT_TYPE_SEMANTIC_BD) {
    auto& labels = *reinterpret_cast<XrSpatialEntityComponentDataSemanticBD*>(out);
    labels.labelCountOutput = 1;
    constexpr std::array names{XR_SEMANTIC_LABEL_FLOOR_BD, XR_SEMANTIC_LABEL_CEILING_BD,
                               XR_SEMANTIC_LABEL_WALL_BD, XR_SEMANTIC_LABEL_TABLE_BD};
    if (labels.labelCapacityInput) labels.labels[0] = names.at(id - 1);
  } else if (info->componentType == XR_SPATIAL_ENTITY_COMPONENT_TYPE_BOUNDING_BOX_2D_BD) {
    reinterpret_cast<XrSpatialEntityComponentDataBoundingBox2DBD*>(out)->boundingBox2D = {{-2, -1}, {4, 2}};
  } else if (info->componentType == XR_SPATIAL_ENTITY_COMPONENT_TYPE_BOUNDING_BOX_3D_BD) {
    auto& box = reinterpret_cast<XrSpatialEntityComponentDataBoundingBox3DBD*>(out)->boundingBox3D;
    box.center = {{0, 0, 0, 1}, {1, 2, 3}};
    box.extents = {2, 2, 2};
  } else if (info->componentType == XR_SPATIAL_ENTITY_COMPONENT_TYPE_POLYGON_BD) {
    auto& polygon = *reinterpret_cast<XrSpatialEntityComponentDataPolygonBD*>(out);
    if (host.pico_room) {
      REQUIRE(id <= 2);
      constexpr XrVector2f floor[]{{-2, -1}, {3, -1}, {3, 1}, {1, 1}, {1, 3}, {-2, 3}};
      polygon.vertexCountOutput = std::size(floor);
      if (polygon.vertexCapacityInput) {
        REQUIRE(polygon.vertexCapacityInput >= std::size(floor));
        std::ranges::copy(floor, polygon.vertices);
        if (host.invalid_polygon) polygon.vertices[1].x = std::numeric_limits<float>::quiet_NaN();
      }
      return XR_SUCCESS;
    }
    polygon.vertexCountOutput = 3;
    if (polygon.vertexCapacityInput) {
      REQUIRE(polygon.vertexCapacityInput >= 3);
      polygon.vertices[0] = {-2, -1};
      polygon.vertices[1] = {2, -1};
      polygon.vertices[2] = {0, 1};
    }
  } else if (info->componentType == XR_SPATIAL_ENTITY_COMPONENT_TYPE_TRIANGLE_MESH_BD) {
    auto& mesh = *reinterpret_cast<XrSpatialEntityComponentDataTriangleMeshBD*>(out);
    mesh.vertexCountOutput = mesh.indexCountOutput = 3;
    if (mesh.vertexCapacityInput && mesh.indexCapacityInput) {
      mesh.vertices[0] = {0, 0, 0};
      mesh.vertices[1] = {1, 0, 0};
      mesh.vertices[2] = {0, 1, 0};
      mesh.indices[0] = 0;
      mesh.indices[1] = 1;
      mesh.indices[2] = host.invalid_index ? 3 : 2;
    }
  } else return XR_ERROR_FUNCTION_UNSUPPORTED;
  return XR_SUCCESS;
}

XrResult XRAPI_CALL resolve(XrInstance, const char* name, PFN_xrVoidFunction* out) {
  if (host.surface && std::string_view(name) == "xrCreateSwapchainAndroidSurfaceKHR") {
    *out = reinterpret_cast<PFN_xrVoidFunction>(static_cast<CreateSurface>(&make_surface));
    return XR_SUCCESS;
  }
#define ENTRY(command, callback) \
  if (std::string_view{name} == #command) { \
    *out = reinterpret_cast<PFN_xrVoidFunction>(static_cast<PFN_##command>(&callback)); \
    return XR_SUCCESS; \
  }
  ENTRY(xrEnumerateInstanceExtensionProperties, list_extensions)
  ENTRY(xrGetInstanceProperties, properties)
  ENTRY(xrGetSystemProperties, system_properties)
  ENTRY(xrGetFoveationEyeTrackedStateMETA, eye_state)
  ENTRY(xrCreateFoveationProfileFB, create_profile)
  ENTRY(xrGetViewConfigurationProperties, view_properties)
  ENTRY(xrCreateHandTrackerEXT, make_hand)
  ENTRY(xrDestroyHandTrackerEXT, destroy_hand)
  ENTRY(xrLocateHandJointsEXT, locate_hand)
  if (host.interaction) {
    ENTRY(xrStringToPath, input_path)
    ENTRY(xrCreateActionSet, input_set)
    ENTRY(xrDestroyActionSet, input_destroy)
    ENTRY(xrCreateAction, input_action)
    ENTRY(xrSuggestInteractionProfileBindings, input_suggest)
    ENTRY(xrAttachSessionActionSets, input_attach)
    ENTRY(xrSyncActions, input_sync)
    ENTRY(xrCreateActionSpace, input_space)
    ENTRY(xrGetActionStateFloat, input_value)
    ENTRY(xrGetActionStatePose, input_pose)
    ENTRY(xrLocateSpace, input_locate)
  }
  ENTRY(xrCreatePassthroughLayerFB, create_camera)
  ENTRY(xrDestroyPassthroughLayerFB, destroy_camera)
  ENTRY(xrPassthroughLayerSetStyleFB, style_camera)
  ENTRY(xrUpdateSwapchainFB, update_chain)
  ENTRY(xrGetSwapchainStateFB, read_chain)
  ENTRY(xrCreateSession, create_session)
  ENTRY(xrDestroySession, destroy_session)
  ENTRY(xrDestroyInstance, destroy_instance)
  ENTRY(xrWaitFrame, no_wait)
  ENTRY(xrCreateSwapchain, create_chain)
  ENTRY(xrDestroySwapchain, destroy_chain)
  ENTRY(xrEndFrame, end_frame)
  ENTRY(xrPollEvent, no_events)
  ENTRY(xrLocateSpace, no_locate)
  ENTRY(xrCreateReferenceSpace, create_space)
  ENTRY(xrDestroySpace, destroy_space)
  ENTRY(xrEnumerateReferenceSpaces, no_spaces)
  ENTRY(xrCreateSenseDataProviderBD, create)
  ENTRY(xrGetSenseDataProviderStateBD, state)
  ENTRY(xrStartSenseDataProviderAsyncBD, start)
  ENTRY(xrStartSenseDataProviderCompleteBD, started)
  ENTRY(xrQuerySenseDataAsyncBD, query)
  ENTRY(xrQuerySenseDataCompleteBD, queried)
  ENTRY(xrCaptureSceneAsyncBD, capture)
  ENTRY(xrCaptureSceneCompleteBD, captured)
  ENTRY(xrPollFutureEXT, poll)
  ENTRY(xrCancelFutureEXT, cancel)
  ENTRY(xrGetQueriedSenseDataBD, enumerate)
  ENTRY(xrEnumerateSpatialEntityComponentTypesBD, types)
  ENTRY(xrGetSpatialEntityComponentDataBD, get)
  ENTRY(xrDestroySenseDataSnapshotBD, release)
  ENTRY(xrStopSenseDataProviderBD, stop)
  ENTRY(xrDestroySenseDataProviderBD, destroy)
#undef ENTRY
  return XR_ERROR_FUNCTION_UNSUPPORTED;
}
}  // namespace

const anchors::Runtime runtime{instance, create_space, nullptr, destroy_space, true, true, true, true,
                               resolve, true, true, true, true};

std::function<PFN_xrVoidFunction(const char*)> start_layer(XrInstance& xr) {
  host.ultra = std::getenv("VENTURE_MOCK_ANDROID_MODEL") || std::getenv("VENTURE_MOCK_ANDROID_PRODUCT");
  XrNegotiateLoaderInfo loader{XR_LOADER_INTERFACE_STRUCT_LOADER_INFO, XR_LOADER_INFO_STRUCT_VERSION,
      sizeof(XrNegotiateLoaderInfo), 1, XR_CURRENT_LOADER_API_LAYER_VERSION, XR_API_VERSION_1_0, XR_API_VERSION_1_1};
  XrNegotiateApiLayerRequest layer{XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST, XR_API_LAYER_INFO_STRUCT_VERSION,
                                    sizeof(XrNegotiateApiLayerRequest)};
  REQUIRE(negotiate(&loader, "XR_APILAYER_VENTURE_quest_compat", &layer) == XR_SUCCESS);
  XrApiLayerNextInfo next{};
  next.nextGetInstanceProcAddr = resolve;
  next.nextCreateApiLayerInstance = create_instance;
  XrApiLayerCreateInfo chain{};
  chain.nextInfo = &next;
  std::vector<const char*> names{"XR_EXT_future", "XR_FB_passthrough", "XR_FB_spatial_entity",
      "XR_FB_spatial_entity_query", "XR_FB_spatial_entity_container", "XR_FB_scene", "XR_FB_scene_capture",
      "XR_META_spatial_entity_mesh", "XR_META_spatial_entity_discovery", "XR_KHR_composition_layer_depth",
      "XR_FB_space_warp", "XR_KHR_vulkan_enable", "XR_FB_swapchain_update_state",
      "XR_FB_swapchain_update_state_vulkan", "XR_KHR_opengl_es_enable", "XR_FB_composition_layer_image_layout",
      "XR_KHR_composition_layer_cylinder", "XR_KHR_composition_layer_equirect", "XR_KHR_composition_layer_equirect2"};
  if (host.surface || host.hands) names.push_back("XR_BD_controller_interaction");
  if (host.partial_graphics) {
    // Two plug-ins request overlapping graphics extensions and each
    // assumes the other one will enable the base extensions.
    std::erase_if(names, [](std::string_view name) {
      return name == "XR_KHR_vulkan_enable" || name == "XR_KHR_opengl_es_enable" ||
             name == "XR_FB_swapchain_update_state";
    });
    names.push_back("XR_KHR_vulkan_enable2");
    names.push_back(host.request_eye_foveation ? "XR_META_foveation_eye_tracked" : "XR_FB_foveation_configuration");
    names.push_back("XR_FB_foveation_vulkan");
    names.push_back("XR_FB_swapchain_update_state_vulkan");
    names.push_back("XR_FB_swapchain_update_state_opengl_es");
    names.push_back("XR_FB_swapchain_update_state_android_surface");
  }
  if (host.hands) {
    names.push_back("XR_EXT_hand_tracking");
    names.push_back("XR_FB_hand_tracking_mesh");
    names.push_back("XR_FB_hand_tracking_aim");
    names.push_back("XR_FB_hand_tracking_capsules");
    if (host.game_interaction) names.push_back("XR_EXT_hand_interaction");
  }
  if (host.surface) {
    if (!host.partial_graphics) names.push_back("XR_KHR_android_surface_swapchain");
    names.push_back("XR_FB_android_surface_swapchain_create");
  }
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_API_VERSION_1_1;
  create.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
  create.enabledExtensionNames = names.data();
  REQUIRE(layer.createApiLayerInstance(&create, &chain, &xr) == XR_SUCCESS);
  return [layer, xr](const char* name) {
    PFN_xrVoidFunction fn{};
    REQUIRE(layer.getInstanceProcAddr(xr, name, &fn) == XR_SUCCESS);
    REQUIRE(fn != nullptr);
    return fn;
  };
}
}  // namespace pico_test
