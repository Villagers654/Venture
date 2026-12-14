#include "xr/hands.h"
#include "common/log.h"
#include "hle/openxr/state.h"
#include "hle/openxr/controller_layer.h"
#include <algorithm>
#include <cstring>
#include <cmath>
#include <iterator>
namespace venture::hle::openxr::guest {
XrResult xrCreateHandTrackerEXT(XrSession handle, const XrHandTrackerCreateInfoEXT *info,
                                XrHandTrackerEXT *out) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(handle, "XrSession"))
    return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_EXT_hand_tracking"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!out || !info || info->type != XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT)
    return XR_ERROR_VALIDATION_FAILURE;
  auto native = *info;
  native.next = nullptr;
  XrHandTrackingDataSourceInfoEXT source{};
  std::vector<XrHandTrackingDataSourceEXT> requested_sources;
  std::set<const void*> seen;
  std::set<XrStructureType> types;
  for (auto p = static_cast<const XrBaseInStructure*>(info->next); p; p = p->next) {
    if (!seen.insert(p).second || seen.size() > 64) return XR_ERROR_VALIDATION_FAILURE;
    const StructureInfo* metadata = nullptr;
    for (const auto& m : structure_metadata()) if (m.type == p->type) { metadata = &m; break; }
    // OpenXR 1.1, "Valid Usage for Structure Pointer Chains" and "Next Chain
    // Structure Uniqueness": ignore disabled extensions and later duplicates.
    // https://registry.khronos.org/OpenXR/specs/1.1/html/xrspec.html#fundamentals-validusage-next
    // Epic's OVRPlugin supplies disabled data-source preferences; skipping
    // them preserves the runtime's default tracking source.
    if (!metadata || !types.insert(p->type).second) continue;
    // XR_EXT_hand_tracking_data_source on a host without it: the request is
    // validated and kept for the state this tracker reports (xrLocateHandJointsEXT).
    const bool local_source = p->type == XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT &&
        enabled(metadata->extension) && !host_xr().enabled_extensions.contains(metadata->extension);
    if (local_source) {
      const auto& request = *reinterpret_cast<const XrHandTrackingDataSourceInfoEXT*>(p);
      if (!request.requestedDataSourceCount || !request.requestedDataSources)
        return XR_ERROR_VALIDATION_FAILURE;
      for (std::uint32_t i = 0; i < request.requestedDataSourceCount; ++i) {
        const auto value = request.requestedDataSources[i];
        if (value != XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT && value != XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT)
          return XR_ERROR_VALIDATION_FAILURE;
        requested_sources.push_back(value);
      }
      continue;
    }
    if (*metadata->extension && (!enabled(metadata->extension) ||
        !host_xr().enabled_extensions.contains(metadata->extension))) continue;
    if (!extends_structure(*metadata, XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT))
      return XR_ERROR_VALIDATION_FAILURE;
    // This is the only supported input extension of HandTrackerCreateInfo.
    // Copy only to remove skipped next nodes; never modify the guest chain.
    if (p->type != XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT)
      return XR_ERROR_FEATURE_UNSUPPORTED;
    source = *reinterpret_cast<const XrHandTrackingDataSourceInfoEXT*>(p);
    source.next = nullptr;
    native.next = &source;
  }
  // Without a guest preference, keep Quest semantics: hands are reported only while free. Hosts
  // that derive skeletons from held controllers (SteamVR with Touch or Index) label those as the
  // controller source, which a Quest app never sees as hand tracking. A hands-only app has no
  // controller input to fall back on, so it takes those skeletons as its hands, held or not.
  static constexpr XrHandTrackingDataSourceEXT any_hands[]{XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT,
                                                           XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT};
  const bool hands_only = !native.next && requested_sources.empty() && hand_tracking_required();
  if (hands_only) requested_sources.assign(std::begin(any_hands), std::end(any_hands));
  XrHandTrackingDataSourceEXT free_hands = XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT;
  if (!native.next && host_xr().enabled_extensions.contains("XR_EXT_hand_tracking_data_source")) {
    source = hands_only ? XrHandTrackingDataSourceInfoEXT{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT, nullptr, 2,
                                                          const_cast<XrHandTrackingDataSourceEXT*>(any_hands)}
                        : XrHandTrackingDataSourceInfoEXT{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT, nullptr, 1, &free_hands};
    native.next = &source;
  }
  auto r = host_call<PFN_xrCreateHandTrackerEXT, "xrCreateHandTrackerEXT">(host_session(handle), &native, out);
  if (XR_SUCCEEDED(r)) {
    if (native.next == &source && source.requestedDataSources)
      requested_sources.assign(source.requestedDataSources,
                               source.requestedDataSources + source.requestedDataSourceCount);
    track_handle(*out, "XrHandTrackerEXT", handle);
    state().hands[*out] = {info->hand == XR_HAND_LEFT_EXT, {}, std::move(requested_sources)};
  }
  return r;
}
XrResult xrDestroyHandTrackerEXT(XrHandTrackerEXT tracker) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(tracker, "XrHandTrackerEXT"))
    return XR_ERROR_HANDLE_INVALID;
  auto r = host_call<PFN_xrDestroyHandTrackerEXT, "xrDestroyHandTrackerEXT">(tracker);
  if (XR_SUCCEEDED(r)) {
    state().hands.erase(tracker);
    forget_handle(tracker);
  }
  return r;
}
XrResult xrLocateHandJointsEXT(XrHandTrackerEXT tracker, const XrHandJointsLocateInfoEXT *info,
                               XrHandJointLocationsEXT *out) {
  std::unique_lock lock(state().mutex);
  if (!valid_handle(tracker, "XrHandTrackerEXT"))
    return XR_ERROR_HANDLE_INVALID;
  // XR_EXT_hand_joints_motion_range on a host without it: the host's default
  // range applies and the request stays out of the host call.
  XrHandJointsLocateInfoEXT local_info{};
  if (info && info->type == XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT && enabled("XR_EXT_hand_joints_motion_range") &&
      !host_xr().enabled_extensions.contains("XR_EXT_hand_joints_motion_range")) {
    local_info = *info;
    auto* next = static_cast<const XrBaseInStructure*>(info->next);
    for (unsigned i = 0; next && next->type == XR_TYPE_HAND_JOINTS_MOTION_RANGE_INFO_EXT && i < 64; ++i) {
      const auto range = reinterpret_cast<const XrHandJointsMotionRangeInfoEXT*>(next)->handJointsMotionRange;
      if (range != XR_HAND_JOINTS_MOTION_RANGE_UNOBSTRUCTED_EXT &&
          range != XR_HAND_JOINTS_MOTION_RANGE_CONFORMING_TO_CONTROLLER_EXT)
        return XR_ERROR_VALIDATION_FAILURE;
      next = next->next;
    }
    local_info.next = next;
    info = &local_info;
  }
  if (!out || out->type != XR_TYPE_HAND_JOINT_LOCATIONS_EXT || out->jointCount != 26 ||
      !out->jointLocations ||
      XR_FAILED(validate_struct(info, XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT)) ||
      !valid_handle(info->baseSpace, "XrSpace"))
    return XR_ERROR_VALIDATION_FAILURE;
  auto copy = *out;
  copy.next = nullptr;
  XrHandJointVelocitiesEXT *velocities = nullptr;
  XrHandTrackingAimStateFB *aim = nullptr;
  XrHandTrackingCapsulesStateFB *capsules = nullptr;
  XrHandTrackingScaleFB *scale = nullptr;
  XrHandTrackingDataSourceStateEXT *source = nullptr, *local_source = nullptr;
  std::set<void *> seen;
  std::set<XrStructureType> types;
  for (auto p = static_cast<XrBaseOutStructure *>(out->next); p; p = p->next) {
    if (!seen.insert(p).second || seen.size() > 64)
      return XR_ERROR_VALIDATION_FAILURE;
    const StructureInfo* metadata = nullptr;
    for (const auto& m : structure_metadata()) if (m.type == p->type) { metadata = &m; break; }
    // The same OpenXR next-chain rules apply to output structures. Skipped
    // nodes, including their payloads and type/next fields, stay untouched.
    if (!metadata || !types.insert(p->type).second) continue;
    if (*metadata->extension && !enabled(metadata->extension)) continue;
    if (!extends_structure(*metadata, XR_TYPE_HAND_JOINT_LOCATIONS_EXT))
      return XR_ERROR_VALIDATION_FAILURE;
    switch (p->type) {
    case XR_TYPE_HAND_JOINT_VELOCITIES_EXT:
      velocities = reinterpret_cast<XrHandJointVelocitiesEXT *>(p);
      break;
    case XR_TYPE_HAND_TRACKING_AIM_STATE_FB:
      aim = reinterpret_cast<XrHandTrackingAimStateFB *>(p);
      break;
    case XR_TYPE_HAND_TRACKING_CAPSULES_STATE_FB:
      capsules = reinterpret_cast<XrHandTrackingCapsulesStateFB *>(p);
      break;
    case XR_TYPE_HAND_TRACKING_SCALE_FB:
      scale = reinterpret_cast<XrHandTrackingScaleFB *>(p);
      break;
    case XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT:
      (host_xr().enabled_extensions.contains(metadata->extension) ? source : local_source) =
          reinterpret_cast<XrHandTrackingDataSourceStateEXT *>(p);
      break;
    default:
      return XR_ERROR_FEATURE_UNSUPPORTED;
    }
  }
  XrHandJointVelocitiesEXT velocity_copy{XR_TYPE_HAND_JOINT_VELOCITIES_EXT};
  XrHandTrackingDataSourceStateEXT source_copy{XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT};
  if (velocities) {
    if (velocities->jointCount != 26 || !velocities->jointVelocities)
      return XR_ERROR_VALIDATION_FAILURE;
    velocity_copy = *velocities;
    velocity_copy.next = nullptr;
    copy.next = &velocity_copy;
  }
  if (source) {
    source_copy.next = copy.next;
    copy.next = &source_copy;
  }
  XrHandTrackingScaleFB scale_copy{XR_TYPE_HAND_TRACKING_SCALE_FB};
  const bool native_scale = scale && host_xr().enabled_extensions.contains("XR_FB_hand_tracking_mesh");
  if (scale) {
    if (scale->overrideHandScale &&
        (!std::isfinite(scale->overrideValueInput) || scale->overrideValueInput <= 0))
      return XR_ERROR_VALIDATION_FAILURE;
    if (native_scale) {
      scale_copy = *scale;
      scale_copy.next = copy.next;
      copy.next = &scale_copy;
    }
  }
  // A Quest tracks no hands while they hold controllers (Venture offers no
  // simultaneous hands and controllers), unless the tracker asked for
  // controller-held hands. Hosts that make hands from controllers (SteamVR's
  // skeletons) are not asked then: the call cost a game's render thread a fifth
  // of its time and sometimes blocked for a second in the runtime (H3VR2, #154).
  if (const auto& h = state().hands.at(tracker);
      std::find(h.requested_sources.begin(), h.requested_sources.end(), XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT) ==
          h.requested_sources.end() &&
      controls::controller_held(h.left ? 0 : 1)) {
    out->isActive = XR_FALSE;
    for (std::uint32_t i = 0; i < out->jointCount; ++i) out->jointLocations[i].locationFlags = 0;
    if (velocities)
      for (std::uint32_t i = 0; i < velocities->jointCount; ++i) velocities->jointVelocities[i].velocityFlags = 0;
    if (aim) aim->status = 0;
    for (auto* s : {source, local_source})
      if (s) {
        s->isActive = XR_FALSE;
        s->dataSource = XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT;
      }
    return XR_SUCCESS;
  }
  // The host call runs unlocked, as xrWaitFrame's and xrEndFrame's do: runtimes
  // may take a while here (SteamVR's skeletons from controllers), and holding
  // the lock stalled the game's main thread in xrSyncActions meanwhile.
  local_info = *info;
  local_info.baseSpace = host_space(local_info.baseSpace);
  lock.unlock();
  auto r = host_call<PFN_xrLocateHandJointsEXT, "xrLocateHandJointsEXT">(tracker, &local_info, &copy);
  lock.lock();
  const auto hand = state().hands.find(tracker);
  if (XR_SUCCEEDED(r) && hand == state().hands.end()) return XR_ERROR_HANDLE_INVALID;
  if (XR_SUCCEEDED(r)) {
    for (std::uint32_t i = 0; i < copy.jointCount; ++i) {
      auto& joint = copy.jointLocations[i];
      sanitize(joint.locationFlags, joint.pose);
      if (!std::isfinite(joint.radius) || joint.radius < 0) joint.radius = 0;
      if (velocities && velocities->jointVelocities && i < velocities->jointCount) {
        auto& v = velocities->jointVelocities[i];
        sanitize(v.velocityFlags, v.linearVelocity, v.angularVelocity);
      }
    }
    out->isActive = copy.isActive;
    if (scale) {
      if (native_scale) {
        scale->sensorOutput = scale_copy.sensorOutput;
        scale->currentOutput = scale_copy.currentOutput;
      } else if (auto scaled = hand_scale(hand->second.left, copy, velocities, *scale);
                 XR_FAILED(scaled)) return scaled;
    }
    if (aim)
      hand_aim(copy, hand->second.pinching, *aim);
    if (capsules)
      hand_capsules(copy, *capsules);
    if (source) {
      source->isActive = source_copy.isActive;
      source->dataSource = source_copy.dataSource;
    }
    if (local_source) {
      // A Quest reports free hands unless the tracker asked for controller-held hands only.
      const auto& requested = hand->second.requested_sources;
      const bool free_hands = requested.empty() ||
          std::find(requested.begin(), requested.end(), XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT) != requested.end();
      local_source->isActive = copy.isActive;
      local_source->dataSource = free_hands ? XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT
                                            : XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT;
    }
  }
  return r;
}
XrResult xrGetHandMeshFB(XrHandTrackerEXT tracker, XrHandTrackingMeshFB *out) {
  std::lock_guard lock(state().mutex);
  if (!valid_handle(tracker, "XrHandTrackerEXT"))
    return XR_ERROR_HANDLE_INVALID;
  if (!enabled("XR_FB_hand_tracking_mesh"))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = host_xr().enabled_extensions.contains("XR_FB_hand_tracking_mesh")
      ? host_call<PFN_xrGetHandMeshFB, "xrGetHandMeshFB">(tracker, out)
      : copy_hand_mesh(hand_model(state().hands.at(tracker).left), out);
  if (XR_FAILED(result) && out)
    log::warn("xr", "xrGetHandMeshFB returned {} capacities={}/{}/{} next_present={}",
              int(result), out->jointCapacityInput, out->vertexCapacityInput,
              out->indexCapacityInput, out->next != nullptr);
  return result;
}
} // namespace venture::hle::openxr::guest
