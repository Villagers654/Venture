#include "quest_layer/scene.h"

#include "xr/math.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

namespace venture::quest_layer::scene {
namespace {
using anchors::Runtime;

template <class Fn>
Fn resolve(const Runtime& runtime, const char* name) {
  PFN_xrVoidFunction fn{};
  if (!runtime.next || XR_FAILED(runtime.next(runtime.instance, name, &fn))) return nullptr;
  return reinterpret_cast<Fn>(fn);
}
template <class Fn, typename... Args>
XrResult call(const Runtime& runtime, const char* name, Args... args) {
  const auto fn = resolve<Fn>(runtime, name);
  return fn ? fn(args...) : XR_ERROR_FUNCTION_UNSUPPORTED;
}
#define SCENE_CALL(name, ...) call<PFN_##name>(runtime, #name, __VA_ARGS__)

template <class T>
XrResult copy(const std::vector<T>& data, std::uint32_t capacity, std::uint32_t& count, T* output) {
  if (capacity && !output) return XR_ERROR_VALIDATION_FAILURE;
  count = static_cast<std::uint32_t>(data.size());
  if (!capacity) return XR_SUCCESS;
  if (capacity < count) return XR_ERROR_SIZE_INSUFFICIENT;
  std::copy(data.begin(), data.end(), output);
  return XR_SUCCESS;
}

std::string_view label(XrSemanticLabelBD value, XrSemanticLabelsSupportFlagsFB flags) {
  switch (value) {
    case XR_SEMANTIC_LABEL_FLOOR_BD: return "FLOOR";
    case XR_SEMANTIC_LABEL_CEILING_BD: return "CEILING";
    case XR_SEMANTIC_LABEL_WALL_BD: return "WALL_FACE";
    case XR_SEMANTIC_LABEL_VIRTUAL_WALL_BD:
      return flags & XR_SEMANTIC_LABELS_SUPPORT_ACCEPT_INVISIBLE_WALL_FACE_BIT_FB ? "INVISIBLE_WALL_FACE" : "WALL_FACE";
    case XR_SEMANTIC_LABEL_WINDOW_BD: return "WINDOW_FRAME";
    case XR_SEMANTIC_LABEL_DOOR_BD: return "DOOR_FRAME";
    case XR_SEMANTIC_LABEL_TABLE_BD:
      return flags & XR_SEMANTIC_LABELS_SUPPORT_ACCEPT_DESK_TO_TABLE_MIGRATION_BIT_FB ? "TABLE" : "DESK";
    case XR_SEMANTIC_LABEL_SOFA_BD: return "COUCH";
    case XR_SEMANTIC_LABEL_CABINET_BD: return "STORAGE";
    case XR_SEMANTIC_LABEL_WALL_ART_BD: return "WALL_ART";
    case XR_SEMANTIC_LABEL_BED_BD: return "BED";
    case XR_SEMANTIC_LABEL_SCREEN_BD: return "SCREEN";
    default: return "OTHER";
  }
}

bool recognized(std::string_view list, std::string_view name) {
  while (!list.empty()) {
    const auto end = list.find(',');
    if (list.substr(0, end) == name) return true;
    if (end == list.npos) break;
    list.remove_prefix(end + 1);
  }
  return false;
}

bool valid(const XrPosef& pose) {
  const auto& [q, p] = pose;
  const auto norm = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
  return std::abs(norm - 1) < 0.01f && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

bool valid_plane(const XrRect2Df& rect) {
  const auto& [p, size] = rect;
  const float right = p.x + size.width, top = p.y + size.height;
  return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(right) && std::isfinite(top) &&
         right > p.x && top > p.y;
}

// PICO Scene Capture describes these surfaces by their Box2D. Floors
// and ceilings instead have a polygon which can be concave.
bool rectangular_surface(XrSemanticLabelBD label) {
  switch (label) {
    case XR_SEMANTIC_LABEL_WALL_BD:
    case XR_SEMANTIC_LABEL_VIRTUAL_WALL_BD:
    case XR_SEMANTIC_LABEL_DOOR_BD:
    case XR_SEMANTIC_LABEL_WINDOW_BD:
    case XR_SEMANTIC_LABEL_OPENING_BD: return true;
    default: return false;
  }
}

// PICO exposes the polygon and the bounding box as independent components.
// Quest clients discover both through BOUNDED_2D, in the same local XY plane.
std::optional<XrRect2Df> polygon_bounds(const std::vector<XrVector2f>& vertices) {
  if (vertices.size() < 3) return {};
  auto low = vertices.front(), high = low, last = vertices.back();
  double area = 0;
  for (const auto p : vertices) {
    if (!std::isfinite(p.x) || !std::isfinite(p.y)) return {};
    low = {std::min(low.x, p.x), std::min(low.y, p.y)};
    high = {std::max(high.x, p.x), std::max(high.y, p.y)};
    area += double(last.x) * p.y - double(last.y) * p.x;
    last = p;
  }
  XrRect2Df bounds{{low.x, low.y}, {high.x - low.x, high.y - low.y}};
  if (area == 0 || !valid_plane(bounds)) return {};
  return bounds;
}

// BD uses entity-local XY coordinates for both its plane and polygon.
// Ask only for the components present on this entity, and bound every
// variable-sized field before allocating space for it.
struct Snapshot {
  XrSenseDataSnapshotBD handle;
  PFN_xrEnumerateSpatialEntityComponentTypesBD types;
  PFN_xrGetSpatialEntityComponentDataBD read;
};

std::optional<Entity> read_entity(const Snapshot& snapshot,
                                  const XrSpatialEntityStateBD& state, XrSpace local,
                                  bool mesh, std::size_t& budget) {
  if (std::ranges::all_of(state.uuid.data, [](auto b) { return b == 0; })) return {};
  std::array<XrSpatialEntityComponentTypeBD, 32> types{};
  std::uint32_t count{};
  if (XR_FAILED(snapshot.types(snapshot.handle, state.entityId, static_cast<std::uint32_t>(types.size()),
                               &count, types.data())) || count > types.size())
    return {};
  const auto has = [&](XrSpatialEntityComponentTypeBD type) {
    return std::find(types.begin(), types.begin() + count, type) != types.begin() + count;
  };
  const auto get = [&](XrSpatialEntityComponentTypeBD type, auto& data, const void* next = nullptr) {
    if (!has(type)) return false;
    XrSpatialEntityComponentGetInfoBD info{XR_TYPE_SPATIAL_ENTITY_COMPONENT_GET_INFO_BD, next, state.entityId, type};
    return XR_SUCCEEDED(snapshot.read(snapshot.handle, &info,
                                      reinterpret_cast<XrSpatialEntityComponentDataBaseHeaderBD*>(&data)));
  };
  XrSpatialEntityLocationGetInfoBD relative{XR_TYPE_SPATIAL_ENTITY_LOCATION_GET_INFO_BD, nullptr, local};
  XrSpatialEntityComponentDataLocationBD location{XR_TYPE_SPATIAL_ENTITY_COMPONENT_DATA_LOCATION_BD,
                                                  nullptr, {XR_TYPE_SPACE_LOCATION}};
  constexpr auto required = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  if (!get(XR_SPATIAL_ENTITY_COMPONENT_TYPE_LOCATION_BD, location, &relative) ||
      (location.location.locationFlags & required) != required || !valid(location.location.pose)) return {};
  Entity item{state.uuid, location.location.pose};
  std::array<XrSemanticLabelBD, 32> names{};
  XrSpatialEntityComponentDataSemanticBD labels{XR_TYPE_SPATIAL_ENTITY_COMPONENT_DATA_SEMANTIC_BD,
                                                nullptr, static_cast<std::uint32_t>(names.size()), 0, names.data()};
  if (get(XR_SPATIAL_ENTITY_COMPONENT_TYPE_SEMANTIC_BD, labels) && labels.labelCountOutput <= names.size())
    item.labels.assign(names.begin(), names.begin() + labels.labelCountOutput);
  if (mesh) {
    // BD and META use entity-local, counter-clockwise triangles. Widen
    // the host's 16-bit indices only after checking the complete snapshot.
    constexpr auto kind = XR_SPATIAL_ENTITY_COMPONENT_TYPE_TRIANGLE_MESH_BD;
    XrSpatialEntityComponentDataTriangleMeshBD data{XR_TYPE_SPATIAL_ENTITY_COMPONENT_DATA_TRIANGLE_MESH_BD};
    if (!get(kind, data) || data.vertexCountOutput < 3 || data.vertexCountOutput > 65536 ||
        !data.indexCountOutput || data.indexCountOutput % 3 ||
        std::uint64_t(data.vertexCountOutput) * sizeof(XrVector3f) +
            std::uint64_t(data.indexCountOutput) * sizeof(std::uint32_t) > budget) return {};
    item.vertices.resize(data.vertexCountOutput);
    std::vector<std::uint16_t> indices(data.indexCountOutput);
    data.vertexCapacityInput = data.vertexCountOutput;
    data.vertices = item.vertices.data();
    data.indexCapacityInput = data.indexCountOutput;
    data.indices = indices.data();
    if (!get(kind, data) || data.vertexCountOutput != item.vertices.size() || data.indexCountOutput != indices.size() ||
        std::ranges::any_of(indices, [&](auto i) { return i >= item.vertices.size(); }) ||
        std::ranges::any_of(item.vertices, [](const auto& v) {
          return !std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z);
        })) return {};
    item.indices.assign(indices.begin(), indices.end());
    budget -= item.mesh_bytes();
    return item;
  }
  XrSpatialEntityComponentDataBoundingBox2DBD plane{XR_TYPE_SPATIAL_ENTITY_COMPONENT_DATA_BOUNDING_BOX_2D_BD};
  if (get(XR_SPATIAL_ENTITY_COMPONENT_TYPE_BOUNDING_BOX_2D_BD, plane) && valid_plane(plane.boundingBox2D))
    item.plane = plane.boundingBox2D;
  if (has(XR_SPATIAL_ENTITY_COMPONENT_TYPE_POLYGON_BD)) {
    XrSpatialEntityComponentDataPolygonBD polygon{XR_TYPE_SPATIAL_ENTITY_COMPONENT_DATA_POLYGON_BD};
    if (get(XR_SPATIAL_ENTITY_COMPONENT_TYPE_POLYGON_BD, polygon) &&
        polygon.vertexCountOutput >= 3 && polygon.vertexCountOutput <= 4096) {
      item.boundary.resize(polygon.vertexCountOutput);
      polygon.vertexCapacityInput = polygon.vertexCountOutput;
      polygon.vertices = item.boundary.data();
      if (get(XR_SPATIAL_ENTITY_COMPONENT_TYPE_POLYGON_BD, polygon) &&
          polygon.vertexCountOutput <= item.boundary.size()) item.boundary.resize(polygon.vertexCountOutput);
      else item.boundary.clear();
      if (const auto bounds = polygon_bounds(item.boundary)) {
        if (!item.plane) item.plane = bounds;
      } else {
        item.boundary.clear();
      }
    }
  } else if (item.plane && item.labels.size() == 1 && rectangular_surface(item.labels.front())) {
    // A rectangular surface can supply its four corners. Never turn a floor
    // bounding box into a room perimeter or replace a failed polygon read.
    const auto& [p, size] = *item.plane;
    item.boundary = {{p.x, p.y}, {p.x + size.width, p.y}, {p.x + size.width, p.y + size.height},
                     {p.x, p.y + size.height}};
  }
  XrSpatialEntityComponentDataBoundingBox3DBD box{XR_TYPE_SPATIAL_ENTITY_COMPONENT_DATA_BOUNDING_BOX_3D_BD};
  if (get(XR_SPATIAL_ENTITY_COMPONENT_TYPE_BOUNDING_BOX_3D_BD, box) && valid(box.boundingBox3D.center)) {
    const auto& [center, extent] = box.boundingBox3D;
    // FB's rectangle has no rotation. A standalone volume can carry the
    // rotation in its space. A plane on the same entity fixes the axes.
    const auto& q = center.orientation;
    const bool aligned = q.x == 0 && q.y == 0 && q.z == 0;
    if (!item.plane || aligned) {
      if (!aligned) item.pose = xr::compose(item.pose, center);
      const auto p = aligned ? center.position : XrVector3f{};
      item.box = {{p.x - extent.width / 2, p.y - extent.height / 2, p.z - extent.depth / 2}, extent};
    }
  }
  return item;
}

XrResult read_snapshot(XrSession session, const Runtime& runtime, XrSenseDataSnapshotBD snapshot,
                       std::vector<Entity>& items, bool mesh, std::size_t budget) {
  XrQueriedSenseDataGetInfoBD info{XR_TYPE_QUERIED_SENSE_DATA_GET_INFO_BD};
  XrQueriedSenseDataBD data{XR_TYPE_QUERIED_SENSE_DATA_BD};
  auto result = SCENE_CALL(xrGetQueriedSenseDataBD, snapshot, &info, &data);
  if (XR_FAILED(result) || !data.stateCountOutput) return result;
  if (data.stateCountOutput > 1024) return XR_ERROR_LIMIT_REACHED;
  std::vector<XrSpatialEntityStateBD> states(data.stateCountOutput, {XR_TYPE_SPATIAL_ENTITY_STATE_BD});
  data.stateCapacityInput = data.stateCountOutput;
  data.states = states.data();
  result = SCENE_CALL(xrGetQueriedSenseDataBD, snapshot, &info, &data);
  if (XR_FAILED(result)) return result;
  if (data.stateCountOutput > states.size()) return XR_ERROR_RUNTIME_FAILURE;
  // A single snapshot can have hundreds of components. Resolve the two
  // accessors once, outside the per-entity loop on the polling thread.
  const Snapshot reader{snapshot,
      resolve<PFN_xrEnumerateSpatialEntityComponentTypesBD>(runtime, "xrEnumerateSpatialEntityComponentTypesBD"),
      resolve<PFN_xrGetSpatialEntityComponentDataBD>(runtime, "xrGetSpatialEntityComponentDataBD")};
  if (!reader.types || !reader.read) return XR_ERROR_FUNCTION_UNSUPPORTED;
  XrReferenceSpaceCreateInfo origin{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
                                    XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {}}};
  XrSpace local{};
  result = runtime.create(session, &origin, &local);
  if (XR_FAILED(result)) return result;
  for (std::uint32_t i = 0; i < data.stateCountOutput; ++i)
    if (auto item = read_entity(reader, states[i], local, mesh, budget)) items.push_back(std::move(*item));
  runtime.destroy(local);
  return XR_SUCCESS;
}
}  // namespace

