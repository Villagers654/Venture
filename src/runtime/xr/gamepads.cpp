#include "xr/gamepads.h"
#include "common/log.h"
#include "java/jvm.h"
#include <SDL3/SDL.h>
#include <jni.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <format>
#include <mutex>
#include <thread>

namespace venture::xr::gamepads {
namespace {
// Android key codes (KeyEvent.KEYCODE_BUTTON_*), as Linux's xpad key layout
// gives an Xbox pad's buttons on a Quest. Positional: south is BUTTON_A.
constexpr std::int32_t kKeys[button_count] = {
    96,   // south: BUTTON_A
    97,   // east: BUTTON_B
    99,   // west: BUTTON_X
    100,  // north: BUTTON_Y
    109,  // back: BUTTON_SELECT
    110,  // guide: BUTTON_MODE
    108,  // start: BUTTON_START
    106,  // left stick: BUTTON_THUMBL
    107,  // right stick: BUTTON_THUMBR
    102,  // left shoulder: BUTTON_L1
    103,  // right shoulder: BUTTON_R1
    0, 0, 0, 0,  // the d-pad is HAT_X and HAT_Y
};
constexpr std::int32_t kL2 = 104, kR2 = 105;
// Digital L2 and R2 follow the triggers with hysteresis, as pads whose triggers
// are also buttons report them (and as apps' default bindings expect).
constexpr float kPress = 0.5f, kRelease = 0.35f;

void put_string(std::vector<std::int32_t>& out, const std::string& text) {
  std::vector<std::int32_t> chars;
  // UTF-8 to UTF-16 code units; malformed bytes become U+FFFD.
  for (std::size_t i = 0; i < text.size();) {
    auto c = static_cast<unsigned char>(text[i]);
    std::uint32_t cp = 0xfffd;
    std::size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (n == 0 || i + n > text.size()) {
      ++i;
    } else {
      cp = n == 1 ? c : c & (0x7f >> n);
      for (std::size_t k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3f);
      i += n;
    }
    if (cp >= 0x10000) {
      cp -= 0x10000;
      chars.push_back(std::int32_t(0xd800 + (cp >> 10)));
      chars.push_back(std::int32_t(0xdc00 + (cp & 0x3ff)));
    } else {
      chars.push_back(std::int32_t(cp));
    }
  }
  out.push_back(std::int32_t(chars.size()));
  out.insert(out.end(), chars.begin(), chars.end());
}
}  // namespace

std::int32_t key_code(Button button) { return button < button_count ? kKeys[button] : 0; }

std::array<float, kAxes.size()> android_axes(const State& s) {
  auto stick = [](std::int16_t v) { return std::max(-1.0f, float(v) / 32767.0f); };
  auto trigger = [](std::int16_t v) { return std::clamp(float(v) / 32767.0f, 0.0f, 1.0f); };
  auto held = [&](Button b) { return (s.buttons >> b) & 1u ? 1.0f : 0.0f; };
  float lt = trigger(s.axes[4]), rt = trigger(s.axes[5]);
  return {stick(s.axes[0]), stick(s.axes[1]), stick(s.axes[2]), stick(s.axes[3]), lt, rt, lt, rt,
          held(dpad_right) - held(dpad_left), held(dpad_down) - held(dpad_up)};
}

Tracker::Pad* Tracker::find(std::uint32_t source) {
  for (auto& pad : pads_)
    if (pad.source == source) return &pad;
  return nullptr;
}

std::uint32_t Tracker::source_of(std::int32_t id) const {
  for (const auto& pad : pads_)
    if (pad.id == id) return pad.source;
  return 0;
}

void Tracker::connect(std::uint32_t source, const Info& info, std::vector<std::int32_t>& out) {
  if (find(source)) return;
  // Android's InputManagerService gives a gamepad the lowest free controller number from 1.
  std::int32_t number = 1;
  while (std::ranges::any_of(pads_, [&](const Pad& p) { return p.number == number; })) ++number;
  auto& pad = pads_.emplace_back(Pad{source, next_id_++, number, {}});
  pad.axes = android_axes(pad.state);
  out.insert(out.end(), {device, pad.id, 1, info.vendor, info.product, number});
  put_string(out, info.name);
  put_string(out, info.descriptor);
}

void Tracker::disconnect(std::uint32_t source, std::vector<std::int32_t>& out) {
  auto* pad = find(source);
  if (!pad) return;
  // Held buttons and deflected axes return to rest first, as a device's last
  // events do when Android closes it.
  update(source, State{}, out);
  out.insert(out.end(), {device, pad->id, 0, 0, 0, 0, 0, 0});
  std::erase_if(pads_, [&](const Pad& p) { return p.source == source; });
}

void Tracker::update(std::uint32_t source, const State& state, std::vector<std::int32_t>& out) {
  auto* pad = find(source);
  if (!pad) return;
  auto changed = pad->state.buttons ^ state.buttons;
  for (std::uint32_t b = 0; b < button_count; ++b) {
    if (!((changed >> b) & 1u) || !kKeys[b]) continue;
    out.insert(out.end(), {key, pad->id, (state.buttons >> b) & 1u ? 0 : 1, kKeys[b]});
  }
  auto axes = android_axes(state);
  auto digital = [&](bool& held, float value, std::int32_t code) {
    bool now = held ? value > kRelease : value >= kPress;
    if (now != held) out.insert(out.end(), {key, pad->id, now ? 0 : 1, code});
    held = now;
  };
  digital(pad->l2, axes[4], kL2);
  digital(pad->r2, axes[5], kR2);
  if (axes != pad->axes) {
    out.insert(out.end(), {motion, pad->id});
    for (float v : axes) {
      std::int32_t bits;
      std::memcpy(&bits, &v, sizeof bits);
      out.push_back(bits);
    }
    pad->axes = axes;
  }
  pad->state = state;
}

namespace {
struct Host {
  // The poll and the app's rumble commands share the pad list.
  std::mutex mutex;
  bool ready = false, failed = false;
  Tracker tracker;
  std::vector<std::pair<SDL_JoystickID, SDL_Gamepad*>> open;
};
Host& host() {
  static Host h;
  return h;
}

bool open_host(Host& h) {
  if (h.ready || h.failed) return h.ready;
  // The game window is rarely the focused one (the player is in the headset),
  // and a Quest app gets its pad's input regardless.
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  SDL_SetHint(SDL_HINT_JOYSTICK_THREAD, "1");
  if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
    log::warn("gamepads", "No host gamepads: {}", SDL_GetError());
    h.failed = true;
    return false;
  }
  // State is polled here; queued events would only fill SDL's queue, or reach
  // the panel and mirror windows' loops.
  SDL_SetGamepadEventsEnabled(false);
  SDL_SetJoystickEventsEnabled(false);
  h.ready = true;
  return true;
}

Info describe(SDL_Gamepad* pad, SDL_JoystickID id) {
  Info info;
  const char* name = SDL_GetGamepadName(pad);
  info.name = name && *name ? name : "Gamepad";
  info.vendor = SDL_GetGamepadVendor(pad);
  info.product = SDL_GetGamepadProduct(pad);
  // Android's descriptor is a stable hex digest of the device's identity; this
  // is SDL's GUID (bus, vendor, product, version) and a hash of its serial or
  // path, so the same pad keeps its descriptor across reconnects.
  char guid[33]{};
  SDL_GUIDToString(SDL_GetGamepadGUIDForID(id), guid, sizeof guid);
  const char* serial = SDL_GetGamepadSerial(pad);
  if (!serial || !*serial) serial = SDL_GetGamepadPath(pad);
  std::uint32_t hash = 2166136261u;
  for (const char* c = serial ? serial : ""; *c; ++c) hash = (hash ^ static_cast<unsigned char>(*c)) * 16777619u;
  info.descriptor = std::format("{}{:08x}", guid, hash);
  return info;
}

State read(SDL_Gamepad* pad) {
  static constexpr SDL_GamepadButton kButtons[button_count] = {
      SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH,
      SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_GUIDE, SDL_GAMEPAD_BUTTON_START,
      SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK,
      SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
      SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT,
      SDL_GAMEPAD_BUTTON_DPAD_RIGHT};
  static constexpr SDL_GamepadAxis kAxesIn[6] = {
      SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY, SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY,
      SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER};
  State s;
  for (std::uint32_t b = 0; b < button_count; ++b)
    if (SDL_GetGamepadButton(pad, kButtons[b])) s.buttons |= 1u << b;
  for (int a = 0; a < 6; ++a) s.axes[a] = SDL_GetGamepadAxis(pad, kAxesIn[a]);
  return s;
}

// One poll: hotplug, then every open pad's state.
void poll(Host& h, std::vector<std::int32_t>& out) {
  SDL_UpdateGamepads();
  int count = 0;
  SDL_JoystickID* ids = SDL_GetGamepads(&count);
  std::vector<SDL_JoystickID> present(ids, ids + (ids ? count : 0));
  SDL_free(ids);
  for (auto it = h.open.begin(); it != h.open.end();) {
    if (std::ranges::find(present, it->first) != present.end() && SDL_GamepadConnected(it->second)) {
      ++it;
      continue;
    }
    log::info("gamepads", "Gamepad {} disconnected", it->first);
    h.tracker.disconnect(it->first, out);
    SDL_CloseGamepad(it->second);
    it = h.open.erase(it);
  }
  for (auto id : present) {
    if (std::ranges::any_of(h.open, [&](const auto& p) { return p.first == id; })) continue;
    auto* pad = SDL_OpenGamepad(id);
    if (!pad) continue;
    auto info = describe(pad, id);
    log::info("gamepads", "Gamepad {} connected: {} ({:04x}:{:04x})", id, info.name, info.vendor, info.product);
    h.open.emplace_back(id, pad);
    h.tracker.connect(id, info, out);
  }
  for (auto& [id, pad] : h.open) h.tracker.update(id, read(pad), out);
}
}  // namespace

