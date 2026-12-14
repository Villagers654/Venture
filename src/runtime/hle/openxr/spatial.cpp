// XR_FB_spatial_entity, _query, _storage, _container, XR_FB_scene,
// XR_FB_scene_capture and XR_META_spatial_entity_discovery, answered as a Quest.
// A spatial anchor is a host LOCAL reference space fixed where the guest placed
// it, so every host locates it like any other space. Saved anchors last for the
// process: host LOCAL coordinates do not carry over to another host session.
// There is no room until the guest asks for one with a scene capture (a Quest's
// Space Setup): the capture then sets up a room around the host's play area, a
// floor, a ceiling and four walls 2.5 m high, as host STAGE spaces. Queries and
// discovery find saved anchors and the room's entities.
// Every completion is an event on the guest's queue (state().events).
#include "common/log.h"
#include "hle/openxr/state.h"
#include "xr/math.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <random>
#include <set>
#include <utility>

namespace venture::hle::openxr {
namespace {
using UuidKey = std::array<std::uint8_t, XR_UUID_SIZE_EXT>;
UuidKey uuid_key(const XrUuidEXT& uuid) {
  UuidKey key;
  std::memcpy(key.data(), uuid.data, key.size());
  return key;
}
XrUuidEXT uuid_of(const UuidKey& key) {
  XrUuidEXT uuid;
  std::memcpy(uuid.data, key.data(), key.size());
  return uuid;
}
// RFC 4122 version 4, as Quest anchor UUIDs are.
XrUuidEXT new_uuid() {
  static std::mt19937_64 random{std::random_device{}()};
  XrUuidEXT uuid;
  const std::uint64_t words[]{random(), random()};
  std::memcpy(uuid.data, words, sizeof(words));
  uuid.data[6] = std::uint8_t((uuid.data[6] & 0x0f) | 0x40);
  uuid.data[8] = std::uint8_t((uuid.data[8] & 0x3f) | 0x80);
  return uuid;
}
bool valid_pose(const XrPosef& pose) {
  const auto& q = pose.orientation;
  const auto& p = pose.position;
  const float norm = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
  return std::isfinite(norm) && std::abs(norm - 1) <= 0.01f && std::isfinite(p.x) && std::isfinite(p.y) &&
         std::isfinite(p.z);
}
State::SpatialAnchor* anchor(XrSpace space) {
  auto found = state().anchors.find(space);
  return found == state().anchors.end() ? nullptr : &found->second;
}
// A host LOCAL space at `pose`, tracked as the guest's anchor `uuid`.
XrResult make_anchor(XrSession session, const XrPosef& pose, const XrUuidEXT& uuid, XrSpace* out) {
  const XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_LOCAL,
                                        pose};
  const auto result = ::xrCreateReferenceSpace(host_session(session), &info, out);
  if (XR_FAILED(result)) return result;
  *out = guest_space(*out);
  track_handle(*out, "XrSpace", session);
  state().anchors[*out] = {session, uuid, pose};
  return XR_SUCCESS;
}
// Where `space` is at `time` in host LOCAL coordinates.
XrResult locate_in_local(XrSession session, XrSpace space, XrTime time, XrSpaceLocation& where) {
  const XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_LOCAL,
                                        {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace local{};
  auto result = ::xrCreateReferenceSpace(host_session(session), &info, &local);
  if (XR_FAILED(result)) return result;
  result = ::xrLocateSpace(host_space(space), local, time, &where);
  ::xrDestroySpace(local);
  if (XR_SUCCEEDED(result) && !anchor_locatable(space)) where.locationFlags = 0;
  return result;
}
using Entity = State::SceneEntity;
const Entity* scene_entity(XrSpace space) {
  const auto* found = anchor(space);
  return found && found->scene >= 0 && std::size_t(found->scene) < state().room.size() ? &state().room[found->scene]
                                                                                       : nullptr;
}
bool plane(const Entity& e) {
  return e.kind == Entity::Kind::floor || e.kind == Entity::Kind::ceiling || e.kind == Entity::Kind::wall;
}
constexpr float kRoomHeight = 2.5f;
// The components a room entity has, all enabled, besides LOCATABLE.
bool entity_component(const Entity& e, XrSpaceComponentTypeFB type) {
  switch (type) {
    case XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB: return true;
    case XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB: return e.kind == Entity::Kind::room && enabled("XR_FB_scene");
    case XR_SPACE_COMPONENT_TYPE_SPACE_CONTAINER_FB:
      return e.kind == Entity::Kind::room && enabled("XR_FB_spatial_entity_container");
    case XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB: return plane(e) && enabled("XR_FB_scene");
    case XR_SPACE_COMPONENT_TYPE_SEMANTIC_LABELS_FB:
      return e.kind != Entity::Kind::room && enabled("XR_FB_scene");
    case XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META:
      return e.kind == Entity::Kind::mesh && enabled("XR_META_spatial_entity_mesh");
    default: return false;
  }
}
const char* entity_label(const Entity& e) {
  switch (e.kind) {
    case Entity::Kind::floor: return "FLOOR";
    case Entity::Kind::ceiling: return "CEILING";
    case Entity::Kind::wall: return "WALL_FACE";
    case Entity::Kind::mesh: return "GLOBAL_MESH";
    default: return "";
  }
}
// Sets up the room a Quest's Space Setup leaves: the host's play area (3 x 3 m
// when the host has none, or a smaller one) with walls 2.5 m high, centered on
// the STAGE origin, floor at y 0.
void set_up_room(XrSession session) {
  if (!state().room.empty()) return;
  float w = 3, d = 3;
  XrExtent2Df bounds{};
  if (XR_SUCCEEDED(::xrGetReferenceSpaceBoundsRect(host_session(session), XR_REFERENCE_SPACE_TYPE_STAGE, &bounds)) &&
      std::isfinite(bounds.width) && std::isfinite(bounds.height) && bounds.width >= 1 && bounds.height >= 1) {
    w = bounds.width;
    d = bounds.height;
  }
  constexpr float h = kRoomHeight, r = 0.70710678f;
  const auto entity = [](Entity::Kind kind, XrQuaternionf q, XrVector3f p, float x, float y) {
    Entity e;
    e.kind = kind;
    const auto uuid = new_uuid();
    std::memcpy(e.uuid.data(), uuid.data, e.uuid.size());
    e.pose = {q, p};
    e.bounds = {{-x / 2, -y / 2}, {x, y}};
    if (kind != Entity::Kind::room) e.boundary = {{-x / 2, -y / 2}, {x / 2, -y / 2}, {x / 2, y / 2}, {-x / 2, y / 2}};
    return e;
  };
  auto& room = state().room;
  room.push_back(entity(Entity::Kind::room, {0, 0, 0, 1}, {0, 0, 0}, 0, 0));
  // A plane's +Z points out of the room, as on a Quest (Unity's forward, -Z, faces in).
  // The floor's +Z points down: its X is the room's X, its Y the room's +Z.
  room.push_back(entity(Entity::Kind::floor, {r, 0, 0, r}, {0, 0, 0}, w, d));
  // The ceiling's +Z points up: its Y is the room's -Z.
  room.push_back(entity(Entity::Kind::ceiling, {-r, 0, 0, r}, {0, h, 0}, w, d));
  // Walls, Y up, in order around the room.
  room.push_back(entity(Entity::Kind::wall, {0, 1, 0, 0}, {0, h / 2, -d / 2}, w, h));
  room.push_back(entity(Entity::Kind::wall, {0, r, 0, r}, {w / 2, h / 2, 0}, d, h));
  room.push_back(entity(Entity::Kind::wall, {0, 0, 0, 1}, {0, h / 2, d / 2}, w, h));
  room.push_back(entity(Entity::Kind::wall, {0, -r, 0, r}, {-w / 2, h / 2, 0}, d, h));
  // The global mesh MRUK loads for the room (games that cut into the walls need
  // it): the room's box, at the floor's centre.
  if (enabled("XR_META_spatial_entity_mesh")) {
    room.push_back(entity(Entity::Kind::mesh, {0, 0, 0, 1}, {0, 0, 0}, w, d));
    room.back().boundary.clear();
  }
  log::info("xr", "Scene capture sets up a {:.1f} x {:.1f} m room, {:.1f} m high, on the play area", w, d, h);
}
// The session's space for room entity `index`, loaded once per session.
XrResult scene_anchor(XrSession session, int index, XrSpace* out) {
  for (const auto& [handle, live] : state().anchors)
    if (live.session == session && live.scene == index) return *out = handle, XR_SUCCESS;
  const auto& e = state().room[index];
  XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_STAGE, e.pose};
  auto result = ::xrCreateReferenceSpace(host_session(session), &info, out);
  if (XR_FAILED(result)) {
    // A host without a stage: the floor is taken 1.6 m under where LOCAL starts.
    info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    info.poseInReferenceSpace.position.y -= 1.6f;
    result = ::xrCreateReferenceSpace(host_session(session), &info, out);
  }
  if (XR_FAILED(result)) return result;
  *out = guest_space(*out);
  track_handle(*out, "XrSpace", session);
  state().anchors[*out] = {session, uuid_of(e.uuid), e.pose, true, false, index};
  return XR_SUCCESS;
}
constexpr XrSpaceLocationFlags kPoseValid = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
bool anchor_component(XrSpaceComponentTypeFB type) {
  return type == XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB ||
         (type == XR_SPACE_COMPONENT_TYPE_STORABLE_FB && enabled("XR_FB_spatial_entity_storage"));
}
// Logs once per kind of entity and component what a guest asked a room entity for
// that it does not have.
void log_missing(const Entity* e, XrSpaceComponentTypeFB type) {
  static std::set<std::pair<int, int>> seen;
  if (seen.insert({e ? int(e->kind) : -1, int(type)}).second)
    log::info("xr", "Scene: component {} asked of a {} it lacks", int(type),
              e ? (e->kind == Entity::Kind::room ? "room" : entity_label(*e)) : "non-scene space");
}
// The room entity behind `space` when it has `component`, or why not.
XrResult scene_component(XrSession session, XrSpace space, const void* output, const char* extension,
                         XrSpaceComponentTypeFB component, const Entity*& entity) {
  if (!valid_handle(session, "XrSession") || !valid_handle(space, "XrSpace")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled(extension)) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!output) return XR_ERROR_VALIDATION_FAILURE;
  entity = scene_entity(space);
  if (entity && entity_component(*entity, component)) return XR_SUCCESS;
  if (entity) log_missing(entity, component);
  return XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB;
}
// Selects among anchors and room entities as a query or discovery filter does:
// by UUID or by component (an anchor's own or a room entity's).
struct Candidate {
  UuidKey uuid;
  int scene;  // -1 for a saved anchor
  XrPosef pose;
  bool has(XrSpaceComponentTypeFB type) const {
    return scene >= 0 ? entity_component(state().room[scene], type) : anchor_component(type);
  }
};
std::vector<Candidate> candidates() {
  std::vector<Candidate> all;
  for (const auto& [uuid, pose] : state().saved_anchors) all.push_back({uuid, -1, pose});
  for (std::size_t i = 0; i < state().room.size(); ++i)
    all.push_back({state().room[i].uuid, int(i), state().room[i].pose});
  return all;
}
// The session's space for a candidate, loaded once per session.
XrResult load(XrSession session, const Candidate& c, XrSpace* out) {
  if (c.scene >= 0) return scene_anchor(session, c.scene, out);
  for (const auto& [handle, live] : state().anchors)
    if (live.session == session && live.scene < 0 && uuid_key(live.uuid) == c.uuid) return *out = handle, XR_SUCCESS;
  return make_anchor(session, c.pose, uuid_of(c.uuid), out);
}
}  // namespace