bool Entity::supports(XrSpaceComponentTypeFB component) const {
  switch (component) {
    case XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB: return plane.has_value();
    case XR_SPACE_COMPONENT_TYPE_BOUNDED_3D_FB: return box.has_value();
    case XR_SPACE_COMPONENT_TYPE_SEMANTIC_LABELS_FB: return !labels.empty();
    case XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB: return !walls.empty();
    case XR_SPACE_COMPONENT_TYPE_SPACE_CONTAINER_FB: return !children.empty();
    case XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META: return !indices.empty();
    default: return false;
  }
}

XrResult Entity::read(XrRect2Df* out) const {
  *out = *plane;
  return XR_SUCCESS;
}

XrResult Entity::read(XrRect3DfFB* out) const {
  *out = *box;
  return XR_SUCCESS;
}

XrResult Entity::read(XrBoundary2DFB* out) const {
  if (out->type != XR_TYPE_BOUNDARY_2D_FB) return XR_ERROR_VALIDATION_FAILURE;
  return copy(boundary, out->vertexCapacityInput, out->vertexCountOutput, out->vertices);
}

XrResult Entity::read(XrSemanticLabelsFB* out) const {
  if (out->type != XR_TYPE_SEMANTIC_LABELS_FB || (out->bufferCapacityInput && !out->buffer))
    return XR_ERROR_VALIDATION_FAILURE;
  XrSemanticLabelsSupportFlagsFB flags{};
  const char* accepted = nullptr;
  for (auto* next = static_cast<const XrBaseInStructure*>(out->next); next; next = next->next) {
    if (next->type != XR_TYPE_SEMANTIC_LABELS_SUPPORT_INFO_FB) continue;
    const auto* info = reinterpret_cast<const XrSemanticLabelsSupportInfoFB*>(next);
    if (!info->recognizedLabels || !recognized(info->recognizedLabels, "OTHER")) return XR_ERROR_VALIDATION_FAILURE;
    flags = info->flags;
    accepted = info->recognizedLabels;
  }
  std::string text;
  for (auto source : labels) {
    auto name = label(source, flags);
    if (accepted && !recognized(accepted, name)) name = "OTHER";
    if (recognized(text, name)) continue;
    if (!text.empty()) text += ',';
    text += name;
    if (!(flags & XR_SEMANTIC_LABELS_SUPPORT_MULTIPLE_SEMANTIC_LABELS_BIT_FB)) break;
  }
  // OVRPlugin consumes this exact number of bytes, excluding any terminator.
  out->bufferCountOutput = static_cast<std::uint32_t>(text.size());
  if (!out->bufferCapacityInput) return XR_SUCCESS;
  if (out->bufferCapacityInput < text.size()) return XR_ERROR_SIZE_INSUFFICIENT;
  std::memcpy(out->buffer, text.c_str(), std::min<std::size_t>(out->bufferCapacityInput, text.size() + 1));
  return XR_SUCCESS;
}

