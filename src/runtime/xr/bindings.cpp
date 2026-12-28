#include "xr/bindings.h"
#include "common/environment.h"
#include "common/json.h"
#include "common/log.h"
#include "common/paths.h"
#include "xr/host_xr.h"
#include "xr/menu_chord.h"
#include "xr/openvr_devices.h"
#include <utility>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif
namespace venture::xr {
namespace {
struct Controls {
  std::uint64_t generation = ~0ull;
  std::map<std::string, std::shared_ptr<const controls::Resolved>, std::less<>> resolved;
  // A Gear VR era app's (controls::gear_vr): its Gear VR controls by controller,
  // else its Quest ones as the Gear VR controller (VENTURE_GEAR_VR_CONTROLS).
  std::map<std::string, std::shared_ptr<const controls::Resolved>, std::less<>> gear_vr;
  std::shared_ptr<const controls::Resolved> sense_touch, sense_touch_gear;
  PendingControls pending{}, pending_gear{};
  // By host profile, the controller whose player controls apply there: the host
  // profile, or the controller the host's evidence names (evident_profile).
  // Kept once known, so every binding of an instance follows one controller.
  std::map<std::string, std::string, std::less<>> evident;
};
std::mutex controls_mutex;
Controls& current() {
  static Controls controls;
  const auto generation = host_procedure_generation();
  if (controls.generation != generation) {
    controls.generation = generation;
    controls.resolved.clear();
    controls.gear_vr.clear();
    controls.evident.clear();
    const auto* text = venture::environment::getenv("VENTURE_CONTROLS");
    const auto config = controls::decode(text ? text : "");
    const auto* gear_text = venture::environment::getenv("VENTURE_GEAR_VR_CONTROLS");
    const auto gear = controls::decode(gear_text ? gear_text : "");
    for (const auto& p : controls::kProfiles) {
      const auto it = config.find(p.path);
      const auto* quest = it == config.end() ? nullptr : &it->second;
      controls.resolved.emplace(std::string(p.path), std::make_shared<const controls::Resolved>(controls::resolve(p, quest)));
      const auto own = gear.find(p.path);
      const auto* gear_choice = own == gear.end() ? quest : &own->second;
      controls.gear_vr.emplace(std::string(p.path), std::make_shared<const controls::Resolved>(controls::gear_vr(controls::resolve(p, gear_choice))));
      if (p.path == controls::kSenseProfilePath) {
        controls.sense_touch = std::make_shared<const controls::Resolved>(controls::sense_as_touch(quest));
        controls.sense_touch_gear = std::make_shared<const controls::Resolved>(controls::gear_vr(controls::sense_as_touch(gear_choice)));
      }
    }
    for (std::size_t i = 0; i < touch_variants.size(); ++i) {
      const auto path = touch_variants[i];
      const bool sense = path == controls::kSenseProfilePath;
      controls.pending[i] = config.contains(path) ? (sense ? controls.sense_touch : controls.resolved.find(path)->second) : nullptr;
      controls.pending_gear[i] = gear.contains(path) || config.contains(path)
          ? (sense ? controls.sense_touch_gear : controls.gear_vr.find(path)->second) : nullptr;
    }
    if (!config.empty()) log::info("xr", "Player controls for {} controller(s)", config.size());
  }
  return controls;
}
std::string path_string(XrInstance instance, XrPath path) {
  char value[XR_MAX_PATH_LENGTH]{};
  std::uint32_t size = 0;
  return path && XR_SUCCEEDED(::xrPathToString(instance, path, sizeof(value), &size, value)) ? value : "";
}
std::mutex models_mutex;
std::optional<std::array<std::string, 2>> models_override;
// The render models the host runtime gives the controllers (openvr_devices.h),
// read at most every two seconds: a query may reach the runtime's server.
std::array<std::string, 2> controller_models() {
  static std::array<std::string, 2> models;
  static std::chrono::steady_clock::time_point next{};
  std::lock_guard lock(models_mutex);
  if (models_override) return *models_override;
  const auto now = std::chrono::steady_clock::now();
  if (now >= next) {
    models = openvr_controller_render_models();
    next = now + std::chrono::seconds(2);
  }
  return models;
}
// khr/simple_controller has no remap: select and the poses.
std::optional<std::string> simple_binding(std::string_view path) {
  bool left = path.starts_with("/user/hand/left/");
  if (!left && !path.starts_with("/user/hand/right/")) return {};
  const auto component = path.substr(left ? 15 : 16);
  const std::string root(path.substr(0, left ? 15 : 16));
  if (component == "/input/trigger" || component == "/input/trigger/value" || component == "/input/trigger/click")
    return root + "/input/select/click";
  if (component == "/input/grip/pose" || component == "/input/aim/pose" || component == "/output/haptic")
    return std::string(path);
  return {};
}
}  // namespace

bool is_touch_profile(std::string_view p) {
  return controls::is_touch(p);
}
bool host_dpad() {
  const auto& extensions = host_xr().enabled_extensions;
  return extensions.contains("XR_EXT_dpad_binding") && extensions.contains("XR_KHR_binding_modification");
}
std::atomic<bool> gear_vr_controls{false};
void set_gear_vr_controls(bool on) { gear_vr_controls = on; }
std::shared_ptr<const controls::Resolved> resolved_controls(std::string_view profile) {
  profile = controls::layout_path(profile);
  std::lock_guard lock(controls_mutex);
  auto& c = current();
  std::string_view key = profile;
  if (const auto evident = c.evident.find(profile); evident != c.evident.end()) {
    key = evident->second;
  } else if (controls::find_profile(profile)) {
    const auto models = controller_models();
    const auto& model = models[0].empty() ? models[1] : models[0];
    if (!model.empty()) {
      key = c.evident.emplace(std::string(profile), std::string(controls::evident_profile(profile, model))).first->second;
      if (key != profile) log::info("xr", "Player controls of {} apply on {} (render model {})", key, profile, model);
    }
  }
  if (profile == controls::kTouchProfilePath && key == controls::kSenseProfilePath)
    return gear_vr_controls ? c.sense_touch_gear : c.sense_touch;
  const auto& map = gear_vr_controls ? c.gear_vr : c.resolved;
  const auto it = map.find(key);
  if (it == map.end()) return nullptr;
  return it->second;
}
PendingControls pending_touch_controls() {
  resolved_controls(controls::kTouchProfilePath);
  std::lock_guard lock(controls_mutex);
  auto& c = current();
  // A previously seen ordinary Touch can be replaced during the session.
  // If a specific model already supplied the base bindings, keep those.
  const auto known = c.evident.find(controls::kTouchProfilePath);
  if (known != c.evident.end() && known->second != controls::kTouchProfilePath) return {};
  return gear_vr_controls ? c.pending_gear : c.pending;
}
std::size_t touch_variant(int hand) {
  const auto profile = controls::evident_profile(controls::kTouchProfilePath, controller_models()[hand]);
  return std::ranges::find(touch_variants, profile) - touch_variants.begin();
}
void LateBindings::refresh(int hand, bool touch) {
  const auto variant = touch && std::ranges::any_of(pending, [](const auto& p) { return bool(p); })
      ? touch_variant(hand) : no_variant;
  active[hand] = variant != no_variant && pending[variant] ? variant : no_variant;
}
std::shared_ptr<const controls::Resolved> LateBindings::mapping(std::string_view profile, int hand) const {
  if (active[hand] != no_variant) return pending[active[hand]];
  // A mixed pair can share one host profile. Once alternatives are prepared,
  // do not let the first named model supply tuning for the other hand.
  if (profile == controls::kTouchProfilePath && std::ranges::any_of(pending, [](const auto& p) { return bool(p); })) {
    std::lock_guard lock(controls_mutex);
    auto& c = current();
    return (gear_vr_controls ? c.gear_vr : c.resolved).find(profile)->second;
  }
  return resolved_controls(profile);
}
void LateBindings::suggest(XrInstance instance, XrActionSet set, const XrPath* hands, XrAction action, const char* name,
                            XrActionType type, int hand, std::string_view guest, std::size_t variant,
                            const std::vector<std::string>& touch, std::vector<XrActionSuggestedBinding>& bindings) {
  const auto& profile = *controls::find_profile(controls::kTouchProfilePath);
  const auto paths = controls::host_bindings(guest, profile, *pending[variant], host_dpad());
  if (paths == touch) return;
  auto& other = alternatives[variant][action][hand];
  if (!other) {
    XrActionCreateInfo ci{XR_TYPE_ACTION_CREATE_INFO};
    std::snprintf(ci.actionName, sizeof(ci.actionName), "alt%zu_%d_%s", variant, hand, name);
    std::snprintf(ci.localizedActionName, sizeof(ci.localizedActionName), "Alternate %zu %s %s", variant, hand ? "right" : "left", name);
    ci.actionType = type;
    ci.countSubactionPaths = 1;
    ci.subactionPaths = hands + hand;
    if (XR_FAILED(::xrCreateAction(set, &ci, &other))) {
      other = {};
      log::warn("xr", "Unable to prepare controller binding for {}", name);
      return;
    }
  }
  for (const auto& path : paths) {
    XrPath input{};
    if (XR_SUCCEEDED(::xrStringToPath(instance, path.c_str(), &input))) bindings.push_back({other, input});
  }
}
XrAction LateBindings::select(XrAction action, int hand) const {
  if (active[hand] != no_variant) {
    const auto& choices = alternatives[active[hand]];
    const auto it = choices.find(action);
    if (it != choices.end() && it->second[hand]) return it->second[hand];
  }
  return action;
}
std::vector<std::string> touch_bindings(std::string_view path, std::string_view profile) {
  if (profile == "/interaction_profiles/khr/simple_controller") {
    auto simple = simple_binding(path);
    if (!simple) return {};
    return {std::move(*simple)};
  }
  const auto* p = controls::find_profile(profile);
  const auto r = resolved_controls(profile);
  if (!p || !r) return {};
  return controls::host_bindings(path, *p, *r, host_dpad());
}
std::vector<std::string> pad_bindings(std::string_view profile, int hand, bool press) {
  std::vector<std::string> out;
  if (host_dpad()) return out;
  const auto* p = controls::find_profile(profile);
  const auto r = resolved_controls(profile);
  if (!p || !r) return out;
  for (const auto& pad : controls::pads(*p, *r, hand))
    out.push_back(std::string(controls::hand_root(hand)) + (press ? pad.press : pad.axes));
  return out;
}
std::array<bool, controls::kQuestCount> split_pad(std::string_view profile, int hand, XrVector2f at, bool pressed) {
  std::array<bool, controls::kQuestCount> out{};
  if (!pressed || host_dpad()) return out;
  const auto r = resolved_controls(profile);
  if (!r) return out;
  for (int q = 0; q < controls::kQuestCount; ++q)
    for (const auto& host : r->rows[std::size_t(hand)][std::size_t(q)])
      if (host.find("/dpad_", 7) != std::string::npos && controls::half_pressed(host, at.x, at.y)) out[std::size_t(q)] = true;
  return out;
}
namespace {
// `offset` placed before `pose` in an action space: the controller moved and turned, then `pose`.
XrPosef place(const controls::Offset& offset, const XrPosef& pose) {
  if (offset.zero()) return pose;
  const auto q = controls::orientation(offset);
  const XrQuaternionf a{q[0], q[1], q[2], q[3]}, b = pose.orientation;
  // v + 2w(u x v) + 2u x (u x v), rotating the pose's position into the moved controller.
  const XrVector3f u{a.x, a.y, a.z}, v = pose.position;
  const XrVector3f t{2 * (u.y * v.z - u.z * v.y), 2 * (u.z * v.x - u.x * v.z), 2 * (u.x * v.y - u.y * v.x)};
  const XrVector3f moved{v.x + a.w * t.x + (u.y * t.z - u.z * t.y), v.y + a.w * t.y + (u.z * t.x - u.x * t.z),
                         v.z + a.w * t.z + (u.x * t.y - u.y * t.x)};
  XrPosef out;
  out.orientation = {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                     a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
  out.position = {offset.position[0] / 1000.f + moved.x, offset.position[1] / 1000.f + moved.y,
                  offset.position[2] / 1000.f + moved.z};
  return out;
}
}  // namespace
XrPosef offset_pose(std::string_view profile, int hand, const XrPosef& pose, bool grip) {
  const auto r = resolved_controls(profile);
  if (!r || hand < 0 || hand > 1) return pose;
  const auto placed = place(r->offsets[std::size_t(hand)], pose);
  return grip ? place(r->quest_grip[std::size_t(hand)], placed) : placed;
}
std::vector<std::string> touch_targets() {
  std::vector<std::string> targets{"/interaction_profiles/oculus/touch_controller"};
  const auto& extensions = host_xr().enabled_extensions;
  controls::for_each_binding_profile([&](std::string_view path, std::string_view extension) {
    if (path != targets.front() && (extension.empty() || extensions.contains(std::string(extension))))
      targets.emplace_back(path);
  });
  // The simple controller last: a runtime picks it only when nothing else fits.
  targets.emplace_back("/interaction_profiles/khr/simple_controller");
  return targets;
}

XrResult suggest_translated(XrInstance instance, XrPath profile, std::vector<XrActionSuggestedBinding> bindings) {
  const auto name = path_string(instance, profile);
  const auto* p = controls::find_profile(name);
  XrInteractionProfileSuggestedBinding info{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
  info.interactionProfile = profile;
  XrResult result = XR_ERROR_PATH_UNSUPPORTED;
  for (int step = 0; step < 3; ++step) {
    if (step) {
      // A host that does not know one of these paths refuses the whole profile.
      std::erase_if(bindings, [&](const XrActionSuggestedBinding& b) {
        const auto path = path_string(instance, b.binding);
        const auto slash = path.find("/input/");
        if (slash == std::string::npos) return false;
        const std::string_view component = std::string_view(path).substr(slash);
        if (component.ends_with("/pose")) return false;
        if (step == 1)
          return component.ends_with("/touch") && !component.ends_with("/thumbrest/touch") &&
                 !(p && controls::find_input(*p, component));
        if (!p) return false;
        std::string_view base = component;
        if (base.ends_with("/x") || base.ends_with("/y")) base.remove_suffix(2);
        return !controls::find_input(*p, base);
      });
    }
    info.countSuggestedBindings = static_cast<std::uint32_t>(bindings.size());
    info.suggestedBindings = bindings.data();
    result = suggest_with_menu_chord(instance, &info);
    if (result != XR_ERROR_PATH_UNSUPPORTED) {
      log::info("xr", "Bindings for {}: {} suggested, result {}", name, bindings.size(), int(result));
      break;
    }
    log::warn("xr", "Host refused bindings for {} ({}); retrying with fewer inputs", name, step + 1);
  }
  return result;
}

std::optional<std::int64_t> sense_options_hold(std::string_view right_profile) {
  if (right_profile != controls::kTouchProfilePath || controls::evident_profile(right_profile, controller_models()[1]) != controls::kSenseProfilePath) return {};
  // Check the original choice, before Touch validation drops Options. A
  // two-button chord must never fire from Options alone.
  const auto sense = resolved_controls(controls::kSenseProfilePath);
  if (!sense || sense->menu.sources.size() != 1 || sense->menu.sources[0].size() != 1 ||
      sense->menu.sources[0][0] != "/user/hand/right/input/options_mndx/click")
    return {};
  return sense->menu.hold_ns;
}

void override_controller_models(std::optional<std::array<std::string, 2>> models) {
  std::lock_guard lock(models_mutex);
  models_override = std::move(models);
}

void report_controllers(XrInstance instance, XrPath left, XrPath right) {
  static std::mutex mutex;
  static std::string last;
  const std::array<std::string, 2> host{path_string(instance, left), path_string(instance, right)};
  // A runtime without a controller's own profile reports a general one; the
  // runtime's render model for the device names the controller itself.
  const auto models = host[0].empty() && host[1].empty() ? std::array<std::string, 2>{} : controller_models();
  const std::array<std::string, 2> shown{std::string(controls::evident_profile(host[0], models[0])),
                                         std::string(controls::evident_profile(host[1], models[1]))};
  {
    static std::string logged;
    // The render models always: a controller SteamVR presents under another
    // controller's profile is named only by its model.
    auto now = host[0] + " | " + host[1];
    if (shown != host) now += " (reported as " + shown[0] + " | " + shown[1] + ")";
    if (!models[0].empty() || !models[1].empty()) now += "; render models " + models[0] + " | " + models[1];
    std::lock_guard lock(mutex);
    if (std::exchange(logged, now) != now) log::info("xr", "Controllers: {}", now);
  }
  const auto* file = venture::environment::getenv("VENTURE_CONTROLLER_REPORT");
  if (!file || !*file) return;
  // Venture's scripted mock runtime has no controller to report.
  if (const auto* mode = venture::environment::getenv("VENTURE_XR_RUNTIME"); mode && std::string_view(mode) == "mock") return;
  const Json report{{"left", shown[0]},
                    {"right", shown[1]},
#ifdef _WIN32
                    {"pid", _getpid()},
#else
                    {"pid", getpid()},
#endif
                    {"time", std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::system_clock::now().time_since_epoch()).count()}};
  const auto key = report["left"].get<std::string>() + "|" + report["right"].get<std::string>();
  std::lock_guard lock(mutex);
  if (key == last || key == "|") return;
  last = key;
  const auto target = paths::from_utf8(file);
  auto temporary = target;
  temporary += ".tmp";
  std::error_code ec;
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out << report.dump();
    if (!out) return;
  }
  std::filesystem::rename(temporary, target, ec);
  if (ec) log::debug("xr", "Controller report not written: {}", ec.message());
}
} // namespace venture::xr
