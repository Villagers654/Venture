// Exercise the scene path without a headset, a game, or a room recording.
// The fake BD provider takes two polls for each future and keeps capture
// separate from queries of its existing scene.
#include "quest_layer/anchors.h"
#include "quest_layer/layer.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <set>
#include <string_view>

namespace {
using namespace venture::quest_layer;

const auto instance = reinterpret_cast<XrInstance>(std::uintptr_t{11});
const auto session = reinterpret_cast<XrSession>(std::uintptr_t{22});
const auto provider = reinterpret_cast<XrSenseDataProviderBD>(std::uintptr_t{33});
const auto snapshot = reinterpret_cast<XrSenseDataSnapshotBD>(std::uintptr_t{44});
const auto starting = reinterpret_cast<XrFutureEXT>(std::uintptr_t{1});
const auto querying = reinterpret_cast<XrFutureEXT>(std::uintptr_t{2});
const auto capturing = reinterpret_cast<XrFutureEXT>(std::uintptr_t{3});

struct Host {
  XrResult allowed = XR_SUCCESS, query_result = XR_SUCCESS;
  XrSenseDataProviderStateBD state = XR_SENSE_DATA_PROVIDER_STATE_INITIALIZED_BD;
  unsigned starts{}, queries{}, captures{}, cancels{}, releases{}, stops{}, destroys{}, polls{};
  std::uintptr_t space = 100;
  bool missing_ceiling = false;
  bool mesh = false, invalid_index = false, stop_fails = false;
} host;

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
constexpr std::array native_names{"XR_EXT_future", "XR_BD_spatial_sensing", "XR_BD_spatial_scene",
                                  "XR_BD_spatial_mesh", "XR_FB_passthrough"};

XrResult XRAPI_CALL list_extensions(const char*, std::uint32_t capacity, std::uint32_t* count,
                                   XrExtensionProperties* out) {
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
  const std::set<std::string_view> native(native_names.begin(), native_names.end());
  std::set<std::string_view> requested;
  for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
    const auto* name = info->enabledExtensionNames[i];
    if (!native.contains(name)) return XR_ERROR_EXTENSION_NOT_PRESENT;
    CHECK(requested.insert(name).second);
  }
  CHECK(requested == native);
  *out = instance;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL create_session(XrInstance, const XrSessionCreateInfo*, XrSession* out) {
  *out = session;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL no_events(XrInstance, XrEventDataBuffer*) { return XR_EVENT_UNAVAILABLE; }
XrResult XRAPI_CALL destroy_session(XrSession) { return XR_SUCCESS; }
XrResult XRAPI_CALL destroy_instance(XrInstance) { return XR_SUCCESS; }
XrResult XRAPI_CALL no_wait(XrSession, const XrFrameWaitInfo*, XrFrameState*) { return XR_ERROR_SESSION_NOT_RUNNING; }
XrResult XRAPI_CALL no_end(XrSession, const XrFrameEndInfo*) { return XR_ERROR_SESSION_NOT_RUNNING; }
XrResult XRAPI_CALL no_locate(XrSpace, XrSpace, XrTime, XrSpaceLocation*) { return XR_ERROR_HANDLE_INVALID; }
XrResult XRAPI_CALL no_spaces(XrSession, std::uint32_t, std::uint32_t*, XrReferenceSpaceType*) {
  return XR_ERROR_FUNCTION_UNSUPPORTED;
}

XrResult XRAPI_CALL enumerate(XrSenseDataSnapshotBD data, XrQueriedSenseDataGetInfoBD*, XrQueriedSenseDataBD* out) {
  CHECK(data == snapshot);
  out->stateCountOutput = host.mesh ? 1 : 4;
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
  *count = host.mesh ? 2 : id == 4 ? 3 : 4;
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
  if (id != 4) out[3] = XR_SPATIAL_ENTITY_COMPONENT_TYPE_POLYGON_BD;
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
#define ENTRY(command, callback) \
  if (std::string_view{name} == #command) { \
    *out = reinterpret_cast<PFN_xrVoidFunction>(static_cast<PFN_##command>(&callback)); \
    return XR_SUCCESS; \
  }
  ENTRY(xrEnumerateInstanceExtensionProperties, list_extensions)
  ENTRY(xrCreateSession, create_session)
  ENTRY(xrDestroySession, destroy_session)
  ENTRY(xrDestroyInstance, destroy_instance)
  ENTRY(xrWaitFrame, no_wait)
  ENTRY(xrEndFrame, no_end)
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

TEST_CASE("a Quest scene client can initialize on a PICO runtime with native passthrough") {
  host = {};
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
  constexpr std::array names{"XR_EXT_future", "XR_FB_passthrough", "XR_FB_spatial_entity",
      "XR_FB_spatial_entity_query", "XR_FB_spatial_entity_container", "XR_FB_scene", "XR_FB_scene_capture",
      "XR_META_spatial_entity_mesh", "XR_META_spatial_entity_discovery"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_API_VERSION_1_1;
  create.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
  create.enabledExtensionNames = names.data();
  XrInstance xr{};
  REQUIRE(layer.createApiLayerInstance(&create, &chain, &xr) == XR_SUCCESS);
  const auto resolve_game = [&](const char* name) {
    PFN_xrVoidFunction fn{};
    REQUIRE(layer.getInstanceProcAddr(xr, name, &fn) == XR_SUCCESS);
    REQUIRE(fn != nullptr);
    return fn;
  };
  for (auto name : {"xrGetSpaceRoomLayoutFB", "xrGetSpaceContainerFB", "xrGetSpaceTriangleMeshMETA",
                    "xrRequestSceneCaptureFB", "xrDiscoverSpacesMETA"})
    resolve_game(name);
  XrSession game{};
  XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO};
  REQUIRE(reinterpret_cast<PFN_xrCreateSession>(resolve_game("xrCreateSession"))(xr, &info, &game) == XR_SUCCESS);
  CHECK(host.starts == 0);
  XrSpaceQueryInfoFB room{XR_TYPE_SPACE_QUERY_INFO_FB, nullptr, XR_SPACE_QUERY_ACTION_LOAD_FB, 32, XR_INFINITE_DURATION};
  XrAsyncRequestIdFB request{};
  const auto query_spaces = reinterpret_cast<PFN_xrQuerySpacesFB>(resolve_game("xrQuerySpacesFB"));
  REQUIRE(query_spaces(game, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB*>(&room), &request) == XR_SUCCESS);
  const auto poll_event = reinterpret_cast<PFN_xrPollEvent>(resolve_game("xrPollEvent"));
  XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
  auto status = XR_EVENT_UNAVAILABLE;
  for (int i = 0; i < 8 && status == XR_EVENT_UNAVAILABLE; ++i) status = poll_event(xr, &event);
  CHECK(status == XR_SUCCESS);
  CHECK(event.type == XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB);
  CHECK(host.queries == 1);
  CHECK(host.captures == 0);
  CHECK_FALSE(host.mesh);
  CHECK(reinterpret_cast<PFN_xrDestroySession>(resolve_game("xrDestroySession"))(game) == XR_SUCCESS);
  CHECK(host.destroys == 1);
  CHECK(reinterpret_cast<PFN_xrDestroyInstance>(resolve_game("xrDestroyInstance"))(xr) == XR_SUCCESS);
}

constexpr auto label_type = XR_SPACE_COMPONENT_TYPE_SEMANTIC_LABELS_FB;
const anchors::Runtime runtime{instance, create_space, nullptr, destroy_space, true, true, true, true,
                               resolve, true, true, true, true};

struct Session {
  Session() {
    host = {};
    anchors::start(session, runtime);
  }
  ~Session() {
    anchors::stop(session);
    anchors::finish(session);
  }
};

template <typename T>
T next(XrStructureType type, XrAsyncRequestIdFB request) {
  XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
  auto result = XR_EVENT_UNAVAILABLE;
  for (int i = 0; i < 8 && result == XR_EVENT_UNAVAILABLE; ++i) result = anchors::poll(instance, &buffer);
  REQUIRE(result == XR_SUCCESS);
  REQUIRE(buffer.type == type);
  T out;
  std::memcpy(&out, &buffer, sizeof(T));
  CHECK(out.requestId == request);
  return out;
}

#define CALL(command) reinterpret_cast<PFN_##command>(anchors::function(runtime, #command))

XrAsyncRequestIdFB query_room(XrSpaceComponentTypeFB type = XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB,
                              XrDuration timeout = XR_INFINITE_DURATION) {
  XrSpaceComponentFilterInfoFB component{XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB, nullptr, type};
  XrSpaceQueryInfoFB info{XR_TYPE_SPACE_QUERY_INFO_FB, nullptr, XR_SPACE_QUERY_ACTION_LOAD_FB, 1,
                           timeout, reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB*>(&component)};
  XrAsyncRequestIdFB request{};
  REQUIRE(CALL(xrQuerySpacesFB)(session, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB*>(&info),
                                &request) == XR_SUCCESS);
  return request;
}

TEST_CASE("PICO scene queries convert a real snapshot into read-only, filtered spaces") {
  Session active;
  const auto room = query_room();
  CHECK(host.starts == 0);
  SUBCASE("never group an incomplete room") { host.missing_ceiling = true; }
  SUBCASE("layout, child discovery and labels") {}
  next<XrEventDataSpaceQueryResultsAvailableFB>(XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB, room);
  XrSpaceQueryResultFB hit;
  XrSpaceQueryResultsFB results{XR_TYPE_SPACE_QUERY_RESULTS_FB, nullptr, 1, 0, &hit};
  REQUIRE(CALL(xrRetrieveSpaceQueryResultsFB)(session, room, &results) == XR_SUCCESS);
  const auto done = next<XrEventDataSpaceQueryCompleteFB>(XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB, room);
  CHECK(done.result == XR_SUCCESS);
  CHECK(host.releases == 1);
  CHECK(host.captures == 0);
  if (host.missing_ceiling) {
    CHECK(results.resultCountOutput == 0);
    return;
  }
  REQUIRE(results.resultCountOutput == 1);
  XrUuidEXT wall;
  XrRoomLayoutFB layout{XR_TYPE_ROOM_LAYOUT_FB};
  layout.wallUuidCapacityInput = 1;
  layout.wallUuids = &wall;
  REQUIRE(CALL(xrGetSpaceRoomLayoutFB)(session, hit.space, &layout) == XR_SUCCESS);
  CHECK(layout.wallUuidCountOutput == 1);
  CHECK(layout.floorUuid.data[0] == 1);
  CHECK(layout.ceilingUuid.data[0] == 2);
  CHECK(wall.data[0] == 3);
  XrUuidEXT children[4];
  XrSpaceContainerFB container{XR_TYPE_SPACE_CONTAINER_FB, nullptr, 1, 0, children};
  REQUIRE(CALL(xrGetSpaceContainerFB)(session, hit.space, &container) == XR_ERROR_SIZE_INSUFFICIENT);
  REQUIRE(container.uuidCountOutput == 4);
  container.uuidCapacityInput = 4;
  REQUIRE(CALL(xrGetSpaceContainerFB)(session, hit.space, &container) == XR_SUCCESS);

  XrSpaceFilterUuidMETA ids{XR_TYPE_SPACE_FILTER_UUID_META, nullptr, 2, children + 2};
  const auto* filter = reinterpret_cast<const XrSpaceFilterBaseHeaderMETA*>(&ids);
  XrSpaceDiscoveryInfoMETA discover{XR_TYPE_SPACE_DISCOVERY_INFO_META, nullptr, 1, &filter};
  XrAsyncRequestIdFB id{};
  REQUIRE(CALL(xrDiscoverSpacesMETA)(session, &discover, &id) == XR_SUCCESS);
  std::memset(children, 0, sizeof(children));  // No retained pointers into the game.
  next<XrEventDataSpaceDiscoveryResultsAvailableMETA>(XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_RESULTS_AVAILABLE_META, id);
  XrSpaceDiscoveryResultMETA items[2];
  XrSpaceDiscoveryResultsMETA found{XR_TYPE_SPACE_DISCOVERY_RESULTS_META, nullptr, 2, 0, items};
  REQUIRE(CALL(xrRetrieveSpaceDiscoveryResultsMETA)(session, id, &found) == XR_SUCCESS);
  REQUIRE(found.resultCountOutput == 2);
  const auto complete = next<XrEventDataSpaceDiscoveryCompleteMETA>(XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_COMPLETE_META, id);
  CHECK(complete.result == XR_SUCCESS);
  CHECK(host.queries == 2);
  CHECK(host.releases == 2);
  CHECK(host.starts == 1);
  CHECK_FALSE(host.mesh);
  const auto space = items[0].space;
  XrRect2Df plane{};
  REQUIRE(CALL(xrGetSpaceBoundingBox2DFB)(session, space, &plane) == XR_SUCCESS);
  CHECK(plane.extent.width == 4);
  XrVector2f vertices[3];
  XrBoundary2DFB boundary{XR_TYPE_BOUNDARY_2D_FB, nullptr, 3, 0, vertices};
  REQUIRE(CALL(xrGetSpaceBoundary2DFB)(session, space, &boundary) == XR_SUCCESS);
  CHECK(boundary.vertexCountOutput == 3);
  CHECK(vertices[1].x == 2);
  XrRect3DfFB box{};
  REQUIRE(CALL(xrGetSpaceBoundingBox3DFB)(session, items[1].space, &box) == XR_SUCCESS);
  CHECK(box.offset.z == 2);
  CHECK(box.extent.height == 2);
  char text[9];
  XrSemanticLabelsFB labels{XR_TYPE_SEMANTIC_LABELS_FB, nullptr, sizeof(text), 0, text};
  REQUIRE(CALL(xrGetSpaceSemanticLabelsFB)(session, space, &labels) == XR_SUCCESS);
  CHECK(std::string_view(text, labels.bufferCountOutput) == "WALL_FACE");
  XrSpaceComponentStatusFB status{XR_TYPE_SPACE_COMPONENT_STATUS_FB};
  CHECK(CALL(xrGetSpaceComponentStatusFB)(space, XR_SPACE_COMPONENT_TYPE_STORABLE_FB, &status) ==
        XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB);
  XrSpaceComponentStatusSetInfoFB disable{XR_TYPE_SPACE_COMPONENT_STATUS_SET_INFO_FB, nullptr, label_type, XR_FALSE};
  REQUIRE(CALL(xrSetSpaceComponentStatusFB)(space, &disable, &id) == XR_SUCCESS);
  CHECK(CALL(xrGetSpaceSemanticLabelsFB)(session, space, &labels) == XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB);
  anchors::destroyed(space);
  CHECK(CALL(xrGetSpaceSemanticLabelsFB)(session, space, &labels) == XR_ERROR_HANDLE_INVALID);
  CHECK(host.captures == 0);
}

TEST_CASE("PICO scene provider preserves consent, native events, cancellation and failure results") {
  Session active;
  SUBCASE("permission denied on provider startup") {
    host.allowed = XR_ERROR_PERMISSION_INSUFFICIENT;
    auto id = query_room();
    auto done = next<XrEventDataSpaceQueryCompleteFB>(XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB, id);
    CHECK(done.result == XR_ERROR_PERMISSION_INSUFFICIENT);
    CHECK(host.queries == 0);
    CHECK(host.captures == 0);
  }
  SUBCASE("query denied after startup") {
    host.query_result = XR_ERROR_PERMISSION_INSUFFICIENT;
    auto id = query_room();
    auto done = next<XrEventDataSpaceQueryCompleteFB>(XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB, id);
    CHECK(done.result == XR_ERROR_PERMISSION_INSUFFICIENT);
    CHECK(host.queries == 1);
    CHECK(host.releases == 0);
    CHECK(host.captures == 0);
  }
  SUBCASE("discovery reports permission denial in the requested API") {
    host.allowed = XR_ERROR_PERMISSION_INSUFFICIENT;
    XrAsyncRequestIdFB id{};
    XrSpaceDiscoveryInfoMETA info{XR_TYPE_SPACE_DISCOVERY_INFO_META};
    REQUIRE(CALL(xrDiscoverSpacesMETA)(session, &info, &id) == XR_SUCCESS);
    auto done = next<XrEventDataSpaceDiscoveryCompleteMETA>(XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_COMPLETE_META, id);
    CHECK(done.result == XR_ERROR_SPACE_PERMISSION_INSUFFICIENT_META);
    CHECK(host.queries == 0);
  }
  SUBCASE("an expired query behind another request does not start or publish results") {
    const auto first = query_room();
    const auto expired = query_room(XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB, 1);
    next<XrEventDataSpaceQueryResultsAvailableFB>(XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB, first);
    next<XrEventDataSpaceQueryCompleteFB>(XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB, first);
    const auto done = next<XrEventDataSpaceQueryCompleteFB>(XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB, expired);
    CHECK(done.result == XR_TIMEOUT_EXPIRED);
    CHECK(host.queries == 1);
    CHECK(host.cancels == 0);
  }
  SUBCASE("explicit capture reports failure without querying the room") {
    XrAsyncRequestIdFB id{};
    XrSceneCaptureRequestInfoFB info{XR_TYPE_SCENE_CAPTURE_REQUEST_INFO_FB};
    REQUIRE(CALL(xrRequestSceneCaptureFB)(session, &info, &id) == XR_SUCCESS);
    auto done = next<XrEventDataSceneCaptureCompleteFB>(XR_TYPE_EVENT_DATA_SCENE_CAPTURE_COMPLETE_FB, id);
    CHECK(done.result == XR_ERROR_RUNTIME_FAILURE);
    CHECK(host.captures == 1);
    CHECK(host.queries == 0);
  }
  SUBCASE("consume only the layer's own events and cancel pending work on teardown") {
    query_room();
    XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
    for (int i = 0; i < 3; ++i) CHECK(anchors::poll(instance, &buffer) == XR_EVENT_UNAVAILABLE);
    CHECK(host.queries == 1);
    XrEventDataSenseDataUpdatedBD event{XR_TYPE_EVENT_DATA_SENSE_DATA_UPDATED_BD, nullptr, provider};
    std::memcpy(&buffer, &event, sizeof(event));
    CHECK(anchors::internal_event(instance, buffer));
    event.provider = reinterpret_cast<XrSenseDataProviderBD>(std::uintptr_t{70});
    std::memcpy(&buffer, &event, sizeof(event));
    CHECK_FALSE(anchors::internal_event(instance, buffer));
    anchors::stop(session);
    CHECK(host.cancels == 1);
    CHECK(host.stops == 1);
    CHECK(host.destroys == 1);
    CHECK(anchors::poll(instance, &buffer) == XR_EVENT_UNAVAILABLE);
    CHECK(host.captures == 0);
  }
  SUBCASE("local anchors alone never expose scene commands") {
    auto local = runtime;
    local.scene = local.capture = local.container = local.mesh = false;
    CHECK(anchors::function(local, "xrRequestSceneCaptureFB") == nullptr);
    CHECK(anchors::function(local, "xrGetSpaceRoomLayoutFB") == nullptr);
    CHECK(anchors::function(local, "xrGetSpaceContainerFB") == nullptr);
    CHECK(anchors::function(local, "xrGetSpaceTriangleMeshMETA") == nullptr);
    CHECK(host.starts == 0);
  }
}

TEST_CASE("an explicit mesh filter requests a bounded snapshot and immediately stops meshing") {
  Session active;
  SUBCASE("the native triangle") {}
  SUBCASE("reject indices outside the vertex array") { host.invalid_index = true; }
  SUBCASE("release the provider if it cannot be stopped") { host.stop_fails = true; }
  const auto id = query_room(XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META);
  CHECK(host.starts == 0);
  next<XrEventDataSpaceQueryResultsAvailableFB>(XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB, id);
  REQUIRE(host.mesh);
  CHECK(host.starts == 1);
  CHECK(host.stops == 1);
  CHECK(host.destroys == (host.stop_fails ? 1 : 0));
  CHECK(host.releases == 1);
  CHECK(host.captures == 0);
  XrSpaceQueryResultFB hit;
  XrSpaceQueryResultsFB results{XR_TYPE_SPACE_QUERY_RESULTS_FB, nullptr, 1, 0, &hit};
  REQUIRE(CALL(xrRetrieveSpaceQueryResultsFB)(session, id, &results) == XR_SUCCESS);
  if (host.invalid_index) {
    CHECK(results.resultCountOutput == 0);
    return;
  }
  REQUIRE(results.resultCountOutput == 1);
  XrSpaceTriangleMeshGetInfoMETA info{XR_TYPE_SPACE_TRIANGLE_MESH_GET_INFO_META};
  XrSpaceTriangleMeshMETA mesh{XR_TYPE_SPACE_TRIANGLE_MESH_META};
  REQUIRE(CALL(xrGetSpaceTriangleMeshMETA)(hit.space, &info, &mesh) == XR_SUCCESS);
  CHECK(mesh.vertexCountOutput == 3);
  CHECK(mesh.indexCountOutput == 3);
  XrVector3f vertices[3];
  std::uint32_t indices[3];
  mesh.vertices = vertices;
  mesh.indices = indices;
  mesh.vertexCapacityInput = 3;
  mesh.indexCapacityInput = 2;
  CHECK(CALL(xrGetSpaceTriangleMeshMETA)(hit.space, &info, &mesh) == XR_ERROR_SIZE_INSUFFICIENT);
  mesh.indexCapacityInput = 3;
  REQUIRE(CALL(xrGetSpaceTriangleMeshMETA)(hit.space, &info, &mesh) == XR_SUCCESS);
  CHECK(vertices[2].y == 1);
  CHECK(indices[2] == 2);
  anchors::destroyed(hit.space);
  CHECK(CALL(xrGetSpaceTriangleMeshMETA)(hit.space, &info, &mesh) == XR_ERROR_HANDLE_INVALID);
}
#undef CALL
}  // namespace
