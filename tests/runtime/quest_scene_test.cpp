// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the scene path without a headset, a game, or a room recording.
// The fake BD provider takes two polls for each future and keeps capture
// separate from queries of its existing scene.
#include "pico_runtime.h"
#include <cstring>
#include <string_view>
#include <doctest/doctest.h>

namespace {
using namespace pico_test;
using namespace venture::quest_layer;

TEST_CASE("a Quest scene client can initialize on a PICO runtime with native passthrough") {
  host = {};
  XrInstance xr{};
  const auto resolve_game = start_layer(xr);
  for (auto name : {"xrGetSpaceRoomLayoutFB", "xrGetSpaceContainerFB", "xrGetSpaceTriangleMeshMETA",
                    "xrRequestSceneCaptureFB", "xrDiscoverSpacesMETA"})
    resolve_game(name);
  XrSession game{};
  XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO};
  REQUIRE(reinterpret_cast<PFN_xrCreateSession>(resolve_game("xrCreateSession"))(xr, &info, &game) == XR_SUCCESS);
  CHECK(host.starts == 0);
  // A rounded Quest eye crop must preserve the frame and its passthrough underlay.
  {
    XrSwapchainCreateInfo image{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    image.width = 6528;
    image.height = 4992;
    image.arraySize = 2;
    image.faceCount = image.sampleCount = image.mipCount = 1;
    image.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    XrSwapchain swapchain{};
    const auto make = reinterpret_cast<PFN_xrCreateSwapchain>(resolve_game("xrCreateSwapchain"));
    const auto destroy = reinterpret_cast<PFN_xrDestroySwapchain>(resolve_game("xrDestroySwapchain"));
    const auto end = reinterpret_cast<PFN_xrEndFrame>(resolve_game("xrEndFrame"));
    REQUIRE(make(game, &image, &swapchain) == XR_SUCCESS);
    XrCompositionLayerPassthroughFB background{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};
    XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                               {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    views[0].subImage = {swapchain, {{-1, 0}, {6529, 4992}}, 0};
    views[1].subImage = {swapchain, {{2, 1}, {6528, 4992}}, 1};
    XrCompositionLayerProjection eyes{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    eyes.viewCount = 2;
    eyes.views = views;
    const XrCompositionLayerBaseHeader* layers[]{reinterpret_cast<const XrCompositionLayerBaseHeader*>(&background),
                                                 reinterpret_cast<const XrCompositionLayerBaseHeader*>(&eyes)};
    XrFrameEndInfo frame{XR_TYPE_FRAME_END_INFO, nullptr, 123, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 2, layers};
    host.original = &frame;
    CHECK(end(game, &frame) == XR_SUCCESS);
    CHECK(host.submissions == 1);
    CHECK(views[0].subImage.imageRect.offset.x == -1);
    CHECK(views[1].subImage.imageRect.extent.width == 6528);
    host.expect_original = true;
    views[0].subImage.imageRect.offset.x = 6528;
    views[1].subImage.imageRect.extent = {6526, 4991};
    CHECK(end(game, &frame) == XR_ERROR_SWAPCHAIN_RECT_INVALID);
    views[0].subImage.imageRect = {{0, 0}, {6528, 4992}};
    CHECK(end(game, &frame) == XR_SUCCESS);
    image.width = 32;
    image.height = 64;
    XrSwapchain auxiliary{};
    REQUIRE(make(game, &image, &auxiliary) == XR_SUCCESS);
    XrBaseInStructure tail{XR_TYPE_UNKNOWN};
    XrCompositionLayerSpaceWarpInfoFB warp{XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB, &tail};
    warp.motionVectorSubImage = {auxiliary, {{-1, 0}, {32, 64}}, 0};
    warp.depthSubImage = {auxiliary, {{0, 1}, {32, 64}}, 0};
    XrCompositionLayerDepthInfoKHR depth{XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR, &warp};
    depth.subImage = {auxiliary, {{0, 0}, {33, 65}}, 0};
    views[0].next = &depth;
    host.tail = &tail;
    host.expect_original = false;
    CHECK(end(game, &frame) == XR_SUCCESS);
    CHECK(depth.subImage.imageRect.extent.width == 33);
    CHECK(warp.motionVectorSubImage.imageRect.offset.x == -1);
    REQUIRE(destroy(auxiliary) == XR_SUCCESS);
    // The runtime reuses the handle with larger dimensions. No stale crop.
    image.width = image.height = 128;
    REQUIRE(make(game, &image, &auxiliary) == XR_SUCCESS);
    REQUIRE(auxiliary == depth.subImage.swapchain);
    warp.motionVectorSubImage.imageRect.offset.x = 0;
    host.expect_original = true;
    host.tail = nullptr;
    CHECK(end(game, &frame) == XR_SUCCESS);
    views[0].next = nullptr;
    REQUIRE(destroy(auxiliary) == XR_SUCCESS);
    REQUIRE(destroy(swapchain) == XR_SUCCESS);
    host.original = nullptr;
    CHECK(host.starts == 0);
  }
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
  SUBCASE("polygon without a separate bounding rectangle") { host.polygon_only = true; }
  SUBCASE("rectangular plane without a separate boundary") { host.rectangle_only = true; }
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
  XrVector2f vertices[4];
  XrBoundary2DFB boundary{XR_TYPE_BOUNDARY_2D_FB, nullptr, 4, 0, vertices};
  REQUIRE(CALL(xrGetSpaceBoundary2DFB)(session, space, &boundary) == XR_SUCCESS);
  REQUIRE(boundary.vertexCountOutput == (host.rectangle_only ? 4 : 3));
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

TEST_CASE("PICO polygon floors and ceilings and rectangular walls are discoverable as Quest planes") {
  Session active;
  host.pico_room = true;
  SUBCASE("the L-shaped floor keeps all its corners") {}
  SUBCASE("invalid coordinates do not produce a plane") { host.invalid_polygon = true; }
  SUBCASE("a floor box alone is not a room perimeter") { host.pico_room = false; host.rectangle_only = true; }
  XrSpaceComponentFilterInfoFB only_planes{XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB, nullptr,
                                           XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB};
  XrSpaceQueryInfoFB info{XR_TYPE_SPACE_QUERY_INFO_FB, nullptr, XR_SPACE_QUERY_ACTION_LOAD_FB, 8,
                           XR_INFINITE_DURATION, reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB*>(&only_planes)};
  XrAsyncRequestIdFB id{};
  REQUIRE(CALL(xrQuerySpacesFB)(session, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB*>(&info), &id)
          == XR_SUCCESS);
  next<XrEventDataSpaceQueryResultsAvailableFB>(XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB, id);
  XrSpaceQueryResultFB hits[3];
  XrSpaceQueryResultsFB found{XR_TYPE_SPACE_QUERY_RESULTS_FB, nullptr, 3, 0, hits};
  REQUIRE(CALL(xrRetrieveSpaceQueryResultsFB)(session, id, &found) == XR_SUCCESS);
  REQUIRE(found.resultCountOutput == (host.invalid_polygon ? 1 : 3));
  XrVector2f vertices[6]{};
  XrBoundary2DFB boundary{XR_TYPE_BOUNDARY_2D_FB, nullptr, 6, 0, vertices};
  auto wall = hits[found.resultCountOutput - 1];
  REQUIRE(wall.uuid.data[0] == 3);
  REQUIRE(CALL(xrGetSpaceBoundary2DFB)(session, wall.space, &boundary) == XR_SUCCESS);
  REQUIRE(boundary.vertexCountOutput == 4);
  CHECK(vertices[0].x == -2);
  CHECK(vertices[2].y == 1);
  if (host.invalid_polygon) return;
  REQUIRE(CALL(xrGetSpaceBoundary2DFB)(session, hits[0].space, &boundary) == XR_SUCCESS);
  if (host.rectangle_only) {
    CHECK(boundary.vertexCountOutput == 0);
    return;
  }
  REQUIRE(boundary.vertexCountOutput == 6);
  CHECK(vertices[3].x == 1);
  CHECK(vertices[3].y == 1);
  XrRect2Df plane{};
  REQUIRE(CALL(xrGetSpaceBoundingBox2DFB)(session, hits[1].space, &plane) == XR_SUCCESS);
  CHECK(plane.offset.x == -2);
  CHECK(plane.offset.y == -1);
  CHECK(plane.extent.width == 5);
  CHECK(plane.extent.height == 4);
  CHECK(host.captures == 0);
  CHECK_FALSE(host.mesh);
}

TEST_CASE("a PICO update racing the first empty scene snapshot can supply the saved room") {
  Session active;
  host.empty_snapshots = 1;
  bool updated = true;
  SUBCASE("an empty snapshot followed by updated room data") {}
  SUBCASE("an empty room without an update completes immediately") { updated = false; }
  SUBCASE("an empty room with repeated updates still completes") { host.empty_snapshots = 2; }
  const auto id = query_room();
  XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
  const XrEventDataSenseDataUpdatedBD event{XR_TYPE_EVENT_DATA_SENSE_DATA_UPDATED_BD, nullptr, provider};
  unsigned updates = 0;
  for (int i = 0; i < 10; ++i) {
    if (updated && host.queries > updates) {
      std::memcpy(&buffer, &event, sizeof(event));
      CHECK(anchors::internal_event(instance, buffer));
      ++updates;
    }
    if (anchors::poll(instance, &buffer) == XR_SUCCESS) break;
  }
  REQUIRE(buffer.type == XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB);
  XrSpaceQueryResultsFB result{XR_TYPE_SPACE_QUERY_RESULTS_FB};
  REQUIRE(CALL(xrRetrieveSpaceQueryResultsFB)(session, id, &result) == XR_SUCCESS);
  CHECK(result.resultCountOutput == (updated && host.empty_snapshots == 1 ? 1 : 0));
  CHECK(host.queries == (updated ? 2 : 1));
  CHECK(host.releases == host.queries);
  CHECK(host.captures == 0);
  CHECK(next<XrEventDataSpaceQueryCompleteFB>(XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB, id).result == XR_SUCCESS);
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
  SUBCASE("an update cannot turn a denied room request into a retry") {
    host.query_result = XR_ERROR_PERMISSION_INSUFFICIENT;
    const auto id = query_room();
    XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
    for (int i = 0; i < 3; ++i) REQUIRE(anchors::poll(instance, &buffer) == XR_EVENT_UNAVAILABLE);
    const XrEventDataSenseDataUpdatedBD update{XR_TYPE_EVENT_DATA_SENSE_DATA_UPDATED_BD, nullptr, provider};
    std::memcpy(&buffer, &update, sizeof(update));
    REQUIRE(anchors::internal_event(instance, buffer));
    CHECK(next<XrEventDataSpaceQueryCompleteFB>(XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB, id).result ==
          XR_ERROR_PERMISSION_INSUFFICIENT);
    CHECK(host.queries == 1);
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
