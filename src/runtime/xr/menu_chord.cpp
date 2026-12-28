#include "common/environment.h"
#include "xr/menu_chord.h"
#include "xr/eye_gaze.h"
#include "xr/grip_toggle.h"
#include "xr/haptic_output.h"
#include "xr/bindings.h"
#include "xr/openvr_devices.h"
#ifndef __ANDROID__
#include "xr/sense_options.h"
#endif
#include "common/controls.h"
#include <algorithm>
#include "xr/host_xr.h"
#include "xr/clock.h"
#include "core/wait.h"
#include "common/log.h"
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>
namespace venture::xr {
namespace {
std::recursive_mutex mutex;
XrActionSet chord_set{};
// The menu's host inputs: the first and second button (or the left and right
// stick click of the automatic chord).
std::array<XrAction, 2> sources{};
std::array<std::array<XrAction, 2>, touch_variants.size()> alternate_sources{};
std::array<XrPath, 2> hands{};
// How each host profile reaches the game's menu (absent: automatic with the
// stick-click fallback, as for a profile Venture does not remap).
struct Plan {
  bool synthesized = false, off = false, automatic = true;
  unsigned count = 2;
  std::int64_t hold = std::int64_t(controls::kChordHoldMs) * 1'000'000;
};
std::map<XrPath, Plan> plans;
std::array<std::optional<Plan>, touch_variants.size()> alternate_plans;
std::optional<bool> options_override;
std::map<XrAction, XrActionSet> parents;
std::map<XrPath, std::map<XrAction, unsigned>> menus;
std::map<XrPath, std::map<XrAction, std::array<XrPath, 2>>> menu_paths;
// Host profiles on which the game binds a stick (or trackpad) click itself.
std::set<XrPath> stick_profiles;
bool conflict_warned = false;
struct Merged { bool value = false; XrTime changed = 0; std::uint64_t sync = 0; XrActionStateBoolean state{XR_TYPE_ACTION_STATE_BOOLEAN}; };
struct Snapshot {
  MenuChord chord;
  std::optional<MenuChord> options;
#ifndef __ANDROID__
  std::unique_ptr<SenseOptions> sense;
#endif
  bool hid_available = false, options_seen = false;
  bool pulse = false, active = false, attached = false;
  bool profiles_stale = true;
  std::uint64_t sync = 0;
  XrTime time = 0;
  std::array<XrPath, 2> profiles{};
  std::array<bool, 2> forced_hands{};
  std::array<bool, 2> chord_hands{};
  bool synthesized = false;  // the current profile's menu comes from its sources
  std::size_t variant = no_variant;
  bool replace_menu = false;
  unsigned source_count = 2;
  std::map<XrAction, unsigned> unbound_menus;
  std::vector<std::pair<XrActionSet, unsigned>> active_sets;
  std::vector<XrActiveActionSet> sync_sets;
  std::map<std::pair<XrAction, XrPath>, Merged> states;
  unsigned active_set_mask(XrActionSet set) const noexcept {
    for (const auto& [entry, bits] : active_sets)
      if (entry == set) return bits;
    return 0u;
  }
};
std::map<XrSession, Snapshot> sessions;
std::string path_string(XrInstance instance, XrPath path) {
  char value[XR_MAX_PATH_LENGTH]{}; std::uint32_t size = 0;
  return XR_SUCCEEDED(::xrPathToString(instance, path, sizeof(value), &size, value)) ? value : "";
}
XrResult create_sources(std::array<XrAction, 2>& actions, std::size_t variant) {
  for (int i = 0; i < 2; ++i) {
    if (actions[i]) continue;
    XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
    const auto name = i ? "menu_second" : "menu_first";
    const auto label = i ? "Menu second button" : "Menu button";
    if (variant == no_variant) {
      std::strcpy(ai.actionName, name);
      std::strcpy(ai.localizedActionName, label);
    } else {
      std::snprintf(ai.actionName, sizeof(ai.actionName), "alt%zu_%s", variant, name);
      std::snprintf(ai.localizedActionName, sizeof(ai.localizedActionName), "Alternate %zu %s", variant, label);
    }
    ai.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
    ai.countSubactionPaths = 2;
    ai.subactionPaths = hands.data();
    XrAction action{};
    const auto result = ::xrCreateAction(chord_set, &ai, &action);
    if (XR_FAILED(result)) return result;
    actions[i] = action;
  }
  return XR_SUCCESS;
}
XrResult ensure(XrInstance instance) {
  if (chord_set) return XR_SUCCESS;
  XrActionSetCreateInfo ci{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strcpy(ci.actionSetName, "venture_menu_chord");
  std::strcpy(ci.localizedActionSetName, "Venture optional menu chord");
  ci.priority = 0; // Never outrank a game's higher-priority action set.
  auto result = ::xrCreateActionSet(instance, &ci, &chord_set);
  if (XR_FAILED(result)) return result;
  for (int hand = 0; hand < 2; ++hand) {
    result = ::xrStringToPath(instance, hand ? "/user/hand/right" : "/user/hand/left", &hands[hand]);
    if (XR_FAILED(result)) break;
  }
  if (XR_SUCCEEDED(result)) result = create_sources(sources, no_variant);
  if (XR_FAILED(result)) { ::xrDestroyActionSet(chord_set); chord_set = {}; sources = {}; }
  return result;
}
unsigned mask(XrPath path) {
  return path == XR_NULL_PATH ? 3u : (path == hands[0] ? 1u : (path == hands[1] ? 2u : 0u));
}
// Each distinct bound source of a game menu action, once, for debug reports.
void log_bound_source(const std::string &path) {
  static std::set<std::string> logged;
  if (logged.insert(path).second) log::info("facts", "Game menu action bound to {}", path);
}
// Query only after a successful focused sync. A zero count before the first
// xrSyncActions is normal and must not become a cached fallback decision.
// Unknown/error answers keep the native binding; absence must be established.
std::optional<unsigned> native_source_hands(XrSession session, XrAction action) {
  XrBoundSourcesForActionEnumerateInfo info{XR_TYPE_BOUND_SOURCES_FOR_ACTION_ENUMERATE_INFO,
                                           nullptr, action};
  std::uint32_t count = 0;
  auto result = host_call<PFN_xrEnumerateBoundSourcesForAction, "xrEnumerateBoundSourcesForAction">(
      session, &info, 0, &count, nullptr);
  if (XR_FAILED(result) || count > 256) return {};
  if (!count) return 0u;
  std::vector<XrPath> sources(count);
  result = host_call<PFN_xrEnumerateBoundSourcesForAction, "xrEnumerateBoundSourcesForAction">(
      session, &info, count, &count, sources.data());
  if (XR_FAILED(result) || count > sources.size()) return {};
  unsigned available = 0;
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto path = path_string(host_xr().instance, sources[i]);
    if (path.empty()) return {};
    log_bound_source(path);
    // Runtimes keep the system button for themselves (SteamVR's dashboard on
    // Index controllers), so a menu bound there never reaches the game.
    if (path.ends_with("/input/system/click") || path.ends_with("/input/system/touch")) continue;
    if (path.starts_with("/user/hand/left/")) available |= 1u;
    if (path.starts_with("/user/hand/right/")) available |= 2u;
  }
  return available;
}
unsigned fallback_hands(const Snapshot &snapshot, XrAction action) {
  if (snapshot.synthesized || snapshot.options) return 3u;
  auto found = snapshot.unbound_menus.find(action);
  unsigned allowed = found == snapshot.unbound_menus.end() ? 0 : found->second;
  for (int hand = 0; hand < 2; ++hand)
    if (snapshot.forced_hands[hand]) allowed |= 1u << hand;
  return allowed;
}
enum class Mode : int { off, automatic, forced };
const char* hands_root(int hand) { return hand ? "/user/hand/right" : "/user/hand/left"; }
Mode mode() {
  static std::atomic<std::uint64_t> configured_generation{0};
  static std::atomic<int> configured{int(Mode::automatic)};
  const auto generation = host_procedure_generation();
  if (configured_generation.load(std::memory_order_acquire) != generation) {
    std::lock_guard lock(mutex);
    if (configured_generation.load(std::memory_order_relaxed) != generation) {
      const auto* value = venture::environment::getenv("VENTURE_MENU_CHORD");
      const std::string_view setting = value ? value : "";
      configured.store(int(setting == "off" ? Mode::off : setting == "stick-clicks" ? Mode::forced : Mode::automatic),
                       std::memory_order_relaxed);
      configured_generation.store(generation, std::memory_order_release);
    }
  }
  return Mode(configured.load(std::memory_order_relaxed));
}
// Host profiles are re-read on a profile-change event, and every 128 syncs in
// case a runtime does not report one.
constexpr std::uint64_t profile_refresh_syncs = 128;
}
void override_sense_options(std::optional<bool> down) {
  std::lock_guard lock(mutex);
  options_override = down;
}
bool menu_chord_enabled() { return mode() != Mode::off; }
bool menu_chord_forced() { return mode() == Mode::forced; }
void note_menu_profiles_changed(XrSession session) {
  std::lock_guard lock(mutex);
  auto it = sessions.find(session);
  if (it != sessions.end()) it->second.profiles_stale = true;
}
void remember_menu_bindings(XrInstance instance, XrPath profile, const XrInteractionProfileSuggestedBinding* info) {
  std::lock_guard lock(mutex);
  menus[profile].clear();
  menu_paths[profile].clear();
  stick_profiles.erase(profile);
  for (std::uint32_t i = 0; i < info->countSuggestedBindings; ++i) {
    const auto& binding = info->suggestedBindings[i];
    auto path = path_string(instance, binding.binding);
    if (path.ends_with("/input/thumbstick/click") || path.ends_with("/input/trackpad/click")) stick_profiles.insert(profile);
    for (int hand = 0; hand < 2; ++hand) {
      const std::string root = hand ? "/user/hand/right" : "/user/hand/left";
      if (path == root + "/input/menu/click") {
        menus[profile][binding.action] |= 1u << hand;
        menu_paths[profile][binding.action][hand] = binding.binding;
      }
    }
  }
}
namespace {
Plan bind_menu(XrInstance instance, const std::string& profile, const std::shared_ptr<const controls::Resolved>& resolved,
               const std::array<XrAction, 2>& actions, std::vector<XrActionSuggestedBinding>& bindings) {
  const auto* known = controls::find_profile(profile);
  Plan plan;
  // Each source's host inputs: any of them presses it.
  std::array<std::vector<std::string>, 2> inputs;
  // A synthesized menu, or the automatic one's stick clicks beside its menu button
  // (bound as the game's own by touch_bindings); VENTURE_MENU_CHORD=off keeps only the button.
  const bool chord = resolved && known && !resolved->menu.sources.empty() &&
                     (resolved->menu.kind == controls::Menu::Kind::synthesized ||
                      (resolved->menu.automatic && menu_chord_enabled()));
  if (chord) {
    plan.synthesized = true;
    plan.automatic = resolved->menu.automatic;
    plan.count = static_cast<unsigned>(std::min<std::size_t>(2, resolved->menu.sources.size()));
    plan.hold = resolved->menu.hold_ns;
    for (unsigned i = 0; i < plan.count; ++i)
      for (const auto& source : resolved->menu.sources[i])
        if (auto path = controls::bindable(source, *known, host_dpad());
            !path.empty() && std::ranges::find(inputs[i], path) == inputs[i].end())
          inputs[i].push_back(std::move(path));
  } else if (resolved && !resolved->menu.automatic) {
    // The player's menu button (bound as the game's own) or no menu: no fallback.
    plan.automatic = false;
    plan.off = resolved->menu.kind == controls::Menu::Kind::off;
  } else if (menu_chord_enabled()) {
    for (int hand = 0; hand < 2; ++hand) {
      const auto path = std::string(hands_root(hand)) + "/input/thumbstick/click";
      inputs[hand] = resolved && known ? controls::host_bindings(path, *known, *resolved, host_dpad())
                                       : touch_bindings(path, profile);
    }
  }
  for (unsigned i = 0; i < 2; ++i)
    for (const auto& input : inputs[i]) {
      XrPath path{};
      if (XR_SUCCEEDED(::xrStringToPath(instance, input.c_str(), &path))) bindings.push_back({actions[i], path});
    }
  return plan;
}
XrResult suggest(XrInstance instance, const XrInteractionProfileSuggestedBinding* info) {
  std::lock_guard lock(mutex);
  auto result = ensure(instance); if (XR_FAILED(result)) return result;
  std::vector<XrActionSuggestedBinding> bindings;
  if (info->countSuggestedBindings) bindings.assign(info->suggestedBindings, info->suggestedBindings + info->countSuggestedBindings);
  const auto profile = path_string(instance, info->interactionProfile);
  const auto resolved = resolved_controls(profile);
  const auto plan = bind_menu(instance, profile, resolved, sources, bindings);
  if (profile == controls::kTouchProfilePath) {
    alternate_plans = {};
    const auto pending = pending_touch_controls();
    for (std::size_t i = 0; i < pending.size(); ++i) {
      if (pending[i] && XR_SUCCEEDED(create_sources(alternate_sources[i], i)))
        alternate_plans[i] = bind_menu(instance, profile, pending[i], alternate_sources[i], bindings);
    }
  }
  plans[info->interactionProfile] = plan;
  if (!conflict_warned && plan.automatic && menu_chord_enabled())
    for (std::uint32_t i = 0; i < info->countSuggestedBindings; ++i) {
      const auto path = path_string(instance, info->suggestedBindings[i].binding);
      if (path.ends_with("/input/thumbstick/click") || path.ends_with("/input/trackpad/click")) {
        conflict_warned = true;
        log::warn("xr", "Optional menu chord overlaps game stick clicks; ordinary clicks remain visible to the game");
        break;
      }
    }
  // Venture's gaze (eye-tracked foveation) joins a game's own eye gaze bindings.
  eye_gaze::add_binding(instance, profile, bindings);
  auto copy = *info;
  copy.countSuggestedBindings = static_cast<std::uint32_t>(bindings.size()); copy.suggestedBindings = bindings.data();
  return ::xrSuggestInteractionProfileBindings(instance, &copy);
}
}  // namespace
XrResult suggest_with_menu_chord(XrInstance instance, const XrInteractionProfileSuggestedBinding* info) {
  auto result = suggest(instance, info);
  if (XR_SUCCEEDED(result)) note_haptic_suggestions(instance, *info);
  return result;
}
XrResult attach_with_menu_chord(XrSession session, const XrSessionActionSetsAttachInfo* info) {
  if (info->countActionSets && !info->actionSets) return XR_ERROR_VALIDATION_FAILURE;
  std::lock_guard lock(mutex);
  auto result = ensure(host_xr().instance); if (XR_FAILED(result)) return result;
  std::vector<XrActionSet> sets;
  if (info->countActionSets) sets.assign(info->actionSets, info->actionSets + info->countActionSets);
  sets.push_back(chord_set);
  // Venture's gaze (eye-tracked foveation) is attached with the game's sets.
  eye_gaze::before_attach(host_xr().instance);
  if (const auto gaze = eye_gaze::action_set(host_xr().instance)) sets.push_back(gaze);
  auto copy = *info; copy.countActionSets = static_cast<std::uint32_t>(sets.size()); copy.actionSets = sets.data();
  result = host_call<PFN_xrAttachSessionActionSets, "xrAttachSessionActionSets">(session, &copy);
  if (XR_SUCCEEDED(result)) {
    sessions[session].attached = true;
    eye_gaze::attached(session);
  }
  return result;
}
XrResult sync_with_menu_chord(XrSession session, const XrActionsSyncInfo* info) {
  if (info->countActiveActionSets && !info->activeActionSets) return XR_ERROR_VALIDATION_FAILURE;
  std::lock_guard lock(mutex);
  auto& snapshot = sessions[session];
  if (!snapshot.attached) return host_call<PFN_xrSyncActions, "xrSyncActions">(session, info);
  auto& sets = snapshot.sync_sets;
  sets.clear();
  if (info->countActiveActionSets) sets.assign(info->activeActionSets, info->activeActionSets + info->countActiveActionSets);
  sets.push_back({chord_set, XR_NULL_PATH});
  if (const auto gaze = eye_gaze::action_set(host_xr().instance)) sets.push_back({gaze, XR_NULL_PATH});
  auto copy = *info; copy.countActiveActionSets = static_cast<std::uint32_t>(sets.size()); copy.activeActionSets = sets.data();
  auto result = host_call<PFN_xrSyncActions, "xrSyncActions">(session, &copy);
  if (XR_FAILED(result)) return result;
  ++snapshot.sync;
  snapshot.active_sets.clear();
  for (std::uint32_t i = 0; i < info->countActiveActionSets; ++i) {
    const auto set = info->activeActionSets[i].actionSet;
    const auto bits = mask(info->activeActionSets[i].subactionPath);
    bool found = false;
    for (auto& entry : snapshot.active_sets) {
      if (entry.first == set) {
        entry.second |= bits;
        found = true;
        break;
      }
    }
    if (!found) snapshot.active_sets.emplace_back(set, bits);
  }
  const bool refresh = result == XR_SUCCESS && (snapshot.profiles_stale || snapshot.sync % profile_refresh_syncs == 1);
  if (refresh) {
    snapshot.profiles_stale = false;
    const bool forced = menu_chord_forced();
    for (int hand = 0; hand < 2; ++hand) {
      XrInteractionProfileState profile{XR_TYPE_INTERACTION_PROFILE_STATE};
      snapshot.profiles[hand] = XR_SUCCEEDED(::xrGetCurrentInteractionProfile(session, hands[hand], &profile)) ? profile.interactionProfile : XR_NULL_PATH;
    }
    report_controllers(host_xr().instance, snapshot.profiles[0], snapshot.profiles[1]);
    // SteamVR may identify the device only after binding suggestions. Touch
    // has no right menu path. Prefer the physical button over legacy state.
    const auto hold = snapshot.profiles[1] ? sense_options_hold(path_string(host_xr().instance, snapshot.profiles[1]))
                                           : std::nullopt;
    if (!hold) snapshot.options.reset();
    else if (!snapshot.options || snapshot.options->threshold != *hold) snapshot.options = MenuChord{*hold};
#ifndef __ANDROID__
    if (!hold) snapshot.sense.reset();
    else if (!snapshot.sense && host_xr().runtime_name == "SteamVR/OpenXR")
      snapshot.sense = std::make_unique<SenseOptions>();
#endif
    // The menu is a left-hand Quest input: the left controller's profile decides.
    const auto current = snapshot.profiles[0] ? snapshot.profiles[0] : snapshot.profiles[1];
    const auto plan_it = plans.find(current);
    auto variant = path_string(host_xr().instance, current) == controls::kTouchProfilePath
        ? touch_variant(snapshot.profiles[0] ? 0 : 1) : no_variant;
    if (variant != no_variant && !alternate_plans[variant]) variant = no_variant;
    Plan plan = plan_it == plans.end() ? Plan{} : plan_it->second;
    if (variant != no_variant) plan = *alternate_plans[variant];
    snapshot.replace_menu = variant != no_variant && plan.synthesized && !plan.automatic;
    if (variant != snapshot.variant) snapshot.chord = {};
    snapshot.variant = variant;
    if (snapshot.synthesized != plan.synthesized || snapshot.chord.threshold != plan.hold) snapshot.chord = {};
    snapshot.synthesized = plan.synthesized;
    snapshot.chord.threshold = plan.hold;
    snapshot.source_count = plan.count;
    const bool fallback = plan.automatic && !plan.synthesized && menu_chord_enabled();
    for (int hand = 0; hand < 2; ++hand) {
      // Automatic also gives the chord to a game that never reads stick clicks: nothing can
      // collide with it, and a runtime may report the menu bound to a button players don't
      // know (SteamVR maps Touch's menu to the Steam Frame controller's View button).
      snapshot.forced_hands[hand] = fallback && (forced || (menus.contains(snapshot.profiles[hand]) &&
                                                            !stick_profiles.contains(snapshot.profiles[hand])));
    }
    snapshot.chord_hands = snapshot.forced_hands;
    snapshot.unbound_menus.clear();
    for (const auto &[action, parent] : parents) {
      if (!fallback) break;
      unsigned requested = 0;
      for (int hand = 0; hand < 2; ++hand) {
        const auto bindings = menus.find(snapshot.profiles[hand]);
        if (snapshot.forced_hands[hand] || bindings == menus.end()) continue;
        const auto binding = bindings->second.find(action);
        if (binding != bindings->second.end()) requested |= binding->second & (1u << hand);
      }
      if (!requested) continue;
      const auto native = native_source_hands(session, action);
      if (!native) continue;
      const auto missing = requested & ~*native;
      if (!missing) continue;
      snapshot.unbound_menus[action] = missing;
      for (int hand = 0; hand < 2; ++hand)
        if (missing & (1u << hand)) snapshot.chord_hands[hand] = true;
    }
  }
  grip_toggle_sync(session, snapshot.sync, snapshot.profiles, refresh);
  XrActionStateBoolean values[2]{{XR_TYPE_ACTION_STATE_BOOLEAN}, {XR_TYPE_ACTION_STATE_BOOLEAN}};
  const auto& actions = snapshot.variant == no_variant ? sources : alternate_sources[snapshot.variant];
  const bool chord = snapshot.synthesized || snapshot.chord_hands[0] || snapshot.chord_hands[1];
  const unsigned count = snapshot.synthesized ? std::max(1u, snapshot.source_count) : 2u;
  for (unsigned i = 0; i < count && XR_SUCCEEDED(result) && chord; ++i) {
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, actions[i], XR_NULL_PATH};
    if (XR_FAILED(::xrGetActionStateBoolean(session, &gi, &values[i]))) values[i].isActive = false;
  }
  if (count == 1) values[1] = values[0];
  const auto now = venture::monotonic_ns();
  snapshot.active = result == XR_SUCCESS && chord && values[0].isActive && values[1].isActive;
  snapshot.pulse = snapshot.chord.update(now, values[0].currentState, values[1].currentState, snapshot.active);
  if (snapshot.options) {
    auto hid = result == XR_SUCCESS ? options_override : std::nullopt;
#ifndef __ANDROID__
    if (!hid && result == XR_SUCCESS && snapshot.sense) hid = snapshot.sense->button();
#endif
    auto down = hid;
    if (!down && result == XR_SUCCESS) down = openvr_right_menu();
    if (result == XR_SUCCESS && snapshot.hid_available != hid.has_value()) {
      snapshot.hid_available = hid.has_value();
      log::info("facts", "Sense Options menu: HID reports {}", hid ? "available" : "lost");
    }
    const bool pressed = down.value_or(false);
    if (pressed && !snapshot.options_seen) {
      snapshot.options_seen = true;
      log::info("facts", "Sense Options menu: received {} press", hid ? "HID" : "OpenVR");
    }
    const bool pulse = snapshot.options->update(now, pressed, pressed, down.has_value());
    // Replace the automatic stick shortcut when we have the physical
    // button. Legacy state alone can report a permanent false.
    if (hid) snapshot.pulse = pulse;
    else snapshot.pulse |= pulse;
    snapshot.active |= down.has_value();
  }
  if (XR_FAILED(monotonic_to_time(now, &snapshot.time))) { snapshot.pulse = false; snapshot.active = false; }
  // Update every mapped menu at each sync, even if the app skips a state query.
  for (const auto& [action, parent] : parents) {
    bool mapped = false;
    for (int hand = 0; hand < 2; ++hand) {
      auto bindings = menus.find(snapshot.profiles[hand]);
      if ((fallback_hands(snapshot, action) & (1u << hand)) && bindings != menus.end() && bindings->second.contains(action)) mapped = true;
    }
    if (!mapped) continue;
    for (auto path : std::array<XrPath, 3>{XR_NULL_PATH, hands[0], hands[1]}) {
      XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, action, path};
      XrActionStateBoolean value{XR_TYPE_ACTION_STATE_BOOLEAN};
      if (XR_SUCCEEDED(::xrGetActionStateBoolean(session, &gi, &value))) menu_action_state(session, &gi, &value);
    }
  }
  return result;
}
void register_menu_action(XrActionSet set, XrAction action) {
  std::lock_guard lock(mutex); parents[action] = set;
}
namespace {
// Forgets the menu actions `match` picks. Only handles of one type are compared: VDXR
// numbers each handle type from 1, so a game's space or swapchain can share its value
// with the game's action set or menu action, and destroying it dropped them (the game's
// menu then never saw the stick clicks).
template <class Match> void forget_menu_actions(Match match) {
  std::lock_guard lock(mutex);
  for (auto it = parents.begin(); it != parents.end();) {
    if (match(it->first, it->second)) {
      for (auto& [profile, actions] : menus) actions.erase(it->first);
      for (auto& [profile, actions] : menu_paths) actions.erase(it->first);
      for (auto& [session, snapshot] : sessions) std::erase_if(snapshot.states, [&](auto& entry) { return entry.first.first == it->first; });
      for (auto& [session, snapshot] : sessions) snapshot.unbound_menus.erase(it->first);
      it = parents.erase(it);
    } else ++it;
  }
}
}  // namespace
void forget_menu_action(XrAction action) {
  forget_menu_actions([&](XrAction a, XrActionSet) { return a == action; });
}
void forget_menu_action_set(XrActionSet set) {
  forget_menu_actions([&](XrAction, XrActionSet s) { return s == set; });
}
void reset_menu_session(XrSession session) {
  eye_gaze::forget_session(session);
  std::lock_guard lock(mutex);
  sessions.erase(session);
}
bool menu_chord_pulse(XrSession session) {
  std::lock_guard lock(mutex); auto it = sessions.find(session);
  return it != sessions.end() && it->second.active && it->second.pulse &&
         (it->second.synthesized || it->second.options || it->second.chord_hands[0]);
}
void menu_action_state(XrSession session, const XrActionStateGetInfo* info, XrActionStateBoolean* value) {
  std::lock_guard lock(mutex);
  auto it = sessions.find(session); auto parent = parents.find(info->action);
  if (it == sessions.end() || parent == parents.end()) return;
  auto& snapshot = it->second;
  const auto allowed = fallback_hands(snapshot, info->action);
  unsigned eligible = 0;
  for (int hand = 0; hand < 2; ++hand) {
    auto profile = menus.find(snapshot.profiles[hand]);
    if (!(allowed & (1u << hand)) || profile == menus.end()) continue;
    auto action = profile->second.find(info->action);
    if (action != profile->second.end()) eligible |= action->second & (1u << hand);
  }
  eligible &= mask(info->subactionPath) & snapshot.active_set_mask(parent->second);
  if (!eligible) { snapshot.states.erase({info->action, info->subactionPath}); return; }
  auto& merged = snapshot.states[{info->action, info->subactionPath}];
  if (!snapshot.active && !value->isActive) {
    merged = {};
    return;
  }
  if (merged.sync != snapshot.sync) {
    const bool replace = snapshot.replace_menu || (snapshot.options && snapshot.hid_available);
    const bool current = (!replace && value->isActive && value->currentState) || (snapshot.active && snapshot.pulse);
    const bool changed = current != merged.value;
    if (changed) merged.changed = snapshot.time;
    merged.state = *value;
    merged.state.currentState = current;
    merged.state.isActive = value->isActive || snapshot.active;
    merged.state.changedSinceLastSync = changed;
    merged.state.lastChangeTime = changed ? snapshot.time : (merged.changed ? merged.changed : value->lastChangeTime);
    merged.value = current; merged.sync = snapshot.sync;
  }
  value->currentState = merged.state.currentState;
  value->isActive = merged.state.isActive;
  value->changedSinceLastSync = merged.state.changedSinceLastSync;
  value->lastChangeTime = merged.state.lastChangeTime;
}
std::vector<XrPath> menu_bound_sources(XrSession session, XrAction action) {
  std::vector<XrPath> found;
  std::lock_guard lock(mutex);
  if (!sessions.contains(session) || !sessions[session].attached) return found;
  const auto& actions = sessions[session].variant == no_variant ? sources : alternate_sources[sessions[session].variant];
  if (!actions[0]) return found;
  const auto allowed = fallback_hands(sessions[session], action);
  XrBoundSourcesForActionEnumerateInfo bound{XR_TYPE_BOUND_SOURCES_FOR_ACTION_ENUMERATE_INFO, nullptr, actions[0]};
  std::uint32_t count = 0;
  if (XR_FAILED(::xrEnumerateBoundSourcesForAction(session, &bound, 0, &count, nullptr)) || !count) return found;
  for (int hand = 0; hand < 2; ++hand) {
    XrInteractionProfileState profile{XR_TYPE_INTERACTION_PROFILE_STATE};
    if (!(allowed & (1u << hand)) || XR_FAILED(::xrGetCurrentInteractionProfile(session, hands[hand], &profile))) continue;
    auto p = menu_paths.find(profile.interactionProfile);
    if (p == menu_paths.end()) continue;
    auto a = p->second.find(action);
    if (a != p->second.end() && a->second[hand]) found.push_back(a->second[hand]);
  }
  return found;
}

} // namespace venture::xr
