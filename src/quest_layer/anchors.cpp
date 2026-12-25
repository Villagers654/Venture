#include "quest_layer/anchors.h"
#include "quest_layer/records.h"
#include "quest_layer/scene.h"

#include "xr/math.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <random>
#include <vector>

namespace venture::quest_layer::anchors {
namespace {
// Host LOCAL reference spaces let the compositor locate the anchor in
// exactly the same coordinate system as the game's other spaces. Never
// reuse a pose from a previous session's origin.
struct Anchor {
  XrUuidEXT uuid;
  XrPosef pose;
  XrSpace space;
  bool locatable = true, storable = true, saved = false;
  std::optional<scene::Entity> item;
  std::set<XrSpaceComponentTypeFB> disabled;

  bool enabled(XrSpaceComponentTypeFB type) const {
    if (type == XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB) return locatable;
    if (type == XR_SPACE_COMPONENT_TYPE_STORABLE_FB) return storable;
    return !disabled.contains(type);
  }
};

struct Query {
  XrAsyncRequestIdFB id;
  bool discovery;
  std::vector<XrSpaceQueryResultFB> results;
};

struct Session;

// A BD provider can complete much later, once xrQuerySpacesFB's input
// structures are gone. Copy the filters and never retain game pointers.
struct Filter {
  std::vector<XrUuidEXT> ids;
  std::vector<XrSpaceComponentTypeFB> components;
  bool local = true;

  bool add(std::uint32_t count, const XrUuidEXT* uuids) {
    if (!count || !uuids || count > 4096 - ids.size()) return false;
    ids.insert(ids.end(), uuids, uuids + count);
    return true;
  }
  bool read(const XrSpaceFilterInfoBaseHeaderFB* filter);
  bool matches(const Session& store, const Anchor& anchor, bool any = false) const;
};

struct Request {
  XrAsyncRequestIdFB id;
  bool discovery, capture;
  std::uint32_t limit;
  Filter include;
  std::optional<Filter> exclude;
  bool query_scene = false, query_mesh = false;
  bool scene_updated = false, retried = false;
  std::vector<scene::Entity> results;
  XrDuration timeout = XR_INFINITE_DURATION;
  std::chrono::steady_clock::time_point submitted{};

  bool expired() const {
    return timeout > 0 && timeout != XR_INFINITE_DURATION &&
           std::chrono::steady_clock::now() - submitted >= std::chrono::nanoseconds(timeout);
  }
};

struct Session {
  Runtime runtime;
  std::vector<Anchor> anchors;
  std::deque<Query> queries;
  std::deque<XrEventDataBuffer> events;
  scene::Provider provider, mesh;
  std::size_t mesh_bytes = 0;
  std::deque<Request> pending;
  XrUuidEXT room_id{}, floor_id{};

  template <class T>
  void queue(const T& event) {
    static_assert(sizeof(T) <= sizeof(XrEventDataBuffer));
    std::memcpy(&events.emplace_back(), &event, sizeof(T));
  }

