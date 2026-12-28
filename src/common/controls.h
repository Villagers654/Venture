#pragma once
// Controls: which host controller input each Quest Touch input reaches, per host
// interaction profile. The launcher shows and edits it (Controls page, a game's
// Controls tab) and passes the player's choices to the runtime in
// VENTURE_CONTROLS; the runtime applies them where it suggests the game's Touch
// bindings (xr/bindings.cpp) and opens the game's menu (xr/menu_chord.cpp).
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venture::controls {

// The Quest inputs a player can move, per hand. Touch sensors follow the button
// they belong to (X touch follows X), so they are not listed separately. The
// rows from Stick touch on are extras that take buttons and are empty by default:
// Stick touch, X/A touch, Y/B touch and Trigger touch add buttons that touch that
// input beside its own sensor, and Stick up, down, left and right push the stick
// all the way that way while one of their buttons is held (push_stick). The next
// seven are the Touch Pro and Touch Plus sensors an OpenXR game may read (VrApi
// has no place for them): a host with them gives the game its own, and these rows
// add inputs beside them (a button gives a full value, an analog input its value).
enum class Quest : int {
  primary, secondary, menu, stick, stick_click, trigger, grip, thumbrest,
  stick_touch, stick_up, stick_down, stick_left, stick_right, primary_touch, secondary_touch, trigger_touch,
  thumb_proximity, trigger_proximity, trigger_curl, trigger_slide, trigger_force, thumbrest_force, stylus_force,
  // Indexed by the physical hand so button selection and conflicts stay local.
  other_stick_up, other_stick_down, other_stick_left, other_stick_right, count
};
inline constexpr int kQuestCount = int(Quest::count);
// A row that pushes the stick one way.
inline constexpr bool is_direction(Quest q) { return q >= Quest::stick_up && q <= Quest::stick_right; }
// An extra row: empty by default, its inputs added beside the Touch input's own.
inline constexpr bool is_extra(Quest q) { return q >= Quest::stick_touch; }
// A Touch Pro or Touch Plus sensor's row.
inline constexpr bool is_pro_plus(Quest q) { return q >= Quest::thumb_proximity && q <= Quest::stylus_force; }
// The extra row whose buttons also touch a Touch input (stick, X/A, Y/B, trigger), or Quest::count.
inline constexpr Quest touch_row(Quest q) {
  return q == Quest::stick ? Quest::stick_touch
         : q == Quest::primary ? Quest::primary_touch
         : q == Quest::secondary ? Quest::secondary_touch
         : q == Quest::trigger ? Quest::trigger_touch
                               : Quest::count;
}

// The headsets and controllers a game can be told it runs on (VENTURE_HEADSET,
// VENTURE_CONTROLLER): the runtime's DeviceIdentity names and the Touch
// controller profiles, with their product names.
struct Emulated {
  std::string_view name, label;
};
inline constexpr std::array<Emulated, 4> kHeadsets{{
    {"quest", "Meta Quest"}, {"quest2", "Meta Quest 2"}, {"questpro", "Meta Quest Pro"}, {"quest3", "Meta Quest 3"}}};
inline constexpr std::array<Emulated, 3> kControllers{{{"touch", "Meta Quest Touch"},
                                                       {"touch_pro", "Meta Quest Touch Pro"},
                                                       {"touch_plus", "Meta Quest Touch Plus"}}};
inline constexpr std::string_view kSenseProfilePath = "/interaction_profiles/mndx/pssense_controller_mndx";
inline constexpr std::string_view kPico4ProfilePath = "/interaction_profiles/bytedance/pico4_controller";
inline constexpr std::string_view kTouchProfilePath = "/interaction_profiles/oculus/touch_controller";
inline constexpr std::string_view kTouchPlusProfilePath = "/interaction_profiles/meta/touch_controller_plus";
inline constexpr std::string_view kTouchProProfilePath = "/interaction_profiles/facebook/touch_controller_pro";
inline constexpr bool is_touch(std::string_view profile) {
  return profile == kTouchProfilePath || profile == kTouchPlusProfilePath || profile == kTouchProProfilePath;
}
inline bool emulated_known(std::span<const Emulated> list, std::string_view name) {
  for (const auto& e : list)
    if (e.name == name) return true;
  return false;
}

struct QuestInput {
  Quest id;
  std::string_view left, right;            // label per hand ("" = none on that hand)
  std::string_view left_path, right_path;  // Touch component
};
inline constexpr std::array<QuestInput, kQuestCount> kQuestInputs{{
    {Quest::primary, "X", "A", "/input/x/click", "/input/a/click"},
    {Quest::secondary, "Y", "B", "/input/y/click", "/input/b/click"},
    {Quest::menu, "Menu", "", "/input/menu/click", ""},
    {Quest::stick, "Thumbstick", "Thumbstick", "/input/thumbstick", "/input/thumbstick"},
    {Quest::stick_click, "Stick click", "Stick click", "/input/thumbstick/click", "/input/thumbstick/click"},
    {Quest::trigger, "Trigger", "Trigger", "/input/trigger/value", "/input/trigger/value"},
    {Quest::grip, "Grip", "Grip", "/input/squeeze/value", "/input/squeeze/value"},
    {Quest::thumbrest, "Thumbrest", "Thumbrest", "/input/thumbrest/touch", "/input/thumbrest/touch"},
    {Quest::stick_touch, "Stick touch", "Stick touch", "/input/thumbstick/touch", "/input/thumbstick/touch"},
    // The stick's halves as Touch paths: what host_bindings answers for a direction row.
    {Quest::stick_up, "Stick up", "Stick up", "/input/thumbstick/dpad_up", "/input/thumbstick/dpad_up"},
    {Quest::stick_down, "Stick down", "Stick down", "/input/thumbstick/dpad_down", "/input/thumbstick/dpad_down"},
    {Quest::stick_left, "Stick left", "Stick left", "/input/thumbstick/dpad_left", "/input/thumbstick/dpad_left"},
    {Quest::stick_right, "Stick right", "Stick right", "/input/thumbstick/dpad_right", "/input/thumbstick/dpad_right"},
    {Quest::primary_touch, "X touch", "A touch", "/input/x/touch", "/input/a/touch"},
    {Quest::secondary_touch, "Y touch", "B touch", "/input/y/touch", "/input/b/touch"},
    {Quest::trigger_touch, "Trigger touch", "Trigger touch", "/input/trigger/touch", "/input/trigger/touch"},
    // Touch Pro paths; host_bindings also answers the Touch Plus ones (proximity_meta, curl_meta, slide_meta).
    {Quest::thumb_proximity, "Thumb proximity", "Thumb proximity", "/input/thumb_fb/proximity_fb", "/input/thumb_fb/proximity_fb"},
    {Quest::trigger_proximity, "Trigger proximity", "Trigger proximity", "/input/trigger/proximity_fb", "/input/trigger/proximity_fb"},
    {Quest::trigger_curl, "Trigger curl", "Trigger curl", "/input/trigger/curl_fb", "/input/trigger/curl_fb"},
    {Quest::trigger_slide, "Trigger slide", "Trigger slide", "/input/trigger/slide_fb", "/input/trigger/slide_fb"},
    {Quest::trigger_force, "Trigger force", "Trigger force", "/input/trigger/force", "/input/trigger/force"},
    {Quest::thumbrest_force, "Thumbrest force", "Thumbrest force", "/input/thumbrest/force", "/input/thumbrest/force"},
    {Quest::stylus_force, "Stylus force", "Stylus force", "/input/stylus_fb/force", "/input/stylus_fb/force"},
    // Internal paths for buttons driving the opposite stick. Only their resolved host paths reach OpenXR.
    {Quest::other_stick_up, "Right stick up", "Left stick up", "/input/other_stick/dpad_up", "/input/other_stick/dpad_up"},
    {Quest::other_stick_down, "Right stick down", "Left stick down", "/input/other_stick/dpad_down", "/input/other_stick/dpad_down"},
    {Quest::other_stick_left, "Right stick left", "Left stick left", "/input/other_stick/dpad_left", "/input/other_stick/dpad_left"},
    {Quest::other_stick_right, "Right stick right", "Left stick right", "/input/other_stick/dpad_right", "/input/other_stick/dpad_right"},
}};

// Where the game sees a controller in the hand: a shift in millimetres and a turn
// in degrees, in the controller's own frame (x right, y up, z toward the player's
// wrist). The turn is tilt (about x), turn (about y) and roll (about z), applied
// as turn, then tilt, then roll. It moves every pose of that hand the game reads
// (grip, aim, palm), as SteamVR's pose offsets do.
inline constexpr float kMaxShiftMm = 200, kMaxTurnDeg = 180;
struct Offset {
  std::array<float, 3> position{};  // mm
  std::array<float, 3> rotation{};  // degrees: tilt, turn, roll
  bool operator==(const Offset&) const = default;
  bool zero() const { return *this == Offset{}; }
};

// One physical input of a host controller.
struct HostInput {
  std::string_view path, label;
  bool reserved = false;  // the runtime keeps it (system / dashboard)
  int hands = 3;          // 1 left only, 2 right only, 3 both
};

// How the game's menu button is reached.
enum class MenuMode : int { automatic, button, hold, chord, off };

struct Profile {
  std::string_view path, name;
  std::string_view aliases;      // extra search words
  std::string_view art;          // WebXR model (launcher/assets/controllers/models.txt) when none is installed, or ""
  std::string_view render_model; // installed SteamVR render models, first found wins: "<name>_left/_right", or "<name>" for both hands
  std::span<const HostInput> inputs;
  // Default host input per Quest input and hand ("" = not assigned).
  std::array<std::array<std::string_view, kQuestCount>, 2> defaults;
  // Automatic menu: the controller's left menu input and its label, or "" where it
  // has none. Automatic also opens the menu with both stick clicks pressed together,
  // on every controller: some runtimes keep the menu button for themselves (SteamVR's
  // dashboard on Touch-shaped controllers), and one default must work on all of them.
  std::string_view menu_path, menu_label;
  // Identifiers with a /touch sensor ("a b trigger"): a Quest touch follows its
  // button only where the host has one.
  std::string_view touches = "";
  // The host extension that defines the profile on an OpenXR 1.0 instance ("" = core).
  std::string_view extension = "";
  // Where a Quest's grip pose sits within this controller's host grip pose, for
  // the right hand (the left is mirrored), when the two differ in the hand.
  // OpenXR leaves the grip's exact pitch to each runtime and controller; Quest
  // games are made for Meta's. Applied to the grip only (aim and palm keep the
  // host's), under the player's offset. Zero: the host's grip is a Quest's.
  Offset quest_grip{};
};

namespace detail {
using Row = std::array<std::string_view, kQuestCount>;
// The common Touch-shaped layout: face buttons, stick, trigger, grip, thumbrest. The
// menu is the profile's menu_path (the left menu button) plus both stick clicks.
inline constexpr Row touch_left{"/input/x/click", "/input/y/click", "", "/input/thumbstick",
                                "/input/thumbstick/click", "/input/trigger/value", "/input/squeeze/value",
                                "/input/thumbrest/touch"};
inline constexpr Row touch_right{"/input/a/click", "/input/b/click", "", "/input/thumbstick",
                                 "/input/thumbstick/click", "/input/trigger/value", "/input/squeeze/value",
                                 "/input/thumbrest/touch"};
inline constexpr Row face_left{"/input/x/click", "/input/y/click", "", "/input/thumbstick",
                               "/input/thumbstick/click", "/input/trigger/value", "/input/squeeze/value", ""};
// HP Reverb G2: the face layout with its left menu button, which runtimes leave to games.
inline constexpr Row hp_left{"/input/x/click", "/input/y/click", "/input/menu/click", "/input/thumbstick",
                             "/input/thumbstick/click", "/input/trigger/value", "/input/squeeze/value", ""};
inline constexpr Row face_right{"/input/a/click", "/input/b/click", "", "/input/thumbstick",
                                "/input/thumbstick/click", "/input/trigger/value", "/input/squeeze/value", ""};
// Cosmos: the face layout with a grip that only clicks.
inline constexpr Row cosmos_left{"/input/x/click", "/input/y/click", "", "/input/thumbstick",
                                 "/input/thumbstick/click", "/input/trigger/value", "/input/squeeze/click", ""};
inline constexpr Row cosmos_right{"/input/a/click", "/input/b/click", "", "/input/thumbstick",
                                  "/input/thumbstick/click", "/input/trigger/value", "/input/squeeze/click", ""};
}  // namespace detail

inline constexpr HostInput kIndexInputs[]{
    {"/input/a/click", "A"},
    {"/input/b/click", "B"},
    {"/input/a/touch", "A touch"},
    {"/input/b/touch", "B touch"},
    {"/input/thumbstick", "Thumbstick"},
    {"/input/thumbstick/click", "Thumbstick click"},
    {"/input/thumbstick/touch", "Thumbstick touch"},
    {"/input/trackpad", "Trackpad (swipe)"},
    {"/input/trackpad/force", "Trackpad press"},
    {"/input/trackpad/touch", "Trackpad touch"},
    {"/input/trackpad/dpad_up", "Trackpad top"},
    {"/input/trackpad/dpad_down", "Trackpad bottom"},
    {"/input/trackpad/dpad_left", "Trackpad left"},
    {"/input/trackpad/dpad_right", "Trackpad right"},
    {"/input/trackpad/dpad_center", "Trackpad center"},
    {"/input/trigger/value", "Trigger"},
    {"/input/trigger/click", "Trigger click"},
    {"/input/trigger/touch", "Trigger touch"},
    {"/input/squeeze/value", "Grip"},
    {"/input/squeeze/force", "Grip squeeze (hard)"},
    {"/input/system/click", "System", true},
};
inline constexpr HostInput kTouchInputs[]{
    {"/input/x/click", "X", false, 1},
    {"/input/y/click", "Y", false, 1},
    {"/input/a/click", "A", false, 2},
    {"/input/b/click", "B", false, 2},
    {"/input/x/touch", "X touch", false, 1},
    {"/input/y/touch", "Y touch", false, 1},
    {"/input/a/touch", "A touch", false, 2},
    {"/input/b/touch", "B touch", false, 2},
    {"/input/menu/click", "Menu", false, 1},
    {"/input/thumbstick", "Thumbstick"},
    {"/input/thumbstick/click", "Thumbstick click"},
    {"/input/thumbstick/touch", "Thumbstick touch"},
    {"/input/trigger/value", "Trigger"},
    {"/input/trigger/touch", "Trigger touch"},
    {"/input/squeeze/value", "Grip"},
    {"/input/thumbrest/touch", "Thumbrest"},
    {"/input/system/click", "Meta button", true, 2},
};
// Trackpad halves and center are XR_EXT_dpad_binding paths (SteamVR, Monado);
// without the extension they fall back to the whole trackpad click.
inline constexpr HostInput kViveInputs[]{
    {"/input/menu/click", "Menu"},
    {"/input/trackpad", "Trackpad"},
    {"/input/trackpad/click", "Trackpad click"},
    {"/input/trackpad/dpad_up", "Trackpad top"},
    {"/input/trackpad/dpad_down", "Trackpad bottom"},
    {"/input/trackpad/dpad_left", "Trackpad left"},
    {"/input/trackpad/dpad_right", "Trackpad right"},
    {"/input/trackpad/dpad_center", "Trackpad center"},
    {"/input/trackpad/touch", "Trackpad touch"},
    {"/input/trigger/value", "Trigger"},
    {"/input/trigger/click", "Trigger click"},
    {"/input/squeeze/click", "Grip"},
    {"/input/system/click", "System", true},
};
// Pico 4 (XR_BD_controller_interaction): the menu button is on the left only
// (the right controller has the Pico home button, the reserved system input).
inline constexpr HostInput kPico4Inputs[]{
    {"/input/x/click", "X", false, 1},
    {"/input/y/click", "Y", false, 1},
    {"/input/a/click", "A", false, 2},
    {"/input/b/click", "B", false, 2},
    {"/input/x/touch", "X touch", false, 1},
    {"/input/y/touch", "Y touch", false, 1},
    {"/input/a/touch", "A touch", false, 2},
    {"/input/b/touch", "B touch", false, 2},
    {"/input/menu/click", "Menu", false, 1},
    {"/input/thumbstick", "Thumbstick"},
    {"/input/thumbstick/click", "Thumbstick click"},
    {"/input/thumbstick/touch", "Thumbstick touch"},
    {"/input/trigger/value", "Trigger"},
    {"/input/trigger/touch", "Trigger touch"},
    {"/input/squeeze/value", "Grip"},
    {"/input/system/click", "System", true},
};
// Pico Neo 3 (XR_BD_controller_interaction): a menu button on each controller.
inline constexpr HostInput kPicoNeo3Inputs[]{
    {"/input/x/click", "X", false, 1},
    {"/input/y/click", "Y", false, 1},
    {"/input/a/click", "A", false, 2},
    {"/input/b/click", "B", false, 2},
    {"/input/x/touch", "X touch", false, 1},
    {"/input/y/touch", "Y touch", false, 1},
    {"/input/a/touch", "A touch", false, 2},
    {"/input/b/touch", "B touch", false, 2},
    {"/input/menu/click", "Menu"},
    {"/input/thumbstick", "Thumbstick"},
    {"/input/thumbstick/click", "Thumbstick click"},
    {"/input/thumbstick/touch", "Thumbstick touch"},
    {"/input/trigger/value", "Trigger"},
    {"/input/trigger/touch", "Trigger touch"},
    {"/input/squeeze/value", "Grip"},
    {"/input/system/click", "System", true},
};
inline constexpr HostInput kHpInputs[]{
    {"/input/x/click", "X", false, 1},
    {"/input/y/click", "Y", false, 1},
    {"/input/a/click", "A", false, 2},
    {"/input/b/click", "B", false, 2},
    {"/input/menu/click", "Menu"},
    {"/input/thumbstick", "Thumbstick"},
    {"/input/thumbstick/click", "Thumbstick click"},
    {"/input/trigger/value", "Trigger"},
    {"/input/squeeze/value", "Grip"},
};
inline constexpr HostInput kFocus3Inputs[]{
    {"/input/x/click", "X", false, 1},
    {"/input/y/click", "Y", false, 1},
    {"/input/a/click", "A", false, 2},
    {"/input/b/click", "B", false, 2},
    {"/input/menu/click", "Menu", false, 1},
    {"/input/thumbstick", "Thumbstick"},
    {"/input/thumbstick/click", "Thumbstick click"},
    {"/input/thumbstick/touch", "Thumbstick touch"},
    {"/input/trigger/value", "Trigger"},
    {"/input/trigger/click", "Trigger click"},
    {"/input/trigger/touch", "Trigger touch"},
    {"/input/squeeze/value", "Grip"},
    {"/input/squeeze/click", "Grip click"},
    {"/input/squeeze/touch", "Grip touch"},
    {"/input/thumbrest/touch", "Thumbrest"},
    {"/input/system/click", "System", true, 2},
};
inline constexpr HostInput kCosmosInputs[]{
    {"/input/x/click", "X", false, 1},
    {"/input/y/click", "Y", false, 1},
    {"/input/a/click", "A", false, 2},
    {"/input/b/click", "B", false, 2},
    {"/input/menu/click", "Menu", false, 1},
    {"/input/shoulder/click", "Bumper"},
    {"/input/thumbstick", "Thumbstick"},
    {"/input/thumbstick/click", "Thumbstick click"},
    {"/input/thumbstick/touch", "Thumbstick touch"},
    {"/input/trigger/value", "Trigger"},
    {"/input/trigger/click", "Trigger click"},
    {"/input/squeeze/click", "Grip"},
    {"/input/system/click", "System", true, 2},
};
inline constexpr HostInput kWmrInputs[]{
    {"/input/menu/click", "Menu"},
    {"/input/thumbstick", "Thumbstick"},
    {"/input/thumbstick/click", "Thumbstick click"},
    {"/input/trackpad", "Trackpad"},
    {"/input/trackpad/click", "Trackpad click"},
    {"/input/trackpad/dpad_up", "Trackpad top"},
    {"/input/trackpad/dpad_down", "Trackpad bottom"},
    {"/input/trackpad/dpad_left", "Trackpad left"},
    {"/input/trackpad/dpad_right", "Trackpad right"},
    {"/input/trackpad/dpad_center", "Trackpad center"},
    {"/input/trackpad/touch", "Trackpad touch"},
    {"/input/trigger/value", "Trigger"},
    {"/input/squeeze/click", "Grip"},
    {"/input/system/click", "Windows button", true},
};
inline constexpr HostInput kSenseInputs[]{
    {"/input/square_mndx/click", "Square", false, 1},
    {"/input/triangle_mndx/click", "Triangle", false, 1},
    {"/input/cross_mndx/click", "Cross", false, 2},
    {"/input/circle_mndx/click", "Circle", false, 2},
    {"/input/square_mndx/touch", "Square touch", false, 1},
    {"/input/triangle_mndx/touch", "Triangle touch", false, 1},
    {"/input/cross_mndx/touch", "Cross touch", false, 2},
    {"/input/circle_mndx/touch", "Circle touch", false, 2},
    {"/input/share_mndx/click", "Create", false, 1},
    {"/input/options_mndx/click", "Options", false, 2},
    {"/input/thumbstick", "Thumbstick"},
    {"/input/thumbstick/click", "Thumbstick click"},
    {"/input/thumbstick/touch", "Thumbstick touch"},
    {"/input/trigger/value", "Trigger"},
    {"/input/trigger/touch", "Trigger touch"},
    {"/input/squeeze/click", "Grip"},
    {"/input/squeeze/touch", "Grip touch"},
    {"/input/system/click", "PS button", true},
};
inline constexpr HostInput kFrameInputs[]{
    {"/input/a/click", "A", false, 2},
    {"/input/b/click", "B", false, 2},
    {"/input/x/click", "X", false, 2},
    {"/input/y/click", "Y", false, 2},
    {"/input/a/touch", "A touch", false, 2},
    {"/input/b/touch", "B touch", false, 2},
    {"/input/x/touch", "X touch", false, 2},
    {"/input/y/touch", "Y touch", false, 2},
    {"/input/dpad_up/click", "D-pad up", false, 1},
    {"/input/dpad_down/click", "D-pad down", false, 1},
    {"/input/dpad_left/click", "D-pad left", false, 1},
    {"/input/dpad_right/click", "D-pad right", false, 1},
    {"/input/dpad_up/touch", "D-pad up touch", false, 1},
    {"/input/dpad_down/touch", "D-pad down touch", false, 1},
    {"/input/dpad_left/touch", "D-pad left touch", false, 1},
    {"/input/dpad_right/touch", "D-pad right touch", false, 1},
    {"/input/view/click", "View", false, 1},
    {"/input/menu/click", "Menu", false, 2},
    {"/input/view/touch", "View touch", false, 1},
    {"/input/menu/touch", "Menu touch", false, 2},
    {"/input/bumper/click", "Bumper"},
    {"/input/bumper/touch", "Bumper touch"},
    {"/input/thumbstick", "Thumbstick"},
    {"/input/thumbstick/click", "Thumbstick click"},
    {"/input/thumbstick/touch", "Thumbstick touch"},
    {"/input/trigger/value", "Trigger"},
    {"/input/trigger/touch", "Trigger touch"},
    {"/input/squeeze/value", "Grip"},
    {"/input/squeeze/touch", "Grip touch"},
    {"/input/system/click", "Steam button", true},
};
inline constexpr HostInput kGenericInputs[]{
    {"/input/primary/click", "Primary"},
    {"/input/secondary/click", "Secondary"},
    {"/input/thumbstick", "Thumbstick"},
    {"/input/thumbstick/click", "Thumbstick click"},
    {"/input/trigger/value", "Trigger"},
    {"/input/squeeze/value", "Grip"},
};

inline constexpr Profile kProfiles[]{
    {"/interaction_profiles/valve/index_controller", "Valve Index", "knuckles bigscreen beyond", "index", "valve_controller_knu_1_0 valve_controller_knu_ev2_0",
     kIndexInputs,
     {{{"/input/a/click", "/input/b/click", "", "/input/thumbstick", "/input/thumbstick/click", "/input/trigger/value",
        "/input/squeeze/value", "/input/trackpad/touch"},
       {"/input/a/click", "/input/b/click", "", "/input/thumbstick", "/input/thumbstick/click", "/input/trigger/value",
        "/input/squeeze/value", "/input/trackpad/touch"}}},
     "/input/trackpad/force", "Left trackpad press", "a b trigger thumbstick trackpad"},
    {kTouchProfilePath, "Meta Quest Touch", "quest 2 oculus rift", "quest2",
     "oculus_quest2_controller oculus_quest_controller oculus_rifts_controller oculus_cv1_controller",
     kTouchInputs, {{detail::touch_left, detail::touch_right}}, "/input/menu/click", "Left menu button", "x y a b trigger thumbstick thumbrest", ""},
    {kTouchPlusProfilePath, "Meta Quest Touch Plus", "quest 3 3s oculus", "touch", "oculus_quest_plus_controller",
     kTouchInputs, {{detail::touch_left, detail::touch_right}}, "/input/menu/click", "Left menu button", "x y a b trigger thumbstick thumbrest", "XR_META_touch_controller_plus"},
    {kTouchProProfilePath, "Meta Quest Touch Pro", "quest pro oculus", "touchpro", "oculus_quest_pro_controller",
     kTouchInputs, {{detail::touch_left, detail::touch_right}}, "/input/menu/click", "Left menu button", "x y a b trigger thumbstick thumbrest", "XR_FB_touch_controller_pro"},
    {"/interaction_profiles/htc/vive_controller", "HTC Vive wand", "vive pro wands", "vive", "vr_controller_vive_1_5 vr_controller_05_wireless_b", kViveInputs,
     {{{"/input/trackpad/dpad_down", "/input/trackpad/dpad_up", "/input/menu/click", "/input/trackpad",
        "/input/trackpad/dpad_center", "/input/trigger/value", "/input/squeeze/click", ""},
       {"/input/trackpad/dpad_down", "/input/trackpad/dpad_up", "", "/input/trackpad", "/input/trackpad/dpad_center",
        "/input/trigger/value", "/input/squeeze/click", ""}}},
     "/input/menu/click", "Left menu button", "trackpad"},
    {"/interaction_profiles/htc/vive_cosmos_controller", "HTC Vive Cosmos", "cosmos elite", "cosmos", "",
     kCosmosInputs, {{detail::cosmos_left, detail::cosmos_right}}, "/input/menu/click", "Left menu button", "thumbstick", "XR_HTC_vive_cosmos_controller_interaction"},
    {"/interaction_profiles/htc/vive_focus3_controller", "HTC Vive Focus 3", "focus vision xr elite", "focus3", "vive_focus3_controller",
     kFocus3Inputs, {{detail::touch_left, detail::touch_right}}, "/input/menu/click", "Left menu button", "trigger thumbstick thumbrest squeeze", "XR_HTC_vive_focus3_controller_interaction"},
    {"/interaction_profiles/hp/mixed_reality_controller", "HP Reverb G2", "wmr windows mixed reality", "wmr", "",
     kHpInputs, {{detail::hp_left, detail::face_right}}, "/input/menu/click", "Left menu button", "", "XR_EXT_hp_mixed_reality_controller"},
    {"/interaction_profiles/microsoft/motion_controller", "Windows Mixed Reality", "wmr samsung odyssey acer dell lenovo",
     "mixedreality", "", kWmrInputs,
     {{{"/input/trackpad/dpad_down", "/input/trackpad/dpad_up", "/input/menu/click", "/input/thumbstick",
        "/input/thumbstick/click", "/input/trigger/value", "/input/squeeze/click", ""},
       {"/input/trackpad/dpad_down", "/input/trackpad/dpad_up", "", "/input/thumbstick", "/input/thumbstick/click",
        "/input/trigger/value", "/input/squeeze/click", ""}}},
     "/input/menu/click", "Left menu button", "trackpad"},
    {kPico4ProfilePath, "Pico 4", "pico 4 ultra", "pico4", "pico_4_controller pico_4_ultra_controller", kPico4Inputs,
     {{detail::face_left, detail::face_right}}, "/input/menu/click", "Left menu button",
     "x y a b trigger thumbstick", "XR_BD_controller_interaction"},
    {"/interaction_profiles/bytedance/pico_neo3_controller", "Pico Neo 3", "pico neo 3 link pro eye", "neo3", "", kPicoNeo3Inputs,
     {{detail::face_left, detail::face_right}}, "/input/menu/click", "Left menu button",
     "x y a b trigger thumbstick", "XR_BD_controller_interaction"},
    {kSenseProfilePath, "PlayStation VR2 Sense", "psvr2 ps5 sony", "",
     "playstation_vr2_sense", kSenseInputs,
     {{{"/input/square_mndx/click", "/input/triangle_mndx/click", "/input/share_mndx/click", "/input/thumbstick",
        "/input/thumbstick/click", "/input/trigger/value", "/input/squeeze/click", ""},
       {"/input/cross_mndx/click", "/input/circle_mndx/click", "", "/input/thumbstick", "/input/thumbstick/click",
        "/input/trigger/value", "/input/squeeze/click", ""}}},
     "/input/share_mndx/click", "Left Create button",
     "square_mndx triangle_mndx cross_mndx circle_mndx trigger thumbstick squeeze", "XR_MNDX_psvr2_interaction"},
    {"/interaction_profiles/valve/frame_controller_valve", "Steam Frame", "valve frame steam link", "",
     "frame_controller", kFrameInputs,
     // No thumb rest: a thumb resting on the face of the controller rests on the
     // X/A button (the left d-pad's down, the right A), whose touch stands in.
     {{{"/input/dpad_down/click", "/input/dpad_up/click", "/input/view/click", "/input/thumbstick",
        "/input/thumbstick/click", "/input/trigger/value", "/input/squeeze/value", "/input/dpad_down/touch"},
       {"/input/a/click", "/input/b/click", "", "/input/thumbstick", "/input/thumbstick/click",
        "/input/trigger/value", "/input/squeeze/value", "/input/a/touch"}}},
     "/input/view/click", "Left View button",
     "a b x y dpad_up dpad_down dpad_left dpad_right view menu bumper thumbstick trigger squeeze",
     "XR_VALVE_frame_controller_interaction",
     // SteamVR's render models put the Frame and Touch Plus in the same hand-aligned
     // device frame (same hand model pose, aim within 0.6 degrees, handles along the
     // same axis), but the Frame's openxr_grip is pitched 2.8 degrees where Touch
     // Plus's is 20.6 (Meta's grip): a Quest game's held objects would point 17.8
     // degrees low. Touch Plus's openxr_grip expressed in the Frame's.
     {{-10.12f, 2.56f, 2.32f}, {17.79f, 0, 0}}},
    {"/interaction_profiles/khr/generic_controller", "Generic controller", "khr other unknown", "", "", kGenericInputs,
     {{{"/input/primary/click", "/input/secondary/click", "", "/input/thumbstick", "/input/thumbstick/click",
        "/input/trigger/value", "/input/squeeze/value", ""},
       {"/input/primary/click", "/input/secondary/click", "", "/input/thumbstick", "/input/thumbstick/click",
        "/input/trigger/value", "/input/squeeze/value", ""}}},
     "", "Both stick clicks", "", "XR_KHR_generic_controller"},
};

// The PICO 4 Ultra (4S in PICO's SDK) and PICO Ultra expose different XR
// paths. Both use the PICO 4 layout and the player's existing controls.
// Keep the runtime path for suggestions and active-profile reporting.
struct ProfileAlias {
  std::string_view path, layout, extension;
};
inline constexpr ProfileAlias kProfileAliases[]{
    {"/interaction_profiles/bytedance/pico4s_controller", kPico4ProfilePath, "XR_BD_controller_interaction"},
    {"/interaction_profiles/bytedance/pico_ultra_controller_bd", kPico4ProfilePath, "XR_BD_ultra_controller_interaction"},
};
inline constexpr std::string_view layout_path(std::string_view path) {
  for (const auto& alias : kProfileAliases)
    if (path == alias.path) return alias.layout;
  return path;
}
template <typename Visit>
void for_each_binding_profile(Visit visit) {
  for (const auto& profile : kProfiles) visit(profile.path, profile.extension);
  for (const auto& alias : kProfileAliases) visit(alias.path, alias.extension);
}

// ---- The player's choices -------------------------------------------------
// One controller's choices. An unset row keeps the default; an empty list leaves
// that Quest input without a host input. A row may list several host inputs: any
// of them presses the Quest input (Stick click on the stick and on a bumper).
// The default hold for one held button, and for two buttons together: a pair
// (both stick clicks by default) is deliberate enough to open the menu at once.
inline constexpr int kHoldMs = 500, kChordHoldMs = 0;
struct MenuChoice {
  MenuMode mode = MenuMode::automatic;
  // Hand-qualified host inputs ("/user/hand/right/input/b/click"): the button
  // (one button, hold), or the pair (two buttons).
  std::string first, second;
  // How long the button (hold) or the pair (two buttons) is held first; 0
  // presses the menu as soon as it is down. A saved value is kept as saved;
  // a saved choice without one gets its mode's default.
  int hold_ms = kHoldMs;
  bool operator==(const MenuChoice&) const = default;
};
// A row's host inputs (component paths), in the player's order.
using Inputs = std::vector<std::string>;
// The same offset for the other hand: mirrored left to right.
Offset mirrored(const Offset& offset);
// How one hand's analog inputs and vibration reach the game, as SteamVR's binding
// modes tune them (joystick dead zone and inversion, click thresholds, haptics).
inline constexpr int kMaxDeadzone = 60, kMinPress = 5, kMaxPress = 95;
struct Tuning {
  int deadzone = 0;  // % of the stick's travel ignored around its centre; the rest is stretched to full travel
  bool invert_x = false, invert_y = false;
  int trigger_press = 0;  // % pulled that presses the trigger; 0: the runtime's own point
  int grip_press = 0;     // % squeezed that presses the grip; 0: the runtime's own point
  bool vibration = true;
  int strength = 100;  // vibration strength, %
  bool operator==(const Tuning&) const = default;
};
Tuning clamped(Tuning tuning);
// The stick as the game sees it: inverted as chosen, then the dead zone.
std::array<float, 2> shape_stick(const Tuning& tuning, float x, float y);
// The stick with the direction rows' buttons held: an axis one of its two
// directions holds goes all the way that way (both: centred), the other keeps
// the stick's own value, and the result stays within the stick's round travel.
std::array<float, 2> push_stick(float x, float y, bool up, bool down, bool left, bool right);
// An analog input pressed at `percent` (0: 50 %), let go a little below it, so a
// value resting at the point does not flicker.
bool analog_press(float value, bool was_pressed, int percent);
// How strongly the game's vibration reaches the controller, 0 to 1.
inline float vibration_scale(const Tuning& t) { return t.vibration ? float(t.strength) / 100.f : 0.f; }
// The rows a Toggle can latch: each press flips held and released.
inline bool can_toggle(Quest q) {
  return q == Quest::primary || q == Quest::secondary || q == Quest::stick_click || q == Quest::trigger || q == Quest::grip;
}
// The offset's turn as a quaternion (x, y, z, w).
std::array<float, 4> orientation(const Offset& offset);
struct Choice {
  std::array<std::array<std::optional<Inputs>, kQuestCount>, 2> rows{};
  std::array<Offset, 2> offsets{};  // per hand
  std::array<Tuning, 2> tuning{};   // per hand
  // Toggle per row (both hands) for A/X, B/Y, stick click and trigger; the grip's is grip_toggle.
  std::array<bool, kQuestCount> toggles{};
  MenuChoice menu;
  // Grip toggle: each press of a grip flips the game's grip between held and
  // released (both hands). Unset: the controller's default (needs_grip_toggle).
  std::optional<bool> grip_toggle;
  bool operator==(const Choice&) const = default;
};
// Choices by interaction profile path; a profile without an entry uses the defaults.
using Config = std::map<std::string, Choice, std::less<>>;

const Profile* find_profile(std::string_view path);
// The controller in one hand, from the host's evidence: `host_profile`, the
// host's current interaction profile, unless the host runtime names the device's
// installed render model (`render_model`, "oculus_quest_plus_controller_left")
// and that model has matching inputs or an explicit translation to the host.
// SteamVR reports Touch for both Touch Plus and PS VR2 Sense.
std::string_view evident_profile(std::string_view host_profile, std::string_view render_model);
// The controller's grip is a side button on a wand (Vive wands, Windows Mixed Reality),
// tiring to hold the whole time a Quest game expects a grab held. The grip toggle
// defaults on for these. Click grips under the fingers (Cosmos, PS VR2 Sense) hold
// like a Touch grip and keep it off.
bool needs_grip_toggle(const Profile& profile);
// A host input of `profile` by component path ("/input/a/click"), or null.
const HostInput* find_input(const Profile& profile, std::string_view path);
inline bool on_hand(const HostInput& input, int hand) { return (input.hands >> hand) & 1; }
// A two-axis input: the stick row takes only these, the other rows never.
inline bool is_axes(std::string_view path) { return path.find('/', 7) == std::string_view::npos; }
std::string_view hand_root(int hand);

// How the game's menu is reached on a controller.
struct Menu {
  enum class Kind { off, direct, synthesized } kind = Kind::off;
  // direct: the left-hand host input the game's menu action is bound to.
  std::string direct;
  // One or two sources held for hold_ns (both together for two), merged into the
  // game's menu: a synthesized menu's inputs, and with automatic also beside a
  // direct one (both stick clicks). A source is pressed by any of its
  // hand-qualified host inputs: automatic's are the Stick click rows, as many
  // inputs as the player gave each; a chosen button is one.
  std::vector<Inputs> sources;
  std::int64_t hold_ns = 0;
  bool automatic = false;  // the controller's default: its menu input (if any) and both stick clicks
};
struct Resolved {
  // Component paths, none or several per row; duplicates never.
  std::array<std::array<Inputs, kQuestCount>, 2> rows{};
  Menu menu;
  bool grip_toggle = false;  // the game's grip latches: one press holds, the next lets go
  std::array<Offset, 2> offsets{};  // per hand, within the limits
  // Per hand, the controller's quest_grip (the left mirrored): placed under the
  // player's offset on the grip pose only.
  std::array<Offset, 2> quest_grip{};
  std::array<Tuning, 2> tuning{};   // per hand, within the limits
  std::array<bool, kQuestCount> toggles{};  // rows other than the grip that latch
};
// The choices in effect: the defaults with `choice` (may be null) applied.
// Inputs the controller cannot take (another hand's button, a reserved input,
// a stick on a button) and repeats are dropped from a row; a row left with none
// of the player's inputs falls back to the default.
Resolved resolve(const Profile& profile, const Choice* choice);
// SteamVR exposes Sense buttons through the Oculus Touch interaction profile.
Resolved sense_as_touch(const Choice* choice);
// Gear VR and Go apps of VrApi before 1.16 know one controller, the Gear VR
// controller: a trigger, a touchpad whose click is their Select, and Back. Their
// controls come from the player's Quest ones: the trigger stays, the stick is the
// touchpad (with its touch and direction rows), X/A and the stick click are the
// touchpad's click, Y/B and the menu input are Back. The other rows and the menu
// get no input. Applying it again changes nothing, so a game's own Gear VR
// controls, saved as gear_vr_choice gives them, pass through as they are.
inline constexpr bool gear_vr_row(Quest q) {
  return q == Quest::trigger || q == Quest::stick || q == Quest::primary || q == Quest::secondary ||
         q == Quest::stick_touch || is_direction(q);
}
Resolved gear_vr(Resolved quest);
// gear_vr of `choice` (may be null) on `profile`, as a choice with every row set.
Choice gear_vr_choice(const Profile& profile, const Choice* choice);
// The host paths a game's Touch path reaches ("/user/hand/left/input/x/click" ->
// "/user/hand/left/input/trackpad/dpad_down"), one per host input of its row, or
// none. Touch sensors follow their button where the host has a sensor there;
// the stick's touch also takes the Stick touch and direction rows' buttons, and
// X/A, Y/B and the trigger's touch the buttons of their touch rows. A Touch Pro
// or Touch Plus sensor names its row's inputs (the layer adds the host's own). The
// stick's halves ("/user/hand/left/input/thumbstick/dpad_up") name a direction
// row's host inputs, which the runtime merges into the stick (push_stick).
// `dpad`: the host binds trackpad and stick halves (XR_EXT_dpad_binding); without
// it halves are left out here and Venture splits the pad itself (pads()).
std::vector<std::string> host_bindings(std::string_view guest_path, const Profile& profile,
                                       const Resolved& resolved, bool dpad);
// Without XR_EXT_dpad_binding the host binds no halves: Venture reads the whole
// pad and its press and decides the half itself. The pads one hand's rows use
// halves of (component paths: "/input/trackpad", "/input/trackpad/click").
struct Pad {
  std::string axes, press;
  bool operator==(const Pad&) const = default;
};
std::vector<Pad> pads(const Profile& profile, const Resolved& resolved, int hand);
// Whether the half `component` names ("/input/trackpad/dpad_up") is where the
// pad is pressed, at (x, y): the center within half the pad's radius, the four
// halves as quarters beyond it.
bool half_pressed(std::string_view component, float x, float y);
// A menu source or direct menu input as the host can bind it (the dpad fallback), or "".
std::string bindable(std::string_view hand_qualified, const Profile& profile, bool dpad);
// Two Quest inputs of one hand on one host input. A held menu shares on purpose
// (a short press still reaches the game) and is not listed.
struct Conflict {
  int hand;
  Quest a, b;
  bool operator==(const Conflict&) const = default;
};
std::vector<Conflict> conflicts(const Resolved& resolved, MenuMode mode);

// VENTURE_CONTROLS and settings.json: {"<profile>": {"left": {"primary": "/input/a/click", ...},
// "right": {...}, "menu": {"mode": "hold", "first": "...", "second": "...", "holdMs": 1000},
// "gripToggle": true, "offsets": {"left": {"position": [0, 0, 0], "rotation": [-30, 0, 0]}}}
// (gripToggle only when the player set it, offsets only for a hand that has one).
// A row is a string ("" for none), or a list of strings when it has several
// inputs ("stickClick": ["/input/thumbstick/click", "/input/shoulder/click"]).
// Row keys: primary, secondary, stick, stickClick, trigger, grip, thumbrest,
// stickTouch, stickUp, stickDown, stickLeft, stickRight, primaryTouch, secondaryTouch,
// triggerTouch, thumbProximity, triggerProximity, triggerCurl, triggerSlide,
// triggerForce, thumbrestForce, stylusForce, otherStickUp, otherStickDown,
// otherStickLeft, otherStickRight (the other stick is opposite the source hand).
std::string encode(const Config& config);
// Malformed text or entries are ignored, never fatal.
Config decode(std::string_view text);
std::string_view quest_key(Quest q);
// Settings > Runtime's former "Menu from both stick clicks": 1 (always) puts the
// menu on both stick clicks pressed together on every controller; 2 (off) keeps each
// controller's own menu button with no stick-click fallback.
Config migrate_menu_button(int menu_button);

}  // namespace venture::controls
