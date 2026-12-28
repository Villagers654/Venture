#include "xr/hands.h"
#include "xr/math.h"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace venture::xr {
namespace {
HandModel make_model(bool left) {
  HandModel m{};
  for (auto &p : m.joints)
    p.orientation.w = 1;
  for (auto &r : m.radii)
    r = 0.007f;
  m.parents[0] = XR_HAND_JOINT_WRIST_EXT;
  m.parents[1] = XR_HAND_JOINT_MAX_ENUM_EXT;
  m.joints[0].position = {0, 0, -0.04f};
  m.radii[0] = 0.025f;
  m.radii[1] = 0.022f;
  const float handed = left ? 1.0f : -1.0f;
  const int starts[]{2, 6, 11, 16, 21};
  const int lengths[]{4, 5, 5, 5, 5};
  for (int finger = 0; finger < 5; ++finger) {
    int start = starts[finger];
    float x = handed * (finger == 0 ? 0.032f : (0.027f - 0.018f * (finger - 1)));
    for (int k = 0; k < lengths[finger]; ++k) {
      int j = start + k;
      m.parents[j] = static_cast<XrHandJointEXT>(k ? j - 1 : 1);
      m.joints[j].position = {x + handed * (finger == 0 ? 0.012f * k : 0), 0,
                              -0.025f - 0.025f * k - (finger == 2 ? 0.008f : 0)};
      m.radii[j] = 0.009f - 0.0012f * k;
    }
  }
  // XR_EXT_hand_tracking: each joint's -Z points along its bone toward the
  // tip. The thumb steps sideways as it extends, so its frames turn about +Y
  // onto that bone; runtimes' thumb rotations then drive this skeleton as-is.
  const float thumb = -handed * std::atan2(0.012f, 0.025f);
  for (int j = 2; j <= 5; ++j)
    m.joints[j].orientation = {0, std::sin(thumb / 2), 0, std::cos(thumb / 2)};
  // Six-sided bone segments with simple rigid skin weights. This intentionally
  // modest asset supplies consistent bind geometry for compatibility APIs.
  constexpr int sides = 6;
  std::array<XrVector3f, sides> normals{};
  for (int k = 0; k < sides; ++k) {
    const float angle = float(k) * std::numbers::pi_v<float> / 3;
    normals[k] = {std::cos(angle), std::sin(angle), 0};
  }
  const auto bones = m.joints.size() - 1;  // Every joint except the wrist has a parent.
  const auto vertices = bones * 2 * sides;
  m.positions.reserve(vertices);
  m.normals.reserve(vertices);
  m.uv.reserve(vertices);
  m.blends.reserve(vertices);
  m.weights.reserve(vertices);
  m.indices.reserve(bones * sides * 6);
  for (int joint = 0; joint < 26; ++joint) {
    auto parent = m.parents[joint];
    if (parent == XR_HAND_JOINT_MAX_ENUM_EXT)
      continue;
    auto a = m.joints[parent].position, b = m.joints[joint].position;
    const auto base = static_cast<std::int16_t>(m.positions.size());
    for (int end = 0; end < 2; ++end)
      for (int k = 0; k < sides; ++k) {
        auto p = end ? b : a;
        float radius = m.radii[joint];
        const auto normal = normals[k];
        p.x += normal.x * radius;
        p.y += normal.y * radius;
        m.positions.push_back(p);
        m.normals.push_back(normal);
        m.uv.push_back({float(k) / sides, float(end)});
        // Every slot names a real joint, as Quest's meshes do; the unused ones
        // weigh 0. Meta Spatial SDK looks all four up (a -1 read out of bounds).
        const auto bone = static_cast<std::int16_t>(parent);
        m.blends.push_back({bone, bone, bone, bone});
        m.weights.push_back({1, 0, 0, 0});
      }
    for (int k = 0; k < sides; ++k) {
      std::int16_t a0 = base + k, b0 = base + (k + 1) % sides, c0 = base + sides + k,
                   d0 = base + sides + (k + 1) % sides;
      for (auto index : {a0, b0, c0, b0, d0, c0})
        m.indices.push_back(index);
    }
  }
  return m;
}
bool valid_joint(const XrHandJointLocationsEXT &joints, int i) {
  constexpr auto valid =
      XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  return joints.isActive && joints.jointLocations && joints.jointCount == 26 &&
         (joints.jointLocations[i].locationFlags & valid) == valid;
}
} // namespace
const HandModel &hand_model(bool left) {
  static const HandModel l = make_model(true), r = make_model(false);
  return left ? l : r;
}
namespace {
// Each pose describes one phalanx in wrist space. Its position is the
// offset to the next joint, along the bone's local -Z axis.
using Finger = std::array<XrPosef, 3>;

XrQuaternionf pitch(float bend) {
  return {std::sin(bend / 2), 0, 0, std::cos(bend / 2)};
}
XrPosef bone(XrQuaternionf q, float length = 0.025f) {
  return {q, rotate(q, {0, 0, -length})};
}
struct Pinch {
  Finger thumb, index;
};
Pinch pinch_pose(bool left, float amount) {
  const auto thumb = pitch(-amount * 0.66f);
  Pinch pose;
  for (int k = 0; k < 3; ++k) {
    constexpr float index[]{0.35f, 0.94f, 1.44f};
    constexpr float oppose[]{0.38f, 0.056f, -0.43f};
    const float spread = (left ? -1.f : 1.f) * std::lerp(std::atan2(0.012f, 0.025f), oppose[k], amount);
    const XrQuaternionf yaw{0, std::sin(spread / 2), 0, std::cos(spread / 2)};
    pose.thumb[k] = bone(multiply(yaw, thumb), std::hypot(0.012f, 0.025f));
    pose.index[k] = bone(pitch(-amount * index[k]));
  }
  return pose;
}
Finger grasp_pose(float amount) {
  return {bone(pitch(-amount * 0.85f)), bone(pitch(-amount * 1.78f)), bone(pitch(-amount * 2.55f))};
}
} // namespace
void controller_hand_joints(bool left, const XrSpaceLocation &grip, float trigger, float squeeze,
                            XrHandJointLocationsEXT &out) {
  constexpr auto valid = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  out.isActive = XR_FALSE;
  if (!out.jointLocations || out.jointCount != XR_HAND_JOINT_COUNT_EXT || (grip.locationFlags & valid) != valid)
    return;
  const auto &model = hand_model(left);
  const auto pressure = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.f, 1.f) : 0.f; };
  const auto pinch = pressure(trigger), curl = pressure(squeeze);
  const auto wrist = compose(grip.pose, {{0, 0, 0, 1}, {0, 0, 0.04f}});
  const auto put = [&](int j, XrQuaternionf orientation, XrVector3f position) {
    const auto p = rotate(wrist.orientation, position);
    out.jointLocations[j] = {grip.locationFlags,
                             {orientation, {wrist.position.x + p.x, wrist.position.y + p.y,
                                            wrist.position.z + p.z}},
                             model.radii[j]};
  };
  const auto palm = multiply(wrist.orientation, model.joints[XR_HAND_JOINT_PALM_EXT].orientation);
  for (int i : {XR_HAND_JOINT_PALM_EXT, XR_HAND_JOINT_WRIST_EXT, XR_HAND_JOINT_INDEX_METACARPAL_EXT,
                XR_HAND_JOINT_MIDDLE_METACARPAL_EXT, XR_HAND_JOINT_RING_METACARPAL_EXT,
                XR_HAND_JOINT_LITTLE_METACARPAL_EXT})
    put(i, palm, model.joints[i].position);

  const auto place = [&](const Finger &finger, auto starts) {
    // The three grasping fingers bend alike but keep their own knuckles.
    std::array<XrQuaternionf, 3> directions;
    for (int k = 0; k < 3; ++k)
      directions[k] = multiply(wrist.orientation, finger[k].orientation);
    for (int start : starts) {
      auto p = model.joints[start].position;
      for (int k = 0; k < 3; ++k) {
        put(start + k, directions[k], p);
        const auto d = finger[k].position;
        p = {p.x + d.x, p.y + d.y, p.z + d.z};
      }
      put(start + 3, directions.back(), p);
    }
  };
  // Precompute only the two endpoints for each independent control.
  // The wrist and every intermediate pressure remain fully continuous.
  static const Pinch open[]{pinch_pose(false, 0), pinch_pose(true, 0)};
  static const Pinch closed[]{pinch_pose(false, 1), pinch_pose(true, 1)};
  static const Finger relaxed = grasp_pose(0), clenched = grasp_pose(1);
  const auto press = [&](const Pinch &pose) {
    place(pose.thumb, std::array{XR_HAND_JOINT_THUMB_METACARPAL_EXT});
    place(pose.index, std::array{XR_HAND_JOINT_INDEX_PROXIMAL_EXT});
  };
  if (pinch == 0 || pinch == 1)
    press(pinch == 0 ? open[left] : closed[left]);
  else
    press(pinch_pose(left, pinch));
  const auto grasp = std::array{XR_HAND_JOINT_MIDDLE_PROXIMAL_EXT, XR_HAND_JOINT_RING_PROXIMAL_EXT,
                                XR_HAND_JOINT_LITTLE_PROXIMAL_EXT};
  if (curl == 0 || curl == 1)
    place(curl == 0 ? relaxed : clenched, grasp);
  else
    place(grasp_pose(curl), grasp);
  out.isActive = XR_TRUE;
}
void hand_aim(const XrHandJointLocationsEXT &joints, std::array<bool, 4> &pinching,
              XrHandTrackingAimStateFB &aim) {
  auto next = aim.next;
  aim = {XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
  aim.next = next;
  aim.aimPose.orientation.w = 1;
  if (joints.isActive) aim.status = XR_HAND_TRACKING_AIM_COMPUTED_BIT_FB;
  // The index knuckle supplies the pointer origin even when its tip is valid.
  if (!valid_joint(joints, XR_HAND_JOINT_WRIST_EXT) || !valid_joint(joints, XR_HAND_JOINT_THUMB_TIP_EXT) ||
      !valid_joint(joints, XR_HAND_JOINT_INDEX_TIP_EXT) ||
      !(joints.jointLocations[XR_HAND_JOINT_INDEX_PROXIMAL_EXT].locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
    pinching.fill(false);
    return;
  }
  aim.status |= XR_HAND_TRACKING_AIM_VALID_BIT_FB;
  aim.aimPose = {joints.jointLocations[XR_HAND_JOINT_WRIST_EXT].pose.orientation,
                 joints.jointLocations[XR_HAND_JOINT_INDEX_PROXIMAL_EXT].pose.position};
  const int tips[]{10, 15, 20, 25};
  float strengths[4]{};
  for (int finger = 0; finger < 4; ++finger) {
    if (!valid_joint(joints, tips[finger])) {
      pinching[finger] = false;
      continue;
    }
    auto thumb = joints.jointLocations[5].pose.position,
         tip = joints.jointLocations[tips[finger]].pose.position;
    float gap = length({thumb.x - tip.x, thumb.y - tip.y, thumb.z - tip.z}) -
                joints.jointLocations[5].radius - joints.jointLocations[tips[finger]].radius;
    strengths[finger] = std::clamp(1.0f - gap / 0.04f, 0.0f, 1.0f);
    pinching[finger] = strengths[finger] > (pinching[finger] ? 0.65f : 0.8f);
    if (pinching[finger])
      aim.status |= XrHandTrackingAimFlagsFB(4) << finger;
  }
  aim.pinchStrengthIndex = strengths[0];
  aim.pinchStrengthMiddle = strengths[1];
  aim.pinchStrengthRing = strengths[2];
  aim.pinchStrengthLittle = strengths[3];
}
void hand_capsules(const XrHandJointLocationsEXT &joints, XrHandTrackingCapsulesStateFB &out) {
  constexpr int starts[]{1, 2, 3, 4, 6, 7, 8, 9, 11, 12, 13, 14, 16, 17, 18, 19, 21, 22, 23};
  static_assert(std::size(starts) == XR_HAND_TRACKING_CAPSULE_COUNT_FB);
  const auto *locations = joints.jointLocations;
  if (!joints.isActive || !locations || joints.jointCount != XR_HAND_JOINT_COUNT_EXT) {
    for (std::size_t n = 0; n < std::size(starts); ++n)
      out.capsules[n] = {{}, 0, static_cast<XrHandJointEXT>(starts[n])};
    return;
  }
  constexpr auto valid = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  for (std::size_t n = 0; n < std::size(starts); ++n) {
    const int a = starts[n], b = a == 1 ? 0 : a + 1;
    auto &c = out.capsules[n];
    c.joint = static_cast<XrHandJointEXT>(a);
    if ((locations[a].locationFlags & locations[b].locationFlags & valid) == valid) {
      c.points[0] = locations[a].pose.position;
      c.points[1] = locations[b].pose.position;
      c.radius = locations[a].radius;
    } else {
      c.points[0] = c.points[1] = {};
      c.radius = 0;
    }
  }
}
XrResult hand_scale(bool left, XrHandJointLocationsEXT &joints, XrHandJointVelocitiesEXT *velocities,
                    XrHandTrackingScaleFB &scale) {
  if (scale.overrideHandScale &&
      (!std::isfinite(scale.overrideValueInput) || scale.overrideValueInput <= 0))
    return XR_ERROR_VALIDATION_FAILURE;
  scale.sensorOutput = scale.currentOutput = 1;
  if (!valid_joint(joints, XR_HAND_JOINT_WRIST_EXT)) return XR_SUCCESS;
  const auto &model = hand_model(left);
  const auto wrist = joints.jointLocations[XR_HAND_JOINT_WRIST_EXT].pose.position;
  // Estimate uniform size using palm bones, which do not change with finger
  // curl. This scale belongs to our independent fallback mesh, not a vendor
  // sensor calibration. XR_FB_hand_tracking_mesh defines override 1 as bind size.
  float measured = 0, bind = 0;
  for (int index : {6, 11, 16, 21}) {
    if (!valid_joint(joints, index)) continue;
    const auto p = joints.jointLocations[index].pose.position;
    const auto b = model.joints[index].position;
    measured += length({p.x - wrist.x, p.y - wrist.y, p.z - wrist.z});
    bind += length(b);
  }
  if (bind <= 0 || measured <= 0 || !std::isfinite(measured)) return XR_SUCCESS;
  scale.sensorOutput = measured / bind;
  scale.currentOutput = scale.overrideHandScale ? scale.overrideValueInput : scale.sensorOutput;
  if (!scale.overrideHandScale) return XR_SUCCESS;
  const float ratio = scale.currentOutput / scale.sensorOutput;
  const auto wristVelocity = velocities ? velocities->jointVelocities[1] : XrHandJointVelocityEXT{};
  for (std::uint32_t index = 0; index < joints.jointCount; ++index) {
    auto &joint = joints.jointLocations[index];
    if (joint.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) {
      auto &p = joint.pose.position;
      p = {wrist.x + (p.x - wrist.x) * ratio, wrist.y + (p.y - wrist.y) * ratio,
           wrist.z + (p.z - wrist.z) * ratio};
      joint.radius *= ratio;
    }
    if (velocities) {
      auto &velocity = velocities->jointVelocities[index];
      if ((velocity.velocityFlags & wristVelocity.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) != 0) {
        auto &v = velocity.linearVelocity;
        const auto w = wristVelocity.linearVelocity;
        v = {w.x + (v.x - w.x) * ratio, w.y + (v.y - w.y) * ratio, w.z + (v.z - w.z) * ratio};
      } else velocity.velocityFlags &= ~XR_SPACE_VELOCITY_LINEAR_VALID_BIT;
    }
  }
  return XR_SUCCESS;
}
XrResult copy_hand_mesh(const HandModel &model, XrHandTrackingMeshFB *out) {
  if (!out || out->type != XR_TYPE_HAND_TRACKING_MESH_FB)
    return XR_ERROR_VALIDATION_FAILURE;
  // No recognized mesh output extensions: OpenXR requires ignoring unknown
  // next-chain structures and preserving their contents, type and next.
  out->jointCountOutput = 26;
  out->vertexCountOutput = std::uint32_t(model.positions.size());
  out->indexCountOutput = std::uint32_t(model.indices.size());
  // OpenXR multi-array enumeration: a zero capacity in any array requests
  // the sizes of all arrays, ignoring every capacity and data pointer.
  if (!out->jointCapacityInput || !out->vertexCapacityInput || !out->indexCapacityInput)
    return XR_SUCCESS;
  if ((out->jointCapacityInput && out->jointCapacityInput < 26) ||
      (out->vertexCapacityInput && out->vertexCapacityInput < model.positions.size()) ||
      (out->indexCapacityInput && out->indexCapacityInput < model.indices.size()))
    return XR_ERROR_SIZE_INSUFFICIENT;
  if (out->jointCapacityInput) {
    if (!out->jointBindPoses || !out->jointRadii || !out->jointParents)
      return XR_ERROR_VALIDATION_FAILURE;
    std::copy(model.joints.begin(), model.joints.end(), out->jointBindPoses);
    std::copy(model.radii.begin(), model.radii.end(), out->jointRadii);
    std::copy(model.parents.begin(), model.parents.end(), out->jointParents);
  }
  if (out->vertexCapacityInput) {
    if (!out->vertexPositions || !out->vertexNormals || !out->vertexUVs ||
        !out->vertexBlendIndices || !out->vertexBlendWeights)
      return XR_ERROR_VALIDATION_FAILURE;
    std::copy(model.positions.begin(), model.positions.end(), out->vertexPositions);
    std::copy(model.normals.begin(), model.normals.end(), out->vertexNormals);
    std::copy(model.uv.begin(), model.uv.end(), out->vertexUVs);
    std::copy(model.blends.begin(), model.blends.end(), out->vertexBlendIndices);
    std::copy(model.weights.begin(), model.weights.end(), out->vertexBlendWeights);
  }
  if (out->indexCapacityInput) {
    if (!out->indices)
      return XR_ERROR_VALIDATION_FAILURE;
    std::copy(model.indices.begin(), model.indices.end(), out->indices);
  }
  return XR_SUCCESS;
}
} // namespace venture::xr