  XrResult load(XrSession session, Anchor& anchor) {
    if (anchor.space) return XR_SUCCESS;
    XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
                                    XR_REFERENCE_SPACE_TYPE_LOCAL, anchor.pose};
    XrSpace space{};
    const auto result = runtime.create(session, &info, &space);
    if (XR_SUCCEEDED(result)) anchor.space = space;
    return result;
  }
};

std::mutex mutex;
std::map<XrSession, Session> sessions;
XrAsyncRequestIdFB next_id = 1;
// The common case needn't lock in xrLocateSpace.
std::atomic<unsigned> disabled{0};

Session* find(XrSession session) {
  const auto it = sessions.find(session);
  return it == sessions.end() ? nullptr : &it->second;
}

std::pair<Session*, Anchor*> lookup(XrSpace space) {
  if (space)
    for (auto& [_, session] : sessions)
      for (auto& anchor : session.anchors)
        if (anchor.space == space) return {&session, &anchor};
  return {};
}

bool same(const XrUuidEXT& a, const XrUuidEXT& b) {
  return std::memcmp(a.data, b.data, sizeof(a.data)) == 0;
}

XrUuidEXT new_uuid() {
  static std::mt19937_64 random{std::random_device{}()};
  const std::uint64_t words[]{random(), random()};
  XrUuidEXT uuid;
  std::memcpy(uuid.data, words, sizeof(words));
  uuid.data[6] = (uuid.data[6] & 0x0f) | 0x40;
  uuid.data[8] = (uuid.data[8] & 0x3f) | 0x80;
  return uuid;
}

XRAPI_ATTR XrResult XRAPI_CALL create_anchor(XrSession session, const XrSpatialAnchorCreateInfoFB* info,
                                            XrAsyncRequestIdFB* request) {
  std::lock_guard lock(mutex);
  auto* store = find(session);
  if (!store) return XR_ERROR_HANDLE_INVALID;
  const auto& runtime = store->runtime;
  if (!runtime.entities) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!request || !info || info->type != XR_TYPE_SPATIAL_ANCHOR_CREATE_INFO_FB) return XR_ERROR_VALIDATION_FAILURE;
  if (!info->space) return XR_ERROR_HANDLE_INVALID;
  if (const auto [owner, base] = lookup(info->space); base) {
    if (owner != store) return XR_ERROR_HANDLE_INVALID;
    if (!base->locatable) return XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB;
  }
  if (info->time <= 0) return XR_ERROR_TIME_INVALID;
  const auto& [q, p] = info->poseInSpace;
  const auto norm = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
  if (!std::isfinite(norm) || std::abs(norm - 1) > 0.01f ||
      !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return XR_ERROR_POSE_INVALID;
  if (store->events.size() >= 64 || store->anchors.size() >= 1024) return XR_ERROR_LIMIT_REACHED;

  XrReferenceSpaceCreateInfo origin{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
                                    XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {}}};
  XrSpace local{};
  XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
  auto result = runtime.create(session, &origin, &local);
  if (XR_SUCCEEDED(result)) {
    result = runtime.locate(info->space, local, info->time, &location);
    runtime.destroy(local);
  }
  if (result == XR_ERROR_HANDLE_INVALID || result == XR_ERROR_TIME_INVALID) return result;
  constexpr auto valid = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  if (XR_SUCCEEDED(result) && (location.locationFlags & valid) != valid) result = XR_ERROR_RUNTIME_FAILURE;
  XrEventDataSpatialAnchorCreateCompleteFB done{XR_TYPE_EVENT_DATA_SPATIAL_ANCHOR_CREATE_COMPLETE_FB};
  done.requestId = *request = next_id++;
  done.result = result;
  if (XR_SUCCEEDED(result)) {
    Anchor anchor{new_uuid(), xr::compose(location.pose, info->poseInSpace), XR_NULL_HANDLE};
    done.result = store->load(session, anchor);
    if (XR_SUCCEEDED(done.result)) {
      done.space = anchor.space;
      done.uuid = anchor.uuid;
      store->anchors.push_back(anchor);
    }
  }
  store->queue(done);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL get_uuid(XrSpace space, XrUuidEXT* uuid) {
  std::lock_guard lock(mutex);
  const auto [store, anchor] = lookup(space);
  if (!anchor) return XR_ERROR_HANDLE_INVALID;
  if (!uuid) return XR_ERROR_VALIDATION_FAILURE;
  *uuid = anchor->uuid;
  return XR_SUCCESS;
}

bool supports(const Session& store, const Anchor& anchor, XrSpaceComponentTypeFB type) {
  if (type == XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB) return true;
  if (!anchor.item) return type == XR_SPACE_COMPONENT_TYPE_STORABLE_FB && store.runtime.storage;
  if (type == XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META) return store.runtime.mesh && anchor.item->supports(type);
  const bool enabled = type == XR_SPACE_COMPONENT_TYPE_SPACE_CONTAINER_FB ? store.runtime.container : store.runtime.scene;
  return enabled && anchor.item->supports(type);
}

XRAPI_ATTR XrResult XRAPI_CALL enumerate_components(XrSpace space, std::uint32_t capacity, std::uint32_t* count,
                                                   XrSpaceComponentTypeFB* components) {
  std::lock_guard lock(mutex);
  const auto [store, anchor] = lookup(space);
  if (!anchor) return XR_ERROR_HANDLE_INVALID;
  if (!count || (capacity && !components)) return XR_ERROR_VALIDATION_FAILURE;
  constexpr XrSpaceComponentTypeFB types[]{
      XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, XR_SPACE_COMPONENT_TYPE_STORABLE_FB,
      XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB, XR_SPACE_COMPONENT_TYPE_BOUNDED_3D_FB,
      XR_SPACE_COMPONENT_TYPE_SEMANTIC_LABELS_FB, XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB,
      XR_SPACE_COMPONENT_TYPE_SPACE_CONTAINER_FB, XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META};
  const auto available = [&](auto type) { return supports(*store, *anchor, type); };
  *count = static_cast<std::uint32_t>(std::ranges::count_if(types, available));
  if (!capacity) return XR_SUCCESS;
  if (capacity < *count) return XR_ERROR_SIZE_INSUFFICIENT;
  std::ranges::copy_if(types, components, available);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL set_component(XrSpace space, const XrSpaceComponentStatusSetInfoFB* info,
                                            XrAsyncRequestIdFB* request) {
  std::lock_guard lock(mutex);
  const auto [store, anchor] = lookup(space);
  if (!anchor) return XR_ERROR_HANDLE_INVALID;
  if (!request || !info || info->type != XR_TYPE_SPACE_COMPONENT_STATUS_SET_INFO_FB || info->enabled > XR_TRUE)
    return XR_ERROR_VALIDATION_FAILURE;
  if (!supports(*store, *anchor, info->componentType)) return XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB;
  if (anchor->enabled(info->componentType) == bool(info->enabled)) return XR_ERROR_SPACE_COMPONENT_STATUS_ALREADY_SET_FB;
  if (store->events.size() >= 64) return XR_ERROR_LIMIT_REACHED;
  if (info->componentType == XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB) {
    anchor->locatable = info->enabled;
    if (info->enabled) --disabled;
    else ++disabled;
  } else if (info->componentType == XR_SPACE_COMPONENT_TYPE_STORABLE_FB) {
    anchor->storable = info->enabled;
  } else {
    if (info->enabled) anchor->disabled.erase(info->componentType);
    else anchor->disabled.insert(info->componentType);
  }
  *request = next_id++;
  store->queue(XrEventDataSpaceSetStatusCompleteFB{XR_TYPE_EVENT_DATA_SPACE_SET_STATUS_COMPLETE_FB,
      nullptr, *request, XR_SUCCESS, space, anchor->uuid, info->componentType, info->enabled});
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL get_component(XrSpace space, XrSpaceComponentTypeFB type, XrSpaceComponentStatusFB* out) {
  std::lock_guard lock(mutex);
  const auto [store, anchor] = lookup(space);
  if (!anchor) return XR_ERROR_HANDLE_INVALID;
  if (!out || (out->type != XR_TYPE_SPACE_COMPONENT_STATUS_FB && out->type != XR_TYPE_UNKNOWN))
    return XR_ERROR_VALIDATION_FAILURE;
  if (!supports(*store, *anchor, type)) return XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB;
  out->enabled = anchor->enabled(type);
  out->changePending = XR_FALSE;
  return XR_SUCCESS;
}

template <typename Event, typename Info>
XrResult store_space(XrSession session, const Info& info, XrAsyncRequestIdFB* request, XrStructureType type, bool save) {
  std::lock_guard lock(mutex);
  auto* store = find(session);
  if (!store) return XR_ERROR_HANDLE_INVALID;
  if (!store->runtime.storage) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!request || (info.location != XR_SPACE_STORAGE_LOCATION_LOCAL_FB &&
                   info.location != XR_SPACE_STORAGE_LOCATION_CLOUD_FB)) return XR_ERROR_VALIDATION_FAILURE;
  auto [owner, anchor] = lookup(info.space);
  if (!anchor || store != owner) return XR_ERROR_HANDLE_INVALID;
  if (anchor->item) return XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB;
  if (!anchor->storable) return XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB;
  if (store->events.size() >= 64) return XR_ERROR_LIMIT_REACHED;
  const auto result = info.location == XR_SPACE_STORAGE_LOCATION_LOCAL_FB ? XR_SUCCESS
                                                                          : XR_ERROR_SPACE_CLOUD_STORAGE_DISABLED_FB;
  if (result == XR_SUCCESS) anchor->saved = save;
  *request = next_id++;
  store->queue(Event{type, nullptr, *request, result, info.space, anchor->uuid, info.location});
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL save_space(XrSession session, const XrSpaceSaveInfoFB* info, XrAsyncRequestIdFB* request) {
  if (!info || info->type != XR_TYPE_SPACE_SAVE_INFO_FB || info->persistenceMode != XR_SPACE_PERSISTENCE_MODE_INDEFINITE_FB)
    return XR_ERROR_VALIDATION_FAILURE;
  return store_space<XrEventDataSpaceSaveCompleteFB>(session, *info, request, XR_TYPE_EVENT_DATA_SPACE_SAVE_COMPLETE_FB, true);
}

XRAPI_ATTR XrResult XRAPI_CALL erase_space(XrSession session, const XrSpaceEraseInfoFB* info, XrAsyncRequestIdFB* request) {
  if (!info || info->type != XR_TYPE_SPACE_ERASE_INFO_FB) return XR_ERROR_VALIDATION_FAILURE;
  return store_space<XrEventDataSpaceEraseCompleteFB>(session, *info, request, XR_TYPE_EVENT_DATA_SPACE_ERASE_COMPLETE_FB, false);
}

bool Filter::read(const XrSpaceFilterInfoBaseHeaderFB* filter) {
  for (auto* item = reinterpret_cast<const XrBaseInStructure*>(filter); item; item = item->next) {
    if (item->type == XR_TYPE_SPACE_STORAGE_LOCATION_FILTER_INFO_FB) {
      local = reinterpret_cast<const XrSpaceStorageLocationFilterInfoFB*>(item)->location ==
              XR_SPACE_STORAGE_LOCATION_LOCAL_FB;
    } else if (item->type == XR_TYPE_SPACE_UUID_FILTER_INFO_FB) {
      const auto& input = *reinterpret_cast<const XrSpaceUuidFilterInfoFB*>(item);
      if (!add(input.uuidCount, input.uuids)) return false;
    } else if (item->type == XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB) {
      components.push_back(reinterpret_cast<const XrSpaceComponentFilterInfoFB*>(item)->componentType);
    } else {
      return false;
    }
  }
  return true;
}

bool Filter::matches(const Session& store, const Anchor& anchor, bool any) const {
  if (!local) return false;
  const auto component = [&](auto type) { return supports(store, anchor, type); };
  const bool named = std::ranges::any_of(ids, [&](const auto& id) { return same(id, anchor.uuid); });
  // Discovery takes the union. FB query filters in a chain all apply.
  if (any) return (ids.empty() && components.empty()) || named || std::ranges::any_of(components, component);
  return (ids.empty() || named) && std::ranges::all_of(components, component);
}

// The scene provider enumerates objects. Only group them into a room if
// there is a single, unambiguous floor and ceiling and at least one wall.
bool group_room(Session& store, std::vector<scene::Entity>& items) {
  scene::Entity room;
  bool floor = false, ceiling = false;
  for (const auto& entity : items) {
    const auto has = [&](auto label) { return std::ranges::find(entity.labels, label) != entity.labels.end(); };
    if (has(XR_SEMANTIC_LABEL_FLOOR_BD)) {
      if (floor) return false;
      floor = true;
      room.floor = entity.uuid;
      room.pose = entity.pose;
    } else if (has(XR_SEMANTIC_LABEL_CEILING_BD)) {
      if (ceiling) return false;
      ceiling = true;
      room.ceiling = entity.uuid;
    } else if (has(XR_SEMANTIC_LABEL_WALL_BD) || has(XR_SEMANTIC_LABEL_VIRTUAL_WALL_BD)) {
      room.walls.push_back(entity.uuid);
    }
    room.children.push_back(entity.uuid);
  }
  if (!floor || !ceiling || room.walls.empty()) return false;
  if (!same(store.floor_id, room.floor) || same(store.room_id, {})) {
    store.floor_id = room.floor;
    store.room_id = new_uuid();
  }
  room.uuid = store.room_id;
  items.push_back(std::move(room));
  return true;
}

// A saved application anchor can be reopened. A scene space lives only
// until destroyed. Every new scene query goes back to the host, including
// for UUIDs, so updates and permission failures never return a cached room.
void complete(XrSession session, Session& store, const Request& request, XrResult status,
              std::vector<scene::Entity> items = {}) {
  // Report failures in the API the game enabled. A BD-specific result
  // need not be known to an application that requested FB/META only.
  if (status == XR_ERROR_SCENE_CAPTURE_FAILURE_BD || status == XR_ERROR_SPATIAL_SENSING_SERVICE_UNAVAILABLE_BD)
    status = XR_ERROR_RUNTIME_FAILURE;
  if (request.discovery && status == XR_ERROR_PERMISSION_INSUFFICIENT)
    status = XR_ERROR_SPACE_PERMISSION_INSUFFICIENT_META;
  if (request.capture) {
    store.queue(XrEventDataSceneCaptureCompleteFB{XR_TYPE_EVENT_DATA_SCENE_CAPTURE_COMPLETE_FB,
                                                  nullptr, request.id, status});
    return;
  }
  if (status == XR_SUCCESS) {
    Query result{request.id, request.discovery};
    const auto full = [&] { return request.limit && result.results.size() >= request.limit; };
    const auto matches = [&](const Anchor& anchor) {
      return request.include.matches(store, anchor, request.discovery) &&
             !(request.exclude && request.exclude->matches(store, anchor));
    };
    for (auto& anchor : store.anchors) {
      if (full()) break;
      if (anchor.saved && matches(anchor) && XR_SUCCEEDED(store.load(session, anchor)))
        result.results.push_back({anchor.space, anchor.uuid});
    }
    for (auto& entity : items) {
      if (full() || store.anchors.size() >= 2048) break;
      Anchor anchor{entity.uuid, entity.pose, XR_NULL_HANDLE, true, false, false, std::move(entity)};
      if (!matches(anchor) || XR_FAILED(store.load(session, anchor))) continue;
      result.results.push_back({anchor.space, anchor.uuid});
      store.mesh_bytes += anchor.item->mesh_bytes();
      store.anchors.push_back(std::move(anchor));
    }
    if (store.queries.size() == 64) store.queries.pop_front();
    store.queries.push_back(std::move(result));
    if (request.discovery)
      store.queue(XrEventDataSpaceDiscoveryResultsAvailableMETA{
          XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_RESULTS_AVAILABLE_META, nullptr, request.id});
    else
      store.queue(XrEventDataSpaceQueryResultsAvailableFB{
          XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB, nullptr, request.id});
  }
  if (request.discovery)
    store.queue(XrEventDataSpaceDiscoveryCompleteMETA{
        XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_COMPLETE_META, nullptr, request.id, status});
  else
    store.queue(XrEventDataSpaceQueryCompleteFB{
        XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB, nullptr, request.id, status});
}

XrResult submit(XrSession session, Session& store, Request task, XrAsyncRequestIdFB* request) {
  if (store.events.size() > 62 || store.pending.size() >= 32) return XR_ERROR_LIMIT_REACHED;
  task.id = *request = next_id++;
  const auto& filter = task.include;
  // A mesh is a separate provider. Only an explicit triangle component
  // filter starts it. In particular, a room-layout query never does.
  constexpr auto mesh = XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META;
  const bool wants_mesh = std::ranges::find(filter.components, mesh) != filter.components.end();
  const auto scene_type = [](auto type) {
    return type != XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META && type != XR_SPACE_COMPONENT_TYPE_STORABLE_FB;
  };
  const bool wants_scene = filter.components.empty() || (task.discovery ?
      !filter.ids.empty() || std::ranges::any_of(filter.components, scene_type) :
      std::ranges::all_of(filter.components, scene_type));
  task.query_mesh = store.runtime.mesh && filter.local && wants_mesh;
  task.query_scene = store.runtime.reads_scene() && filter.local && wants_scene && !task.capture;
  if (task.capture || task.query_scene || task.query_mesh) {
    task.submitted = std::chrono::steady_clock::now();
    store.pending.push_back(std::move(task));
  } else {
    complete(session, store, task, XR_SUCCESS);
  }
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL query(XrSession session, const XrSpaceQueryInfoBaseHeaderFB* header,
                                    XrAsyncRequestIdFB* request) {
  std::lock_guard lock(mutex);
  auto* store = find(session);
  if (!store) return XR_ERROR_HANDLE_INVALID;
  if (!store->runtime.query) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!request || !header || header->type != XR_TYPE_SPACE_QUERY_INFO_FB) return XR_ERROR_VALIDATION_FAILURE;
  const auto& info = *reinterpret_cast<const XrSpaceQueryInfoFB*>(header);
  Request task{0, false, false, info.maxResultCount};
  task.timeout = info.timeout;
  if (info.queryAction != XR_SPACE_QUERY_ACTION_LOAD_FB || !task.include.read(info.filter) ||
      (info.excludeFilter && !task.exclude.emplace().read(info.excludeFilter))) return XR_ERROR_VALIDATION_FAILURE;
  return submit(session, *store, std::move(task), request);
}

XRAPI_ATTR XrResult XRAPI_CALL discover(XrSession session, const XrSpaceDiscoveryInfoMETA* info,
                                       XrAsyncRequestIdFB* request) {
  std::lock_guard lock(mutex);
  auto* store = find(session);
  if (!store) return XR_ERROR_HANDLE_INVALID;
  if (!store->runtime.discovery) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!request || !info || info->type != XR_TYPE_SPACE_DISCOVERY_INFO_META ||
      (info->filterCount && !info->filters) || info->filterCount > 1024) return XR_ERROR_VALIDATION_FAILURE;
  Request task{0, true, false};
  for (std::uint32_t i = 0; i < info->filterCount; ++i) {
    const auto* filter = info->filters[i];
    if (!filter) return XR_ERROR_VALIDATION_FAILURE;
    if (filter->type == XR_TYPE_SPACE_FILTER_UUID_META) {
      const auto& ids = *reinterpret_cast<const XrSpaceFilterUuidMETA*>(filter);
      if (!task.include.add(ids.uuidCount, ids.uuids)) return XR_ERROR_VALIDATION_FAILURE;
    } else if (filter->type == XR_TYPE_SPACE_FILTER_COMPONENT_META) {
      task.include.components.push_back(reinterpret_cast<const XrSpaceFilterComponentMETA*>(filter)->componentType);
    } else {
      return XR_ERROR_VALIDATION_FAILURE;
    }
  }
  return submit(session, *store, std::move(task), request);
}

XRAPI_ATTR XrResult XRAPI_CALL capture(XrSession session, const XrSceneCaptureRequestInfoFB* info,
                                      XrAsyncRequestIdFB* request) {
  std::lock_guard lock(mutex);
  auto* store = find(session);
  if (!store) return XR_ERROR_HANDLE_INVALID;
  if (!store->runtime.capture) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!request || !info || info->type != XR_TYPE_SCENE_CAPTURE_REQUEST_INFO_FB ||
      (info->requestByteCount && !info->request)) return XR_ERROR_VALIDATION_FAILURE;
  return submit(session, *store, Request{0, false, true}, request);
}

template <XrSpaceComponentTypeFB component, class T>
XRAPI_ATTR XrResult XRAPI_CALL read(XrSession session, XrSpace space, T* out) {
  std::lock_guard lock(mutex);
  const auto [store, anchor] = lookup(space);
  if (!anchor || store != find(session)) return XR_ERROR_HANDLE_INVALID;
  if (!out) return XR_ERROR_VALIDATION_FAILURE;
  if (!supports(*store, *anchor, component)) return XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB;
  if (!anchor->enabled(component)) return XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB;
  return anchor->item->read(out);
}

XRAPI_ATTR XrResult XRAPI_CALL read_mesh(XrSpace space, const XrSpaceTriangleMeshGetInfoMETA* info,
                                         XrSpaceTriangleMeshMETA* out) {
  std::lock_guard lock(mutex);
  const auto [store, anchor] = lookup(space);
  if (!anchor) return XR_ERROR_HANDLE_INVALID;
  if (!info || info->type != XR_TYPE_SPACE_TRIANGLE_MESH_GET_INFO_META || !out) return XR_ERROR_VALIDATION_FAILURE;
  constexpr auto type = XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META;
  if (!supports(*store, *anchor, type)) return XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB;
  if (!anchor->enabled(type)) return XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB;
  return anchor->item->read(out);
}

template <typename Results>
XrResult retrieve(XrSession session, XrAsyncRequestIdFB request, Results* results, XrStructureType type, bool discovery) {
  std::lock_guard lock(mutex);
  auto* store = find(session);
  if (!store) return XR_ERROR_HANDLE_INVALID;
  if (!results || results->type != type || (results->resultCapacityInput && !results->results))
    return XR_ERROR_VALIDATION_FAILURE;
  const auto it = std::ranges::find(store->queries, request, &Query::id);
  if (it == store->queries.end() || it->discovery != discovery) return XR_ERROR_VALIDATION_FAILURE;
  results->resultCountOutput = static_cast<std::uint32_t>(it->results.size());
  if (!results->resultCapacityInput) return XR_SUCCESS;
  if (results->resultCapacityInput < it->results.size()) return XR_ERROR_SIZE_INSUFFICIENT;
  for (std::size_t i = 0; i < it->results.size(); ++i)
    results->results[i] = {it->results[i].space, it->results[i].uuid};
  store->queries.erase(it);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL query_results(XrSession session, XrAsyncRequestIdFB id, XrSpaceQueryResultsFB* out) {
  return retrieve(session, id, out, XR_TYPE_SPACE_QUERY_RESULTS_FB, false);
}

XRAPI_ATTR XrResult XRAPI_CALL discovery_results(XrSession session, XrAsyncRequestIdFB id, XrSpaceDiscoveryResultsMETA* out) {
  return retrieve(session, id, out, XR_TYPE_SPACE_DISCOVERY_RESULTS_META, true);
}
}  // namespace

void start(XrSession session, Runtime runtime) {
  std::lock_guard lock(mutex);
  sessions.emplace(session, Session{runtime});
}

void stop(XrSession session) {
  std::lock_guard lock(mutex);
  if (auto* store = find(session)) {
    store->pending.clear();
    store->provider.close(store->runtime);
    store->mesh.close(store->runtime);
  }
}

void finish(XrSession session) {
  std::lock_guard lock(mutex);
  if (auto* store = find(session)) {
    for (const auto& anchor : store->anchors)
      if (!anchor.locatable) --disabled;
    sessions.erase(session);
  }
}

void destroyed(XrSpace space) {
  std::lock_guard lock(mutex);
  auto [store, anchor] = lookup(space);
  if (!anchor) return;
  if (!anchor->locatable) --disabled;
  if (anchor->item) store->mesh_bytes -= anchor->item->mesh_bytes();
  for (auto& query : store->queries)
    std::erase_if(query.results, [&](const auto& hit) { return hit.space == space; });
  if (anchor->saved) {
    anchor->space = XR_NULL_HANDLE;
    anchor->locatable = anchor->storable = true;
    anchor->disabled.clear();
  } else {
    std::erase_if(store->anchors, [&](const Anchor& a) { return a.space == space; });
  }
}

bool locatable(XrSpace space) {
  if (!disabled.load(std::memory_order_relaxed)) return true;
  std::lock_guard lock(mutex);
  const auto* anchor = lookup(space).second;
  return !anchor || anchor->locatable;
}

bool internal_event(XrInstance instance, const XrEventDataBuffer& event) {
  XrSenseDataProviderBD provider{};
  if (event.type == XR_TYPE_EVENT_DATA_SENSE_DATA_PROVIDER_STATE_CHANGED_BD)
    provider = reinterpret_cast<const XrEventDataSenseDataProviderStateChangedBD&>(event).provider;
  else if (event.type == XR_TYPE_EVENT_DATA_SENSE_DATA_UPDATED_BD)
    provider = reinterpret_cast<const XrEventDataSenseDataUpdatedBD&>(event).provider;
  else
    return false;
  std::lock_guard lock(mutex);
  for (auto& [_, store] : sessions) {
    if (store.runtime.instance != instance) continue;
    if (store.mesh.owns(provider)) return true;
    if (!store.provider.owns(provider)) continue;
    if (event.type == XR_TYPE_EVENT_DATA_SENSE_DATA_UPDATED_BD && store.provider.querying() && !store.pending.empty())
      store.pending.front().scene_updated = true;
    return true;
  }
  return false;
}

XrResult poll(XrInstance instance, XrEventDataBuffer* out) {
  std::lock_guard lock(mutex);
  for (auto& [session, store] : sessions) {
    if (store.runtime.instance != instance) continue;
    if (store.events.empty() && !store.pending.empty()) {
      using Operation = scene::Provider::Operation;
      auto& task = store.pending.front();
      const bool mesh = !task.query_scene && task.query_mesh;
      auto& provider = mesh ? store.mesh : store.provider;
      const auto operation = mesh ? Operation::mesh : task.capture ? Operation::capture : Operation::query;
      constexpr std::size_t limit = 32u << 20;
      // A finite query budget includes time spent behind other requests.
      // Only the front request can have an outstanding native future.
      std::optional<XrResult> result;
      if (task.expired()) {
        if (provider.pending()) provider.close(store.runtime);
        result = XR_TIMEOUT_EXPIRED;
      } else {
        result = provider.advance(session, store.runtime, operation, task.results, limit - store.mesh_bytes);
      }
      if (!result) continue;
      if (mesh) provider.pause(store.runtime);
      if (task.query_scene && *result == XR_SUCCESS) {
        // A provider can start running before the saved scene arrives.
        // If an update overtook an empty snapshot, read it once more under
        // the same request ID, permission checks and original time budget.
        if (task.results.empty() && task.scene_updated && !task.retried) {
          task.retried = true;
          continue;
        }
        // Never put room coordinates, labels or UUIDs in a debug report.
        if (group_room(store, task.results))
          VENTURE_QUEST_RECORD_ONCE("scene: room layout available");
        else if (task.results.empty())
          VENTURE_QUEST_RECORD_ONCE("scene: no usable entities");
        else
          VENTURE_QUEST_RECORD_ONCE("scene: no complete room layout");
        task.query_scene = false;
        if (task.query_mesh) continue;
      } else if (task.query_scene) {
        // Async provider failures are returned as events, so the normal
        // error recorder for OpenXR function results cannot see them.
        if (*result == XR_ERROR_PERMISSION_INSUFFICIENT)
          VENTURE_QUEST_RECORD_ONCE("scene: spatial data permission denied");
        else
          VENTURE_QUEST_RECORD_ONCE("scene: query failed " + records::result_name(*result));
      }
      complete(session, store, task, *result, std::move(task.results));
      store.pending.pop_front();
    }
    if (store.events.empty()) continue;
    *out = store.events.front();
    store.events.pop_front();
    return XR_SUCCESS;
  }
  return XR_EVENT_UNAVAILABLE;
}

PFN_xrVoidFunction function(const Runtime& runtime, std::string_view name) {
  const auto fn = [](auto pointer) { return reinterpret_cast<PFN_xrVoidFunction>(pointer); };
  if (runtime.entities) {
    if (name == "xrCreateSpatialAnchorFB") return fn(&create_anchor);
    if (name == "xrGetSpaceUuidFB") return fn(&get_uuid);
    if (name == "xrEnumerateSpaceSupportedComponentsFB") return fn(&enumerate_components);
    if (name == "xrSetSpaceComponentStatusFB") return fn(&set_component);
    if (name == "xrGetSpaceComponentStatusFB") return fn(&get_component);
  }
  if (runtime.storage) {
    if (name == "xrSaveSpaceFB") return fn(&save_space);
    if (name == "xrEraseSpaceFB") return fn(&erase_space);
  }
  if (runtime.query) {
    if (name == "xrQuerySpacesFB") return fn(&query);
    if (name == "xrRetrieveSpaceQueryResultsFB") return fn(&query_results);
  }
  if (runtime.discovery) {
    if (name == "xrDiscoverSpacesMETA") return fn(&discover);
    if (name == "xrRetrieveSpaceDiscoveryResultsMETA") return fn(&discovery_results);
  }
  if (runtime.scene) {
    if (name == "xrGetSpaceBoundingBox2DFB") return fn(&read<XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB, XrRect2Df>);
    if (name == "xrGetSpaceBoundingBox3DFB") return fn(&read<XR_SPACE_COMPONENT_TYPE_BOUNDED_3D_FB, XrRect3DfFB>);
    if (name == "xrGetSpaceBoundary2DFB") return fn(&read<XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB, XrBoundary2DFB>);
    if (name == "xrGetSpaceRoomLayoutFB") return fn(&read<XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB, XrRoomLayoutFB>);
    if (name == "xrGetSpaceSemanticLabelsFB") return fn(&read<XR_SPACE_COMPONENT_TYPE_SEMANTIC_LABELS_FB, XrSemanticLabelsFB>);
  }
  if (runtime.container && name == "xrGetSpaceContainerFB")
    return fn(&read<XR_SPACE_COMPONENT_TYPE_SPACE_CONTAINER_FB, XrSpaceContainerFB>);
  if (runtime.capture && name == "xrRequestSceneCaptureFB") return fn(&capture);
  if (runtime.mesh && name == "xrGetSpaceTriangleMeshMETA") return fn(&read_mesh);
  return nullptr;
}
}  // namespace venture::quest_layer::anchors
