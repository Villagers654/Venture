// SPDX-License-Identifier: GPL-3.0-or-later
#include "launcher/headset_identity.h"

namespace venture::launcher::headset {
const DeviceIdentity& game_headset(std::string_view chosen, std::string_view supported_devices) {
  if (const auto* named = named_device_identity(chosen)) return *named;
  return select_device_identity(supported_devices);
}

std::optional<AndroidProduct> android_build(const android::native_host::HostProfile& host, std::string_view identity,
                                            const DeviceIdentity& headset) {
  if (!android::native_host::presents_headset(host, identity)) return std::nullopt;
  return android_product(headset);
}
}  // namespace venture::launcher::headset
