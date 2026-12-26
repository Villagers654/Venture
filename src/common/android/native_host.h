#pragma once
// How a Quest game runs on another headset's own Android (a native host):
// the game's code runs natively under the device's ART and the device keeps
// its OpenXR runtime, input, keyboard, audio and passthrough. Venture supplies
// only what is Meta-specific and missing there. See docs/design/native-headsets.md.
//
// Everything here is decided from capabilities: what the APK contains and
// what the headset reports about itself. Shell launch tags may also come
// from the device's documented Android contract when discovery is incomplete.
#include "common/android/manifest.h"
#include "common/paths.h"

#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace venture::android::native_host {
// What an APK brings that decides how it runs on a native host.
struct ApkProfile {
  std::string package;
  std::int32_t min_sdk = 0, target_sdk = 0;
  // ABI -> the native libraries (file names) of its lib/<abi>/ slice.
  std::map<std::string, std::vector<std::string>> slices;
  // Categories of the MAIN intent filters on real <activity> elements, and on
  // <activity-alias> elements (which some shells do not start), sorted.
  std::vector<std::string> activity_categories, alias_categories;
  std::vector<std::string> required_features, native_libraries;
  std::vector<std::string> permissions;  // what the manifest asks (<uses-permission>)
  // ABI -> libraries of that slice that are Meta's platform loader under
  // another name (an SDK's renamed copy), found by what they export.
  std::map<std::string, std::vector<std::string>> platform_copies;
  bool horizon_platform = false;
  bool needs_horizon_audio = false;  // ARM64 Meta Spatial SDK requires Horizon OS spatial audio at load time
};
ApkProfile profile(const Manifest& manifest, std::span<const std::string> entry_names);
ApkProfile profile(const fs::path& apk);

// An installed app that offers OpenXR API layers to the games Venture adapts:
// a service for the action Khronos reserves for API layers and their
// components (kApiLayerService), with each layer's standard manifest where a
// loader reads it inside an APK (kImplicitLayers) and its library, named by a
// bare file name, in the APK's lib/<abi>/.
inline constexpr std::string_view kApiLayerService = "org.khronos.openxr.OpenXRApiLayerService";
inline constexpr std::string_view kImplicitLayers = "assets/openxr/1/api_layers/implicit.d/";
struct LayerProvider {
  std::string package, version;  // its versionName
  std::int64_t updated = 0;      // when Android last installed or updated it (ms): then the games are adapted again
  fs::path apk;
  // Approval is for this installation only. An updated app can supply different native code.
  std::string key() const { return package + ":" + std::to_string(updated); }
};
using LayerApprovals = std::set<std::string>;

// What the headset reports about itself, probed on the device by Venture's
// companion (Build.SUPPORTED_ABIS, SDK_INT, the runtime's negotiated version
// and xrEnumerateInstanceExtensionProperties, its installed services).
struct HostProfile {
  std::vector<std::string> abis;  // preferred first
  std::int32_t android_api = 0;
  std::uint32_t xr_api_major = 1, xr_api_minor = 0;  // highest version the runtime accepts
  std::map<std::string, std::uint32_t> xr_extensions;
  bool vrapi = false;             // the device has a VrApi implementation (Meta's runtime stack)
  bool platform_service = false;  // the device has the Oculus Platform service
  // A headset its games already know by its own make and model (Pico, Pimax:
  // the vendors complete_launch_markers knows), where they ran before Venture
  // presented another headset to them (presents_headset).
  bool own_identity = false;
  bool pico = false;  // confirmed by the device, not by another app's intent filters
  // Manifest markers the device's shell needs to start an app in VR: intent
  // categories on the launch activity, and <application> meta-data.
  std::vector<std::string> launch_categories;
  std::vector<std::pair<std::string, std::string>> launch_metadata;
  // For each of its ABIs that has one, the library the device's system-wide
  // runtime manifest names (system_runtime_libraries): a game's loader opens
  // the one for the game's ABI.
  std::map<std::string, std::string> xr_system_libraries;
  // Of xr_permission_names(), the ones the device defines (Android XR's).
  std::vector<std::string> xr_permissions;
  std::vector<LayerProvider> layer_providers;
  LayerApprovals approved_layers;
  std::vector<LayerProvider> enabled_layers() const;
};

