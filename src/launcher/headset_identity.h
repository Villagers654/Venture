// SPDX-License-Identifier: GPL-3.0-or-later
// The headset a game is told it runs on where it runs as the device's own app
// (platform/android/headset_play.cpp): which one, and whether its Android
// (android.os.Build) says so too.
#pragma once
#include "common/android/native_host.h"
#include "core/device_identity.h"

#include <optional>
#include <string_view>

namespace venture::launcher::headset {
// The headset a game runs as: the player's choice (`chosen`, a
// controls::kHeadsets name), or else the one its manifest's supported devices
// pick (`supported_devices`), as the desktop runtime picks it.
const DeviceIdentity& game_headset(std::string_view chosen, std::string_view supported_devices);
// What the game's android.os.Build reports: `headset`'s product where
// native_host::presents_headset says so (`identity`, the game's choice), or
// nullopt for the device's own.
std::optional<AndroidProduct> android_build(const android::native_host::HostProfile& host, std::string_view identity,
                                            const DeviceIdentity& headset);
}  // namespace venture::launcher::headset