namespace guest {
XrResult xrCreateSpatialAnchorFB(XrSession session, const XrSpatialAnchorCreateInfoFB* info,
                                 XrAsyncRequestIdFB* requestId) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(session, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_spatial_entity")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!requestId || !info || info->type != XR_TYPE_SPATIAL_ANCHOR_CREATE_INFO_FB) return XR_ERROR_VALIDATION_FAILURE;
  if (!valid_handle(info->space, "XrSpace")) return XR_ERROR_HANDLE_INVALID;
  if (!valid_pose(info->poseInSpace)) return XR_ERROR_POSE_INVALID;
  if (info->time <= 0) return XR_ERROR_TIME_INVALID;
  XrSpaceLocation where{XR_TYPE_SPACE_LOCATION};
  const auto located = locate_in_local(session, info->space, info->time, where);
  if (located == XR_ERROR_TIME_INVALID || located == XR_ERROR_HANDLE_INVALID) return located;
  XrEventDataSpatialAnchorCreateCompleteFB done{XR_TYPE_EVENT_DATA_SPATIAL_ANCHOR_CREATE_COMPLETE_FB};
  done.requestId = *requestId = state().next_request++;
  // A space that is not tracked now gives no world position: the request fails as on a Quest.
  done.result = XR_FAILED(located) ? located
              : (where.locationFlags & kPoseValid) != kPoseValid ? XR_ERROR_RUNTIME_FAILURE
              : make_anchor(session, venture::xr::compose(where.pose, info->poseInSpace), new_uuid(), &done.space);
  if (XR_SUCCEEDED(done.result)) done.uuid = state().anchors.at(done.space).uuid;
  log::info("xr", "Spatial anchor request {} result={} space={}", done.requestId, int(done.result),
            reinterpret_cast<std::uintptr_t>(done.space));
  queue_event(done);
  return XR_SUCCESS;
}
XrResult xrGetSpaceUuidFB(XrSpace space, XrUuidEXT* uuid) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(space, "XrSpace")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_spatial_entity")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto* found = anchor(space);
  if (!uuid || !found) return XR_ERROR_VALIDATION_FAILURE;
  *uuid = found->uuid;
  return XR_SUCCESS;
}
XrResult xrEnumerateSpaceSupportedComponentsFB(XrSpace space, uint32_t componentTypeCapacityInput,
                                               uint32_t* componentTypeCountOutput,
                                               XrSpaceComponentTypeFB* componentTypes) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(space, "XrSpace")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_spatial_entity")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!componentTypeCountOutput || (componentTypeCapacityInput && !componentTypes)) return XR_ERROR_VALIDATION_FAILURE;
  // Reference and action spaces are not spatial entities and have no components.
  std::vector<XrSpaceComponentTypeFB> types;
  if (const auto* e = scene_entity(space)) {
    for (const auto type : {XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB,
                            XR_SPACE_COMPONENT_TYPE_SEMANTIC_LABELS_FB, XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB,
                            XR_SPACE_COMPONENT_TYPE_SPACE_CONTAINER_FB, XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META})
      if (entity_component(*e, type)) types.push_back(type);
  } else if (anchor(space)) {
    types.push_back(XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB);
    if (enabled("XR_FB_spatial_entity_storage")) types.push_back(XR_SPACE_COMPONENT_TYPE_STORABLE_FB);
  }
  *componentTypeCountOutput = std::uint32_t(types.size());
  if (!componentTypeCapacityInput) return XR_SUCCESS;
  if (componentTypeCapacityInput < types.size()) return XR_ERROR_SIZE_INSUFFICIENT;
  std::copy(types.begin(), types.end(), componentTypes);
  return XR_SUCCESS;
}
XrResult xrSetSpaceComponentStatusFB(XrSpace space, const XrSpaceComponentStatusSetInfoFB* info,
                                     XrAsyncRequestIdFB* requestId) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(space, "XrSpace")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_spatial_entity")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!requestId || !info || info->type != XR_TYPE_SPACE_COMPONENT_STATUS_SET_INFO_FB) return XR_ERROR_VALIDATION_FAILURE;
  auto* found = anchor(space);
  const auto* entity = scene_entity(space);
  if (!found || (entity ? !entity_component(*entity, info->componentType) : !anchor_component(info->componentType)))
    return XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB;
  // A room entity's scene components stay on, as a Quest's do.
  if (info->componentType != XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB && entity)
    return info->enabled ? XR_ERROR_SPACE_COMPONENT_STATUS_ALREADY_SET_FB : XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB;
  auto& status = info->componentType == XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB ? found->locatable : found->storable;
  if (status == bool(info->enabled)) return XR_ERROR_SPACE_COMPONENT_STATUS_ALREADY_SET_FB;
  status = info->enabled;
  XrEventDataSpaceSetStatusCompleteFB done{XR_TYPE_EVENT_DATA_SPACE_SET_STATUS_COMPLETE_FB};
  done.requestId = *requestId = state().next_request++;
  done.result = XR_SUCCESS;
  done.space = space;
  done.uuid = found->uuid;
  done.componentType = info->componentType;
  done.enabled = info->enabled ? XR_TRUE : XR_FALSE;
  queue_event(done);
  return XR_SUCCESS;
}
XrResult xrGetSpaceComponentStatusFB(XrSpace space, XrSpaceComponentTypeFB componentType,
                                     XrSpaceComponentStatusFB* status) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(space, "XrSpace")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_spatial_entity")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!status) return XR_ERROR_VALIDATION_FAILURE;
  if (status->type != XR_TYPE_SPACE_COMPONENT_STATUS_FB) {
    // Some OVRPlugin builds pass the output untyped; a Quest fills it all the same.
    static bool logged = false;
    if (!std::exchange(logged, true))
      log::info("xr", "xrGetSpaceComponentStatusFB output has type {}, filled as XrSpaceComponentStatusFB",
                int(status->type));
    if (status->type != XR_TYPE_UNKNOWN) return XR_ERROR_VALIDATION_FAILURE;
  }
  const auto* found = anchor(space);
  const auto* entity = scene_entity(space);
  if (!found || (entity ? !entity_component(*entity, componentType) : !anchor_component(componentType))) {
    if (entity) log_missing(entity, componentType);
    return XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB;
  }
  status->enabled = (componentType == XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB ? found->locatable
                     : entity                                              ? true
                                                                           : found->storable)
                        ? XR_TRUE : XR_FALSE;
  status->changePending = XR_FALSE;
  return XR_SUCCESS;
}