// The XR permissions a Quest game's Meta permissions stand for on another
// headset's Android, which knows only its own (Android XR: developer.android.com
// /develop/xr/permissions and /develop/xr/openxr/extensions; Meta's Horizon OS
// docs for what each of its own grants). Of `requested`, each Meta permission
// with a counterpart gives those of its counterparts in `defined`, once each, in
// the table's order. Meta's with none (cloud anchor sharing, the boundary,
// colocation, render models) give nothing; on a phone `defined` is empty.
std::vector<std::string> xr_permissions(std::span<const std::string> requested, std::span<const std::string> defined);
// Every Android permission the table can give: what a headset is asked whether it defines.
std::vector<std::string_view> xr_permission_names();
// What a game asks as it starts, with Android's prompt: of the XR permissions
// Venture added to it (Plan::xr_permissions), those it does not hold
// (`not_granted`) and that were not asked before (`asked`, kept per game).
// Each is asked once: a denial stands, as it does for the game's own.
std::vector<std::string> xr_permissions_to_ask(std::span<const std::string> added,
                                               std::span<const std::string> not_granted,
                                               std::span<const std::string> asked);

// The runtime library named by the system-wide runtime manifest the Khronos
// Android loader built for `abi` falls back to when no runtime broker answers:
// in /product, /odm, /oem, /vendor and /system (under `root`), the first of
// etc/openxr/1/active_runtime.<abi>.json and etc/openxr/1/active_runtime.json,
// in the loader's order (PlatformGetGlobalRuntimeFileName). Empty when there is
// none. Android's linker opens such a system library in an app only when the
// app's manifest declares it (<uses-native-library>), as Android XR's runtime
// requires.
std::string system_runtime_library(std::string_view abi, const fs::path& root = "/");
// system_runtime_library for each of `abis`, those that have one.
std::map<std::string, std::string> system_runtime_libraries(std::span<const std::string> abis,
                                                            const fs::path& root = "/");

// Whether a game's process presents the headset it runs as in android.os.Build
// (game/PlatformInit.java), from the game's choice (Settings::Emulated::identity):
// "headset" yes, "device" no. Empty is automatic: yes on a device without VrApi
// and without an identity of its own (Android XR, where Unreal picks a Quest
// title's Vulkan profile by make and model, and phones); a Pico or a Pimax keeps
// its own, which its games ran with. A Meta headset reports itself either way.
bool presents_headset(const HostProfile& host, std::string_view identity);

// A new headset can have no immersive apps visible to PackageManager.
// Fill gaps in launch tags only. Hardware and runtime capabilities are probed.
void complete_launch_markers(HostProfile& host, std::string_view manufacturer,
                             std::string_view brand, std::string_view model);

enum class Execution {
  native,          // the game's own slice runs on the device's CPU
  translated_a32,  // an ARM32-only game on an AArch64-only CPU: Venture's A32 translator
  unsupported,
};
// A game library Venture's build stands in for on this host.
enum class Supply {
  vrapi,          // VrApi on the device's OpenXR runtime
  openxr_loader,  // the Khronos Android loader, which finds the device's runtime
  platform,       // the Oculus Platform SDK on Venture's Meta session
  // A renamed copy of the platform loader: an alias that loads Venture's
  // platform loader, so the game has one Platform instance however it names it.
  platform_alias,
  vrintegration,  // legacy thread scheduling hints
};
struct Replacement {
  std::string library;  // file name in the installed slice
  Supply with;
};
struct Plan {
  Execution execution = Execution::unsupported;
  std::string abi;  // the slice installed; empty for a game without native code
  std::vector<Replacement> replace;
  // Opt older APKs into the host's minimum target and its stricter
  // permission model. Never lower the game's target or change minSdk.
  std::int32_t raise_target_sdk = 0;
  bool quest_layer = false;  // Venture's implicit OpenXR API layer is added
  // Quest extensions the device's runtime lacks that the layer answers.
  std::vector<std::string> layer_extensions;
  bool pico_scene = false;  // game requested scene access and the host supplies a native scene provider
  bool lower_api_version = false;  // the runtime accepts only OpenXR 1.0: the layer serves 1.1 games on it
  bool meta_java = false;          // Meta's Java classes (horizonos/metavr Build, com.oculus.*) are added
  // The platform loader is Venture's: the manifest declares its start-up
  // provider, lets the game see and call the Venture app, and use the network.
  bool platform_broker = false;
  bool horizon_audio_fallback = false;  // supply the missing library and report spatial audio unavailable
  // System libraries the manifest declares (<uses-native-library>, not
  // required) so the game's loader may open the device's OpenXR runtime.
  std::vector<std::string> native_libraries;
  // The headset's own XR permissions for the Meta ones the game asks
  // (xr_permissions) that the game does not declare already: Venture declares
  // them, and asks them once when the game starts (xr_permissions_to_ask).
  // One the game declares itself is the game's to ask.
  std::vector<std::string> xr_permissions;
  // Eligible games track the approved providers even when the selection is empty.
  // Venture's own layer is independent of these approvals.
  bool takes_layers = false;
  std::vector<LayerProvider> layer_providers;
  bool supplies_vrapi() const;
  bool supplies_xr_loader() const;
  std::vector<std::string> add_categories;
  std::vector<std::pair<std::string, std::string>> set_metadata;
  std::vector<std::string> blockers;  // why it cannot run; empty when it can
};
Plan plan(const ApkProfile& apk, const HostProfile& host);

