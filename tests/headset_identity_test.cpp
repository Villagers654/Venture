// SPDX-License-Identifier: GPL-3.0-or-later
// The headset a game runs as where it is the device's own app, and whether
// its Android (android.os.Build) names it.
#include "launcher/headset_identity.h"

#include <doctest/doctest.h>

namespace nh = venture::android::native_host;
using namespace venture;
using namespace venture::launcher::headset;

namespace {
nh::HostProfile host(std::string_view manufacturer) {
  nh::HostProfile out;
  out.abis = {"arm64-v8a"};
  nh::complete_launch_markers(out, manufacturer, "", "");
  return out;
}
}  // namespace

TEST_CASE("a game's Android names the headset it runs as where that helps, and the device's own on a Pico or Pimax") {
  const auto android_xr = host("XREAL"), phone = host("Google"), pico = host("PICO"), pimax = host("Pimax");
  auto meta = host("Oculus");
  meta.vrapi = true;
  CHECK_FALSE(android_xr.own_identity);
  CHECK(pico.own_identity);
  CHECK(pimax.own_identity);

  // Automatic, with the headset the game's manifest picks (as the desktop runtime picks it).
  const auto& automatic = game_headset("", "quest2|quest3");
  CHECK(automatic.manifest_name == "quest3");
  const auto product = android_build(android_xr, "", automatic);
  REQUIRE(product);
  CHECK(product->model == android_product(automatic).model);
  CHECK(product->manufacturer == "Oculus");
  CHECK(android_build(phone, "", automatic));
  // Where games already ran with the device's own make and model, they keep it.
  CHECK_FALSE(android_build(pico, "", automatic));
  CHECK_FALSE(android_build(pimax, "", automatic));
  // A Meta headset reports itself.
  CHECK_FALSE(android_build(meta, "", automatic));

  // The player's own choice of headset, and of what the game's Android says.
  const auto& chosen = game_headset("quest2", "quest3");
  CHECK(chosen.manifest_name == "quest2");
  const auto on_pico = android_build(pico, "headset", chosen);
  REQUIRE(on_pico);
  CHECK(on_pico->model == android_product(chosen).model);
  CHECK_FALSE(android_build(android_xr, "device", chosen));
  CHECK_FALSE(android_build(meta, "headset", chosen));
}
