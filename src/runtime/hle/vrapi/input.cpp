#include "xr/menu_chord.h"
#include "xr/grip_toggle.h"
#include "core/av_telemetry.h"
#include "xr/haptic_output.h"
#include "xr/haptic_sequence.h"
#include "hle/vrapi/host.h"
#include "xr/sanitize.h"
#include "hle/vrapi/state.h"
#include "xr/bindings.h"
#include "xr/hands.h"
#include "xr/clock.h"
#include "xr/system_keyboard.h"
#include "core/wait.h"
#include "common/log.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <optional>

namespace venture::hle::vrapi {
namespace {
// One hand's grip and aim spaces, with the player's offset for its current controller.
XrResult make_hand_spaces(int hand) {
  auto &input = state().input;
  for (auto *space : {&input.grip[hand], &input.aim[hand]})
    if (*space) {
      ::xrDestroySpace(*space);
      *space = {};
    }
  const auto &profile = input.profile_names[hand];
  XrActionSpaceCreateInfo ci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
  ci.action = input.grip_action;
  ci.subactionPath = input.hands[hand];
  // VrApi reports the legacy Oculus controller pose, not the OpenXR grip: Meta's OpenXR plugin puts
  // the grip 4 cm behind and 3 cm below it, pitched up 60 degrees (OculusPoseToGrip). This is
  // that legacy pose within the grip (a Quest's grip on this controller: offset_pose's grip).
  ci.poseInActionSpace =
      venture::xr::offset_pose(profile, hand, {{-0.5f, 0, 0, 0.8660254f}, {0, -0.0196410f, -0.0459808f}}, true);
  auto r = ::xrCreateActionSpace(session().handle, &ci, &input.grip[hand]);
  if (XR_FAILED(r))
    return r;
  ci.poseInActionSpace = venture::xr::offset_pose(profile, hand, {{0, 0, 0, 1}, {0, 0, 0}});
  ci.action = input.aim_action;
  return ::xrCreateActionSpace(session().handle, &ci, &input.aim[hand]);
}
// After the host reports another controller: its offset moves the hand's spaces.
void refresh_profiles() {
  auto &input = state().input;
  if (!input.profiles_stale || !input.set)
    return;
  input.profiles_stale = false;
  for (int hand = 0; hand < 2; ++hand) {
    XrInteractionProfileState profile{XR_TYPE_INTERACTION_PROFILE_STATE};
    if (XR_FAILED(::xrGetCurrentInteractionProfile(session().handle, input.hands[hand], &profile)) ||
        profile.interactionProfile == input.profiles[hand])
      continue;
    // The new controller has not received the old controller's held level.
    if (input.profiles[hand]) forget_haptic_level(hand);
    input.profiles[hand] = profile.interactionProfile;
    char name[XR_MAX_PATH_LENGTH]{};
    std::uint32_t size = 0;
    input.profile_names[hand] =
        profile.interactionProfile &&
                XR_SUCCEEDED(::xrPathToString(host_xr().instance, profile.interactionProfile, sizeof(name), &size, name))
            ? name
            : "";
    if (XR_FAILED(make_hand_spaces(hand)))
      log::warn("vrapi", "Controller spaces not remade for {}", input.profile_names[hand]);
  }
}
void destroy_hand_trackers() {
  for (auto &tracker : state().input.trackers) {
    if (!tracker) continue;
    host_call<PFN_xrDestroyHandTrackerEXT, "xrDestroyHandTrackerEXT">(tracker);
    tracker = {};
  }
}
} // namespace
XrResult initialize_input() {
  auto &input = state().input;
  input.hands_required = host::hand_tracking_required();
  venture::xr::set_gear_vr_controls(gear_vr_era());
  auto instance = host_xr().instance;
  XrActionSetCreateInfo sci{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strcpy(sci.actionSetName, "vrapi");
  std::strcpy(sci.localizedActionSetName, "Venture VrApi");
  auto r = ::xrCreateActionSet(instance, &sci, &input.set);
  if (XR_FAILED(r))
    return r;
  ::xrStringToPath(instance, "/user/hand/left", &input.hands[0]);
  ::xrStringToPath(instance, "/user/hand/right", &input.hands[1]);
  struct Spec {
    XrAction *handle;
    const char *name;
    XrActionType type;
    const char *left;
    const char *right;
  };
  Spec specs[]{
      {&input.grip_action.handle, "grip", XR_ACTION_TYPE_POSE_INPUT, "/input/grip/pose",
       "/input/grip/pose"},
      {&input.aim_action, "aim", XR_ACTION_TYPE_POSE_INPUT, "/input/aim/pose", "/input/aim/pose"},
      {&input.trigger.handle, "trigger", XR_ACTION_TYPE_FLOAT_INPUT, "/input/trigger/value",
       "/input/trigger/value"},
      {&input.squeeze.handle, "squeeze", XR_ACTION_TYPE_FLOAT_INPUT, "/input/squeeze/value",
       "/input/squeeze/value"},
      {&input.stick.handle, "stick", XR_ACTION_TYPE_VECTOR2F_INPUT, "/input/thumbstick",
       "/input/thumbstick"},
      {&input.a.handle, "a", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/x/click", "/input/a/click"},
      {&input.b.handle, "b", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/y/click", "/input/b/click"},
      {&input.click.handle, "click", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/thumbstick/click",
       "/input/thumbstick/click"},
      {&input.menu.handle, "menu", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/menu/click", nullptr},
      {&input.haptic, "haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT, "/output/haptic",
       "/output/haptic"},
      {&input.touch_trigger.handle, "touch_trigger", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/trigger/touch",
       "/input/trigger/touch"},
      {&input.touch_stick.handle, "touch_stick", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/thumbstick/touch",
       "/input/thumbstick/touch"},
      {&input.touch_a.handle, "touch_a", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/x/touch", "/input/a/touch"},
      {&input.touch_b.handle, "touch_b", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/y/touch", "/input/b/touch"},
      {&input.touch_rest.handle, "touch_rest", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/thumbrest/touch",
       "/input/thumbrest/touch"},
      {&input.stick_up.handle, "stick_up", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/thumbstick/dpad_up",
       "/input/thumbstick/dpad_up"},
      {&input.stick_down.handle, "stick_down", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/thumbstick/dpad_down",
       "/input/thumbstick/dpad_down"},
      {&input.stick_left.handle, "stick_left", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/thumbstick/dpad_left",
       "/input/thumbstick/dpad_left"},
      {&input.stick_right.handle, "stick_right", XR_ACTION_TYPE_BOOLEAN_INPUT, "/input/thumbstick/dpad_right",
       "/input/thumbstick/dpad_right"},
      {&input.other_stick_up.handle, "other_stick_up", XR_ACTION_TYPE_BOOLEAN_INPUT,
       "/input/other_stick/dpad_up", "/input/other_stick/dpad_up"},
      {&input.other_stick_down.handle, "other_stick_down", XR_ACTION_TYPE_BOOLEAN_INPUT,
       "/input/other_stick/dpad_down", "/input/other_stick/dpad_down"},
      {&input.other_stick_left.handle, "other_stick_left", XR_ACTION_TYPE_BOOLEAN_INPUT,
       "/input/other_stick/dpad_left", "/input/other_stick/dpad_left"},
      {&input.other_stick_right.handle, "other_stick_right", XR_ACTION_TYPE_BOOLEAN_INPUT,
       "/input/other_stick/dpad_right", "/input/other_stick/dpad_right"},
      // Bound below, only where the player's controls use pad halves the host cannot bind.
      {&input.pad.handle, "trackpad", XR_ACTION_TYPE_VECTOR2F_INPUT, nullptr, nullptr},
      {&input.pad_press.handle, "trackpad_press", XR_ACTION_TYPE_BOOLEAN_INPUT, nullptr, nullptr},
  };
  for (auto &spec : specs) {
    XrActionCreateInfo ci{XR_TYPE_ACTION_CREATE_INFO};
    std::strcpy(ci.actionName, spec.name);
    std::strcpy(ci.localizedActionName, spec.name);
    ci.actionType = spec.type;
    ci.countSubactionPaths = 2;
    ci.subactionPaths = input.hands;
    r = ::xrCreateAction(input.set, &ci, spec.handle);
    if (XR_FAILED(r))
      return r;
    if (spec.handle == &input.menu.handle)
      venture::xr::register_menu_action(input.set, input.menu);
    if (spec.handle == &input.squeeze.handle)
      venture::xr::register_grip_action(input.squeeze, 3);
  }
  XrPath menu_path{};
  r = ::xrStringToPath(instance, "/user/hand/left/input/menu/click", &menu_path);
  if (XR_FAILED(r)) return r;
  // VrApi hands every game its stick clicks, so declare them too: the automatic menu
  // chord then never assumes a VrApi game leaves both sticks free.
  XrPath stick_path{};
  r = ::xrStringToPath(instance, "/user/hand/left/input/thumbstick/click", &stick_path);
  if (XR_FAILED(r)) return r;
  const XrActionSuggestedBinding declared_menu[]{{input.menu, menu_path}, {input.menu, stick_path}};
  // Every controller the host defines, each under the player's controls.
  for (const auto& profile : venture::xr::touch_targets()) {
#ifdef VENTURE_TEST_XR_FALLBACKS
    if (profile != "/interaction_profiles/khr/simple_controller" &&
        !profile.starts_with("/interaction_profiles/bytedance/")) continue;
#endif
    std::vector<XrActionSuggestedBinding> bindings;
    if (profile == controls::kTouchProfilePath) input.late.pending = pending_touch_controls();
    for (auto &spec : specs)
      for (int hand = 0; hand < 2; ++hand) {
        auto suffix = hand ? spec.right : spec.left;
        if (!suffix)
          continue;
        const auto guest = std::string(controls::hand_root(hand)) + suffix;
        const auto paths = touch_bindings(guest, profile);
        if (profile == controls::kTouchProfilePath && spec.type != XR_ACTION_TYPE_POSE_INPUT &&
            spec.type != XR_ACTION_TYPE_VIBRATION_OUTPUT) {
          for (std::size_t variant = 0; variant < input.late.pending.size(); ++variant) {
            if (!input.late.pending[variant]) continue;
            input.late.suggest(instance, input.set, input.hands, *spec.handle, spec.name, spec.type, hand, guest,
                               variant, paths, bindings);
          }
        }
        for (const auto &mapped : paths) {
          XrPath path{};
          if (XR_SUCCEEDED(::xrStringToPath(instance, mapped.c_str(), &path)))
            bindings.push_back({*spec.handle, path});
        }
      }
    for (int hand = 0; hand < 2; ++hand)
      for (const bool press : {false, true})
        for (const auto &mapped : venture::xr::pad_bindings(profile, hand, press)) {
          XrPath path{};
          if (XR_SUCCEEDED(::xrStringToPath(instance, mapped.c_str(), &path)))
            bindings.push_back({press ? input.pad_press : input.pad, path});
        }
    XrInteractionProfileSuggestedBinding bi{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    ::xrStringToPath(instance, profile.c_str(), &bi.interactionProfile);
    auto suggested = venture::xr::suggest_translated(instance, bi.interactionProfile, std::move(bindings));
    if (XR_FAILED(suggested))
      failure("controller bindings", suggested);
    else {
      // Preserve the guest's menu intent even when this host profile omits
      // that native binding (Index, or a runtime-reserved Touch menu).
      const XrInteractionProfileSuggestedBinding declared{
          XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr, bi.interactionProfile,
          2, declared_menu};
      venture::xr::remember_menu_bindings(instance, bi.interactionProfile, &declared);
    }
  }
  XrSessionActionSetsAttachInfo ai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1, &input.set};
  r = venture::xr::attach_with_menu_chord(session().handle, &ai);
  if (XR_FAILED(r))
    return r;
  for (int hand = 0; hand < 2; ++hand) {
    r = make_hand_spaces(hand);
    if (XR_FAILED(r))
      return r;
  }
  if (host_xr().enabled_extensions.contains("XR_EXT_hand_tracking")) {
    XrSystemHandTrackingPropertiesEXT hands{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
    XrSystemProperties props{XR_TYPE_SYSTEM_PROPERTIES, &hands};
    if (XR_SUCCEEDED(::xrGetSystemProperties(instance, host_xr().system, &props)) &&
        hands.supportsHandTracking) {
      // A Quest reports hands only while they are free; held controllers are not hands. Hosts
      // that derive skeletons from controllers (SteamVR with Touch or Index) report those as
      // the controller data source, so ask for unobstructed hands only.
      XrHandTrackingDataSourceEXT free_hands = XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT;
      XrHandTrackingDataSourceInfoEXT source{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT, nullptr, 1,
                                             &free_hands};
      for (int hand = 0; hand < 2; ++hand) {
        XrHandTrackerCreateInfoEXT ci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
        if (host_xr().enabled_extensions.contains("XR_EXT_hand_tracking_data_source"))
          ci.next = &source;
        ci.hand = hand ? XR_HAND_RIGHT_EXT : XR_HAND_LEFT_EXT;
        ci.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
        XrHandTrackerEXT tracker{};
        auto created = host_call<PFN_xrCreateHandTrackerEXT, "xrCreateHandTrackerEXT">(session().handle, &ci, &tracker);
        if (created == XR_ERROR_FEATURE_UNSUPPORTED && ci.next && input.hands_required) {
          // A hands-only app on a host without free hands (Monado: controller-conforming only):
          // the host's controller-derived skeleton is the only hand source there is.
          static constexpr XrHandTrackingDataSourceEXT any_hands[]{
              XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT, XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT};
          XrHandTrackingDataSourceInfoEXT conforming{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT, nullptr, 2,
                                                     const_cast<XrHandTrackingDataSourceEXT*>(any_hands)};
          ci.next = &conforming;
          created = host_call<PFN_xrCreateHandTrackerEXT, "xrCreateHandTrackerEXT">(session().handle, &ci, &tracker);
          ci.next = &source;
          if (XR_SUCCEEDED(created) && hand == 0)
            log::info("vrapi", "App requires hand tracking; host hands include controller-conforming skeletons");
        }
        if (XR_FAILED(created)) {
          // A host may expose only one tracker. Keep both hands on
          // the same input source when falling back to controllers.
          destroy_hand_trackers();
          failure("hand tracker", created);
          break;
        }
        input.trackers[hand] = tracker;
      }
      input.hands_supported = input.trackers[0] && input.trackers[1];
    }
  }
  if (!input.hands_supported && input.hands_required) {
    input.hands_supported = true;
    log::info("vrapi", "Hand tracking required. Using the controllers for hand poses.");
  }
  return XR_SUCCESS;
}
void destroy_input() {
  cancel_haptics();
  // The queued stops reach the host before its actions go.
  venture::xr::cancel_sequence(session().handle);
  venture::xr::clear_haptic_bindings(session().handle);
  auto &i = state().input;
  for (auto space : {i.grip[0], i.grip[1], i.aim[0], i.aim[1]})
    if (space)
      ::xrDestroySpace(space);
  destroy_hand_trackers();
  if (i.squeeze)
    venture::xr::forget_grip_action(i.squeeze);
  if (i.set) {
    venture::xr::forget_menu_action_set(i.set);
    ::xrDestroyActionSet(i.set);
  }
  i = {};
}
namespace {
// The player's toggles (controls::Choice::toggles) by hand and Quest row: a latch
// sees each sync once, however often the game reads the state in between.
std::uint64_t input_syncs = 0;  // protected by state().mutex
std::array<std::array<venture::xr::GripLatch, controls::kQuestCount>, 2> toggles{};
std::array<bool, 2> trigger_down{}, grip_down{};
// Gear VR era apps: per hand, when Back (B, Y or menu) went down, while it is held.
std::array<std::chrono::steady_clock::time_point, 2> back_since{};
std::array<bool, 2> back_held{};
// OpenXR guarantees stable action states between xrSyncActions calls.
// Cache successful reads only. All callers use null next chains. Pose
// locations, input timestamps, toggles and keyboard masking stay live.
struct ActionReader {
  Input& input;
  XrSession host = session().handle;

  template<class T, class Read>
  bool sample(Input::Action<T>& action, int hand, XrActionStateGetInfo info, T& value, Read query) const {
    const auto snapshot = input.snapshot;
    if (snapshot && action.sampled[hand] == snapshot) {
      value = action.value[hand];
      return true;
    }
    // Select once per snapshot. Keep the logical action for grip and menu processing.
    info.action = input.late.select(action, hand);
    const auto result = query(host, &info, &value);
    if (result == XR_SUCCESS && snapshot) {
      action.value[hand] = value;
      action.sampled[hand] = snapshot;
    }
    return XR_SUCCEEDED(result);
  }
  float axis(Input::Action<XrActionStateFloat>& action, int hand) const {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, action,
                            input.hands[hand]};
    XrActionStateFloat value{XR_TYPE_ACTION_STATE_FLOAT};
    if (!sample(action, hand, gi, value, ::xrGetActionStateFloat)) return 0;
    venture::xr::grip_action_state(host, &gi, &value);  // the grip, latched with grip toggle on
    return value.isActive ? value.currentState : 0;
  }
  bool button(Input::Action<XrActionStateBoolean>& action, int hand) const {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, action,
                            input.hands[hand]};
    XrActionStateBoolean value{XR_TYPE_ACTION_STATE_BOOLEAN};
    return sample(action, hand, gi, value, ::xrGetActionStateBoolean) && value.isActive &&
           value.currentState;
  }
  bool active(int hand) const {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, input.grip_action,
                            input.hands[hand]};
    XrActionStatePose value{XR_TYPE_ACTION_STATE_POSE};
    return sample(input.grip_action, hand, gi, value, ::xrGetActionStatePose) && value.isActive;
  }
};
void follow_gear_hand();
} // namespace
XrResult sync_input() {
  ++input_syncs;
  state().input.snapshot = 0;
  XrActiveActionSet active{state().input.set, XR_NULL_PATH};
  XrActionsSyncInfo info{XR_TYPE_ACTIONS_SYNC_INFO, nullptr, 1, &active};
  const auto r = venture::xr::sync_with_menu_chord(session().handle, &info);
  if (r == XR_SUCCESS) {
    auto& input = state().input;
    const bool refresh = input.profiles_stale || input_syncs % 128 == 1;
    refresh_profiles();
    if (refresh)
      for (int hand = 0; hand < 2; ++hand)
        input.late.refresh(hand, input.profile_names[hand] == controls::kTouchProfilePath);
    input.snapshot = input_syncs;
  }
  if (r == XR_SUCCESS && gear_vr_era())
    follow_gear_hand();
  // The system keyboard, while open, takes each controller's aim ray and trigger.
  if (r == XR_SUCCESS && venture::xr::keyboard::shown()) [[unlikely]] {
    auto &i = state().input;
    const ActionReader read{i};
    XrTime now = 0;
    if (XR_FAILED(venture::xr::monotonic_to_time(venture::monotonic_ns(), &now))) now = 0;
    for (int hand = 0; hand < 2; ++hand) {
      XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, i.trigger, i.hands[hand]};
      XrActionStateFloat value{XR_TYPE_ACTION_STATE_FLOAT};
      const float pulled = read.sample(i.trigger, hand, gi, value, ::xrGetActionStateFloat) && value.isActive
                               ? value.currentState : 0.f;
      if (venture::xr::keyboard::point(hand, i.aim[hand], pulled, now))
        venture::xr::keyboard::tick("vrapi_simple", session().handle, i.haptic, i.hands[hand]);
    }
  }
  return r;
}
namespace {
// A Gear VR or Go had one controller, held in either hand. Here it is the
// controller last pressed with (trigger, A or X, or a stick click), so either
// hand plays and the other is free; Back (B, Y or menu) does not move it.
void follow_gear_hand() {
  auto &i = state().input;
  const ActionReader read{i};
  auto pressed = [&](int hand) {
    return read.axis(i.trigger, hand) > 0.55f || read.button(i.a, hand) || read.button(i.click, hand);
  };
  int &held = state().gear_hand;
  const int other = 1 - held;
  if ((pressed(other) && !pressed(held)) || (!read.active(held) && read.active(other))) held = other;
}
XrResult joints(int hand, XrTime time, XrHandJointLocationsEXT &out) {
  if (!state().input.hands_supported)
    return XR_ERROR_FEATURE_UNSUPPORTED;
  auto &input = state().input;
  if (input.trackers[hand]) {
    XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, nullptr, state().app, time};
    auto result = host_call<PFN_xrLocateHandJointsEXT, "xrLocateHandJointsEXT">(input.trackers[hand], &li, &out);
    if (XR_FAILED(result)) return result;
    if (out.isActive) {
      for (std::uint32_t i = 0; i < out.jointCount; ++i) {
        venture::xr::sanitize(out.jointLocations[i].locationFlags, out.jointLocations[i].pose);
        if (!std::isfinite(out.jointLocations[i].radius)) out.jointLocations[i].radius = 0;
      }
      return result;
    }
    // A runtime can keep the tracker alive but suspend optical tracking
    // while a controller is held. A hands-only app would lose all input.
    if (!input.hands_required) return result;
  }
  out.isActive = XR_FALSE;
  const ActionReader read{input};
  if (!read.active(hand)) return XR_SUCCESS;
  XrSpaceLocation grip{XR_TYPE_SPACE_LOCATION};
  auto result = ::xrLocateSpace(input.grip[hand], state().app, time, &grip);
  if (XR_FAILED(result)) return result;
  venture::xr::sanitize(grip.locationFlags, grip.pose);
  venture::xr::controller_hand_joints(hand == 0, grip, read.axis(input.trigger, hand), read.axis(input.squeeze, hand), out);
  return XR_SUCCESS;
}
XrQuaternionf hand_basis(bool left) {
  // OVR hand frames point along +/-X, whereas OpenXR fingers point along -Z.
  // Meta Unity-Movement SkeletonUtilities.ConvertOpenXRHandToOvrHand uses
  // (180,90,0) for the left frame and (0,270,0) for the right frame.
  constexpr float h = 0.7071067811865475f;
  return left ? XrQuaternionf{h, 0, -h, 0} : XrQuaternionf{0, -h, 0, h};
}
XrQuaternionf hand_local_rotation(XrQuaternionf rotation, XrQuaternionf basis) {
  return multiply(multiply(inverse(basis), rotation), basis);
}
// The Gear VR controller's touchpad, in VrApi's units (0..max on each axis).
constexpr std::uint16_t kTrackpadMax = 300;
// VrApi before 1.16 (Gear VR and Go apps) knew one controller, the Gear VR
// controller (VrApi_Input.h of that era): its trigger set ovrButton_A, a click
// of its touchpad ovrButton_Enter with the touch's position, and a short press
// of Back ovrButton_Back for one read. A, X and a stick click are the touchpad's
// click (these apps' "Select"), the stick the thumb on it. Only those bits are
// set: the Quest's own overlap them (A is 0x1, the menu button 0x100000).
void gear_vr_controller(int hand, RemoteState &remote, bool trigger, bool click, bool back) {
  remote.buttons = (trigger ? 1u : 0u) | (click ? 0x100000u : 0u);
  // A stick without a touch sensor is touched while it is pushed.
  if ((remote.touches & 0x20u) || std::hypot(remote.raw_joystick.x, remote.raw_joystick.y) >= 0.15f) {
    remote.pad_status = 1;
    remote.pad = {(remote.raw_joystick.x + 1) * 0.5f * kTrackpadMax,
                  (1 - remote.raw_joystick.y) * 0.5f * kTrackpadMax};
  }
  // While remote emulation is on, Back already reaches the app as KEYCODE_BACK.
  if (state().remote_emulation) return;
  using Clock = std::chrono::steady_clock;
  const auto now = Clock::now();
  if (back && !back_held[hand]) back_since[hand] = now;
  if (!back && back_held[hand] && now - back_since[hand] < std::chrono::milliseconds(500))
    remote.buttons |= 0x200000u;
  back_held[hand] = back;
}
} // namespace
namespace guest {
std::int32_t vrapi_EnumerateInputDevices(Mobile *mobile, std::uint32_t index, InputHeader *out) {
  std::lock_guard lock(state().mutex);
  if (!valid(mobile) || !out)
    return invalid;
  // One device per hand, as on a Quest: a tracked free hand replaces that side's controller (hosts
  // in hand-tracking mode may still present a simulated controller), and without the data-source
  // extension a present controller wins over a skeleton the host may derive from it, unless the
  // app requires hand tracking.
  static const bool sourced = host_xr().enabled_extensions.contains("XR_EXT_hand_tracking_data_source");
  const ActionReader read{state().input};
  std::array<InputHeader, 2> devices{};
  unsigned count = 0;
  bool hand_shown[2]{};
  if (state().input.hands_supported)
    for (int hand = 0; hand < 2; ++hand) {
      XrHandJointLocationEXT locations[26]{};
      XrHandJointLocationsEXT loc{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, nullptr, XR_FALSE, 26,
                                  locations};
      hand_shown[hand] = venture::xr::hand_replaces_controller(
          XR_SUCCEEDED(joints(hand, time_from_seconds(0), loc)) && loc.isActive, sourced, read.active(hand),
          state().input.hands_required);
    }
  for (int hand = 0; hand < 2; ++hand)
    if (!hand_shown[hand] && read.active(hand))
      devices[count++] = {4, std::uint32_t(hand + 1)};
  // A Gear VR or Go had one controller: an app of that era (VrApi before 1.16)
  // sees one, id 2, the hand last pressed with (controller_hand).
  if (gear_vr_era() && count) {
    devices[0] = {4, 2};
    count = 1;
  }
  for (int hand = 0; hand < 2; ++hand)
    if (hand_shown[hand])
      devices[count++] = {32, std::uint32_t(hand + 3)};
  if (index >= count)
    return no_device;
  *out = devices[index];
  return success;
}
std::int32_t vrapi_GetInputDeviceCapabilities(Mobile *mobile, InputHeader *out) {
  std::lock_guard lock(state().mutex);
  if (!valid(mobile) || !out)
    return invalid;
  auto id = out->id;
  if (out->type == 4 && id >= 1 && id <= 2) {
    auto *caps = reinterpret_cast<RemoteCapabilities *>(out);
    *caps = {};
    caps->header = {4, id};
    caps->capabilities = 1 | 2 | (id == 1 ? 4 : 8) | 0x40 | 0x80 | 0x200 | 0x400 | 0x2000 | 0x4000;
    caps->haptic_max = 256;
    caps->haptic_ms = 4;
    caps->buttons =
        0x20000000 | 0x04000000 | 0x80000000 | (id == 1 ? 0x100 | 0x200 | 0x100000 : 1 | 2);
    caps->touches = 0x40 | 0x20 | (id == 1 ? 4 | 8 : 1 | 2);
    if (gear_vr_era()) {
      // VrApi before 1.16 knew only the Gear VR controller: orientation, a hand,
      // the trigger (A), the touchpad (Enter and its position) and Back.
      caps->capabilities = 1 | 2 | (controller_hand(id) ? 8 : 4);
      caps->buttons = 1 | 0x100000 | 0x200000;
      caps->pad_max_x = caps->pad_max_y = kTrackpadMax;
      caps->pad_size_x = caps->pad_size_y = 0.04f;
    }
    return success;
  }
  if (out->type == 32 && id >= 3 && id <= 4 && state().input.hands_supported) {
    auto *caps = reinterpret_cast<HandCapabilities *>(out);
    *caps = {{32, id}, id == 3 ? 1u : 2u, 15};
    return success;
  }
  return no_device;
}
std::int32_t vrapi_GetCurrentInputState(Mobile *mobile, std::uint32_t id, InputStateHeader *out) {
  std::lock_guard lock(state().mutex);
  if (!valid(mobile) || !out)
    return invalid;
  auto &i = state().input;
  if (id >= 1 && id <= 2 && out->type == 4) {
    int hand = controller_hand(id);
    if (!internal_input_read) state().app_reads_controllers = true;
    auto *remote = reinterpret_cast<RemoteState *>(out);
    *remote = {};
    remote->header.type = 4;
    remote->header.time = vrapi_GetTimeInSeconds();
    const ActionReader read{i};
    if (!read.active(hand))
      return no_device;
    // The open system keyboard has the controllers: the game sees them at rest,
    // still connected and tracked, as on a Quest.
    if (venture::xr::keyboard::shown()) [[unlikely]] {
      remote->recenter = std::uint8_t(state().recenter_count);
      return success;
    }
    // Pad halves the host cannot bind, split here from the pad and its press.
    auto halves = [&](int source) {
      std::array<bool, controls::kQuestCount> half{};
      if (!i.pad || venture::xr::host_dpad()) return half;
      XrActionStateGetInfo pi{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, i.pad, i.hands[source]};
      XrActionStateVector2f at{XR_TYPE_ACTION_STATE_VECTOR2F};
      if (read.sample(i.pad, source, pi, at, ::xrGetActionStateVector2f) && at.isActive)
        half = venture::xr::split_pad(i.profile_names[source], source, at.currentState, read.button(i.pad_press, source));
      return half;
    };
    const auto half = halves(hand);
    using controls::Quest;
    auto pad = [&](Quest q) { return half[std::size_t(q)]; };
    // The player's tuning and toggles for this hand's controller.
    const auto resolved = i.late.mapping(i.profile_names[hand], hand);
    const controls::Tuning tuning = resolved ? resolved->tuning[hand] : controls::Tuning{};
    remote->trigger = pad(Quest::trigger) ? 1.f : read.axis(i.trigger, hand);
    remote->grip = pad(Quest::grip) ? 1.f : read.axis(i.squeeze, hand);
    remote->recenter = std::uint8_t(state().recenter_count);
    bool trigger_pressed = remote->trigger > 0.55f;
    if (tuning.trigger_press)
      trigger_pressed = trigger_down[hand] = controls::analog_press(remote->trigger, trigger_down[hand], tuning.trigger_press);
    bool grip_pressed = remote->grip > 0.55f;
    if (tuning.grip_press && !(resolved && resolved->grip_toggle))
      grip_pressed = grip_down[hand] = controls::analog_press(remote->grip, grip_down[hand], tuning.grip_press);
    bool a = read.button(i.a, hand) || pad(Quest::primary), b = read.button(i.b, hand) || pad(Quest::secondary),
         click = read.button(i.click, hand) || pad(Quest::stick_click);
    auto toggled = [&](Quest q, bool pressed) {
      auto &latch = toggles[hand][std::size_t(q)];
      if (!resolved || !resolved->toggles[std::size_t(q)]) return latch = {}, pressed;
      return latch.update(input_syncs, pressed ? 1.f : 0.f, true, 0);
    };
    a = toggled(Quest::primary, a);
    b = toggled(Quest::secondary, b);
    click = toggled(Quest::stick_click, click);
    if (resolved && resolved->toggles[std::size_t(Quest::trigger)])
      remote->trigger = (trigger_pressed = toggled(Quest::trigger, trigger_pressed)) ? 1.f : 0.f;
    remote->buttons =
        (a ? (hand ? 1u : 0x100u) : 0u) | (b ? (hand ? 2u : 0x200u) : 0u) | (click ? 0x80000000u : 0u) |
        ((read.button(i.menu, hand) || (!hand && venture::xr::menu_chord_pulse(session().handle))) ? 0x100000u : 0u) |
        (trigger_pressed ? 0x20000000u : 0u) | (grip_pressed ? 0x04000000u : 0u);
    // A touch row's buttons reach the touch actions through touch_bindings; its pad halves here.
    remote->touches = (read.button(i.touch_trigger, hand) || pad(Quest::trigger_touch) ? 0x40u : 0u) |
                      (read.button(i.touch_stick, hand) || pad(Quest::stick_touch) ? 0x20u : 0u) |
                      (read.button(i.touch_a, hand) || pad(Quest::primary_touch) ? (hand ? 1u : 4u) : 0u) |
                      (read.button(i.touch_b, hand) || pad(Quest::secondary_touch) ? (hand ? 2u : 8u) : 0u) |
                      (read.button(i.touch_rest, hand) || pad(Quest::thumbrest) ? 0x1000u : 0u);
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, i.stick, i.hands[hand]};
    XrActionStateVector2f stick{XR_TYPE_ACTION_STATE_VECTOR2F};
    if (read.sample(i.stick, hand, gi, stick, ::xrGetActionStateVector2f) && stick.isActive) {
      controls::Tuning turned = tuning;  // inversion only: the raw stick keeps its centre
      turned.deadzone = 0;
      const auto raw = controls::shape_stick(turned, stick.currentState.x, stick.currentState.y);
      remote->raw_joystick = {raw[0], raw[1]};
      if (tuning.deadzone) {
        const auto shaped = controls::shape_stick(tuning, stick.currentState.x, stick.currentState.y);
        remote->joystick = {shaped[0], shaped[1]};
      } else if (std::hypot(raw[0], raw[1]) >= 0.1f) {
        remote->joystick = remote->raw_joystick;
      }
    }
    // The direction rows' buttons push the stick all the way; the thumb is on it.
    const auto source = 1 - hand;
    // A shared host profile can still have different per-hand mappings.
    const auto other_controls = i.profile_names[source] == i.profile_names[hand] && i.late.active[source] == i.late.active[hand]
                                    ? resolved : i.late.mapping(i.profile_names[source], source);
    std::optional<std::array<bool, controls::kQuestCount>> other_half;
    auto other = [&](auto& action, Quest q) {
      if (!other_controls || other_controls->rows[source][std::size_t(q)].empty()) return false;
      if (read.button(action, source)) return true;
      if (!other_half) other_half = halves(source);
      return (*other_half)[std::size_t(q)];
    };
    const bool up = read.button(i.stick_up, hand) || pad(Quest::stick_up) || other(i.other_stick_up, Quest::other_stick_up);
    const bool down = read.button(i.stick_down, hand) || pad(Quest::stick_down) || other(i.other_stick_down, Quest::other_stick_down);
    const bool left = read.button(i.stick_left, hand) || pad(Quest::stick_left) || other(i.other_stick_left, Quest::other_stick_left);
    const bool right = read.button(i.stick_right, hand) || pad(Quest::stick_right) || other(i.other_stick_right, Quest::other_stick_right);
    if (up || down || left || right) {
      const auto raw = controls::push_stick(remote->raw_joystick.x, remote->raw_joystick.y, up, down, left, right);
      const auto shaped = controls::push_stick(remote->joystick.x, remote->joystick.y, up, down, left, right);
      remote->raw_joystick = {raw[0], raw[1]};
      remote->joystick = {shaped[0], shaped[1]};
      remote->touches |= 0x20u;
    }
    if (!internal_input_read && gear_vr_era())
      gear_vr_controller(hand, *remote, trigger_pressed, click || a,
                         b || read.button(i.menu, hand) || read.button(i.b, 1 - hand) || read.button(i.menu, 1 - hand));
    if (av::enabled()) {
      using Clock = std::chrono::steady_clock;
      static std::array<Clock::time_point, 2> reported{}; // protected by state().mutex
      const auto now = Clock::now();
      if (now - reported[hand] >= std::chrono::milliseconds(250)) {
        reported[hand] = now;
        av::emit({{"kind", "controller_state"}, {"api", "vrapi"},
                  {"hand", hand ? "/user/hand/right" : "/user/hand/left"},
                  {"trigger", remote->trigger}, {"squeeze", remote->grip},
                  {"buttons", remote->buttons}, {"touches", remote->touches},
                  {"input_frame_index", state().input_frame_index}});
      }
    }
    return success;
  }
  if (id >= 3 && id <= 4 && out->type == 32) {
    auto *hand = reinterpret_cast<HandState *>(out);
    *hand = {};
    hand->header.type = 32;
    hand->header.time = vrapi_GetTimeInSeconds();
    XrHandJointLocationEXT data[26]{};
    XrHandJointLocationsEXT loc{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, nullptr, XR_FALSE, 26, data};
    auto r = joints(int(id - 3), time_from_seconds(0), loc);
    if (XR_FAILED(r))
      return result(r, "GetCurrentInputState hand");
    if (!loc.isActive)
      return no_device;
    XrHandTrackingAimStateFB aim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
    std::array<bool, 4> pinch{};
    hand_aim(loc, pinch, aim);
    hand->pointer = pose(aim.aimPose);
    hand->status = std::uint32_t(aim.status) & ~1u;
    hand->pinch[0] = aim.pinchStrengthIndex;
    hand->pinch[1] = aim.pinchStrengthMiddle;
    hand->pinch[2] = aim.pinchStrengthRing;
    hand->pinch[3] = aim.pinchStrengthLittle;
    if (venture::xr::keyboard::shown()) [[unlikely]] {
      // No pinches or menu gesture reach the game while the keyboard is open.
      hand->status &= ~0x13cu;
      std::fill(std::begin(hand->pinch), std::end(hand->pinch), 0.f);
    }
    return success;
  }
  return no_device;
}
std::int32_t vrapi_GetInputTrackingState(Mobile *mobile, std::uint32_t id, double time,
                                         TrackingHead *out) {
  std::lock_guard lock(state().mutex);
  if (!valid(mobile) || !out)
    return invalid;
  if (id < 1 || id > 2)
    return no_device;
  const auto query_time = time_from_seconds(time);
  const auto tracking = tracking_at(query_time, state().input.grip[controller_hand(id)]);
  *out = TrackingHead{tracking.status, 0, tracking.head};
  // Record the pose actually returned to the guest, without another host
  // locate or any clock/serialization work when optional AV telemetry is off.
  if (av::enabled()) {
    using Clock = std::chrono::steady_clock;
    static std::array<Clock::time_point, 2> reported{}; // protected by state().mutex
    const auto now = Clock::now();
    const auto hand = controller_hand(id);
    if (now - reported[hand] >= std::chrono::milliseconds(250)) {
      reported[hand] = now;
      const auto& p = out->head.pose.position;
      const auto& q = out->head.pose.orientation;
      av::emit({{"kind", "controller_pose"}, {"api", "vrapi"},
                {"hand", hand ? "/user/hand/right" : "/user/hand/left"},
                {"space", (std::uint64_t)state().input.grip[hand]},  // a pointer or, 32-bit, an integer
                {"tracking_status", out->status}, {"orientation_valid", bool(out->status & 4u)},
                {"query_seconds", time}, {"query_xr_time", query_time},
                {"input_frame_index", state().input_frame_index},
                {"prediction_frame_index", state().prediction_index},
                {"bound_frame_index", state().frame_index},
                {"position", {p.x, p.y, p.z}},
                {"orientation", {q.x, q.y, q.z, q.w}}});
    }
  }
  return success;
}
std::int32_t vrapi_GetHandPose(Mobile *mobile, std::uint32_t id, double seconds,
                               HandPoseHeader *header) {
  std::lock_guard lock(state().mutex);
  if (!valid(mobile) || !header || header->version != hand_version)
    return invalid;
  if (id < 3 || id > 4)
    return no_device;
  auto *out = reinterpret_cast<HandPose *>(header);
  *out = {};
  out->header.version = hand_version;
  out->scale = 1;
  out->requested_time = seconds;
  XrHandJointLocationEXT data[26]{};
  XrHandJointLocationsEXT loc{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, nullptr, XR_FALSE, 26, data};
  auto r = joints(int(id - 3), time_from_seconds(seconds), loc);
  if (XR_FAILED(r))
    return result(r, "GetHandPose");
  out->sample_time = vrapi_GetTimeInSeconds();
  if (!loc.isActive)
    return success;
  if (!(data[1].locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))
    return success;
  out->status = 1;
  const auto basis = hand_basis(id == 3);
  auto root = data[1].pose;
  root.orientation = multiply(root.orientation, basis);
  out->root = pose(root);
  out->confidence = 0x3f800000;
  for (int bone = 0; bone < 24; ++bone) {
    const auto &joint = data[ovr_joint_map[bone]];
    int parent = ovr_parent_map[bone];
    auto rotation = parent < 0 ? XrQuaternionf{0, 0, 0, 1}
                               : multiply(inverse(data[ovr_joint_map[parent]].pose.orientation),
                                          joint.pose.orientation);
    rotation = hand_local_rotation(rotation, basis);
    out->rotations[bone] = {rotation.x, rotation.y, rotation.z, rotation.w};
    if (!(joint.locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT))
      out->confidence = 0;
  }
  for (auto &confidence : out->finger_confidence)
    confidence = out->confidence;
  return success;
}
std::int32_t vrapi_GetHandSkeleton(Mobile *mobile, std::int32_t hand, std::uint32_t *header) {
  std::lock_guard lock(state().mutex);
  if (!valid(mobile) || !header || *header != hand_version || hand < 1 || hand > 2)
    return invalid;
  if (!state().input.hands_supported)
    return unavailable;
  auto *out = reinterpret_cast<HandSkeleton *>(header);
  *out = {};
  out->version = hand_version;
  out->bone_count = 24;
  out->capsule_count = 19;
  const auto &model = hand_model(hand == 1);
  const auto basis = hand_basis(hand == 1);
  for (int bone = 0; bone < 24; ++bone) {
    int parent = ovr_parent_map[bone];
    out->parents[bone] = std::int16_t(parent);
    auto joint = model.joints[ovr_joint_map[bone]];
    if (parent >= 0)
      joint = compose(inverse(model.joints[ovr_joint_map[parent]]), joint);
    joint.position = rotate(inverse(basis), joint.position);
    joint.orientation = hand_local_rotation(joint.orientation, basis);
    out->poses[bone] = pose(joint);
    if (bone < 19) {
      auto &capsule = out->capsules[bone];
      capsule.bone = std::int16_t(bone);
      capsule.radius = model.radii[ovr_joint_map[bone]];
      const auto end = rotate(inverse(basis), {0, 0, -0.02f});
      capsule.points[1] = {end.x, end.y, end.z};
    }
  }
  return success;
}
std::int32_t vrapi_GetHandMesh(Mobile *mobile, std::int32_t hand, std::uint32_t *header) {
  std::lock_guard lock(state().mutex);
  if (!valid(mobile) || !header || *header != hand_version || hand < 1 || hand > 2)
    return invalid;
  if (!state().input.hands_supported)
    return unavailable;
  auto *out = reinterpret_cast<HandMesh *>(header);
  *out = {};
  out->version = hand_version;
  const auto &model = hand_model(hand == 1);
  const auto basis = inverse(hand_basis(hand == 1));
  out->vertex_count = std::uint32_t(model.positions.size());
  out->index_count = std::uint32_t(model.indices.size());
  for (std::size_t n = 0; n < model.positions.size(); ++n) {
    auto p = rotate(basis, model.positions[n]), normal = rotate(basis, model.normals[n]);
    out->positions[n] = {p.x, p.y, p.z};
    out->normals[n] = {normal.x, normal.y, normal.z};
    out->uv[n] = {model.uv[n].x, model.uv[n].y};
    int joint = model.blends[n].x, bone = 0;
    for (int k = 0; k < 19; ++k)
      if (ovr_joint_map[k] == joint)
        bone = k;
    out->blend_indices[n] = {std::int16_t(bone), -1, -1, -1};
    out->blend_weights[n] = {1, 0, 0, 0};
  }
  std::copy(model.indices.begin(), model.indices.end(), out->indices);
  return success;
}
} // namespace guest
} // namespace venture::hle::vrapi
