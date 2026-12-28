#pragma once
#include "common/paths.h"
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venture::android {
// The identity an APK declares in its binary AndroidManifest.xml.
struct Manifest {
  std::string package, version_name;
  std::int64_t version_code = 0;  // versionCodeMajor in the upper 32 bits
  std::string label;              // a literal android:label; read_apk also resolves a label resource
  std::uint32_t label_id = 0;     // android:label as a resource reference (resources.arsc)
  std::uint32_t banner_id = 0, icon_id = 0;  // <application> android:banner and android:icon
  std::vector<std::string> required_features;  // <uses-feature> names whose android:required is true
  std::int32_t min_sdk = 0, target_sdk = 0;    // <uses-sdk>, 0 when absent
  // Each <intent-filter> with action MAIN on an <activity> or <activity-alias>:
  // how the home screen (or a headset's VR shell) may start the app.
  struct LaunchFilter {
    bool alias = false;  // on an <activity-alias>, which some shells do not start
    std::vector<std::string> categories;
    std::string activity;    // its activity's android:name, as written
    bool immersive = false;  // that activity has an immersive (VR) category in any filter, or names a native library
  };
  std::vector<LaunchFilter> launch_filters;
  // <application> meta-data com.samsung.android.vr.application.mode is vr_only.
  bool vr_only = false;
  bool horizon_platform = false;  // OS-supplied Horizon Platform Java client requested
  std::vector<std::string> native_libraries;  // <uses-native-library> names: system libraries the app asks for
  std::vector<std::string> permissions;       // <uses-permission> (and -sdk-23) names
};
// AOSP ResourceTypes.h binary XML; throws for malformed input or a manifest
// without a package.
Manifest parse_manifest(std::span<const std::uint8_t> xml);
Manifest read_apk(const fs::path &apk);
// Whether the activity a headset launches is a 2D panel rather than immersive:
// the first MAIN filter with INFO, then LAUNCHER, then Quest's VR category picks
// it, and it is 2D unless one of its filters names an immersive category, it is
// a NativeActivity (or names its native library, android.app.lib_name) or the
// application is vr_only (the runtime's own rule, core/device_identity.h).
bool launches_2d(const Manifest &m);
// SDL games with an app-owned AppCompat front end can redirect from their
// immersive entry point to a panel before opening their own XR session.
enum class ViewMode { none, embedded, sdl_menu };
ViewMode view_mode(const fs::path &apk, std::string_view package);
// Whether the app's code draws Android views, so even an immersive app needs
// AOSP's View stack (layoutlib, docs/design/layoutlib.md): it bundles Jetpack
// Compose UI, or classes in its own package (the manifest package's first two
// segments) or a Presentation subclass's package extend android.view.View
// or an android.widget class, as 4XVR's
// menus extend LinearLayout and render into VR textures. Engine games define
// their views in the engine's packages, if at all.
inline bool uses_android_views(const fs::path &apk, std::string_view package) {
  return view_mode(apk, package) != ViewMode::none;
}
Manifest read_apk(std::span<const std::uint8_t> apk);  // an APK in memory
// Give a player's copy of the app resource table its installed namespace.
// Keep compiled IDs intact and the original name available for string lookups.
class Archive;
std::vector<std::uint8_t> player_resources(const Archive &apk, std::string_view player);
// resources.arsc lookups as Android resolves them for an en-US device. Both
// follow references and return an empty string for missing or odd entries.
std::string resource_string(std::span<const std::uint8_t> arsc, std::uint32_t id);
std::string resource_file(std::span<const std::uint8_t> arsc, std::uint32_t id);  // highest-density PNG/JPEG/WebP
// How the home screen presents an app: its label, banner and icon image bytes,
// each empty when the APK declares none.
struct Presentation {
  std::string label;
  std::vector<std::uint8_t> banner, icon;
};
Presentation read_presentation(const fs::path &apk);
}  // namespace venture::android
