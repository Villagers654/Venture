// Host gamepads as Android input devices. On a Quest, a Bluetooth gamepad is an
// Android input device (an Xbox pad: KEYBOARD | GAMEPAD | JOYSTICK sources,
// BUTTON_* key events, stick, trigger and hat axes in joystick motion events)
// that apps find through InputDevice and receive through dispatchKeyEvent and
// dispatchGenericMotionEvent, or a NativeActivity's input queue. This reads the
// PC's gamepads through SDL and reports them in exactly that form, so any app
// that supports a gamepad on Android (an emulator such as CitraVR, a Unity or
// Unreal game) sees one, with nothing per app.
//
// com.venture.runtime.Gamepads waits in nativeWait on its own daemon thread,
// which polls SDL's gamepad state: every few milliseconds while a pad is
// connected, a few times a second otherwise. SDL's gamepad events stay off, so
// the panel and mirror windows' event loops never see them, and nothing runs
// until an app starts the service.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <span>
#include <vector>

namespace venture::xr::gamepads {
// Record kinds in the int stream Gamepads.java parses:
//   key:    kind, device, action (0 down, 1 up), key code
//   motion: kind, device, then kAxes.size() float bits in kAxes order
//   device: kind, device, connected (0/1), vendor, product, controller number,
//           name length, name chars (UTF-16), descriptor length, descriptor chars
enum Record : std::int32_t { key = 1, motion = 2, device = 3 };
// Android axes an Xbox pad reports, in record order: X, Y, Z, RZ (sticks),
// LTRIGGER, RTRIGGER, BRAKE, GAS (triggers, both pairs as Linux's xpad gives),
// HAT_X, HAT_Y (the d-pad).
inline constexpr std::array<std::int32_t, 10> kAxes{0, 1, 11, 14, 17, 18, 23, 22, 15, 16};

// One pad's state as the host reports it.
struct State {
  // Buttons, by Button below.
  std::uint32_t buttons = 0;
  // Left x, left y, right x, right y (-32768..32767, +y down), left and right
  // trigger (0..32767).
  std::array<std::int16_t, 6> axes{};
};
enum Button : std::uint32_t {
  south, east, west, north, back, guide, start, left_stick, right_stick, left_shoulder, right_shoulder,
  dpad_up, dpad_down, dpad_left, dpad_right, button_count
};
struct Info {
  std::string name, descriptor;
  std::int32_t vendor = 0, product = 0;
};

// Turns pad states into Android records; no SDL, so tests drive it directly.
class Tracker {
 public:
  // A pad appeared (source = the host's stable handle for it).
  void connect(std::uint32_t source, const Info& info, std::vector<std::int32_t>& out);
  void disconnect(std::uint32_t source, std::vector<std::int32_t>& out);
  // The pad's current state: key records for changed buttons, one motion record
  // when any axis changed.
  void update(std::uint32_t source, const State& state, std::vector<std::int32_t>& out);
  bool empty() const { return pads_.empty(); }
  // The host handle of an Android device id, or 0 when no such pad is connected.
  std::uint32_t source_of(std::int32_t id) const;

 private:
  struct Pad {
    std::uint32_t source;
    std::int32_t id, number;
    State state;
    bool l2 = false, r2 = false;
    std::array<float, kAxes.size()> axes{};
  };
  Pad* find(std::uint32_t source);
  std::vector<Pad> pads_;
  std::int32_t next_id_ = 10;
};

// The Android key code of a button, 0 for the d-pad (it is the hat axes).
std::int32_t key_code(Button button);
// Android axis values for a state, in kAxes order.
std::array<float, kAxes.size()> android_axes(const State& state);

// Drives a connected pad's motors (0..65535 each) for milliseconds; false
// when the pad is gone or has no rumble.
bool rumble(std::int32_t id, std::uint16_t low, std::uint16_t high, std::uint32_t milliseconds);

// Blocks up to about a second for the next records, polling the host's pads;
// empty when nothing changed. One caller at a time.
std::vector<std::int32_t> wait();

// Queues records from another input source for the next wait(), waking it: a
// Gear VR headset's back key (KEY, device id -1) and touchpad (TOUCH: kind 4,
// device id, MotionEvent action, x and y in thousandths of the screen).
void post(std::span<const std::int32_t> records);
inline constexpr std::int32_t kKeyRecord = 1, kTouchRecord = 4;

// Registers com.venture.runtime.Gamepads' natives (before or after the JVM starts).
void install_java_bridge();
}  // namespace venture::xr::gamepads