XrResult xrQuerySpacesFB(XrSession session, const XrSpaceQueryInfoBaseHeaderFB* info, XrAsyncRequestIdFB* requestId) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(session, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_spatial_entity_query")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!requestId || !info || info->type != XR_TYPE_SPACE_QUERY_INFO_FB) return XR_ERROR_VALIDATION_FAILURE;
  const auto& query = *reinterpret_cast<const XrSpaceQueryInfoFB*>(info);
  if (query.queryAction != XR_SPACE_QUERY_ACTION_LOAD_FB) return XR_ERROR_VALIDATION_FAILURE;
  // What a filter selects. Every anchor and room entity is in LOCAL storage.
  const auto matches = [](const XrSpaceFilterInfoBaseHeaderFB* filter, const Candidate& c, bool& valid) {
    valid = true;
    for (auto p = reinterpret_cast<const XrBaseInStructure*>(filter ? filter->next : nullptr); p; p = p->next)
      if (p->type == XR_TYPE_SPACE_STORAGE_LOCATION_FILTER_INFO_FB &&
          reinterpret_cast<const XrSpaceStorageLocationFilterInfoFB*>(p)->location != XR_SPACE_STORAGE_LOCATION_LOCAL_FB)
        return false;
    if (!filter) return true;
    if (filter->type == XR_TYPE_SPACE_UUID_FILTER_INFO_FB) {
      const auto& uuids = *reinterpret_cast<const XrSpaceUuidFilterInfoFB*>(filter);
      if (uuids.uuidCount && !uuids.uuids) return valid = false;
      for (std::uint32_t i = 0; i < uuids.uuidCount; ++i)
        if (uuid_key(uuids.uuids[i]) == c.uuid) return true;
      return false;
    }
    if (filter->type == XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB)
      return c.has(reinterpret_cast<const XrSpaceComponentFilterInfoFB*>(filter)->componentType);
    return valid = false;
  };
  std::vector<XrSpaceQueryResultFB> results;
  for (const auto& c : candidates()) {
    bool valid = true, excluded = false;
    const bool selected = matches(query.filter, c, valid);
    if (!valid) return XR_ERROR_VALIDATION_FAILURE;
    if (query.excludeFilter) {
      excluded = matches(query.excludeFilter, c, valid);
      if (!valid) return XR_ERROR_VALIDATION_FAILURE;
    }
    if (!selected || excluded || (query.maxResultCount && results.size() >= query.maxResultCount)) continue;
    XrSpace space{};
    if (XR_FAILED(load(session, c, &space))) continue;
    results.push_back({space, uuid_of(c.uuid)});
  }
  const auto id = *requestId = state().next_request++;
  log::info("xr", "Space query {} found {} anchors and room entities{}", id, results.size(),
            query.filter && query.filter->type == XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB ? " (component filter)" : "");
  // Results not retrieved stay bounded.
  while (state().space_queries.size() >= 64) state().space_queries.erase(state().space_queries.begin());
  state().space_queries[id] = std::move(results);
  queue_event(XrEventDataSpaceQueryResultsAvailableFB{XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB, nullptr, id});
  queue_event(XrEventDataSpaceQueryCompleteFB{XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB, nullptr, id, XR_SUCCESS});
  return XR_SUCCESS;
}
XrResult xrRetrieveSpaceQueryResultsFB(XrSession session, XrAsyncRequestIdFB requestId, XrSpaceQueryResultsFB* results) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(session, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_spatial_entity_query")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!results || results->type != XR_TYPE_SPACE_QUERY_RESULTS_FB ||
      (results->resultCapacityInput && !results->results))
    return XR_ERROR_VALIDATION_FAILURE;
  auto found = state().space_queries.find(requestId);
  if (found == state().space_queries.end()) return XR_ERROR_VALIDATION_FAILURE;
  const auto& list = found->second;
  results->resultCountOutput = std::uint32_t(list.size());
  if (!results->resultCapacityInput) return XR_SUCCESS;
  if (results->resultCapacityInput < list.size()) return XR_ERROR_SIZE_INSUFFICIENT;
  std::copy(list.begin(), list.end(), results->results);
  state().space_queries.erase(found);
  return XR_SUCCESS;
}

