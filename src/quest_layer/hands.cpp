// SPDX-License-Identifier: GPL-3.0-or-later
#include "quest_layer/hands.h"

#include "quest_layer/hand_actions.h"
#include "quest_layer/records.h"
#include "runtime/xr/hands.h"

#include <array>
#include <cmath>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace venture::quest_layer::hands {
namespace {
struct Tracker {
  XrSession session;
  bool left, default_joints;
  Runtime runtime;
  std::array<bool, 4> pinching{};
  bool native_pinched = false;
};
std::mutex mutex;
std::unordered_map<XrHandTrackerEXT, std::shared_ptr<Tracker>> trackers;

std::shared_ptr<Tracker> find(XrHandTrackerEXT handle) {
  std::lock_guard lock(mutex);
  const auto it = trackers.find(handle);
  return it == trackers.end() ? nullptr : it->second;
}

// The runtime can write velocities and any other native output in place.
// Temporarily unlink only our outputs, restoring even adjacent nodes and
// preserving all caller pointers on every return, including a denied query.
struct Outputs {
  XrHandTrackingAimStateFB* aim = nullptr;
  XrHandTrackingScaleFB* scale = nullptr;
  XrHandTrackingCapsulesStateFB* capsules = nullptr;
  XrHandJointVelocitiesEXT* velocities = nullptr;
  struct Link { XrBaseOutStructure* parent; XrBaseOutStructure* node; };
  std::array<Link, 3> links{};
  unsigned count = 0;

  bool detach(XrHandJointLocationsEXT& joints, const Runtime& runtime) {
    auto* parent = reinterpret_cast<XrBaseOutStructure*>(&joints);
    // Reject cyclic output chains before changing any of their links.
    auto* slow = parent;
    for (auto* fast = parent; fast && fast->next;) {
      slow = slow->next;
      fast = fast->next->next;
      if (slow == fast) return false;
    }
    while (auto* node = parent->next) {
      if (runtime.aim && node->type == XR_TYPE_HAND_TRACKING_AIM_STATE_FB) {
        if (aim) return false;
        aim = reinterpret_cast<XrHandTrackingAimStateFB*>(node);
      } else if (runtime.mesh && node->type == XR_TYPE_HAND_TRACKING_SCALE_FB) {
        if (scale) return false;
        scale = reinterpret_cast<XrHandTrackingScaleFB*>(node);
        if (scale->overrideHandScale && (!std::isfinite(scale->overrideValueInput) || scale->overrideValueInput <= 0))
          return false;
      } else if (runtime.capsules && node->type == XR_TYPE_HAND_TRACKING_CAPSULES_STATE_FB) {
        if (capsules) return false;
        capsules = reinterpret_cast<XrHandTrackingCapsulesStateFB*>(node);
      } else {
        if (node->type == XR_TYPE_HAND_JOINT_VELOCITIES_EXT) {
          if (velocities) return false;
          velocities = reinterpret_cast<XrHandJointVelocitiesEXT*>(node);
          if (!velocities->jointVelocities || velocities->jointCount != XR_HAND_JOINT_COUNT_EXT) return false;
        }
        parent = node;
        continue;
      }
      links[count++] = {parent, node};
      parent->next = node->next;
    }
    return true;
  }
  ~Outputs() {
    while (count) {
      const auto [parent, node] = links[--count];
      parent->next = node;
    }
  }
};
}  // namespace

XrResult create(const Runtime& runtime, XrSession session, const XrHandTrackerCreateInfoEXT* info, XrHandTrackerEXT* out) {
  if (!runtime.create) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
  const auto result = runtime.create(session, info, out);
  if (XR_SUCCEEDED(result)) {
    std::lock_guard lock(mutex);
    trackers[*out] = std::make_shared<Tracker>(Tracker{session, info->hand == XR_HAND_LEFT_EXT,
                                                       info->handJointSet == XR_HAND_JOINT_SET_DEFAULT_EXT, runtime});
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy(XrHandTrackerEXT tracker) {
  std::unique_lock lock(mutex);
  auto node = trackers.extract(tracker);
  if (!node) return XR_ERROR_HANDLE_INVALID;
  lock.unlock();
  const auto result = node.mapped()->runtime.destroy(tracker);
  if (XR_FAILED(result)) {
    lock.lock();
    trackers.insert(std::move(node));
  }
  return result;
}

void forget(XrSession session) {
  std::lock_guard lock(mutex);
  std::erase_if(trackers, [&](const auto& entry) { return entry.second->session == session; });
}

XRAPI_ATTR XrResult XRAPI_CALL mesh(XrHandTrackerEXT tracker, XrHandTrackingMeshFB* out) {
  const auto hand = find(tracker);
  if (!hand) return XR_ERROR_HANDLE_INVALID;
  if (!hand->runtime.mesh || !hand->default_joints) return XR_ERROR_FUNCTION_UNSUPPORTED;
  return xr::copy_hand_mesh(xr::hand_model(hand->left), out);
}

XRAPI_ATTR XrResult XRAPI_CALL locate(XrHandTrackerEXT tracker, const XrHandJointsLocateInfoEXT* info,
                                      XrHandJointLocationsEXT* joints) {
  const auto hand = find(tracker);
  if (!hand) return XR_ERROR_HANDLE_INVALID;
  // The model is indexed by the 26 standard joints. Leave any extended
  // joint set (including its count and output structures) to its provider.
  if (!hand->default_joints) return hand->runtime.locate(tracker, info, joints);
  if (!info || !joints || joints->type != XR_TYPE_HAND_JOINT_LOCATIONS_EXT || !joints->jointLocations ||
      joints->jointCount != XR_HAND_JOINT_COUNT_EXT) return XR_ERROR_VALIDATION_FAILURE;
  Outputs outputs;
  if (!outputs.detach(*joints, hand->runtime)) return XR_ERROR_VALIDATION_FAILURE;
  const auto result = hand->runtime.locate(tracker, info, joints);
  if (XR_FAILED(result) || !joints->isActive) {
    std::lock_guard lock(mutex);
    hand->pinching.fill(false);
    hand->native_pinched = false;
  }
  if (XR_FAILED(result)) return result;
  if (outputs.scale) {
    const auto scaled = xr::hand_scale(hand->left, *joints, outputs.velocities, *outputs.scale);
    if (XR_FAILED(scaled)) return scaled;
  }
  if (outputs.aim) {
    Actions::Sample native;
    if (joints->isActive && hand->runtime.actions)
      native = hand->runtime.actions->sample(hand->session, hand->left, *info);
    std::lock_guard lock(mutex);
    auto& aim = *outputs.aim;
    xr::hand_aim(*joints, hand->pinching, aim);
    if (aim.status & XR_HAND_TRACKING_AIM_VALID_BIT_FB) {
      if (native.ray) aim.aimPose = *native.ray;
      if (native.pinch) {
        // A relaxed hand can still report a partial pinch. Leave a
        // dead band between pressing and releasing the index finger.
        aim.pinchStrengthIndex = *native.pinch;
        hand->native_pinched = *native.pinch >= (hand->native_pinched ? 0.65f : 0.9f);
        if (hand->native_pinched) aim.status |= XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB;
        else aim.status &= ~XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB;
      } else hand->native_pinched = false;
    } else hand->native_pinched = false;
  }
  if (outputs.capsules) xr::hand_capsules(*joints, *outputs.capsules);
  if (joints->isActive && outputs.count)
    VENTURE_QUEST_RECORD_ONCE("shim: derived hand outputs from PICO joints");
  return result;
}
}  // namespace venture::quest_layer::hands
