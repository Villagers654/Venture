// SPDX-License-Identifier: GPL-3.0-or-later
#include "pico_runtime.h"
#include <doctest/doctest.h>

namespace {
using namespace pico_test;
using namespace venture::quest_layer;

TEST_CASE("PICO's hand interaction can refine Quest aiming without replacing the game's bindings") {
  host = {};
  host.hands = host.interaction = true;
  SUBCASE("a relaxed hand releases selection despite close fingertips") {}
  SUBCASE("the application owns the hand profile") { host.game_interaction = true; }
  SUBCASE("profile unavailable") { host.reject_profile = true; }
  SUBCASE("no room for another set") { host.reject_attach = true; }
  SUBCASE("no room for another active set") { host.reject_sync = true; }
  SUBCASE("a permission denial is returned unchanged") { host.deny_attach = true; }
  XrInstance xr{};
  const auto proc = start_layer(xr);
  CHECK(host.suggestions == 0);
  XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO};
  XrSession game{};
  REQUIRE(reinterpret_cast<PFN_xrCreateSession>(proc("xrCreateSession"))(xr, &info, &game) == XR_SUCCESS);
  XrSessionActionSetsAttachInfo sets{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1, &game_set};
  const auto attached = reinterpret_cast<PFN_xrAttachSessionActionSets>(proc("xrAttachSessionActionSets"))(game, &sets);
  if (host.deny_attach) {
    CHECK(attached == XR_ERROR_PERMISSION_INSUFFICIENT);
    CHECK(reinterpret_cast<PFN_xrDestroyInstance>(proc("xrDestroyInstance"))(xr) == XR_SUCCESS);
    return;
  }
  REQUIRE(attached == XR_SUCCESS);
  CHECK(host.suggestions == (host.game_interaction ? 0 : 1));
  CHECK(host.failed_sets == (host.reject_profile ? 1 : 0));
  CHECK(sets.countActionSets == 1);
  CHECK(sets.actionSets == &game_set);
  XrHandTrackerCreateInfoEXT setup{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT, nullptr, XR_HAND_RIGHT_EXT,
                                   XR_HAND_JOINT_SET_DEFAULT_EXT};
  XrHandTrackerEXT hand{};
  REQUIRE(reinterpret_cast<PFN_xrCreateHandTrackerEXT>(proc("xrCreateHandTrackerEXT"))(game, &setup, &hand) == XR_SUCCESS);
  XrHandJointsLocateInfoEXT at{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, nullptr, origin, 12345};
  XrHandJointLocationEXT data[XR_HAND_JOINT_COUNT_EXT]{};
  XrHandJointVelocityEXT speeds[XR_HAND_JOINT_COUNT_EXT]{};
  XrHandJointVelocitiesEXT velocities{XR_TYPE_HAND_JOINT_VELOCITIES_EXT, nullptr, XR_HAND_JOINT_COUNT_EXT, speeds};
  XrHandTrackingAimStateFB aim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB, &velocities};
  XrHandJointLocationsEXT joints{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, &aim, XR_FALSE, XR_HAND_JOINT_COUNT_EXT, data};
  const auto locate = reinterpret_cast<PFN_xrLocateHandJointsEXT>(proc("xrLocateHandJointsEXT"));
  REQUIRE(locate(hand, &at, &joints) == XR_SUCCESS);
  CHECK(host.reads == 0);
  const XrActiveActionSet active{game_set, XR_NULL_PATH};
  XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO, nullptr, 1, &active};
  const bool native = !(host.game_interaction || host.reject_profile || host.reject_attach || host.reject_sync);
  const auto check = [&](float strength, bool held) {
    host.pinch = strength;
    REQUIRE(reinterpret_cast<PFN_xrSyncActions>(proc("xrSyncActions"))(game, &sync) == XR_SUCCESS);
    CHECK(sync.countActiveActionSets == 1);
    CHECK(sync.activeActionSets == &active);
    REQUIRE(locate(hand, &at, &joints) == XR_SUCCESS);
    CHECK(aim.pinchStrengthIndex == (native ? strength : 1.f));
    CHECK(((aim.status & XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB) != 0) == (native ? held : true));
    CHECK((aim.aimPose.position.x == .5f) == native);
  };
  check(.6f, false);
  check(1.f, true);
  check(.76f, true);
  check(.6f, false);
  check(.76f, false);
  host.tracked = false;
  REQUIRE(locate(hand, &at, &joints) == XR_SUCCESS);
  CHECK(aim.status == 0);
  CHECK(host.reads == (native ? 5 : 0));
  CHECK(reinterpret_cast<PFN_xrDestroySession>(proc("xrDestroySession"))(game) == XR_SUCCESS);
  CHECK(reinterpret_cast<PFN_xrDestroyInstance>(proc("xrDestroyInstance"))(xr) == XR_SUCCESS);
}

