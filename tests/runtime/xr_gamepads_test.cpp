// Host gamepads as Android input devices (xr/gamepads.h): the Xbox-style key
// codes and axes, the records Gamepads.java reads, and over SDL's virtual
// joystick a pad's hotplug, buttons and sticks end to end.
#include "xr/gamepads.h"
#include <SDL3/SDL.h>
#include <doctest/doctest.h>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>

namespace gp = venture::xr::gamepads;

namespace {
float bits(std::int32_t v) {
  float f;
  std::memcpy(&f, &v, sizeof f);
  return f;
}
struct Parsed {
  struct Key { std::int32_t device, action, code; };
  struct Device { std::int32_t device, connected, vendor, product, number; std::string name, descriptor; };
  std::vector<Key> keys;
  std::vector<std::vector<float>> motions;
  std::vector<Device> devices;
};
std::string text(const std::vector<std::int32_t>& r, std::size_t& i) {
  std::string out;
  auto n = std::size_t(r.at(i++));
  for (std::size_t k = 0; k < n; ++k) out += char(r.at(i++));
  return out;
}
Parsed parse(const std::vector<std::int32_t>& r) {
  Parsed p;
  for (std::size_t i = 0; i < r.size();) {
    switch (r[i]) {
      case gp::key: p.keys.push_back({r[i + 1], r[i + 2], r[i + 3]}); i += 4; break;
      case gp::motion: {
        std::vector<float> axes;
        for (std::size_t a = 0; a < gp::kAxes.size(); ++a) axes.push_back(bits(r[i + 2 + a]));
        p.motions.push_back(axes);
        i += 2 + gp::kAxes.size();
        break;
      }
      case gp::device: {
        Parsed::Device d{r[i + 1], r[i + 2], r[i + 3], r[i + 4], r[i + 5], {}, {}};
        i += 6;
        d.name = text(r, i);
        d.descriptor = text(r, i);
        p.devices.push_back(d);
        break;
      }
      default: FAIL("unknown record " << r[i]); return p;
    }
  }
  return p;
}
}  // namespace

TEST_CASE("Gamepad buttons are an Xbox pad's Android key codes") {
  CHECK(gp::key_code(gp::south) == 96);  // BUTTON_A
  CHECK(gp::key_code(gp::east) == 97);   // BUTTON_B
  CHECK(gp::key_code(gp::west) == 99);   // BUTTON_X
  CHECK(gp::key_code(gp::north) == 100); // BUTTON_Y
  CHECK(gp::key_code(gp::left_shoulder) == 102);
  CHECK(gp::key_code(gp::right_shoulder) == 103);
  CHECK(gp::key_code(gp::left_stick) == 106);
  CHECK(gp::key_code(gp::right_stick) == 107);
  CHECK(gp::key_code(gp::start) == 108);
  CHECK(gp::key_code(gp::back) == 109);
  CHECK(gp::key_code(gp::guide) == 110);
  // The d-pad is the hat axes, as on an Xbox pad.
  CHECK(gp::key_code(gp::dpad_up) == 0);
}

TEST_CASE("Gamepad states become Android key and joystick records") {
  gp::Tracker t;
  std::vector<std::int32_t> out;
  t.connect(7, {"Pad", "abc", 0x045e, 0x0b12}, out);
  auto p = parse(out);
  REQUIRE(p.devices.size() == 1);
  const auto id = p.devices[0].device;
  CHECK(id >= 10);
  CHECK(p.devices[0].connected == 1);
  CHECK(p.devices[0].vendor == 0x045e);
  CHECK(p.devices[0].product == 0x0b12);
  CHECK(p.devices[0].number == 1);
  CHECK(p.devices[0].name == "Pad");
  CHECK(p.devices[0].descriptor == "abc");

  // A second pad takes the next controller number.
  out.clear();
  t.connect(8, {"Other", "def", 1, 2}, out);
  CHECK(parse(out).devices.at(0).number == 2);

  out.clear();
  gp::State s;
  s.buttons = 1u << gp::south | 1u << gp::dpad_left | 1u << gp::dpad_down;
  s.axes = {32767, -32768, 0, 16384, 32767, 0};
  t.update(7, s, out);
  p = parse(out);
  // A down, then L2 from the trigger; nothing for the d-pad buttons.
  REQUIRE(p.keys.size() == 2);
  CHECK(p.keys[0].device == id);
  CHECK(p.keys[0].action == 0);
  CHECK(p.keys[0].code == 96);
  CHECK(p.keys[1].code == 104);
  CHECK(p.keys[1].action == 0);
  REQUIRE(p.motions.size() == 1);
  const auto& m = p.motions[0];
  CHECK(m[0] == doctest::Approx(1.0f));    // X
  CHECK(m[1] == doctest::Approx(-1.0f));   // Y
  CHECK(m[2] == doctest::Approx(0.0f));    // Z
  CHECK(m[3] == doctest::Approx(0.5f).epsilon(0.001));  // RZ
  CHECK(m[4] == doctest::Approx(1.0f));    // LTRIGGER
  CHECK(m[6] == doctest::Approx(1.0f));    // BRAKE follows it
  CHECK(m[5] == doctest::Approx(0.0f));    // RTRIGGER
  CHECK(m[8] == doctest::Approx(-1.0f));   // HAT_X: left
  CHECK(m[9] == doctest::Approx(1.0f));    // HAT_Y: down

  // Unchanged state: nothing.
  out.clear();
  t.update(7, s, out);
  CHECK(out.empty());

  // The trigger's button holds until it falls below the release point.
  out.clear();
  s.axes[4] = std::int16_t(32767 * 0.4f);
  t.update(7, s, out);
  CHECK(parse(out).keys.empty());
  out.clear();
  s.axes[4] = std::int16_t(32767 * 0.3f);
  t.update(7, s, out);
  p = parse(out);
  REQUIRE(p.keys.size() == 1);
  CHECK(p.keys[0].code == 104);
  CHECK(p.keys[0].action == 1);

  // Disconnecting releases what is held and centres the axes before the removal.
  out.clear();
  t.disconnect(7, out);
  p = parse(out);
  REQUIRE(p.keys.size() == 1);
  CHECK(p.keys[0].code == 96);
  CHECK(p.keys[0].action == 1);
  REQUIRE(p.motions.size() == 1);
  for (float v : p.motions[0]) CHECK(v == 0.0f);
  REQUIRE(p.devices.size() == 1);
  CHECK(p.devices[0].device == id);
  CHECK(p.devices[0].connected == 0);

  // The freed controller number goes to the next pad.
  out.clear();
  t.connect(9, {"Third", "ghi", 1, 2}, out);
  CHECK(parse(out).devices.at(0).number == 1);
}