XrResult Entity::read(XrRoomLayoutFB* out) const {
  if (out->type != XR_TYPE_ROOM_LAYOUT_FB) return XR_ERROR_VALIDATION_FAILURE;
  out->floorUuid = floor;
  out->ceilingUuid = ceiling;
  return copy(walls, out->wallUuidCapacityInput, out->wallUuidCountOutput, out->wallUuids);
}

XrResult Entity::read(XrSpaceContainerFB* out) const {
  if (out->type != XR_TYPE_SPACE_CONTAINER_FB) return XR_ERROR_VALIDATION_FAILURE;
  return copy(children, out->uuidCapacityInput, out->uuidCountOutput, out->uuids);
}

XrResult Entity::read(XrSpaceTriangleMeshMETA* out) const {
  if (out->type != XR_TYPE_SPACE_TRIANGLE_MESH_META || (out->vertexCapacityInput && !out->vertices) ||
      (out->indexCapacityInput && !out->indices)) return XR_ERROR_VALIDATION_FAILURE;
  out->vertexCountOutput = static_cast<std::uint32_t>(vertices.size());
  out->indexCountOutput = static_cast<std::uint32_t>(indices.size());
  if ((out->vertexCapacityInput && out->vertexCapacityInput < vertices.size()) ||
      (out->indexCapacityInput && out->indexCapacityInput < indices.size())) return XR_ERROR_SIZE_INSUFFICIENT;
  if (out->vertexCapacityInput) std::copy(vertices.begin(), vertices.end(), out->vertices);
  if (out->indexCapacityInput) std::copy(indices.begin(), indices.end(), out->indices);
  return XR_SUCCESS;
}