TEST_CASE("a hand-only application receives geometry from authorized PICO joints") {
  host = {};
  host.hands = true;
  SUBCASE("derive the hand ray and pinch from the tracked joints") {}
  SUBCASE("the runtime supplies its own hand ray") { host.native_aim = true; }
  XrInstance xr{};
  const auto proc = start_layer(xr);
  XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO};
  XrSession game{};
  REQUIRE(reinterpret_cast<PFN_xrCreateSession>(proc("xrCreateSession"))(xr, &info, &game) == XR_SUCCESS);
  const auto create = reinterpret_cast<PFN_xrCreateHandTrackerEXT>(proc("xrCreateHandTrackerEXT"));
  const auto destroy = reinterpret_cast<PFN_xrDestroyHandTrackerEXT>(proc("xrDestroyHandTrackerEXT"));
  const auto locate = reinterpret_cast<PFN_xrLocateHandJointsEXT>(proc("xrLocateHandJointsEXT"));
  const auto mesh = reinterpret_cast<PFN_xrGetHandMeshFB>(proc("xrGetHandMeshFB"));
  XrHandTrackerCreateInfoEXT setup{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT, nullptr, XR_HAND_LEFT_EXT,
                                   XR_HAND_JOINT_SET_DEFAULT_EXT};
  XrHandTrackerEXT hand{};
  host.hand_result = XR_ERROR_PERMISSION_INSUFFICIENT;
  CHECK(create(game, &setup, &hand) == XR_ERROR_PERMISSION_INSUFFICIENT);
  XrHandTrackingMeshFB geometry{XR_TYPE_HAND_TRACKING_MESH_FB};
  CHECK(mesh(tracker, &geometry) == XR_ERROR_HANDLE_INVALID);
  host.hand_result = XR_SUCCESS;
  REQUIRE(create(game, &setup, &hand) == XR_SUCCESS);
  REQUIRE(mesh(hand, &geometry) == XR_SUCCESS);
  CHECK(geometry.jointCountOutput == XR_HAND_JOINT_COUNT_EXT);
  CHECK(geometry.vertexCountOutput > 0);
  CHECK(geometry.indexCountOutput > 0);
  geometry.jointCapacityInput = geometry.jointCountOutput;
  geometry.vertexCapacityInput = geometry.vertexCountOutput;
  geometry.indexCapacityInput = geometry.indexCountOutput - 1;
  CHECK(mesh(hand, &geometry) == XR_ERROR_SIZE_INSUFFICIENT);

  XrHandJointsLocateInfoEXT at{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
  XrHandJointLocationEXT data[XR_HAND_JOINT_COUNT_EXT]{};
  XrHandJointVelocityEXT speeds[XR_HAND_JOINT_COUNT_EXT]{};
  XrBaseOutStructure tail{XR_TYPE_UNKNOWN};
  host.velocity_tail = &tail;
  XrHandTrackingCapsulesStateFB capsules{XR_TYPE_HAND_TRACKING_CAPSULES_STATE_FB, &tail};
  XrHandTrackingScaleFB scale{XR_TYPE_HAND_TRACKING_SCALE_FB, &capsules};
  XrHandJointVelocitiesEXT velocities{XR_TYPE_HAND_JOINT_VELOCITIES_EXT, &scale, XR_HAND_JOINT_COUNT_EXT, speeds};
  XrHandTrackingAimStateFB aim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB, &velocities};
  XrHandJointLocationsEXT joints{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, &aim, XR_FALSE, XR_HAND_JOINT_COUNT_EXT, data};
  const auto check_chain = [&] {
    CHECK(joints.next == &aim);
    CHECK(aim.next == &velocities);
    CHECK(velocities.next == &scale);
    CHECK(scale.next == &capsules);
    CHECK(capsules.next == &tail);
  };
  REQUIRE(locate(hand, &at, &joints) == XR_SUCCESS);
  check_chain();
  CHECK(joints.isActive == XR_TRUE);
  CHECK(aim.pinchStrengthIndex == (host.native_aim ? 0.125f : 1.f));
  if (!host.native_aim) CHECK((aim.status & XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB) != 0);
  CHECK(capsules.capsules[0].radius > 0);
  CHECK(scale.sensorOutput > 0);
  tail.next = &tail;
  CHECK(locate(hand, &at, &joints) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(tail.next == &tail);
  tail.next = nullptr;
  check_chain();
  host.tracked = false;
  REQUIRE(locate(hand, &at, &joints) == XR_SUCCESS);
  CHECK(joints.isActive == XR_FALSE);
  CHECK(capsules.capsules[0].radius == 0);
  if (!host.native_aim) CHECK(aim.status == 0);
  scale.overrideHandScale = XR_TRUE;
  scale.overrideValueInput = -1;
  CHECK(locate(hand, &at, &joints) == XR_ERROR_VALIDATION_FAILURE);
  check_chain();
  scale.overrideHandScale = XR_FALSE;
  host.hand_result = XR_ERROR_PERMISSION_INSUFFICIENT;
  CHECK(locate(hand, &at, &joints) == XR_ERROR_PERMISSION_INSUFFICIENT);
  check_chain();
  host.hand_result = XR_ERROR_RUNTIME_FAILURE;
  CHECK(destroy(hand) == XR_ERROR_RUNTIME_FAILURE);
  host.hand_result = XR_SUCCESS;
  CHECK(destroy(hand) == XR_SUCCESS);
  CHECK(mesh(hand, &geometry) == XR_ERROR_HANDLE_INVALID);
  setup.handJointSet = XR_HAND_JOINT_SET_HAND_WITH_FOREARM_ULTRALEAP;
  REQUIRE(create(game, &setup, &hand) == XR_SUCCESS);
  XrHandJointLocationEXT extended[XR_HAND_JOINT_COUNT_EXT + 1]{};
  XrHandJointVelocityEXT extended_speeds[XR_HAND_JOINT_COUNT_EXT + 1]{};
  XrHandJointVelocitiesEXT native{XR_TYPE_HAND_JOINT_VELOCITIES_EXT, &tail, XR_HAND_JOINT_COUNT_EXT + 1, extended_speeds};
  XrHandJointLocationsEXT full{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, &native, XR_TRUE, XR_HAND_JOINT_COUNT_EXT + 1, extended};
  host.native_aim = false;
  CHECK(locate(hand, &at, &full) == XR_SUCCESS);
  CHECK(full.isActive == XR_FALSE);
  CHECK(mesh(hand, &geometry) == XR_ERROR_FUNCTION_UNSUPPORTED);
  CHECK(destroy(hand) == XR_SUCCESS);
  setup.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
  REQUIRE(create(game, &setup, &hand) == XR_SUCCESS);
  CHECK(reinterpret_cast<PFN_xrDestroySession>(proc("xrDestroySession"))(game) == XR_SUCCESS);
  CHECK(mesh(hand, &geometry) == XR_ERROR_HANDLE_INVALID);
  CHECK(reinterpret_cast<PFN_xrDestroyInstance>(proc("xrDestroyInstance"))(xr) == XR_SUCCESS);
}
}  // namespace
