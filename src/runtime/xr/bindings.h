#pragma once
#include "common/controls.h"
#include "xr/api.h"
#include <array>
#include <memory>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
namespace venture::xr {
// The host paths a game's Touch path reaches on host profile `profile`, under the
// player's controls (VENTURE_CONTROLS, else the defaults in common/controls.h):
// one per host input the player gave its Quest input, each suggested for the
// game's action (OpenXR combines them). Empty means the profile has no
// corresponding physical input. Never steal runtime system/menu input or
// pretend advanced Touch sensors exist.
std::vector<std::string> touch_bindings(std::string_view path, std::string_view profile);
bool is_touch_profile(std::string_view profile);
// The host profiles a Touch game's bindings are suggested for, Touch first;
// those the host does not define (a missing extension) are left out.
std::vector<std::string> touch_targets();
// The player's controls in effect on a host profile, or none for one Venture
// does not remap (khr/simple_controller, profiles a game binds itself). Where
// the host runtime's render model names another compatible controller
// (controls::evident_profile), that controller's controls.
std::shared_ptr<const controls::Resolved> resolved_controls(std::string_view profile);
// SteamVR can report generic Touch until after attachment. Only prepare
// alternate actions for saved profiles whose inputs translate to Touch.
inline constexpr std::array touch_variants{
    controls::kSenseProfilePath, controls::kTouchPlusProfilePath, controls::kTouchProProfilePath};
inline constexpr auto no_variant = touch_variants.size();
using PendingControls = std::array<std::shared_ptr<const controls::Resolved>, touch_variants.size()>;
PendingControls pending_touch_controls();
std::size_t touch_variant(int hand);
struct LateBindings {
  PendingControls pending{};
  std::array<std::map<XrAction, std::array<XrAction, 2>>, touch_variants.size()> alternatives;
  std::array<std::size_t, 2> active{no_variant, no_variant};
  void refresh(int hand, bool touch);
  std::shared_ptr<const controls::Resolved> mapping(std::string_view profile, int hand) const;
  void suggest(XrInstance instance, XrActionSet set, const XrPath* hands, XrAction action, const char* name,
               XrActionType type, int hand, std::string_view guest, std::size_t variant,
               const std::vector<std::string>& touch, std::vector<XrActionSuggestedBinding>& bindings);
  XrAction select(XrAction action, int hand) const;
};
// A Gear VR era VrApi app (VrApi before 1.16): its controls are the Gear VR
// controller's (controls::gear_vr). Set before its bindings are suggested.
void set_gear_vr_controls(bool on);
// The host binds trackpad and stick halves (XR_EXT_dpad_binding).
bool host_dpad();
// Without XR_EXT_dpad_binding: the host paths of the pads one hand's rows use
// halves of on `profile` ("/user/hand/left/input/trackpad"), and their presses,
// for a pad action and a press action that split_pad reads.
std::vector<std::string> pad_bindings(std::string_view profile, int hand, bool press);
// The Quest rows of one hand a pad's halves press: the pad at `at`, pressed or
// not. All false with XR_EXT_dpad_binding (the host binds the halves).
std::array<bool, controls::kQuestCount> split_pad(std::string_view profile, int hand, XrVector2f at, bool pressed);
// The player's offset for the hand's controller (`profile`), placed before a
// pose in an action space: the controller moved and turned in the hand, then `pose`.
// `grip`: a pose in the host's grip pose space, which first moves to where a
// Quest's grip sits on that controller (controls::Profile::quest_grip).
XrPosef offset_pose(std::string_view profile, int hand, const XrPosef& pose, bool grip = false);
// Suggests translated Touch bindings for host profile `profile`. A host that
// refuses a path gets the suggestion again without touch sensors, then with
// only the controller's listed inputs, so one unknown sensor never costs a
// whole controller.
XrResult suggest_translated(XrInstance instance, XrPath profile, std::vector<XrActionSuggestedBinding> bindings);
// The controller in each hand, for the launcher's Controls page
// (VENTURE_CONTROLLER_REPORT names the file), written when it changes: the
// host's current profile, or the compatible controller that
// the host runtime's render model for the device names (controls::evident_profile;
// SteamVR reports Touch for Touch Plus and names the model). The game is told
// its own Quest 3 profile either way, and the player controls of the evident
// controller apply on the host profile (resolved_controls).
void report_controllers(XrInstance instance, XrPath left, XrPath right);
// Hold time in ns for a Sense Options menu button behind Touch, if selected.
std::optional<std::int64_t> sense_options_hold(std::string_view right_profile);
// Tests: the render models the host runtime gives the controllers (left, right)
// in place of the runtime's own answer; nullopt reads the runtime again.
void override_controller_models(std::optional<std::array<std::string, 2>> models);
} // namespace venture::xr