// Applies a plan's manifest edits to a compiled AndroidManifest.xml before the
// system installs the game: its categories go on the launch activity's MAIN
// filter (prefer an immersive filter, then another MAIN activity or alias),
// and its <application> meta-data is set. With platform_broker, the
// Platform start-up provider, a <queries> entry for the Venture app and the
// INTERNET permission are added. When Venture supplies the Khronos loader
// (VrApi or libopenxr_loader.so), the runtime brokers are queried and the
// OpenXR permissions requested. VrApi clients can look up Venture as their
// runtime package independently of the networked Platform API. Throws when
// the manifest has no activity to launch.
std::vector<std::uint8_t> adapt_manifest(std::span<const std::uint8_t> xml, const Plan& plan);

// The Android 11+ player has its own application ID and private storage.
// Its only exported components require the launcher's signature permission.
bool use_player(const HostProfile& host);
std::vector<std::uint8_t> player_manifest(std::span<const std::uint8_t> shell,
                                          std::span<const std::uint8_t> original,
                                          Plan plan, const std::string& player,
                                          const Manifest& title, bool has_resources);

// Names the adapted game and the Venture app share.
inline constexpr std::string_view kVenturePackage = "org.venture_emu.venture";
inline constexpr std::string_view kPlatformProvider = "org.venture_emu.game.PlatformInit";
inline constexpr std::string_view kPlatformXrProvider = "org.venture_emu.game.PlatformInit$WithXr";
inline constexpr std::string_view kSettingsProvider = "org.venture_emu.game.PlatformInit$SettingsOnly";
inline constexpr std::string_view kPlatformOpenXrProvider = "org.venture_emu.game.PlatformInit$WithOpenXr";
inline constexpr std::string_view kOpenXrProvider = "org.venture_emu.game.PlatformInit$OpenXrOnly";
inline constexpr std::string_view kPlatformLoader = "libovrplatformloader.so";
inline constexpr std::string_view kHorizonAudio = "libhzos.meta.so";
// The Khronos Android loader's runtime brokers and permissions (OpenXR
// loader specification, Android): a game whose loader Venture supplies
// declares them.
inline constexpr std::string_view kRuntimeBroker = "org.khronos.openxr.runtime_broker";
inline constexpr std::string_view kSystemRuntimeBroker = "org.khronos.openxr.system_runtime_broker";
inline constexpr std::string_view kRuntimeBrokers =
    "org.khronos.openxr.runtime_broker;org.khronos.openxr.system_runtime_broker";
// The actions Khronos reserves for a runtime's and an API layer's service: their client side in the game (Monado's)
// finds and binds its own package by them.
inline constexpr std::string_view kRuntimeService = "org.khronos.openxr.OpenXRRuntimeService";
inline constexpr std::string_view kLayerService = "org.khronos.openxr.OpenXRApiLayerService";
inline constexpr std::string_view kOpenXrPermission = "org.khronos.openxr.permission.OPENXR";
inline constexpr std::string_view kOpenXrSystemPermission = "org.khronos.openxr.permission.OPENXR_SYSTEM";
// Whether a library's exports make it Meta's platform loader.
bool is_platform_loader(std::span<const std::string> exports);
}  // namespace venture::android::native_host
