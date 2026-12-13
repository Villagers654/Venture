#pragma once
#include "common/android/archive.h"
#include "common/android/axml.h"
#include "common/android/game_adapter.h"
#include <algorithm>
#include <stdexcept>

// Test copies only. Keep the two Khronos runtime broker queries. Strip
// network access, optional permissions and app-specific package visibility.
// This cannot hide services Android exposes automatically to all apps.
inline void restrict_manifest(venture::android::ApkEdit& edit, bool generic_launch, bool fixed, bool online = false) {
  namespace nh = venture::android::native_host;
  namespace xml = venture::android::axml;
  auto& bytes = edit.bytes.at("AndroidManifest.xml");
  auto doc = xml::parse(bytes);
  if (generic_launch) {
    // Exercise startup without the Quest shell declaring a volumetric app.
    // The headset may decline to give this activity an immersive session.
    auto strip = [](auto&& self, xml::Node& parent) -> void {
      std::erase_if(parent.children, [](const xml::Node& node) {
        if (node.name == "uses-horizonos-sdk" || node.name == "uses-horizonos-supplement") return true;
        const auto* attr = node.attribute(0x01010003, "name");
        if (!attr) return false;
        const auto name = xml::text(*attr);
        const bool vendor = name.starts_with("com.oculus.") || name.starts_with("com.meta.") ||
                            name.ends_with(".oculus.so") || name.ends_with(".meta.so") ||
                            name == "libvrapi.so" || name == "libvrintegrationloader.so";
        // A Horizon shader cache provider can start even before Unity.
        if (node.name == "provider" && name == "com.meta.psocache.VulkanCacheInitializer") return true;
        return ((node.name == "uses-native-library" || node.name == "uses-library") && vendor) ||
               (node.name == "category" && name == "com.oculus.intent.category.VR") ||
               // Engines inspect the VR device and focus declarations
               // locally. Neither declaration grants vendor service access.
               (node.name == "meta-data" && name != "com.oculus.supportedDevices" &&
                name != "com.oculus.vr.focusaware" &&
                (name.starts_with("com.oculus.") || name.starts_with("com.meta.")));
      });
      for (auto& child : parent.children) self(self, child);
    };
    strip(strip, doc.root);
  }
  std::erase_if(doc.root.children, [fixed, online](const xml::Node& node) {
    if (node.name == "queries") return true;
    if (!node.name.starts_with("uses-permission")) return false;
    const auto* attr = node.attribute(0x01010003, "name");
    if (!attr) return true;
    // A connectivity query is a normal Android operation even while offline.
    // Some engines abort on SecurityException if the query itself is denied.
    const auto name = xml::text(*attr);
    // Optional ordinary network access for a single account-installed game.
    // Keep the same restrictions on host services and package visibility.
    if (online && fixed &&
        (name == "android.permission.INTERNET" || name == "android.permission.ACCESS_WIFI_STATE" ||
         // Preserve the game's own accessory declarations (including its
         // maxSdkVersion). Android still mediates Nearby Devices consent.
         name == "android.permission.BLUETOOTH" || name == "android.permission.BLUETOOTH_ADMIN" ||
         name == "android.permission.BLUETOOTH_CONNECT")) return false;
    return (fixed || (name != nh::kOpenXrPermission && name != nh::kOpenXrSystemPermission)) &&
           name != "android.permission.ACCESS_NETWORK_STATE" && name != "android.permission.VIBRATE" &&
           name != "android.permission.WAKE_LOCK" && name != "android.permission.MODIFY_AUDIO_SETTINGS";
  });
  xml::Node provider{.name = "provider"};
  provider.set(0x01010018, "authorities", std::string(nh::kRuntimeBrokers));
  xml::Node queries{.name = "queries"};
  if (!fixed) queries.children.push_back(std::move(provider));
  xml::Node launcher{.name = "package"};
  launcher.set(0x01010003, "name", std::string(nh::kVenturePackage));
  queries.children.push_back(std::move(launcher));
  const auto app = std::ranges::find(doc.root.children, "application", &xml::Node::name);
  doc.root.children.insert(app, std::move(queries));
  bytes = xml::serialize(doc);
}

// Sample the actual loader origins in the signed test process. Package
// inspection alone cannot tell whether Android chose a system library.
inline void attach_runtime_audit(venture::android::ApkEdit& edit, const std::filesystem::path& game,
                                 const std::filesystem::path& launcher, const std::string& abi) {
  namespace a = venture::android;
  namespace xml = a::axml;
  a::Archive source(game), assets(launcher);
  const std::string lib = "lib/" + abi + "/libventure_xr_audit.so";
  auto* bridge = assets.find("assets/game/test/audit.dex");
  auto* observer = assets.find("assets/game/" + lib);
  if (!bridge || !observer || source.find(lib)) throw std::runtime_error("Missing or conflicting XR audit module");
  std::vector<std::string> names;
  for (const auto& entry : source.entries()) names.push_back(entry.name);
  for (const auto& entry : edit.bytes) names.push_back(entry.first);
  edit.bytes[a::next_dex_name(names)] = assets.read(*bridge, 1 << 20);
  edit.bytes[lib] = assets.read(*observer, 4 << 20);
  auto& bytes = edit.bytes.at("AndroidManifest.xml");
  auto doc = xml::parse(bytes);
  const auto app = std::ranges::find(doc.root.children, "application", &xml::Node::name);
  const auto package = doc.root.attribute(0, "package");
  if (!package || app == doc.root.children.end()) throw std::runtime_error("Missing test application");
  xml::Node provider{.name = "provider"};
  provider.set(0x01010003, "name", "org.venture_emu.test.RuntimeAudit");
  provider.set(0x01010018, "authorities", xml::text(*package) + ".venture_runtime_audit");
  provider.set_value(0x01010010, "exported", xml::kBoolean, 0);
  provider.set_value(0x0101001a, "initOrder", xml::kIntDec, 1001);
  app->children.push_back(std::move(provider));
  bytes = xml::serialize(doc);
}