std::optional<XrResult> Provider::advance(XrSession session, const Runtime& runtime, Operation operation,
                                          std::vector<Entity>& entities, std::size_t mesh_budget) {
  const bool mesh = operation == Operation::mesh;
  if (!handle) {
    XrSenseDataProviderCreateInfoSpatialMeshBD detail{XR_TYPE_SENSE_DATA_PROVIDER_CREATE_INFO_SPATIAL_MESH_BD,
                                                     nullptr, 0, XR_SPATIAL_MESH_LOD_MEDIUM_BD};
    XrSenseDataProviderCreateInfoBD create{XR_TYPE_SENSE_DATA_PROVIDER_CREATE_INFO_BD, mesh ? &detail : nullptr,
        mesh ? XR_SENSE_DATA_PROVIDER_TYPE_MESH_BD : XR_SENSE_DATA_PROVIDER_TYPE_SCENE_BD};
    XrSenseDataProviderBD provider{};
    const auto result = SCENE_CALL(xrCreateSenseDataProviderBD, session, &create, &provider);
    if (XR_FAILED(result)) return result;
    handle = provider;
  }
  bool started = false;
  if (step != Step::idle) {
    XrFuturePollInfoEXT info{XR_TYPE_FUTURE_POLL_INFO_EXT, nullptr, future};
    XrFuturePollResultEXT status{XR_TYPE_FUTURE_POLL_RESULT_EXT};
    auto result = SCENE_CALL(xrPollFutureEXT, runtime.instance, &info, &status);
    if (XR_FAILED(result)) {
      close(runtime);
      return result;
    }
    if (status.state == XR_FUTURE_STATE_PENDING_EXT) return {};
    const auto completed = std::exchange(step, Step::idle);
    if (completed == Step::query) {
      XrSenseDataQueryCompletionBD done{XR_TYPE_SENSE_DATA_QUERY_COMPLETION_BD};
      result = SCENE_CALL(xrQuerySenseDataCompleteBD, handle, future, &done);
      if (XR_FAILED(result)) return result;
      if (done.futureResult != XR_SUCCESS) return done.futureResult;
      if (!done.snapshot) return XR_ERROR_RUNTIME_FAILURE;
      result = read_snapshot(session, runtime, done.snapshot, entities, mesh, mesh_budget);
      SCENE_CALL(xrDestroySenseDataSnapshotBD, done.snapshot);
      return result;
    }
    XrFutureCompletionEXT done{XR_TYPE_FUTURE_COMPLETION_EXT};
    result = completed == Step::start ? SCENE_CALL(xrStartSenseDataProviderCompleteBD, session, future, &done)
                                      : SCENE_CALL(xrCaptureSceneCompleteBD, handle, future, &done);
    if (XR_FAILED(result)) return result;
    if (completed == Step::capture || done.futureResult != XR_SUCCESS) return done.futureResult;
    started = true;
  }
  XrSenseDataProviderStateBD state{};
  auto result = SCENE_CALL(xrGetSenseDataProviderStateBD, handle, &state);
  if (XR_FAILED(result)) return result;
  Step pending;
  if (state != XR_SENSE_DATA_PROVIDER_STATE_RUNNING_BD) {
    if (started) return XR_ERROR_RUNTIME_FAILURE;
    XrSenseDataProviderStartInfoBD info{XR_TYPE_SENSE_DATA_PROVIDER_START_INFO_BD};
    result = SCENE_CALL(xrStartSenseDataProviderAsyncBD, handle, &info, &future);
    pending = Step::start;
  } else if (operation == Operation::capture) {
    XrSceneCaptureInfoBD info{XR_TYPE_SCENE_CAPTURE_INFO_BD};
    result = SCENE_CALL(xrCaptureSceneAsyncBD, handle, &info, &future);
    pending = Step::capture;
  } else {
    XrSenseDataQueryInfoBD info{XR_TYPE_SENSE_DATA_QUERY_INFO_BD};
    result = SCENE_CALL(xrQuerySenseDataAsyncBD, handle, &info, &future);
    pending = Step::query;
  }
  if (XR_FAILED(result)) return result;
  step = pending;
  return {};
}

void Provider::pause(const Runtime& runtime) {
  if (!handle) return;
  XrSenseDataProviderStateBD state{};
  if (XR_FAILED(SCENE_CALL(xrGetSenseDataProviderStateBD, handle, &state)) ||
      (state == XR_SENSE_DATA_PROVIDER_STATE_RUNNING_BD && XR_FAILED(SCENE_CALL(xrStopSenseDataProviderBD, handle)))) {
    // A mesh provider must not keep scanning if the normal stop fails.
    SCENE_CALL(xrDestroySenseDataProviderBD, handle);
    *this = {};
  }
}

void Provider::close(const Runtime& runtime) {
  if (!handle) return;
  if (step != Step::idle) {
    XrFutureCancelInfoEXT cancel{XR_TYPE_FUTURE_CANCEL_INFO_EXT, nullptr, future};
    SCENE_CALL(xrCancelFutureEXT, runtime.instance, &cancel);
  }
  pause(runtime);
  if (handle) SCENE_CALL(xrDestroySenseDataProviderBD, handle);
  *this = {};
}
#undef SCENE_CALL
}  // namespace venture::quest_layer::scene