XrResult xrSaveSpaceFB(XrSession session, const XrSpaceSaveInfoFB* info, XrAsyncRequestIdFB* requestId) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(session, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_spatial_entity_storage")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!requestId || !info || info->type != XR_TYPE_SPACE_SAVE_INFO_FB) return XR_ERROR_VALIDATION_FAILURE;
  if (!valid_handle(info->space, "XrSpace")) return XR_ERROR_HANDLE_INVALID;
  if ((info->location != XR_SPACE_STORAGE_LOCATION_LOCAL_FB && info->location != XR_SPACE_STORAGE_LOCATION_CLOUD_FB) ||
      info->persistenceMode != XR_SPACE_PERSISTENCE_MODE_INDEFINITE_FB)
    return XR_ERROR_VALIDATION_FAILURE;
  const auto* found = anchor(info->space);
  if (!found || !found->storable) return XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB;
  XrEventDataSpaceSaveCompleteFB done{XR_TYPE_EVENT_DATA_SPACE_SAVE_COMPLETE_FB};
  done.requestId = *requestId = state().next_request++;
  done.space = info->space;
  done.uuid = found->uuid;
  done.location = info->location;
  // No account cloud: a Quest without anchor sharing declines cloud saves.
  done.result = info->location == XR_SPACE_STORAGE_LOCATION_CLOUD_FB ? XR_ERROR_SPACE_CLOUD_STORAGE_DISABLED_FB : XR_SUCCESS;
  if (XR_SUCCEEDED(done.result)) state().saved_anchors[uuid_key(found->uuid)] = found->pose;
  queue_event(done);
  return XR_SUCCESS;
}
XrResult xrEraseSpaceFB(XrSession session, const XrSpaceEraseInfoFB* info, XrAsyncRequestIdFB* requestId) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(session, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_spatial_entity_storage")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!requestId || !info || info->type != XR_TYPE_SPACE_ERASE_INFO_FB) return XR_ERROR_VALIDATION_FAILURE;
  if (!valid_handle(info->space, "XrSpace")) return XR_ERROR_HANDLE_INVALID;
  if (info->location != XR_SPACE_STORAGE_LOCATION_LOCAL_FB && info->location != XR_SPACE_STORAGE_LOCATION_CLOUD_FB)
    return XR_ERROR_VALIDATION_FAILURE;
  const auto* found = anchor(info->space);
  if (!found || !found->storable) return XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB;
  XrEventDataSpaceEraseCompleteFB done{XR_TYPE_EVENT_DATA_SPACE_ERASE_COMPLETE_FB};
  done.requestId = *requestId = state().next_request++;
  done.space = info->space;
  done.uuid = found->uuid;
  done.location = info->location;
  done.result = info->location == XR_SPACE_STORAGE_LOCATION_CLOUD_FB ? XR_ERROR_SPACE_CLOUD_STORAGE_DISABLED_FB : XR_SUCCESS;
  if (XR_SUCCEEDED(done.result)) state().saved_anchors.erase(uuid_key(found->uuid));
  queue_event(done);
  return XR_SUCCESS;
}