namespace {
// Records other input sources post (post()), delivered with the pads' own.
struct Posted {
  std::mutex mutex;
  std::condition_variable changed;
  std::vector<std::int32_t> records;
};
Posted& posted() {
  static Posted p;
  return p;
}
void take_posted(std::vector<std::int32_t>& out) {
  auto& p = posted();
  std::lock_guard lock(p.mutex);
  out.insert(out.end(), p.records.begin(), p.records.end());
  p.records.clear();
}
// Sleeps for d, or until a record is posted.
void nap(std::chrono::milliseconds d) {
  auto& p = posted();
  std::unique_lock lock(p.mutex);
  p.changed.wait_for(lock, d, [&] { return !p.records.empty(); });
}
}  // namespace

void post(std::span<const std::int32_t> records) {
  auto& p = posted();
  {
    std::lock_guard lock(p.mutex);
    p.records.insert(p.records.end(), records.begin(), records.end());
  }
  p.changed.notify_all();
}

std::vector<std::int32_t> wait() {
  using namespace std::chrono;
  auto& h = host();
  std::vector<std::int32_t> out;
  bool ready;
  {
    std::lock_guard lock(h.mutex);
    ready = open_host(h);
  }
  const auto until = steady_clock::now() + seconds(1);
  while (true) {
    if (ready) {
      std::lock_guard lock(h.mutex);
      poll(h, out);
    }
    take_posted(out);
    if (!out.empty() || steady_clock::now() >= until) return out;
    // Input every 4 ms (250 Hz) while a pad is connected; hotplug checks otherwise.
    nap(!ready ? milliseconds(1000) : h.open.empty() ? milliseconds(250) : milliseconds(4));
  }
}

