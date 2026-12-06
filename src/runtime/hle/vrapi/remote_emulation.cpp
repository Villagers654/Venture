// VrApi remote emulation: on a Gear VR the controller also acted as the
// headset's touchpad and back button, through Android's input events, until
// the app called vrapi_SetRemoteEmulation(false). Apps of that era (VrApi
// before 1.16, when Quest support came) that read only the headset's touchpad
// (Cubey Tube: Unity's mouse-button taps) or its back key get those events
// from the player's controllers here. Quest-era apps never did, and get none.
#include "hle/vrapi/remote_emulation.h"
#include "hle/vrapi/state.h"
#include "hle/vrapi/vrapi.h"
#include "xr/gamepads.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace venture::hle::vrapi::remote_emulation {
namespace {
constexpr std::int32_t kDevice = -1;  // KeyCharacterMap.VIRTUAL_KEYBOARD: no listed device
constexpr std::int32_t kDown = 0, kUp = 1, kMove = 2;
constexpr std::int32_t kBack = 4;  // KEYCODE_BACK

struct Touch {
  std::int32_t action, x, y;
};
struct Emulation {
  std::mutex mutex;
  bool tapping = false, back = false;
  int swipe = -1;            // direction of the stick's last push: 0 right, 1 left, 2 up, 3 down
  std::deque<Touch> pending; // a swipe's touches, one per frame so the app sees it move
};
Emulation &emulation() {
  static Emulation e;
  return e;
}

bool wanted() {
  std::lock_guard lock(state().mutex);
  return state().remote_emulation && gear_vr_era();
}
// An app that reads the controllers itself (Dead and Buried, Elevator... to the
// Moon!, VrApi 1.13) presses its buttons through them: a tap at the screen's
// centre with every trigger or A press took its menu clicks.
bool app_reads_controllers() {
  std::lock_guard lock(state().mutex);
  return state().app_reads_controllers;
}

bool read(Mobile *mobile, std::uint32_t id, RemoteState &out) {
  out = {};
  out.header.type = 4;
  internal_input_read = true;
  const bool read = guest::vrapi_GetCurrentInputState(mobile, id, &out.header) == success;
  internal_input_read = false;
  return read;
}
} // namespace

void frame(Mobile *mobile) {
  if (!wanted()) return;
  RemoteState left, right;
  const bool has_left = read(mobile, 1, left), has_right = read(mobile, 2, right);
  // Tap: the trigger, A or a stick click (the touchpad's click on a Gear VR controller).
  const bool touchpad = !app_reads_controllers();
  const bool tap = touchpad && has_right && (right.buttons & (0x20000000u | 1u | 0x80000000u));
  // Back: B, or the left controller's Y or menu button.
  const bool back = (has_right && (right.buttons & 2u)) || (has_left && (left.buttons & (0x200u | 0x100000u)));
  // Swipe: the right stick pushed most of the way.
  int swipe = -1;
  if (touchpad && has_right) {
    const float x = right.joystick.x, y = right.joystick.y;
    if (std::fabs(x) > 0.7f || std::fabs(y) > 0.7f)
      swipe = std::fabs(x) >= std::fabs(y) ? (x > 0 ? 0 : 1) : (y > 0 ? 2 : 3);
  }
  std::vector<std::int32_t> records;
  auto touch = [&](const Touch &t) {
    records.insert(records.end(), {gamepads::kTouchRecord, kDevice, t.action, t.x, t.y});
  };
  auto &e = emulation();
  std::lock_guard lock(e.mutex);
  if (back != e.back) {
    records.insert(records.end(), {gamepads::kKeyRecord, kDevice, back ? kDown : kUp, kBack});
    e.back = back;
  }
  if (!e.pending.empty()) {
    touch(e.pending.front());
    e.pending.pop_front();
  } else if (tap != e.tapping) {
    touch({tap ? kDown : kUp, 500, 500});
    e.tapping = tap;
  } else if (!e.tapping && swipe != e.swipe && swipe >= 0) {
    // A finger drawn across the pad from its centre: down, two moves, up.
    static constexpr std::array<std::array<int, 2>, 4> kTo{{{1, 0}, {-1, 0}, {0, -1}, {0, 1}}};
    const auto [dx, dy] = kTo[std::size_t(swipe)];
    touch({kDown, 500, 500});
    e.pending = {{kMove, 500 + dx * 150, 500 + dy * 150}, {kMove, 500 + dx * 300, 500 + dy * 300},
                 {kUp, 500 + dx * 300, 500 + dy * 300}};
  }
  e.swipe = swipe;
  if (!records.empty()) gamepads::post(records);
}
} // namespace venture::hle::vrapi::remote_emulation
