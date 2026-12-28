// Process-wide configuration of the hosted game: identity and guest paths.
#pragma once

#include <cstdint>
#include <array>
#include <optional>
#include <filesystem>
#include <map>
#include <string>
#include <vector>
#include "core/device_identity.h"
#include "core/guest.h"

namespace venture {
// The process id guest code observes (getpid, /proc, AT_* and thread groups).
inline constexpr int kGuestPid = 1000;

struct ProcessConfig {
  std::string package;          // com.example.game
  std::string version_name;
  std::int64_t version_code = 0;
  std::string source = "meta";  // launch-plan source, never inferred from guest code
  std::string abi = "arm64-v8a";   // "armeabi-v7a" selects an A32 process
  GuestIsa isa() const { return abi == "armeabi-v7a" ? GuestIsa::a32 : GuestIsa::a64; }
  int sdk_level = 32;           // reported ro.build.version.sdk (Quest 3: Android 12L / API 32)

  // Host locations.
  std::filesystem::path apk;           // downloaded base APK
  std::filesystem::path obb_dir;       // directory containing main.*.obb / patch.*.obb
  // The install's expansion and asset files Venture publishes in obb_dir: read-only to the
  // game, which may create its own files beside them as on Android.
  std::vector<std::string> expansion_files;
  std::filesystem::path data_dir;      // per-game persistent storage root
  std::filesystem::path cache_dir;     // per-game cache root (extracted libs, translated code)
  std::filesystem::path mod_folder;      // optional per-game PC overrides
  std::filesystem::path native_lib_dir;  // extracted lib/<abi>/ directory

  // Guest-visible paths (Android conventions).
  std::string guest_apk_path() const { return "/data/app/" + package + "/base.apk"; }
  std::string guest_data_dir() const { return "/data/user/0/" + package; }
  std::string guest_native_lib_dir() const { return "/data/app/" + package + native_lib_suffix; }
  std::string guest_system_lib_dir() const { return system_lib_path; }
  std::string guest_obb_dir() const { return "/storage/emulated/0/Android/obb/" + package; }
  std::string guest_external_files_dir() const { return "/storage/emulated/0/Android/data/" + package + "/files"; }

  // System properties (__system_property_get) presented to the guest.
  std::map<std::string, std::string> properties;
  // Selected before guest execution and immutable for the lifetime of this launch.
  const DeviceIdentity* device_identity = &native_device_identity();
  // Chosen once by select_process_isa before HLE registration, so path users
  // do not introduce per-call ISA branches on A64.
  std::string native_lib_suffix = "/lib/arm64", system_lib_path = "/system/lib64";
  // Additive fields: guest writes never reach the shared extraction/conversion
  // cache.
  std::string account_key = "local";
  std::filesystem::path guest_cache_dir;
  // Other Android cache mounts share the same per-account parent. Persistent
  // files under data_dir can be on a different drive.
  std::filesystem::path guest_cache_path(std::string_view relative) const {
    return guest_cache_dir.empty() ? std::filesystem::path{} : guest_cache_dir.parent_path() / relative;
  }
  bool platform_leaderboard_writes = true; // per-launch opt-out, owner-authorized by default
  bool embedded_java_scripts = false; // tooling agent needed only for prepared Java loaders
  bool has_code = true; // classes.dex present; a native-only APK (hasCode="false") has none
  // The launch activity is a 2D panel (manifest_launches_2d); VENTURE_ANDROID_2D=0/1 overrides.
  bool launches_2d = false;
  // The activity this process starts (the launch activity, or a restart's) is a
  // 2D panel too: it needs no headset, so the host XR runtime is optional.
  bool starts_on_panel = false;
  // The APK has no native code: the guest ISA is the device's primary ABI and
  // nothing is extracted.
  bool no_native_code = false;
  // VENTURE_PASSTHROUGH (on unless "0"), captured once before guest/XR initialization.
  bool passthrough = true;
  // VENTURE_PASSTHROUGH_KEY: the user's color key (sRGB), the only way the
  // color key passthrough backend is chosen.
  std::optional<std::array<std::uint8_t, 3>> passthrough_key;
};

ProcessConfig& process_config();
std::uint64_t guest_physical_memory(); // bytes, selected Quest device profile
std::uint64_t guest_usable_memory(); // profile RAM bounded by admitted guest backing

}  // namespace venture