XrResult xrGetSpaceBoundingBox2DFB(XrSession session, XrSpace space, XrRect2Df* boundingBox2DOutput) {
  std::lock_guard lock(state().mutex);
  const Entity* e = nullptr;
  const auto result =
      scene_component(session, space, boundingBox2DOutput, "XR_FB_scene", XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB, e);
  if (XR_SUCCEEDED(result)) *boundingBox2DOutput = e->bounds;
  return result;
}
XrResult xrGetSpaceBoundingBox3DFB(XrSession session, XrSpace space, XrRect3DfFB* boundingBox3DOutput) {
  std::lock_guard lock(state().mutex);
  const Entity* e = nullptr;
  return scene_component(session, space, boundingBox3DOutput, "XR_FB_scene", XR_SPACE_COMPONENT_TYPE_BOUNDED_3D_FB, e);
}
XrResult xrGetSpaceSemanticLabelsFB(XrSession session, XrSpace space, XrSemanticLabelsFB* semanticLabelsOutput) {
  std::lock_guard lock(state().mutex);
  if (semanticLabelsOutput && (semanticLabelsOutput->type != XR_TYPE_SEMANTIC_LABELS_FB ||
                               (semanticLabelsOutput->bufferCapacityInput && !semanticLabelsOutput->buffer)))
    return XR_ERROR_VALIDATION_FAILURE;
  const Entity* e = nullptr;
  const auto result = scene_component(session, space, semanticLabelsOutput, "XR_FB_scene",
                                      XR_SPACE_COMPONENT_TYPE_SEMANTIC_LABELS_FB, e);
  if (XR_FAILED(result)) return result;
  // The count is the label's characters without a terminating null: OVRPlugin
  // makes the string from exactly that many bytes, so
  // a counted null ends up inside it and MRUK knows no "FLOOR " (Hell Horde's
  // room had no floor and the game quit). A null still follows where it fits.
  const std::string_view label = entity_label(*e);
  semanticLabelsOutput->bufferCountOutput = std::uint32_t(label.size());
  if (!semanticLabelsOutput->bufferCapacityInput) return XR_SUCCESS;
  if (semanticLabelsOutput->bufferCapacityInput < label.size()) return XR_ERROR_SIZE_INSUFFICIENT;
  std::memcpy(semanticLabelsOutput->buffer, label.data(), label.size());
  if (semanticLabelsOutput->bufferCapacityInput > label.size()) semanticLabelsOutput->buffer[label.size()] = 0;
  return XR_SUCCESS;
}
XrResult xrGetSpaceBoundary2DFB(XrSession session, XrSpace space, XrBoundary2DFB* boundary2DOutput) {
  std::lock_guard lock(state().mutex);
  if (boundary2DOutput && (boundary2DOutput->type != XR_TYPE_BOUNDARY_2D_FB ||
                           (boundary2DOutput->vertexCapacityInput && !boundary2DOutput->vertices)))
    return XR_ERROR_VALIDATION_FAILURE;
  const Entity* e = nullptr;
  const auto result =
      scene_component(session, space, boundary2DOutput, "XR_FB_scene", XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB, e);
  if (XR_FAILED(result)) return result;
  boundary2DOutput->vertexCountOutput = std::uint32_t(e->boundary.size());
  if (!boundary2DOutput->vertexCapacityInput) return XR_SUCCESS;
  if (boundary2DOutput->vertexCapacityInput < e->boundary.size()) return XR_ERROR_SIZE_INSUFFICIENT;
  std::copy(e->boundary.begin(), e->boundary.end(), boundary2DOutput->vertices);
  return XR_SUCCESS;
}
XrResult xrGetSpaceRoomLayoutFB(XrSession session, XrSpace space, XrRoomLayoutFB* roomLayoutOutput) {
  std::lock_guard lock(state().mutex);
  if (roomLayoutOutput && (roomLayoutOutput->type != XR_TYPE_ROOM_LAYOUT_FB ||
                           (roomLayoutOutput->wallUuidCapacityInput && !roomLayoutOutput->wallUuids)))
    return XR_ERROR_VALIDATION_FAILURE;
  const Entity* e = nullptr;
  const auto result =
      scene_component(session, space, roomLayoutOutput, "XR_FB_scene", XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB, e);
  if (XR_FAILED(result)) return result;
  std::vector<XrUuidEXT> walls;
  for (const auto& other : state().room) {
    if (other.kind == Entity::Kind::floor) roomLayoutOutput->floorUuid = uuid_of(other.uuid);
    if (other.kind == Entity::Kind::ceiling) roomLayoutOutput->ceilingUuid = uuid_of(other.uuid);
    if (other.kind == Entity::Kind::wall) walls.push_back(uuid_of(other.uuid));
  }
  roomLayoutOutput->wallUuidCountOutput = std::uint32_t(walls.size());
  if (!roomLayoutOutput->wallUuidCapacityInput) return XR_SUCCESS;
  if (roomLayoutOutput->wallUuidCapacityInput < walls.size()) return XR_ERROR_SIZE_INSUFFICIENT;
  std::copy(walls.begin(), walls.end(), roomLayoutOutput->wallUuids);
  return XR_SUCCESS;
}
XrResult xrGetSpaceContainerFB(XrSession session, XrSpace space, XrSpaceContainerFB* spaceContainerOutput) {
  std::lock_guard lock(state().mutex);
  if (spaceContainerOutput && (spaceContainerOutput->type != XR_TYPE_SPACE_CONTAINER_FB ||
                               (spaceContainerOutput->uuidCapacityInput && !spaceContainerOutput->uuids)))
    return XR_ERROR_VALIDATION_FAILURE;
  const Entity* e = nullptr;
  const auto result = scene_component(session, space, spaceContainerOutput, "XR_FB_spatial_entity_container",
                                      XR_SPACE_COMPONENT_TYPE_SPACE_CONTAINER_FB, e);
  if (XR_FAILED(result)) return result;
  // The room holds its planes and its global mesh.
  std::vector<XrUuidEXT> children;
  for (const auto& other : state().room)
    if (other.kind != Entity::Kind::room) children.push_back(uuid_of(other.uuid));
  spaceContainerOutput->uuidCountOutput = std::uint32_t(children.size());
  if (!spaceContainerOutput->uuidCapacityInput) return XR_SUCCESS;
  if (spaceContainerOutput->uuidCapacityInput < children.size()) return XR_ERROR_SIZE_INSUFFICIENT;
  std::copy(children.begin(), children.end(), spaceContainerOutput->uuids);
  return XR_SUCCESS;
}
// XR_META_spatial_entity_mesh: the global mesh is the room's box, its triangles
// facing into the room (counterclockwise seen from inside), in the entity's space.
XrResult xrGetSpaceTriangleMeshMETA(XrSpace space, const XrSpaceTriangleMeshGetInfoMETA* getInfo,
                                    XrSpaceTriangleMeshMETA* triangleMeshOutput) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(space, "XrSpace")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_META_spatial_entity_mesh")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!getInfo || getInfo->type != XR_TYPE_SPACE_TRIANGLE_MESH_GET_INFO_META || !triangleMeshOutput ||
      triangleMeshOutput->type != XR_TYPE_SPACE_TRIANGLE_MESH_META ||
      (triangleMeshOutput->vertexCapacityInput && !triangleMeshOutput->vertices) ||
      (triangleMeshOutput->indexCapacityInput && !triangleMeshOutput->indices))
    return XR_ERROR_VALIDATION_FAILURE;
  const auto* e = scene_entity(space);
  if (!e || !entity_component(*e, XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META)) {
    log_missing(e, XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META);
    return XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB;
  }
  const float x = e->bounds.extent.width / 2, z = e->bounds.extent.height / 2, h = kRoomHeight;
  // Corners: bit 0 +X, bit 1 up, bit 2 +Z.
  std::array<XrVector3f, 8> corners{};
  for (int i = 0; i < 8; ++i) corners[i] = {i & 1 ? x : -x, i & 2 ? h : 0.f, i & 4 ? z : -z};
  // Each face as a quad of corners; the winding is set below from the face's side.
  constexpr std::array<std::array<std::uint32_t, 4>, 6> faces{{
      {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 5, 7, 6}, {0, 2, 6, 4}, {1, 3, 7, 5}}};
  std::vector<std::uint32_t> indices;
  const XrVector3f centre{0, h / 2, 0};
  for (const auto& f : faces)
    for (const auto& t : {std::array{f[0], f[1], f[2]}, std::array{f[0], f[2], f[3]}}) {
      const auto &a = corners[t[0]], &b = corners[t[1]], &c = corners[t[2]];
      const XrVector3f u{b.x - a.x, b.y - a.y, b.z - a.z}, v{c.x - a.x, c.y - a.y, c.z - a.z};
      const XrVector3f n{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
      const bool inward = n.x * (centre.x - a.x) + n.y * (centre.y - a.y) + n.z * (centre.z - a.z) > 0;
      indices.insert(indices.end(), {t[0], inward ? t[1] : t[2], inward ? t[2] : t[1]});
    }
  triangleMeshOutput->vertexCountOutput = std::uint32_t(corners.size());
  triangleMeshOutput->indexCountOutput = std::uint32_t(indices.size());
  if (!triangleMeshOutput->vertexCapacityInput && !triangleMeshOutput->indexCapacityInput) return XR_SUCCESS;
  if (triangleMeshOutput->vertexCapacityInput < corners.size() ||
      triangleMeshOutput->indexCapacityInput < indices.size())
    return XR_ERROR_SIZE_INSUFFICIENT;
  std::copy(corners.begin(), corners.end(), triangleMeshOutput->vertices);
  std::copy(indices.begin(), indices.end(), triangleMeshOutput->indices);
  return XR_SUCCESS;
}
XrResult xrDiscoverSpacesMETA(XrSession session, const XrSpaceDiscoveryInfoMETA* info, XrAsyncRequestIdFB* requestId) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(session, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_META_spatial_entity_discovery")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!requestId || !info || info->type != XR_TYPE_SPACE_DISCOVERY_INFO_META || (info->filterCount && !info->filters))
    return XR_ERROR_VALIDATION_FAILURE;
  // A space is discovered when it passes any filter (none: every space).
  for (std::uint32_t i = 0; i < info->filterCount; ++i) {
    const auto* filter = info->filters[i];
    if (!filter) return XR_ERROR_VALIDATION_FAILURE;
    if (filter->type == XR_TYPE_SPACE_FILTER_UUID_META) {
      const auto& uuids = *reinterpret_cast<const XrSpaceFilterUuidMETA*>(filter);
      if (!uuids.uuidCount || !uuids.uuids) return XR_ERROR_VALIDATION_FAILURE;
    } else if (filter->type != XR_TYPE_SPACE_FILTER_COMPONENT_META) {
      return XR_ERROR_VALIDATION_FAILURE;
    }
  }
  const auto passes = [&](const Candidate& c) {
    if (!info->filterCount) return true;
    for (std::uint32_t i = 0; i < info->filterCount; ++i) {
      const auto* filter = info->filters[i];
      if (filter->type == XR_TYPE_SPACE_FILTER_COMPONENT_META) {
        if (c.has(reinterpret_cast<const XrSpaceFilterComponentMETA*>(filter)->componentType)) return true;
        continue;
      }
      const auto& uuids = *reinterpret_cast<const XrSpaceFilterUuidMETA*>(filter);
      if (std::any_of(uuids.uuids, uuids.uuids + uuids.uuidCount,
                      [&](const XrUuidEXT& u) { return uuid_key(u) == c.uuid; }))
        return true;
    }
    return false;
  };
  std::vector<XrSpaceQueryResultFB> results;
  for (const auto& c : candidates()) {
    XrSpace space{};
    if (passes(c) && XR_SUCCEEDED(load(session, c, &space))) results.push_back({space, uuid_of(c.uuid)});
  }
  const auto id = *requestId = state().next_request++;
  log::info("xr", "Space discovery {} found {} anchors and room entities", id, results.size());
  while (state().space_queries.size() >= 64) state().space_queries.erase(state().space_queries.begin());
  state().space_queries[id] = std::move(results);
  queue_event(XrEventDataSpaceDiscoveryResultsAvailableMETA{XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_RESULTS_AVAILABLE_META,
                                                            nullptr, id});
  queue_event(XrEventDataSpaceDiscoveryCompleteMETA{XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_COMPLETE_META, nullptr, id,
                                                    XR_SUCCESS});
  return XR_SUCCESS;
}
XrResult xrRetrieveSpaceDiscoveryResultsMETA(XrSession session, XrAsyncRequestIdFB requestId,
                                             XrSpaceDiscoveryResultsMETA* results) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(session, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_META_spatial_entity_discovery")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!results || results->type != XR_TYPE_SPACE_DISCOVERY_RESULTS_META ||
      (results->resultCapacityInput && !results->results))
    return XR_ERROR_VALIDATION_FAILURE;
  auto found = state().space_queries.find(requestId);
  if (found == state().space_queries.end()) return XR_ERROR_VALIDATION_FAILURE;
  const auto& list = found->second;
  results->resultCountOutput = std::uint32_t(list.size());
  if (!results->resultCapacityInput) return XR_SUCCESS;
  if (results->resultCapacityInput < list.size()) return XR_ERROR_SIZE_INSUFFICIENT;
  for (std::size_t i = 0; i < list.size(); ++i) results->results[i] = {list[i].space, list[i].uuid};
  state().space_queries.erase(found);
  return XR_SUCCESS;
}
XrResult xrRequestSceneCaptureFB(XrSession session, const XrSceneCaptureRequestInfoFB* info,
                                 XrAsyncRequestIdFB* requestId) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(session, "XrSession")) return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_scene_capture")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!requestId || !info || info->type != XR_TYPE_SCENE_CAPTURE_REQUEST_INFO_FB ||
      (info->requestByteCount && !info->request))
    return XR_ERROR_VALIDATION_FAILURE;
  // Space Setup finishes at once with the room around the play area.
  set_up_room(session);
  const auto id = *requestId = state().next_request++;
  log::info("xr", "Scene capture request {} completes with the room", id);
  queue_event(XrEventDataSceneCaptureCompleteFB{XR_TYPE_EVENT_DATA_SCENE_CAPTURE_COMPLETE_FB, nullptr, id, XR_SUCCESS});
  return XR_SUCCESS;
}
}  // namespace guest
}  // namespace venture::hle::openxr
