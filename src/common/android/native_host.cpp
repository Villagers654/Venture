#include "common/android/native_host.h"

#include "common/android/archive.h"
#include "common/android/axml.h"
#include "common/android/elf.h"
#include "common/android/pico_hands.h"
#include "common/android/pico_scene.h"
#include "common/android/pico_surface.h"
#include "common/quest_xr_surface.h"

#include <algorithm>
#include <array>
#include <set>
#include <stdexcept>
#include <string_view>

namespace venture::android::native_host {
namespace {
constexpr std::string_view kArm64 = "arm64-v8a", kArm32 = "armeabi-v7a";

// Keep the plan in sync with what the Android loader will find in the APK.
constexpr std::pair<std::string_view, std::uint32_t> kLayerExtensions[] = {
#include "quest_layer/extensions.inc"
};

// Game libraries by the file names Meta's SDKs ship them under. A copy under
// another name (an SDK's renamed platform loader) is recognised by its exports
// (ApkProfile::platform_copies).
struct Library {
  std::string_view name;
  Supply supply;
};
constexpr Library kMetaLibraries[]{
    {"libvrapi.so", Supply::vrapi},
    {"libvrintegrationloader.so", Supply::vrintegration},
    {"libopenxr_loader.so", Supply::openxr_loader},
    {"libovrplatformloader.so", Supply::platform},
    {"libovrplatform.so", Supply::platform},
};
// Present when the game drives VR through OpenXR or VrApi.
constexpr std::string_view kXrLibraries[]{"libvrapi.so", "libopenxr_loader.so", "libOVRPlugin.so"};

bool contains(const std::vector<std::string>& list, std::string_view value) {
  return std::ranges::find(list, value) != list.end();
}
}  // namespace

ApkProfile profile(const Manifest& manifest, std::span<const std::string> entry_names) {
  ApkProfile out;
  out.package = manifest.package;
  out.horizon_platform = manifest.horizon_platform;
  out.min_sdk = manifest.min_sdk;
  out.target_sdk = manifest.target_sdk;
  out.required_features = manifest.required_features;
  out.native_libraries = manifest.native_libraries;
  out.permissions = manifest.permissions;
  std::set<std::string> activity, alias;
  for (const auto& filter : manifest.launch_filters)
    (filter.alias ? alias : activity).insert(filter.categories.begin(), filter.categories.end());
  out.activity_categories.assign(activity.begin(), activity.end());
  out.alias_categories.assign(alias.begin(), alias.end());
  // lib/<abi>/<name>.so, directly in the slice: the installer extracts nothing deeper.
  for (std::string_view entry : entry_names) {
    if (!entry.starts_with("lib/")) continue;
    entry.remove_prefix(4);
    const auto slash = entry.find('/');
    if (slash == 0 || slash == std::string_view::npos) continue;
    const auto abi = entry.substr(0, slash), name = entry.substr(slash + 1);
    if (name.empty() || name.find('/') != std::string_view::npos || !name.ends_with(".so")) continue;
    out.slices[std::string(abi)].emplace_back(name);
  }
  for (auto& [abi, libraries] : out.slices) std::ranges::sort(libraries);
  return out;
}

bool is_platform_loader(std::span<const std::string> exports) {
  return std::ranges::any_of(exports, [](const std::string& name) {
    return name == "ovr_PlatformInitializeAndroid" || name == "ovr_PlatformInitializeAndroidAsynchronous";
  });
}

ApkProfile profile(const fs::path& apk) {
  Archive archive(apk);
  std::vector<std::string> names;
  names.reserve(archive.entries().size());
  for (const auto& entry : archive.entries()) names.push_back(entry.name);
  auto out = profile(read_apk(apk), names);
  // A platform loader is a few MB; engines are far larger and never one.
  constexpr std::uint64_t kLoaderLimit = 16 << 20;
  for (const auto& [abi, libraries] : out.slices)
    for (const auto& library : libraries) {
      if (std::ranges::any_of(kMetaLibraries, [&](const Library& l) { return l.name == library; })) continue;
      const auto* entry = archive.find("lib/" + abi + "/" + library);
      if (!entry || entry->size > kLoaderLimit) continue;
      const auto bytes = archive.read(*entry, kLoaderLimit);
      if (abi == kArm64 && library == "libMetaSpatialSDKSpatialAudio.so")
        out.needs_horizon_audio = elf::needs(bytes, kHorizonAudio);
      if (is_platform_loader(elf::exports(bytes))) out.platform_copies[abi].push_back(library);
    }
  return out;
}

void complete_launch_markers(HostProfile& host, std::string_view manufacturer,
                             std::string_view brand, std::string_view model) {
  // Match a complete vendor word, avoiding unrelated model names.
  const auto matches = [&](std::string_view vendor) {
    for (auto id : {manufacturer, brand, model}) {
      id = id.substr(0, id.find_first_of(" -_"));
      if (id.size() != vendor.size()) continue;
      if (std::ranges::equal(id, vendor, [](char a, char b) {
            return (a >= 'A' && a <= 'Z' ? a + ('a' - 'A') : a) == b;
          })) return true;
    }
    return false;
  };
  auto category = [&](const char* tag) {
    if (!contains(host.launch_categories, tag)) host.launch_categories.emplace_back(tag);
  };
  auto metadata = [&](const char* key) {
    if (std::ranges::none_of(host.launch_metadata, [&](const auto& pair) { return pair.first == key; }))
      host.launch_metadata.emplace_back(key, "vr");
  };
  if (matches("pico")) {
    host.own_identity = true;
    host.pico = true;
    category("com.picovr.intent.category.VR");
    category("org.khronos.openxr.intent.category.IMMERSIVE_HMD");
    metadata("pvr.app.type");
  } else if (matches("pimax")) {
    host.own_identity = true;
    metadata("com.pimax.vr.application.mode");
  }
}

bool presents_headset(const HostProfile& host, std::string_view identity) {
  if (host.vrapi || identity == "device") return false;
  return identity == "headset" || !host.own_identity;
}

std::string system_runtime_library(std::string_view abi, const fs::path& root) {
  for (const char* partition : {"product", "odm", "oem", "vendor", "system"})
    for (const auto& name : {"active_runtime." + std::string(abi) + ".json", std::string("active_runtime.json")}) {
      const auto file = root / partition / "etc/openxr/1" / name;
      std::error_code error;
      if (!fs::exists(file, error)) continue;
      // The loader stops at the first manifest it finds, readable or not.
      Json manifest;
      try {
        manifest = paths::read_json(file);
      } catch (const std::exception&) {
        return {};
      }
      const auto& library = field(field(manifest, "runtime"), "library_path");
      return library.is_string() ? fs::path(library.get<std::string>()).filename().string() : std::string();
    }
  return {};
}

std::map<std::string, std::string> system_runtime_libraries(std::span<const std::string> abis, const fs::path& root) {
  std::map<std::string, std::string> out;
  for (const auto& abi : abis)
    if (auto library = system_runtime_library(abi, root); !library.empty()) out.emplace(abi, std::move(library));
  return out;
}

namespace {
// Meta's permission and what it stands for on Android XR. Hand tracking's joints and mesh need HAND_TRACKING (pinch,
// poke, aim and grip do not); eye tracking's gaze and foveation need EYE_TRACKING_FINE, its coarse pose
// EYE_TRACKING_COARSE; the body's permission has two names, the docs' android.permission.BODY_TRACKING and the one the
// platform defines and Google's Unity package asks, com.android.extensions.xr.BODY_TRACKING: whichever the headset
// defines. Scene data takes SCENE_UNDERSTANDING_COARSE (planes, anchors, raycasts) and _FINE (depth, meshing); anchors
// alone the coarse one.
struct XrPermission {
  std::string_view meta;
  std::array<std::string_view, 2> android;
};
constexpr XrPermission kXrPermissions[] = {
    {"com.oculus.permission.HAND_TRACKING", {"android.permission.HAND_TRACKING"}},
    {"com.oculus.permission.EYE_TRACKING",
     {"android.permission.EYE_TRACKING_FINE", "android.permission.EYE_TRACKING_COARSE"}},
    {"com.oculus.permission.FACE_TRACKING", {"android.permission.FACE_TRACKING"}},
    {"com.oculus.permission.BODY_TRACKING",
     {"com.android.extensions.xr.BODY_TRACKING", "android.permission.BODY_TRACKING"}},
    {"com.oculus.permission.USE_SCENE",
     {"android.permission.SCENE_UNDERSTANDING_COARSE", "android.permission.SCENE_UNDERSTANDING_FINE"}},
    {"com.oculus.permission.USE_ANCHOR_API", {"android.permission.SCENE_UNDERSTANDING_COARSE"}},
};
}  // namespace

std::vector<std::string> xr_permissions(std::span<const std::string> requested, std::span<const std::string> defined) {
  std::vector<std::string> out;
  for (const auto& entry : kXrPermissions) {
    if (std::ranges::find(requested, entry.meta) == requested.end()) continue;
    for (const auto name : entry.android)
      if (!name.empty() && std::ranges::find(defined, name) != defined.end() &&
          std::ranges::find(out, name) == out.end())
        out.emplace_back(name);
  }
  return out;
}

std::vector<std::string_view> xr_permission_names() {
  std::vector<std::string_view> out;
  for (const auto& entry : kXrPermissions)
    for (const auto name : entry.android)
      if (!name.empty() && std::ranges::find(out, name) == out.end()) out.push_back(name);
  out.push_back(pico_scene::permission);
  return out;
}

std::vector<std::string> xr_permissions_to_ask(std::span<const std::string> added,
                                               std::span<const std::string> not_granted,
                                               std::span<const std::string> asked) {
  std::vector<std::string> out;
  for (const auto& name : added)
    if (std::ranges::find(not_granted, name) != not_granted.end() && std::ranges::find(asked, name) == asked.end())
      out.push_back(name);
  return out;
}

std::vector<LayerProvider> HostProfile::enabled_layers() const {
  std::vector<LayerProvider> out;
  if (!vrapi)
    for (const auto& p : layer_providers)
      if (!p.package.empty() && p.updated > 0 && approved_layers.contains(p.key())) out.push_back(p);
  return out;
}

Plan plan(const ApkProfile& apk, const HostProfile& host) {
  Plan out;
  out.xr_permissions = xr_permissions(apk.permissions, host.xr_permissions);
  std::erase_if(out.xr_permissions, [&](const std::string& name) { return contains(apk.permissions, name); });
  if (host.android_api > 0 && apk.min_sdk > host.android_api)
    out.blockers.push_back("The game needs Android API " + std::to_string(apk.min_sdk) + "; the headset has " +
                           std::to_string(host.android_api) + ".");

  // Android 14 requires target 23, Android 15 requires target 24. The
  // adapted game must use runtime permissions, even on its first install.
  const auto minimum_target = host.android_api >= 35 ? 24 : host.android_api >= 34 ? 23 : 0;
  if (apk.target_sdk > 0 && apk.target_sdk < minimum_target)
    out.raise_target_sdk = minimum_target;

  // The device's preferred ABI that the game ships wins. An ARM32-only game on
  // a CPU without AArch32 runs through Venture's translator instead.
  if (apk.slices.empty()) {
    out.execution = Execution::native;
  } else {
    for (const auto& abi : host.abis)
      if (apk.slices.contains(abi)) {
        out.execution = Execution::native;
        out.abi = abi;
        break;
      }
    if (out.execution == Execution::unsupported && apk.slices.contains(std::string(kArm32)) &&
        contains(host.abis, kArm64)) {
      out.execution = Execution::translated_a32;
      out.abi = kArm32;
    }
    if (out.execution == Execution::unsupported) {
      std::string shipped;
      for (const auto& [abi, libraries] : apk.slices) shipped += (shipped.empty() ? "" : ", ") + abi;
      out.blockers.push_back("The game ships native code only for " + shipped +
                             ", which this headset's CPU cannot run.");
    }
  }

  static const std::vector<std::string> none;
  const auto slice = apk.slices.find(out.abi);
  const auto& libraries = slice != apk.slices.end() ? slice->second : none;
  // Android resolves the SDK's audio library before it can choose a non-spatial output.
  // Keep device and bundled implementations authoritative.
  out.horizon_audio_fallback = apk.needs_horizon_audio && out.abi == kArm64 && !host.vrapi &&
      !host.platform_service && !contains(libraries, kHorizonAudio) &&
      (contains(host.launch_categories, "com.picovr.intent.category.VR") ||
       host.xr_extensions.contains("XR_BD_controller_interaction"));
  const bool xr = std::ranges::any_of(kXrLibraries, [&](auto name) { return contains(libraries, name); });
  // The game's loader opens the device's runtime in the game's own process,
  // where Android allows a system library only when the manifest declares it:
  // the one the manifest for the game's ABI names (a 32-bit game on a device
  // with both gets the 32-bit runtime's).
  // The player has its own manifest. A declaration that already existed in
  // the game does not give the player access to that runtime.
  if (const auto library = host.xr_system_libraries.find(out.abi);
      xr && library != host.xr_system_libraries.end() &&
      ((use_player(host) && out.abi == kArm64) || !contains(apk.native_libraries, library->second)))
    out.native_libraries.push_back(library->second);

  // Meta's libraries stand in for services a Meta headset provides; replace
  // only those the device does not provide itself.
  for (const auto& library : kMetaLibraries) {
    if (!contains(libraries, library.name)) continue;
    const bool provided = library.supply == Supply::platform ? host.platform_service : host.vrapi;
    if (!provided) out.replace.push_back({std::string(library.name), library.supply});
  }
  if (!host.platform_service)
    if (const auto copies = apk.platform_copies.find(out.abi); copies != apk.platform_copies.end())
      for (const auto& copy : copies->second) out.replace.push_back({copy, Supply::platform_alias});
  // A Java-only Horizon client can need the broker even with no legacy
  // Platform SDK in the APK. Both front ends share one verified session.
  out.platform_broker = (apk.horizon_platform && !host.platform_service) ||
      std::ranges::any_of(out.replace, [](const Replacement& r) {
        return r.with == Supply::platform || r.with == Supply::platform_alias;
      });
  out.meta_java = !host.vrapi || out.platform_broker;  // Meta's Java classes come with its VR OS

  if (xr) {
    if (!host.xr_extensions.contains("XR_KHR_opengl_es_enable") &&
        !host.xr_extensions.contains("XR_KHR_vulkan_enable") &&
        !host.xr_extensions.contains("XR_KHR_vulkan_enable2"))
      out.blockers.push_back("The headset's OpenXR runtime offers neither OpenGL ES nor Vulkan rendering.");
    // Only the layer can supply extensions on a native host. The PC bridge
    // implements additional features that are absent from the APK.
    for (const auto& [name, version] : kLayerExtensions) {
      // Both native ABIs run the layer directly. Only an A32 game
      // translated to A64 needs the PC bridge's structure adapters.
      if (out.execution == Execution::translated_a32) {
        const auto* extension = quest_xr::find(name);
        if (!extension || extension->isa == quest_xr::Isa::a64) continue;
      }
      if (!host.xr_extensions.contains(std::string(name))) out.layer_extensions.emplace_back(name);
    }
    const auto has = [&](const char* name) { return host.xr_extensions.contains(name); };
    if (out.execution == Execution::native && out.supplies_xr_loader()) {
      if (pico_surface::supported(has)) out.layer_extensions.emplace_back(pico_surface::extension);
      // Keep controller games on their existing input path. Only add
      // geometry and aiming to a required, native hand-tracking source.
      if (contains(apk.required_features, "oculus.software.handtracking") && pico_hands::supported(has))
        for (const auto& extension : pico_hands::extensions)
          if (!has(extension.name)) out.layer_extensions.emplace_back(extension.name);
    }
    // A local anchor alone doesn't require access to the user's room.
    // Ask only where the app declared scene access, the headset defines
    // the permission, and the game will run with our layer on that host.
    const bool declared = contains(apk.permissions, pico_scene::permission);
    if (out.execution == Execution::native && out.supplies_xr_loader() &&
        (declared || contains(apk.permissions, "com.oculus.permission.USE_SCENE")) &&
        contains(host.xr_permissions, pico_scene::permission) &&
        pico_scene::supported(has)) {
      out.pico_scene = true;
      if (!declared) out.xr_permissions.emplace_back(pico_scene::permission);
      for (const auto& extension : pico_scene::extensions)
        if (extension.name != pico_scene::mesh || host.xr_extensions.contains(pico_scene::mesh_provider))
          out.layer_extensions.emplace_back(extension.name);
    }
    out.lower_api_version = host.xr_api_major == 1 && host.xr_api_minor == 0;
    out.quest_layer = !out.layer_extensions.empty() || out.lower_api_version;
    // A device that is not Meta's may lack what the game expects of a Quest,
    // such as its controllers; the layers installed apps offer for that join.
    out.takes_layers = !host.vrapi;
    if (out.takes_layers) out.layer_providers = host.enabled_layers();
  }

  // The device's shell starts what its own VR apps declare. Aliases do not
  // count: some shells start only real activities.
  for (const auto& category : host.launch_categories)
    if (!contains(apk.activity_categories, category) && !contains(out.add_categories, category))
      out.add_categories.push_back(category);
  out.set_metadata = host.launch_metadata;
  // Venture's start-up code (game/PlatformInit.java) asks them: a game it adds
  // none to would declare them and never ask.
  if (!out.platform_broker && !out.supplies_xr_loader()) out.xr_permissions.clear();
  return out;
}

namespace {
constexpr std::uint32_t kNameId = 0x01010003, kValueId = 0x01010024, kTargetActivityId = 0x01010202,
                        kExportedId = 0x01010010, kAuthoritiesId = 0x01010018, kInitOrderId = 0x0101001a,
                        kProcessId = 0x01010011, kEnabledId = 0x0101000e, kHasCodeId = 0x0101000c,
                        kRequiredId = 0x0101028e;

std::string attribute_text(const axml::Node& node, std::uint32_t id, std::string_view name) {
  const auto* a = node.attribute(id, name);
  if (!a && id) a = node.attribute(0, name);  // shrunk manifests keep IDs; hand-made ones may keep names
  return a ? axml::text(*a) : std::string();
}
// "com.x.y.Main" from "com.x.y.Main", ".Main" or "Main" in package com.x.y.
std::string class_name(std::string name, const std::string& package) {
  if (name.starts_with(".")) return package + name;
  if (name.find('.') == std::string::npos) return package + "." + name;
  return name;
}
bool is_main_filter(const axml::Node& filter) {
  if (filter.text || filter.name != "intent-filter") return false;
  for (const auto& child : filter.children)
    if (!child.text && child.name == "action" && attribute_text(child, kNameId, "name") == "android.intent.action.MAIN")
      return true;
  return false;
}

// A panel and an immersive activity may both have MAIN filters. An alias
// can be the only public entry to a private VR activity. Its target, not
// the alias, specifies which process Android starts.
struct Launch {
  axml::Node* activity = nullptr;
  axml::Node* filter = nullptr;
  axml::Node* alias = nullptr;
};

Launch game_launch(axml::Node& application, const std::string& package) {
  Launch best;
  int rank = 0;
  for (auto& component : application.children) {
    const bool alias = component.name == "activity-alias";
    if (component.text || (!alias && component.name != "activity")) continue;
    const auto off = [&](std::uint32_t id, std::string_view name) {
      const auto* a = component.attribute(id, name);
      return a && a->type == axml::kBoolean && !a->data;
    };
    if (off(kEnabledId, "enabled") || off(kExportedId, "exported")) continue;
    for (auto& filter : component.children) {
      if (!is_main_filter(filter)) continue;
      int priority = 1;
      for (const auto& c : filter.children) {
        if (c.text || c.name != "category") continue;
        const auto name = attribute_text(c, kNameId, "name");
        if (name == "com.oculus.intent.category.VR" || name == "com.picovr.intent.category.VR" ||
            name == "org.khronos.openxr.intent.category.IMMERSIVE_HMD") {
          priority = 3;
          break;
        }
        if (name == "android.intent.category.LAUNCHER") priority = 2;
      }
      // Among equally suitable entries prefer a real activity.
      const auto score = 2 * priority + !alias;
      if (score <= rank) continue;
      auto* activity = &component;
      if (alias) {
        const auto target = class_name(attribute_text(component, kTargetActivityId, "targetActivity"), package);
        const auto it = std::ranges::find_if(application.children, [&](const axml::Node& child) {
          return !child.text && child.name == "activity" &&
                 class_name(attribute_text(child, kNameId, "name"), package) == target;
        });
        if (it == application.children.end()) continue;
        activity = &*it;
      }
      rank = score;
      best = {activity, &filter, alias ? &component : nullptr};
      // Some shells only see real activities. Give an already public
      // target its own filter, but never expose a private target or add
      // its first filter without android:exported (invalid on target 31+).
      if (alias) {
        const auto* exported = activity->attribute(kExportedId, "exported");
        if (exported ? exported->type == axml::kBoolean && exported->data
                     : std::ranges::any_of(activity->children, [](const axml::Node& child) {
                         return !child.text && child.name == "intent-filter";
                       }))
          best.filter = nullptr;
      }
    }
  }
  return best;
}

axml::Node named(std::string tag, std::string name) {
  axml::Node node{.name = std::move(tag)};
  node.set(kNameId, "name", std::move(name));
  return node;
}
}  // namespace

bool Plan::supplies_vrapi() const {
  return std::ranges::any_of(replace, [](const Replacement& r) { return r.with == Supply::vrapi; });
}

bool Plan::supplies_xr_loader() const {
  return std::ranges::any_of(replace, [](const Replacement& r) {
    return r.with == Supply::vrapi || r.with == Supply::openxr_loader;
  });
}

std::vector<std::uint8_t> adapt_manifest(std::span<const std::uint8_t> xml, const Plan& plan) {
  auto document = axml::parse(xml);
  auto& root = document.root;
  const auto package = attribute_text(root, 0, "package");
  if (plan.raise_target_sdk) {
    constexpr std::uint32_t target_sdk = 0x01010270;
    for (auto& child : root.children) {
      if (child.text || child.name != "uses-sdk") continue;
      const auto id = child.attribute(target_sdk, "targetSdkVersion") ? target_sdk : 0u;
      child.set_value(id, "targetSdkVersion", axml::kIntDec, std::uint32_t(plan.raise_target_sdk));
    }
  }
  if (plan.platform_broker) {
    // Resolve the client from the adapted package, including on a test
    // headset that could otherwise put the OS implementation first.
    std::erase_if(root.children, [](const axml::Node& node) {
      return node.name == "uses-horizonos-supplement" &&
             attribute_text(node, kNameId, "name") == "horizonos-supplement-hzplatformclientcore";
    });
  }
  axml::Node* application = nullptr;
  for (auto& child : root.children)
    if (!child.text && child.name == "application") {
      application = &child;
      break;
    }
  if (!application) throw std::runtime_error("The APK manifest has no application.");

  auto [activity, filter, alias] = game_launch(*application, package);
  const auto process = activity ? attribute_text(*activity, kProcessId, "process") : std::string();
  if (!plan.add_categories.empty()) {
    if (!activity) throw std::runtime_error("The APK manifest has no activity to launch.");
    if (!filter) {
      auto& added = activity->children.emplace_back(axml::Node{.name = "intent-filter"});
      added.children.push_back(named("action", "android.intent.action.MAIN"));
      filter = &added;
    }
    for (const auto& category : plan.add_categories) {
      const bool present = std::ranges::any_of(filter->children, [&](const axml::Node& c) {
        return !c.text && c.name == "category" && attribute_text(c, kNameId, "name") == category;
      });
      if (!present) filter->children.push_back(named("category", category));
    }
  }

  // NativeActivity reads ActivityInfo for the component in the intent.
  // An alias has its own meta-data bundle. Without the target's native
  // entry point Android falls back to libmain.so / ANativeActivity_onCreate.
  if (alias) {
    for (const auto& entry : activity->children) {
      if (entry.text || entry.name != "meta-data") continue;
      const auto key = attribute_text(entry, kNameId, "name");
      if (key != "android.app.lib_name" && key != "android.app.func_name") continue;
      if (std::ranges::none_of(alias->children, [&](const axml::Node& c) {
            return !c.text && c.name == "meta-data" && attribute_text(c, kNameId, "name") == key;
          }))
        alias->children.push_back(entry);
    }
  }

  // The Khronos Android loader Venture supplies (as libopenxr_loader.so or
  // inside libvrapi.so) finds the runtime through the runtime broker's content
  // provider, which Android 11 hides unless the game declares it.
  const bool khronos_loader = plan.supplies_xr_loader();
  if (plan.platform_broker || khronos_loader) {
    // A native-only game can tell Android to skip classes.dex. The new
    // startup provider must be loadable before Android creates the activity.
    if (application->attribute(kHasCodeId, "hasCode"))
      application->set_value(kHasCodeId, "hasCode", axml::kBoolean, 0xffffffffu);

    auto has = [](const axml::Node& parent, std::string_view tag, std::string_view name) {
      return std::ranges::any_of(parent.children, [&](const axml::Node& c) {
        return !c.text && c.name == tag && attribute_text(c, kNameId, "name") == name;
      });
    };
    auto queried = [&](auto&& match) {
      return std::ranges::any_of(root.children, [&](const axml::Node& c) {
        return !c.text && c.name == "queries" && std::ranges::any_of(c.children, match);
      });
    };
    // Elements before <application>, where aapt puts them.
    std::vector<axml::Node> before;
    auto permission = [&](std::string_view name) {
      if (!has(root, "uses-permission", name)) before.push_back(named("uses-permission", std::string(name)));
    };
    axml::Node queries{.name = "queries"};
    if (plan.platform_broker) permission("android.permission.INTERNET");
    if (plan.platform_broker || plan.supplies_vrapi()) {
      // The Platform broker binds the app. Unity's Gear VR provider
      // checks that the package providing the local VrApi is installed.
      if (!queried([](const axml::Node& c) {
            return !c.text && c.name == "package" && attribute_text(c, kNameId, "name") == kVenturePackage;
          }))
        queries.children.push_back(named("package", std::string(kVenturePackage)));
    }
    for (const auto& name : plan.xr_permissions) permission(name);
    if (khronos_loader) {
      permission(kOpenXrPermission);
      permission(kOpenXrSystemPermission);
      // A game may already query just one broker. Android matches complete
      // authorities in a semicolon-separated list, not substrings.
      std::string missing;
      for (auto broker : {kRuntimeBroker, kSystemRuntimeBroker}) {
        const std::string token = ";" + std::string(broker) + ";";
        if (!queried([&](const axml::Node& c) {
              return !c.text && c.name == "provider" &&
                     (";" + attribute_text(c, kAuthoritiesId, "authorities") + ";").contains(token);
            })) {
          if (!missing.empty()) missing += ';';
          missing += broker;
        }
      }
      if (!missing.empty()) {
        axml::Node provider{.name = "provider"};
        provider.set(kAuthoritiesId, "authorities", missing);
        queries.children.push_back(std::move(provider));
      }
      // The runtime the broker names may run its client inside the game and bind its own service (Monado looks its
      // package up by kRuntimeService): Android 11 hides that package unless the game queries the action, and the
      // game got XR_ERROR_RUNTIME_UNAVAILABLE. The Khronos loader's AAR declares these two queries in its manifest
      // ("so client-side code of runtime/layers can talk to their service sides"); a Quest game does not use it.
      for (const auto action : {kRuntimeService, kLayerService}) {
        if (queried([&](const axml::Node& c) {
              return !c.text && c.name == "intent" && std::ranges::any_of(c.children, [&](const axml::Node& a) {
                       return !a.text && a.name == "action" && attribute_text(a, kNameId, "name") == action;
                     });
            }))
          continue;
        axml::Node intent{.name = "intent"};
        intent.children.push_back(named("action", std::string(action)));
        queries.children.push_back(std::move(intent));
      }
    }
    if (!queries.children.empty()) before.push_back(std::move(queries));
    const auto index = std::ranges::find_if(root.children, [](const axml::Node& c) {
      return !c.text && c.name == "application";
    }) - root.children.begin();
    root.children.insert(root.children.begin() + index, before.begin(), before.end());
    application = &root.children[std::size_t(index) + before.size()];
    auto startup = kPlatformProvider;
    if (std::ranges::any_of(plan.replace, [](const auto& r) { return r.with == Supply::openxr_loader; }))
      startup = plan.platform_broker ? kPlatformOpenXrProvider : kOpenXrProvider;
    else if (khronos_loader)
      startup = plan.platform_broker ? kPlatformXrProvider : kSettingsProvider;
    if (!has(*application, "provider", startup)) {
      auto provider = named("provider", std::string(startup));
      provider.set(kAuthoritiesId, "authorities", package + ".venture_platform");
      provider.set_value(kExportedId, "exported", axml::kBoolean, 0);
      // Each process has its own Java VM and native libraries. Attaching
      // the broker or XR settings in the panel process cannot initialize
      // an engine running in a separate process.
      if (!process.empty()) provider.set(kProcessId, "process", process);
      // Started before the game's own providers, so its first Platform call finds the library ready.
      provider.set_value(kInitOrderId, "initOrder", axml::kIntDec, 1000);
      application->children.push_back(std::move(provider));
    }
  }

  for (const auto& [key, value] : plan.set_metadata) {
    axml::Node* entry = nullptr;
    for (auto& child : application->children)
      if (!child.text && child.name == "meta-data" && attribute_text(child, kNameId, "name") == key) entry = &child;
    if (!entry) entry = &application->children.emplace_back(named("meta-data", key));
    entry->set(kValueId, "value", value);
  }
  for (const auto& library : plan.native_libraries) {
    const bool declared = std::ranges::any_of(application->children, [&](const axml::Node& c) {
      return !c.text && c.name == "uses-native-library" && attribute_text(c, kNameId, "name") == library;
    });
    if (declared) continue;
    auto& entry = application->children.emplace_back(named("uses-native-library", library));
    entry.set_value(kRequiredId, "required", axml::kBoolean, 0);
  }
  return axml::serialize(document);
}

bool use_player(const HostProfile& host) {
  return host.pico && host.android_api >= 30 && !host.platform_service && !host.vrapi &&
         contains(host.abis, kArm64);
}

std::vector<std::uint8_t> player_manifest(std::span<const std::uint8_t> shell,
                                          std::span<const std::uint8_t> original,
                                          Plan plan, const std::string& player,
                                          const Manifest& title, bool has_resources) {
  constexpr std::uint32_t kLabel = 0x01010001, kVersion = 0x0101021b, kVersionMajor = 0x01010576;
  auto doc = axml::parse(shell);
  auto& root = doc.root;
  auto game = axml::parse(original);
  const auto package = attribute_text(game.root, 0, "package");
  auto child = [](axml::Node& parent, std::string_view tag) -> axml::Node& {
    for (auto& entry : parent.children)
      if (!entry.text && entry.name == tag) return entry;
    throw std::runtime_error("The player is missing its " + std::string(tag) + ".");
  };
  if (attribute_text(root, 0, "package") != "org.venture_emu.play.template" ||
      !player.starts_with("org.venture_emu.play.g") || package.empty())
    throw std::runtime_error("Invalid Venture Play package.");
  root.set(0, "package", player);
  // Native engines read their version and SDK from PackageManager. Do not
  // force older games into a newer API contract than the player requires.
  if (!title.version_name.empty()) root.set(0x0101021c, "versionName", title.version_name);
  if (title.target_sdk > 0)
    plan.raise_target_sdk = std::max({30, title.target_sdk, plan.raise_target_sdk});
  for (auto [id, name] : {std::pair{kVersion, "versionCode"}, std::pair{kVersionMajor, "versionCodeMajor"}}) {
    if (const auto* value = game.root.attribute(id, name))
      root.set_value(id, name, axml::kIntDec, value->data);
  }

  auto& input = child(game.root, "application");
  auto launch = game_launch(input, package);
  if (!launch.activity) throw std::runtime_error("This game has no launch activity.");
  auto& app = child(root, "application");
  auto& activity = child(app, "activity");
  const auto main = attribute_text(*launch.activity, kNameId, "name");
  if (main.empty()) throw std::runtime_error("The game's launch activity has no name.");
  const auto entry_class = class_name(main, package);
  activity.set(kNameId, "name", entry_class);
  const auto custom = attribute_text(input, kNameId, "name");
  if (!custom.empty()) app.set(kNameId, "name", class_name(custom, package));
  const auto& label = title.label;
  app.set(kLabel, "label", "Venture · " + (label.empty() || label.size() > 180 ? package : label));
  for (auto& node : app.children) {
    if (node.name != "provider") continue;
    const bool staging = attribute_text(node, kNameId, "name") == "org.venture_emu.play.Stage";
    node.set(kAuthoritiesId, "authorities", player + (staging ? ".stage" : ".resources"));
  }
  // PackageManager resolves android:value and keeps android:resource as
  // an ID. Neither can be supplied later by an in-process ResourcesLoader.
  auto startup = [has_resources](const axml::Node& from, axml::Node& to) {
    constexpr std::uint32_t kTheme = 0x01010000, kResource = 0x01010025;
    // Android can read these styles before the game's first callback.
    if (const auto* theme = from.attribute(kTheme, "theme");
        theme && theme->type == axml::kReference && has_resources)
      to.set_value(kTheme, "theme", theme->type, theme->data);
    for (const auto& meta : from.children) {
      if (meta.name != "meta-data") continue;
      const auto key = attribute_text(meta, kNameId, "name");
      if (key.empty()) continue;
      auto item = named("meta-data", key);
      if (const auto* resource = meta.attribute(kResource, "resource"); resource && resource->type == axml::kReference) {
        if (!has_resources) continue;
        item.set_value(kResource, "resource", resource->type, resource->data);
      } else {
        const auto* value = meta.attribute(kValueId, "value");
        if (!value || (value->type == axml::kReference && !has_resources)) continue;
        if (value->type == axml::kString) item.set(kValueId, "value", axml::text(*value));
        else item.set_value(kValueId, "value", value->type, value->data);
      }
      // The player starts the real activity. A selected alias can override
      // its target's native library or entry point for this particular launch.
      if (from.name == "activity-alias")
        std::erase_if(to.children, [&](const axml::Node& old) {
          return old.name == "meta-data" && attribute_text(old, kNameId, "name") == key;
        });
      to.children.push_back(std::move(item));
    }
  };
  startup(*launch.activity, activity);
  if (launch.alias) startup(*launch.alias, activity);
  startup(input, app);

  // A splash activity can start the engine with an explicit Intent and
  // immediately finish. Android must know about that second activity. Keep
  // every internal handoff in :game with no external entry or intent filters.
  std::set<std::string> declared{entry_class};
  for (const auto& component : input.children) {
    if (component.text || component.name != "activity") continue;
    const auto name = attribute_text(component, kNameId, "name");
    if (name.empty()) continue;
    const auto target = class_name(name, package);
    if (!declared.insert(target).second) continue;
    auto next = named("activity", target);
    next.set(kProcessId, "process", ":game");
    next.set_value(kExportedId, "exported", axml::kBoolean, 0);
    for (const auto& [id, key] : {std::pair{kEnabledId, "enabled"}, {0x0101001du, "launchMode"},
                                 {0x0101001eu, "screenOrientation"}, {0x0101001fu, "configChanges"},
                                 {0x0101022du, "noHistory"}, {0x010102d3u, "hardwareAccelerated"}}) {
      const auto* value = component.attribute(id, key);
      if (value && value->type != axml::kString && (value->type != axml::kReference || has_resources))
        next.set_value(id, key, value->type, value->data);
    }
    startup(component, next);
    app.children.push_back(std::move(next));
  }

  // Do not inherit arbitrary components, shared UIDs, permissions, backup
  // settings or exported providers. Keep game permission decisions in Android.
  constexpr std::string_view allowed[]{
      "android.permission.ACCESS_NETWORK_STATE", "android.permission.ACCESS_WIFI_STATE",
      "android.permission.CHANGE_WIFI_MULTICAST_STATE", "android.permission.VIBRATE",
      "android.permission.WAKE_LOCK", "android.permission.MODIFY_AUDIO_SETTINGS",
      "android.permission.RECORD_AUDIO", "android.permission.BLUETOOTH",
      "android.permission.BLUETOOTH_CONNECT", "com.picovr.permission.HAND_TRACKING",
      "com.picovr.permission.EYE_TRACKING", pico_scene::permission};
  std::vector<axml::Node> declarations;
  for (const auto& entry : game.root.children) {
    const auto name = attribute_text(entry, kNameId, "name");
    // The runtime sees the installed player's features. Preserve the game's
    // VR declarations without requiring a Quest-specific feature on PICO.
    if (entry.name == "uses-feature" &&
        (name == "android.hardware.vr.headtracking" || name == "com.oculus.feature.PASSTHROUGH")) {
      constexpr std::uint32_t kFeatureVersion = 0x01010519;
      auto feature = named("uses-feature", name);
      feature.set_value(kRequiredId, "required", axml::kBoolean, 0);
      if (const auto* version = entry.attribute(kFeatureVersion, "version");
          version && (version->type == axml::kIntDec || version->type == axml::kIntHex))
        feature.set_value(kFeatureVersion, "version", version->type, version->data);
      declarations.push_back(std::move(feature));
    }
    if ((entry.name == "uses-permission" && std::ranges::find(allowed, name) != std::end(allowed)) ||
        (entry.name == "uses-feature" && name == "oculus.software.handtracking"))
      declarations.push_back(entry);
  }
  const auto before_app = std::ranges::find(root.children, "application", &axml::Node::name);
  root.children.insert(before_app, declarations.begin(), declarations.end());
  return adapt_manifest(axml::serialize(doc), plan);
}
}  // namespace venture::android::native_host