bool rumble(std::int32_t id, std::uint16_t low, std::uint16_t high, std::uint32_t milliseconds) {
  auto& h = host();
  std::lock_guard lock(h.mutex);
  if (!h.ready) return false;
  auto source = h.tracker.source_of(id);
  for (auto& [joystick, pad] : h.open)
    if (source && joystick == source) return SDL_RumbleGamepad(pad, low, high, milliseconds);
  return false;
}

namespace {
void JNICALL java_rumble(JNIEnv*, jclass, jint id, jint low, jint high, jint milliseconds) {
  rumble(id, std::uint16_t(std::clamp(low, 0, 65535)), std::uint16_t(std::clamp(high, 0, 65535)),
         std::uint32_t(std::max(milliseconds, 0)));
}
jintArray JNICALL java_wait(JNIEnv* env, jclass) {
  try {
    auto records = wait();
    if (records.empty()) return nullptr;
    auto out = env->NewIntArray(jsize(records.size()));
    if (out) env->SetIntArrayRegion(out, 0, jsize(records.size()), records.data());
    return out;
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}
// Development scripts' virtual pad: an SDL virtual gamepad the poll finds like a real one.
void JNICALL java_virtual_pad(JNIEnv*, jclass, jint op, jint index, jint value) {
  static std::mutex mutex;
  static SDL_JoystickID id = 0;
  static SDL_Joystick* joystick = nullptr;
  std::lock_guard lock(mutex);
  // Holds a reference for the process, so the pad outlives this call.
  static const bool ready = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
  if (!ready) return;
  static constexpr SDL_GamepadButton kButtons[button_count] = {
      SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH,
      SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_GUIDE, SDL_GAMEPAD_BUTTON_START,
      SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK,
      SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
      SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT,
      SDL_GAMEPAD_BUTTON_DPAD_RIGHT};
  switch (op) {
    case 0:
      if (!id) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.vendor_id = 0x045e;  // an Xbox Wireless Controller's identity
        desc.product_id = 0x0b13;
        desc.name = "Xbox Wireless Controller";
        id = SDL_AttachVirtualJoystick(&desc);
        joystick = id ? SDL_OpenJoystick(id) : nullptr;
      }
      break;
    case 1:
      if (joystick && index >= 0 && index < jint(button_count))
        SDL_SetJoystickVirtualButton(joystick, kButtons[index], value != 0);
      break;
    case 2:
      if (joystick && index >= 0 && index < SDL_GAMEPAD_AXIS_COUNT)
        SDL_SetJoystickVirtualAxis(joystick, index, std::int16_t(std::clamp(value, jint(-32768), jint(32767))));
      break;
    case 3:
      if (joystick) SDL_CloseJoystick(joystick);
      if (id) SDL_DetachVirtualJoystick(id);
      joystick = nullptr;
      id = 0;
      break;
    default:
      break;
  }
}
void register_natives(JNIEnv* env) {
  auto cls = env->FindClass("com/venture/runtime/Gamepads");
  if (!cls) {  // runs without venture-framework.jar (guest tests, NDK fixtures)
    env->ExceptionClear();
    return;
  }
  JNINativeMethod methods[] = {
      {const_cast<char*>("nativeWait"), const_cast<char*>("()[I"), reinterpret_cast<void*>(java_wait)},
      {const_cast<char*>("nativeRumble"), const_cast<char*>("(IIII)V"), reinterpret_cast<void*>(java_rumble)},
      {const_cast<char*>("nativeVirtualPad"), const_cast<char*>("(III)V"), reinterpret_cast<void*>(java_virtual_pad)},
  };
  if (env->RegisterNatives(cls, methods, jint(std::size(methods))) != JNI_OK) {
    env->ExceptionClear();
    log::warn("gamepads", "Gamepad natives were not registered");
  }
  env->DeleteLocalRef(cls);
}
}  // namespace

void install_java_bridge() {
  static std::once_flag once;
  std::call_once(once, [] {
    try {
      java::add_framework_natives(register_natives);
    } catch (const std::exception& e) {
      log::warn("gamepads", "Host gamepads unavailable: {}", e.what());
    }
  });
}
}  // namespace venture::xr::gamepads