TEST_CASE("A host gamepad reaches Android records through SDL") {
  // SDL's virtual joystick, typed as a gamepad, stands in for a real pad.
  (void)gp::wait();  // starts SDL's gamepad subsystem
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.vendor_id = 0x045e;
  desc.product_id = 0x0b13;
  desc.name = "Venture test pad";
  // The pad records the rumble it is asked for.
  static std::uint16_t rumble_low = 0, rumble_high = 0;
  desc.Rumble = [](void*, Uint16 low, Uint16 high) {
    rumble_low = low;
    rumble_high = high;
    return true;
  };
  const auto joystick = SDL_AttachVirtualJoystick(&desc);
  REQUIRE(joystick != 0);
  auto* handle = SDL_OpenJoystick(joystick);
  REQUIRE(handle);

  auto until = [](auto done) {
    Parsed all;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!done(all) && std::chrono::steady_clock::now() < end) {
      auto p = parse(gp::wait());
      all.keys.insert(all.keys.end(), p.keys.begin(), p.keys.end());
      all.motions.insert(all.motions.end(), p.motions.begin(), p.motions.end());
      all.devices.insert(all.devices.end(), p.devices.begin(), p.devices.end());
    }
    return all;
  };
  auto added = until([](const Parsed& p) {
    for (auto& d : p.devices) if (d.name == "Venture test pad" && d.connected) return true;
    return false;
  });
  std::int32_t id = -1;
  for (auto& d : added.devices)
    if (d.name == "Venture test pad") {
      id = d.device;
      CHECK(d.vendor == 0x045e);
      CHECK(d.product == 0x0b13);
      CHECK(d.descriptor.size() == 40);
    }
  REQUIRE(id >= 10);

  SDL_SetJoystickVirtualButton(handle, SDL_GAMEPAD_BUTTON_EAST, true);
  SDL_SetJoystickVirtualAxis(handle, SDL_GAMEPAD_AXIS_LEFTX, 32767);
  auto pressed = until([&](const Parsed& p) {
    bool key = false, axis = false;
    for (auto& k : p.keys) key |= k.device == id && k.code == 97 && k.action == 0;
    for (auto& m : p.motions) axis |= m[0] > 0.99f;
    return key && axis;
  });
  bool b = false;
  for (auto& k : pressed.keys) b |= k.device == id && k.code == 97 && k.action == 0;
  CHECK(b);

  // Rumble reaches the pad's motors; an unknown device id has none.
  CHECK(gp::rumble(id, 0x4000, 0xffff, 200));
  CHECK(rumble_low == 0x4000);
  CHECK(rumble_high == 0xffff);
  CHECK_FALSE(gp::rumble(id + 100, 1, 1, 10));

  SDL_CloseJoystick(handle);
  SDL_DetachVirtualJoystick(joystick);
  auto removed = until([&](const Parsed& p) {
    for (auto& d : p.devices) if (d.device == id && !d.connected) return true;
    return false;
  });
  bool released = false, gone = false;
  for (auto& k : removed.keys) released |= k.device == id && k.code == 97 && k.action == 1;
  for (auto& d : removed.devices) gone |= d.device == id && !d.connected;
  CHECK(released);
  CHECK(gone);
}
