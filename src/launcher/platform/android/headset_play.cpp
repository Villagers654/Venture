// SPDX-License-Identifier: GPL-3.0-or-later
// Play on an Android headset (launcher/headset_play.h): probe the headset,
// prepare the package for this device, install through Android, copy its
// expansion files, record it for the Platform broker and start it.
#include "launcher/headset_identity.h"
#include "launcher/headset_play.h"

#include "launcher/headset_check.h"
#include "launcher/host_features.h"

#include "common/android/apk_rewrite.h"
#include "common/android/archive.h"
#include "runtime/core/device_identity.h"
#include "common/android/game_adapter.h"
#include "common/android/headset_games.h"
#include "common/android/pico_scene.h"
#include "common/digest.h"
#include "common/download/manager.h"
#include "common/game_cache.h"
#include "common/json.h"
#include "common/log.h"
#include "common/paths.h"
#include "common/platform/android/jni.h"
#ifdef VENTURE_TEST_FIXED_POSE
#include "stage_game.h"
#endif

#define XR_USE_PLATFORM_ANDROID
#include <dlfcn.h>
#include <jni.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>

namespace venture::launcher::headset {
namespace jni = venture::android;
namespace nh = venture::android::native_host;
namespace {
// Changes whenever Venture's adaptation of a game changes, so a new Venture
// reinstalls the games it adapted with the older one.
constexpr std::string_view kAdaptation = VENTURE_VERSION " android-xr-23";

jmethodID method(JNIEnv* env, const char* name, const char* signature) {
  if (!jni::ready() || !jni::classes().installer) throw std::runtime_error("Venture's installer is unavailable.");
  jmethodID id = env->GetStaticMethodID(jni::classes().installer, name, signature);
  if (!id) {
    jni::take_exception(env);
    throw std::runtime_error("Venture's installer is unavailable.");
  }
  return id;
}

// An Installer call returning null on success or a sentence for the user.
std::string call(const char* name, const char* signature, auto... arguments) {
  JNIEnv* env = jni::env();
  jni::LocalFrame frame(env);
  auto* result = static_cast<jstring>(
      env->CallStaticObjectMethod(jni::classes().installer, method(env, name, signature), arguments...));
  if (auto error = jni::take_exception(env); !error.empty()) return "Venture's installer failed: " + error;
  return result ? jni::utf8(env, result) : std::string{};
}
void check(const std::string& error) {
  if (!error.empty()) throw std::runtime_error(error);
}
jstring java_path(JNIEnv* env, const fs::path& path) { return jni::java_string(env, paths::utf8(path)); }
jstring text(JNIEnv* env, std::string_view value) { return jni::java_string(env, value); }

// The OpenXR runtime's version and extensions, through the app's own copy of
// the Khronos loader, mapped directly from the uncompressed game asset.
void probe_xr(nh::HostProfile& host, std::string& runtime) {
  const auto path = paths::utf8(jni::app().apk) + "!/assets/game/lib/arm64-v8a/libopenxr_loader.so";
  void* loader = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!loader) {
    log::warn("headset", "the Khronos loader did not load: {}", dlerror());
    return;
  }
  auto get = reinterpret_cast<PFN_xrGetInstanceProcAddr>(dlsym(loader, "xrGetInstanceProcAddr"));
  PFN_xrInitializeLoaderKHR initialize = nullptr;
  PFN_xrEnumerateInstanceExtensionProperties enumerate = nullptr;
  PFN_xrCreateInstance create = nullptr;
  if (get) {
    get(XR_NULL_HANDLE, "xrInitializeLoaderKHR", reinterpret_cast<PFN_xrVoidFunction*>(&initialize));
    get(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", reinterpret_cast<PFN_xrVoidFunction*>(&enumerate));
    get(XR_NULL_HANDLE, "xrCreateInstance", reinterpret_cast<PFN_xrVoidFunction*>(&create));
  }
  XrLoaderInitInfoAndroidKHR init{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR, nullptr, jni::vm(), jni::context()};
  if (!initialize || !enumerate || !create ||
      XR_FAILED(initialize(reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&init)))) {
    log::warn("headset", "the Khronos loader could not start");
    return;  // the loader stays loaded: it keeps process-wide state
  }
  std::uint32_t count = 0;
  if (XR_FAILED(enumerate(nullptr, 0, &count, nullptr))) {
    log::warn("headset", "no OpenXR runtime is active on this headset");
    return;
  }
  std::vector<XrExtensionProperties> extensions(count, {XR_TYPE_EXTENSION_PROPERTIES});
  if (XR_FAILED(enumerate(nullptr, count, &count, extensions.data())) || count > extensions.size()) {
    log::warn("headset", "could not enumerate the headset's OpenXR extensions");
    return;
  }
  for (std::uint32_t i = 0; i < count; ++i)
    host.xr_extensions.emplace(extensions[i].extensionName, extensions[i].extensionVersion);
  // The highest version the runtime accepts: an instance asking for 1.1.
  const bool android_instance = host.xr_extensions.contains("XR_KHR_android_create_instance");
  const char* enabled[] = {"XR_KHR_android_create_instance"};
  XrInstanceCreateInfoAndroidKHR android{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR, nullptr, jni::vm(),
                                         jni::context()};
  XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
  if (android_instance) {
    info.next = &android;
    info.enabledExtensionCount = 1;
    info.enabledExtensionNames = enabled;
  }
  std::strncpy(info.applicationInfo.applicationName, "Venture headset check", XR_MAX_APPLICATION_NAME_SIZE - 1);
  info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 1, 0);
  XrInstance instance = XR_NULL_HANDLE;
  XrResult result = create(&info, &instance);
  host.xr_api_major = 1;
  host.xr_api_minor = XR_SUCCEEDED(result) ? 1 : 0;
  if (XR_FAILED(result)) {
    if (result != XR_ERROR_API_VERSION_UNSUPPORTED)
      log::warn("headset", "an OpenXR 1.1 instance failed with {}; assuming 1.0", static_cast<int>(result));
    // A 1.0 instance, for the runtime's name in the headset check.
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    if (XR_FAILED(create(&info, &instance))) instance = XR_NULL_HANDLE;
  }
  if (instance != XR_NULL_HANDLE) {
    PFN_xrGetInstanceProperties properties = nullptr;
    get(instance, "xrGetInstanceProperties", reinterpret_cast<PFN_xrVoidFunction*>(&properties));
    XrInstanceProperties about{XR_TYPE_INSTANCE_PROPERTIES};
    if (properties && XR_SUCCEEDED(properties(instance, &about)))
      runtime = std::format("{} {}.{}.{}", about.runtimeName, XR_VERSION_MAJOR(about.runtimeVersion),
                            XR_VERSION_MINOR(about.runtimeVersion), XR_VERSION_PATCH(about.runtimeVersion));
    PFN_xrDestroyInstance destroy = nullptr;
    get(instance, "xrDestroyInstance", reinterpret_cast<PFN_xrVoidFunction*>(&destroy));
    if (destroy) destroy(instance);
  }
}

struct Probe {
  nh::HostProfile host;
  HostFacts facts;
};
fs::path g_runtime_file;  // use_runtime

// The runtime use_runtime names, in place of the device's.
void replace_runtime(nh::HostProfile& host, std::string& runtime) {
  const auto json = paths::read_json(g_runtime_file);
  // The smoke profile describes a standalone non-Meta device even when
  // the Android testbed itself provides the Quest services.
  host.platform_service = false;
  host.vrapi = false;
  host.launch_categories.clear();
  host.launch_metadata.clear();
  nh::complete_launch_markers(host, str(json, "headset"), "", "");
  runtime = str(json, "runtime") + " (from " + paths::utf8(g_runtime_file.filename()) + ")";
  host.xr_api_major = 1;
  host.xr_api_minor = static_cast<std::int32_t>(number(json, "api_minor"));
  host.xr_extensions.clear();
  if (auto it = json.find("extensions"); it != json.end() && it->is_object())
    for (const auto& [name, version] : it->items())
      if (version.is_number_unsigned()) host.xr_extensions.emplace(name, version.get<std::uint32_t>());
  log::warn("headset", "the OpenXR runtime is {}, not the device's", runtime);
}

// Query on demand. Installing or updating a provider changes its APK path.
std::vector<nh::LayerProvider> layer_providers() {
  std::vector<nh::LayerProvider> out;
  const auto rows = parse_json(call("layerProviders", "()Ljava/lang/String;"));
  for (const auto& provider : rows.is_array() ? rows : Json::array())
    if (provider.is_object() && !str(provider, "apk").empty())
      out.push_back({str(provider, "package"), str(provider, "version"),
                     static_cast<std::int64_t>(number(provider, "updated")), paths::from_utf8(str(provider, "apk"))});
  return out;
}

Probe probe() {
  Probe out;
  auto& host = out.host;
  auto& facts = out.facts;
  auto json = parse_json(call("probe", "()Ljava/lang/String;"));
  // The device's ABIs, preferred first. A 32-bit ABI counts only when the
  // device lists it among its 32-bit ones (Build.SUPPORTED_32_BIT_ABIS): then
  // an ARM32 game runs natively, with Venture's 32-bit libraries.
  std::vector<std::string> abis32;
  if (auto it = json.find("abis32"); it != json.end() && it->is_array())
    for (const auto& abi : *it)
      if (abi.is_string()) abis32.push_back(abi.get<std::string>());
  if (auto it = json.find("abis"); it != json.end() && it->is_array())
    for (const auto& abi : *it) {
      if (!abi.is_string()) continue;
      auto name = abi.get<std::string>();
      const bool bits32 = name == "armeabi-v7a" || name == "armeabi" || name == "x86";
      if (!bits32 || std::ranges::find(abis32, name) != abis32.end()) host.abis.push_back(std::move(name));
    }
  facts.abis32 = abis32;
  facts.device = str(json, "device");
  facts.install_permission = field(json, "installPermission") == true;
  facts.obb_access = field(json, "obbAccess") == true;
  facts.page_size = sysconf(_SC_PAGESIZE);
  host.android_api = static_cast<std::int32_t>(number(json, "sdk"));
  host.platform_service = field(json, "platformService") == true;
  if (auto it = json.find("launchCategories"); it != json.end() && it->is_array())
    for (const auto& c : *it)
      if (c.is_string()) host.launch_categories.push_back(c.get<std::string>());
  if (auto it = json.find("launchMetadata"); it != json.end() && it->is_array())
    for (const auto& pair : *it)
      if (pair.is_array() && pair.size() == 2 && pair[0].is_string() && pair[1].is_string())
        host.launch_metadata.emplace_back(pair[0].get<std::string>(), pair[1].get<std::string>());
  nh::complete_launch_markers(host, str(json, "manufacturer"), str(json, "brand"), str(json, "model"));
  // The XR permissions the device defines (Android XR's): a game asking Meta's gets these.
  for (const auto name : nh::xr_permission_names()) {
    JNIEnv* env = jni::env();
    jni::LocalFrame frame(env);
    const bool defined = env->CallStaticBooleanMethod(
        jni::classes().installer, method(env, "permissionDefined", "(Ljava/lang/String;)Z"), text(env, name));
    if (jni::take_exception(env).empty() && defined) host.xr_permissions.emplace_back(name);
  }
  // A VrApi implementation is a system library any app may load.
  if (void* vrapi = dlopen("libvrapi.so", RTLD_NOW | RTLD_LOCAL)) {
    host.vrapi = true;
    dlclose(vrapi);
  }
  // What the loader Venture supplies finds for each of the device's ABIs.
  host.xr_system_libraries = nh::system_runtime_libraries(host.abis);
  if (g_runtime_file.empty())
    probe_xr(host, facts.runtime);
  else
    replace_runtime(host, facts.runtime);
  // What the runtime brokers name for each ABI: a 32-bit game needs one for its ABI.
  const auto rows = parse_json(call("runtimes", "()Ljava/lang/String;"));
  for (const auto& row : rows.is_array() ? rows : Json::array())
    if (row.is_object())
      facts.runtimes.push_back({str(row, "broker"), str(row, "abi"), str(row, "package"), str(row, "library"),
                                field(row, "present") == true});
  std::string abis;
  for (const auto& abi : host.abis) abis += (abis.empty() ? "" : ",") + abi;
  log::info("headset", "probed: API {}, ABIs {}, OpenXR 1.{} with {} extensions, VrApi {}, Platform service {}",
            host.android_api, abis, host.xr_api_minor, host.xr_extensions.size(), host.vrapi, host.platform_service);
  return out;
}
const Probe& probed() {
  static std::once_flag once;
  static Probe value;
  std::call_once(once, [] { value = probe(); });
  return value;
}

const meta::File* first(const meta::Plan& plan, std::string_view kind) {
  auto it = std::ranges::find(plan.files, kind, &meta::File::kind);
  return it == plan.files.end() ? nullptr : &*it;
}

// <data>/headset/adapted/<package>: the binary and Venture version the
// installed copy was adapted from.
fs::path stamp_file(const fs::path& data, std::string_view package) {
  if (!paths::safe_name(package)) throw std::runtime_error("The game's package name is not valid.");
  return data / "headset" / "adapted" / paths::from_utf8(package);
}
// Beside it, <package>.xr-permissions: the XR permissions Venture added to
// the game when it adapted it ("added") and the ones the game has asked so far
// ("asked"), which stay through updates.
fs::path permissions_file(const fs::path& data, std::string_view package) {
  auto file = stamp_file(data, package);
  file += ".xr-permissions";
  return file;
}
std::vector<std::string> strings(const Json& json, const char* key) {
  std::vector<std::string> out;
  if (auto it = json.find(key); it != json.end() && it->is_array())
    for (const auto& s : *it)
      if (s.is_string()) out.push_back(s.get<std::string>());
  return out;
}
Json read_permissions(const fs::path& file) {
  try {
    if (fs::exists(file)) return paths::read_json(file);
  } catch (const std::exception& e) {
    log::warn("headset", "could not read {}: {}", paths::utf8(file), e.what());
  }
  return Json::object();
}
// Keep a layer stamp even for an empty selection so opting in or out invalidates
// the previous installation. Ineligible games have no layer stamp.
std::string stamp(const meta::Plan& plan, const std::vector<nh::LayerProvider>* layers) {
  // A patched APK and its restored original share the same store build.
  const auto* apk = first(plan, "apk");
  auto out = plan.binary_id + " " + std::string(kAdaptation) + " " + (apk ? apk->sha256 : "") +
             (g_runtime_file.empty() ? "" : " smoke");
  if (plan.package.starts_with(android::kPlayerPrefix)) out += " player-7";
  if (layers) {
    out += " layers";
    for (const auto& provider : *layers) out += " " + provider.key();
  }
  return out;
}
std::string read_text(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
std::int64_t version_code(const meta::Plan& plan) {
  try {
    return std::stoll(plan.version_code);
  } catch (...) {
    return 0;
  }
}

// The headset's copy of a game: its version code (-1: not installed), whether
// the game key signed it, and whether it was adapted from this version by this
// Venture.
struct Installed {
  std::int64_t version = -1;
  bool ours = false, current = false;
};
// Of the headset's XR permissions (native_host::xr_permission_names), the ones the
// installed `package` declares and has not been granted.
Json permissions_to_ask(const std::string& package) {
  std::string names;
  for (const auto name : nh::xr_permission_names()) names.append(name).push_back('\n');
  JNIEnv* env = jni::env();
  jni::LocalFrame frame(env);
  auto* asked = static_cast<jstring>(env->CallStaticObjectMethod(
      jni::classes().installer,
      method(env, "permissionsToAsk", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"), text(env, package),
      text(env, names)));
  Json out = Json::array();
  if (const auto error = jni::take_exception(env); !error.empty()) {
    log::warn("headset", "could not read {}'s permissions: {}", package, error);
    return out;
  }
  const auto lines = asked ? jni::utf8(env, asked) : std::string();
  for (std::string_view rest = lines; !rest.empty();) {
    const auto line = rest.substr(0, rest.find('\n'));
    rest.remove_prefix(std::min(rest.size(), line.size() + 1));
    if (!line.empty()) out.push_back(std::string(line));
  }
  return out;
}

Installed installed(const meta::Plan& plan, const fs::path& data, const std::vector<nh::LayerProvider>& enabled) {
  JNIEnv* env = jni::env();
  jni::LocalFrame frame(env);
  Installed out;
  const auto stamp_path = stamp_file(data, plan.package);
  auto result = static_cast<jstring>(env->CallStaticObjectMethod(
      jni::classes().installer, method(env, "installedGame", "(Ljava/lang/String;)Ljava/lang/String;"),
      text(env, plan.package)));
  check(jni::take_exception(env));
  if (!result) return out;
  const auto info = parse_json(jni::utf8(env, result));
  out.version = info.at("version").get<std::int64_t>();
  out.ours = info.at("signedByVenture").get<bool>();
  if (!out.ours) return out;
  const auto written = read_text(stamp_path);
  const auto bare = stamp(plan, nullptr);
  // Use the same snapshot for comparison and adaptation, including after consent is revoked.
  const auto expected = written.starts_with(bare + " layers") ? stamp(plan, &enabled) : bare;
  out.current = out.version == version_code(plan) && written == expected;
  return out;
}

// Measure the same files copy_expansions will use, including locally
// available optional assets. Do not create a new player or touch another
// package's OBB directory just to find out the game will not fit.
void check_player_space(const fs::path& apk, const std::vector<fs::path>& files,
                        const fs::path& signed_player = {}, bool second_copy = false) {
  std::uintmax_t expansions = 0, installed = 0, temporary = 0;
  for (const auto& file : files)
    if (std::error_code ec; fs::is_regular_file(file, ec)) expansions += fs::file_size(file);
  if (!signed_player.empty()) {
    installed = fs::file_size(signed_player);
    // The player manifest requests extracted ARM64 libraries.
    android::Archive archive(signed_player);
    for (const auto& entry : archive.entries())
      if (entry.name.starts_with("lib/arm64-v8a/") && entry.name.ends_with(".so")) installed += entry.size;
    // The work folder, including any private input snapshot, is released
    // after the Android install and before the player's private staging.
    for (const auto& entry : fs::recursive_directory_iterator(signed_player.parent_path()))
      if (entry.is_regular_file()) temporary += entry.file_size();
  }
  check(call("checkPlayerSpace", "(JJJJZ)Ljava/lang/String;", jlong(fs::file_size(apk)),
             jlong(expansions), jlong(installed), jlong(temporary), jboolean(second_copy)));
}

// Copies the files that exist into Android/obb/<package> (Installer.copyObbs).
void copy_expansions(const std::string& package, const std::vector<fs::path>& files,
                     const std::string& subdir, const android::ExpansionNames& names) {
  std::vector<const fs::path*> present;
  for (const auto& path : files)
    if (std::error_code ec; fs::is_regular_file(path, ec)) present.push_back(&path);
  if (present.empty()) return;
  JNIEnv* env = jni::env();
  jni::LocalFrame frame(env);
  const auto strings = env->FindClass("java/lang/String");
  auto array = env->NewObjectArray(jsize(present.size()), strings, nullptr);
  auto targets = names.empty() ? nullptr : env->NewObjectArray(jsize(present.size()), strings, nullptr);
  check(jni::take_exception(env));
  for (std::size_t i = 0; i < present.size(); ++i) {
    jni::LocalFrame file(env);  // Thousands of assets need only two temporary strings at a time.
    env->SetObjectArrayElement(array, jsize(i), java_path(env, *present[i]));
    if (!targets) continue;
    const auto name = paths::utf8(present[i]->filename());
    if (auto it = names.find(name); it != names.end())
      env->SetObjectArrayElement(targets, jsize(i), text(env, it->second));
  }
  check(call("copyObbs", "(Ljava/lang/String;[Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;)Ljava/lang/String;",
             text(env, package), array, text(env, subdir), targets));
}

void copy_to_obb(const std::string& package, const std::vector<fs::path>& files,
                 const std::string& subdir = {}) {
  copy_expansions(package, files, subdir, {});
}

struct AssetRoute {
  fs::path install;
  std::function<Json(const Json&)> handler;
  android::ExpansionNames expansions;
};
std::mutex g_routes_mutex;
std::map<std::string, AssetRoute, std::less<>> g_routes;
void serve_assets(std::string package, fs::path install, std::function<Json(const Json&)> handler,
                  const android::ExpansionNames& expansions) {
  std::lock_guard lock(g_routes_mutex);
  g_routes[std::move(package)] = {std::move(install), std::move(handler), expansions};
}
}  // namespace

std::optional<Json> asset_request(std::string_view package, const Json& request) {
  AssetRoute route;
  {
    std::lock_guard lock(g_routes_mutex);
    auto it = g_routes.find(package);
    if (it == g_routes.end()) return std::nullopt;
    route = it->second;
  }
  auto reply = route.handler(request);
  // The download lands in Venture's copy of the game; the game reads its OBB folder.
  const auto op = str(request, "op"), name = str(request, "name");
  try {
    if (op == "asset.status" && field(reply, "ok") == true && field(reply, "state").is_number_integer() &&
        reply["state"].get<int>() == static_cast<int>(download::State::complete))
      copy_expansions(std::string(package), {route.install / paths::from_utf8(name), route.install / "plan.json"},
                      {}, route.expansions);
    else if (op == "asset.delete" && field(reply, "success") == true) {
      JNIEnv* env = jni::env();
      jni::LocalFrame frame(env);
      const auto mapped = route.expansions.find(name);
      check(call("removeObb", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", text(env, package),
                 text(env, mapped == route.expansions.end() ? name : mapped->second)));
      copy_to_obb(std::string(package), {route.install / "plan.json"});
    }
  } catch (const std::exception& e) {
    log::warn("headset", "could not update the OBB folder of {}: {}", package, e.what());
    return Json{{"ok", false}};
  }
  return reply;
}

const nh::HostProfile& host() { return probed().host; }
std::vector<nh::LayerProvider> available_layers() {
  if (host().vrapi) return {};
  return layer_providers();
}
}  // namespace venture::launcher::headset

namespace venture::launcher {
// Games here are the device's own apps (play() below).
HostFeatures host_features() { return device_app_features(); }
}  // namespace venture::launcher

namespace venture::launcher::headset {
void use_runtime(const fs::path& file) { g_runtime_file = file; }

void play(const library::Install& install, const std::string& account, const fs::path& data,
          const Json& settings, const nh::LayerApprovals& approvals,
          std::function<Json(const Json&)> assets, std::stop_token stop,
          const std::function<void(std::string)>& status) {
  const auto& plan = install.plan;
  const auto* apk_file = first(plan, "apk");
  if (!apk_file) throw std::runtime_error("This game's install has no APK.");
  auto now = host();
  now.approved_layers = approvals;
  if (!approvals.empty()) now.layer_providers = available_layers();
  if (!paths::safe_package(plan.package) || plan.package.starts_with(android::kPlayerPrefix) ||
      !paths::safe_name(apk_file->name))
    throw std::runtime_error("This game's package or APK name is invalid.");
  const auto apk = install.directory / paths::from_utf8(apk_file->name);
  auto target = plan;
  std::optional<nh::ApkProfile> candidate;
  bool player = nh::use_player(now);
#ifdef VENTURE_TEST_FIXED_POSE
  // Keep restricted staging and developer runtime probes on their own path.
  if (!g_runtime_file.empty()) player = false;
#endif
  if (player) {
    candidate = nh::profile(apk);
    const auto check_plan = nh::plan(*candidate, now);
    player = check_plan.abi == "arm64-v8a" && check_plan.execution == nh::Execution::native &&
             check_plan.supplies_xr_loader();
  }
  const auto enabled = now.enabled_layers();
  bool second_copy = false;
  if (player) {
    const auto existing = installed(plan, data, enabled);
    if (const auto reason = install_conflict(existing.version, existing.ours); !reason.empty())
      throw std::runtime_error(std::string(reason));
    second_copy = existing.version >= 0;
    target.package = android::player_package(plan.package);
    log::info("headset", "PICO hosted launch for {} using {}", plan.package, target.package);
  }
  const auto expansion_names = player ? android::player_expansions(plan) : android::ExpansionNames{};
  const auto previous = installed(target, data, enabled);
  // A different signer (or a lost Keystore key) cannot update an existing
  // install. Stop before preparing any files for this package.
  if (const auto reason = install_conflict(previous.version, previous.ours); !reason.empty())
    throw std::runtime_error(std::string(reason));

  // An external library must never hold the verified input snapshot or
  // signed player staging files. Keep the per-install cache layout in both cases.
  const bool private_snapshot = player && (!paths::within(jni::app().data, install.directory) ||
                                           !paths::within(jni::app().data, apk));
  const auto cache = game_cache::headset_directory(install, private_snapshot ? jni::app().cache : fs::path{});
  const auto config = cache / "venture-settings.json";
  auto effective = settings;
#ifdef VENTURE_TEST_FIXED_POSE
  if (!g_runtime_file.empty()) {
    const auto settings_profile = paths::read_json(g_runtime_file);
    const auto model = str(settings_profile, "guestHeadset");
    if (field(settings_profile, "overlay") == true) effective["overlay"] = "on";
    if (model == "quest" || model == "quest2" || model == "questpro" || model == "quest3")
      effective["headset"] = model;
  }
#endif
  if (str(effective, "headset").empty()) {
    // Match the desktop runtime's automatic compatibility mode on every
    // launch. A manually selected headset always takes precedence.
    try {
      android::Archive archive(apk);
      if (const auto* entry = archive.find("AndroidManifest.xml")) {
        const auto xml = archive.read(*entry);
        const auto supported = manifest_supported_devices(std::as_bytes(std::span(xml)));
        effective["headset"] = game_headset("", supported).manifest_name;
      }
    } catch (const std::exception&) {
      log::warn("headset", "Could not resolve automatic headset from the manifest");
    }
  }
  // A native host keeps its own Android, yet the game's Java asks
  // android.os.Build which headset it runs on: Unreal picks its device profile
  // by make and model (on a Quest title, the profile that has Vulkan) and Unity's
  // Oculus plugin checks the maker. The game process presents the headset the
  // game runs as there (game/PlatformInit.java), the product the desktop runtime
  // presents through its system properties. Where games already know the
  // device by its own (a Pico, a Pimax), only a game whose settings ask
  // (native_host::presents_headset). A Meta headset reports itself.
  if (const auto* device = named_device_identity(str(effective, "headset")))
    if (const auto product = android_build(host(), str(effective, "identity"), *device)) {
      effective["androidBuild"] = {{"MANUFACTURER", std::string(product->manufacturer)},
                                   {"BRAND", std::string(product->brand)},
                                   {"MODEL", std::string(product->model)},
                                   {"DEVICE", std::string(product->device)},
                                   {"PRODUCT", std::string(product->name)}};
    }
  paths::atomic_write(config, effective.dump());
  const std::int64_t version = version_code(plan);
  // Use the same signed-out slot as the desktop broker. Do not change an
  // existing game's account when the user cancels an update.
  auto package = target.package;
  std::vector<fs::path> files;
  for (const auto& f : plan.files)
    if (f.kind == "obb" || f.kind == "asset") files.push_back(install.directory / paths::from_utf8(f.name));
  // Publish the catalog and launch settings only after their assets.
  files.push_back(install.directory / "plan.json");
  files.push_back(config);
  const auto register_game = [&] {
    if (player) {
      android::register_player(data, {plan.package, plan.app_id, plan.binary_id, version, plan.version,
                                      account.empty() ? "local" : account});
      return;
    }
#ifdef VENTURE_TEST_FIXED_POSE
    if (package != plan.package) {
      // Index only this test registration by its actual Android ID. The
      // broker still checks the signed-in account and original store item.
      android::save_headset_games(data / "headset-tests" / package,
                                  {{plan.package, plan.app_id, plan.binary_id, version, plan.version,
                                    account.empty() ? "local" : account}});
      return;
    }
#endif
    android::record_headset_game(data, {plan.package, plan.app_id, plan.binary_id, version, plan.version,
                                        account.empty() ? "local" : account});
  };

  JNIEnv* env = jni::env();
#ifdef VENTURE_TEST_FIXED_POSE
  fs::path installer_test;
  Json test_profile;
  if (!g_runtime_file.empty() && previous.version >= 0)
    throw std::runtime_error("Cannot test over an existing installation");
#endif

  if (!previous.current) {
    status("Preparing the game for this headset\xE2\x80\xA6");
    const auto profile = candidate ? std::move(*candidate) : nh::profile(apk);
    const auto adapted = nh::plan(profile, now);
    if (!adapted.blockers.empty()) throw std::runtime_error(adapted.blockers.front());
    // An ARM32 game runs natively where the CPU has a 32-bit mode (the plan
    // then picks armeabi-v7a); only a CPU without one is left.
    if (adapted.execution != nh::Execution::native)
      throw std::runtime_error(
          "This game ships only 32-bit ARM code, and this headset's CPU has no 32-bit mode to run it. Venture for "
          "headsets cannot translate it yet.");
    const auto work = cache / "staging";
    std::error_code ec;
    fs::remove_all(work, ec);
    fs::create_directories(work);
    struct Cleanup {
      fs::path path;
      ~Cleanup() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
      }
    } cleanup{work};
    auto source = apk;
    android::ApkEdit edit;
    const bool new_player = player && previous.version < 0;
    if (new_player) check_player_space(apk, files);
    if (player) {
      status("Verifying the game\xE2\x80\xA6");
      jni::LocalFrame frame(env);
      // The normal library is private. For a custom library location verify
      // and package the same private snapshot, even if the source is replaced
      // during setup. Stage also checks the signed digest before loading it.
      if (private_snapshot) {
        source = work / "original.apk";
        fs::copy_file(apk, source);
      }
      check(call("verifyOriginal", "(Ljava/lang/String;Ljava/lang/String;J)Ljava/lang/String;",
                 java_path(env, source), text(env, plan.package), jlong(version)));
      if (stop.stop_requested()) throw std::runtime_error("Cancelled.");
      std::ifstream input(source, std::ios::binary);
      const auto pin = digest::sha256(input);
      if (!apk_file->sha256.empty() && pin != apk_file->sha256)
        throw std::runtime_error("The game APK has changed. Verify the download and try again.");
      edit = android::prepare_player(source, adapted, jni::app().apk, work / "parts", package, pin);
      log::info("headset", "{} original APK signature, package and version verified", plan.package);
    } else {
      edit = android::adapt_game(apk, adapted, jni::app().apk, work / "parts");
    }
#ifdef VENTURE_TEST_FIXED_POSE
    bool test_install = false;
    if (!g_runtime_file.empty()) {
      const auto profile = paths::read_json(g_runtime_file);
      const bool online = str(profile, "networkPackage") == plan.package && !plan.local;
      headset_test::restrict_game(apk, edit, online);
      if (online && field(profile, "isolatedApplication") == true)
        package = headset_test::isolate_application(edit, plan.package);
      test_install = field(profile, "installThroughPlay") == true;
      if (test_install && (!online || account.empty() || account == "local"))
        throw std::runtime_error("Play testing needs a signed-in catalog game");
      if (test_install) test_profile = profile;
      attach_runtime_audit(edit, apk, jni::app().apk, adapted.abi);
    }
#endif
    const auto unsigned_apk = work / "unsigned.apk", signed_apk = work / "game.apk";
    android::rewrite_apk(source, edit, unsigned_apk, stop);
    if (stop.stop_requested()) throw std::runtime_error("Cancelled.");
    if (!player) status("Signing the game\xE2\x80\xA6");
    {
      jni::LocalFrame frame(env);
      check(call("sign", "(Ljava/lang/String;Ljava/lang/String;I)Ljava/lang/String;", java_path(env, unsigned_apk),
                 java_path(env, signed_apk), jint(player ? 30 : profile.min_sdk)));
    }
    fs::remove(unsigned_apk, ec);
    if (new_player) {
      check_player_space(apk, files, signed_apk, second_copy);
      if (stop.stop_requested()) throw std::runtime_error("Cancelled.");
    }
#ifdef VENTURE_TEST_FIXED_POSE
    if (!g_runtime_file.empty()) {
      if (field(test_profile, "startupFrames") == true)
        headset_test::verify_contents(apk, signed_apk, edit, stop);
      const auto staged = headset_test::stage(signed_apk, install.directory / "plan.json", config, plan, test_install);
      if (test_install)
        installer_test = staged;
      else
        register_game();
      log::info("headset", "Staged restricted game signed by Venture: {}", plan.package);
      if (!test_install) return;
      headset_test::wait_for_screen(staged, signed_apk, stop);
      auto test_target = plan;
      test_target.package = package;
      if (installed(test_target, data, {}).version >= 0) throw std::runtime_error("Game already installed");
    }
#endif
    status("Installing the game\xE2\x80\xA6 Confirm the install when Android asks.");
    {
      jni::LocalFrame frame(env);
      check(call("install", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", java_path(env, signed_apk),
                 text(env, package)));
    }
    const auto stamp_path = stamp_file(data, package);
    fs::create_directories(stamp_path.parent_path());
    paths::atomic_write(stamp_path, stamp(target, adapted.takes_layers ? &adapted.layer_providers : nullptr));
    auto permissions = read_permissions(permissions_file(data, package));
    permissions["added"] = adapted.xr_permissions;
    paths::atomic_write(permissions_file(data, package), permissions.dump());
    log::info("headset", "installed {} {} ({} replacements, layer {})", package, plan.version,
              adapted.replace.size(), adapted.quest_layer);
  }

  if (player) {
    if (stop.stop_requested()) throw std::runtime_error("Cancelled.");
    status("Preparing the game for this headset\xE2\x80\xA6");
    jni::LocalFrame frame(env);
    check(call("preparePlayer", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;",
               text(env, package), java_path(env, apk)));
    log::info("headset", "{} verified private APK ready, player {}", plan.package,
              previous.current ? "reused" : "installed");
  }

  // The XR permissions Venture added that the game does not hold and has not
  // asked yet (native_host::xr_permissions_to_ask): the game asks them as it
  // starts (game/PlatformInit.java), with Android's own prompt, since it asks
  // only Meta's. Once each: a denial stands. Keep this pending until the
  // expansion copy and Android's launch handoff have both succeeded.
  std::optional<std::string> pending_permissions;
  {
    const auto file = permissions_file(data, package);
    auto permissions = read_permissions(file);
    std::vector<std::string> not_granted;
    for (const auto& name : permissions_to_ask(package)) not_granted.push_back(name.get<std::string>());
    auto asked = strings(permissions, "asked");
    const auto ask = nh::xr_permissions_to_ask(strings(permissions, "added"), not_granted, asked);
    if (!ask.empty()) {
      effective["xrPermissions"] = ask;
      paths::atomic_write(config, effective.dump());
      asked.insert(asked.end(), ask.begin(), ask.end());
      permissions["asked"] = asked;
      pending_permissions = permissions.dump();
    }
  }
  // Expansion and asset files go to Android/obb/<package>, where the game
  // reads them, with their catalog (plan.json) for the Platform loader's
  // asset file calls. This comes after the install: on Android 11 and later
  // Venture may write that folder once the user allowed it to install apps,
  // which the install asks for; Android 10 asks for storage access here
  // (Installer.obbAccess).
  status("Copying the game's expansion files\xE2\x80\xA6");
  copy_expansions(package, files, {}, expansion_names);
  register_game();
  reset_platform_session(package);
  // Asset downloads the game asks for while it runs.
  if (assets) serve_assets(package, install.directory, std::move(assets), expansion_names);

#ifdef VENTURE_TEST_FIXED_POSE
  if (!installer_test.empty())
    headset_test::record_install(installer_test, package, test_profile, plan, copy_to_obb);
#endif
  status("Starting the game\xE2\x80\xA6");
  jni::LocalFrame frame(env);
  bool test_display = false;
#ifdef VENTURE_TEST_FIXED_POSE
  test_display = !installer_test.empty();
#endif
  check(call("launch", "(Ljava/lang/String;Z)Ljava/lang/String;", text(env, package), jboolean(test_display)));
  log::info("headset", "Android accepted the launch request for {}", plan.package);
  if (pending_permissions) {
    try {
      paths::atomic_write(permissions_file(data, package), *pending_permissions);
    } catch (const std::exception&) {
      log::warn("headset", "Could not save the XR permission prompt state for {}", package);
    }
  }
  // Android launches another app, so no runtime-<package>.log is created.
  // Remember the handoff even if the game exits before its first log line.
  try {
    paths::atomic_write(data / "headset" / "last-launch", plan.package);
  } catch (const std::exception&) {
    log::warn("headset", "Could not save the last launch for debug reports.");
  }
}

static fs::path game_obb(std::string_view package) {
  JNIEnv* env = jni::env();
  jni::LocalFrame frame(env);
  const auto path = call("obbPath", "(Ljava/lang/String;)Ljava/lang/String;", text(env, package));
  return paths::from_utf8(path);
}

Check check(const std::vector<library::Install>& installs,
            const std::function<std::string(const library::Install&)>& name, std::string_view package,
            const fs::path& data, const nh::LayerApprovals& approvals) {
  Check out;
  try {
    const auto& p = probed();
    auto current = p.host;
    current.layer_providers = available_layers();
    current.approved_layers = approvals;
    const auto enabled = current.enabled_layers();
    out.text = describe_host(current, p.facts);
    for (const auto& install : installs) {
      GameFacts game{.name = name(install), .package = install.plan.package, .version = install.plan.version};
      try {
        if (const auto* apk = first(install.plan, "apk"))
          game.apk = nh::profile(install.directory / paths::from_utf8(apk->name));
        else
          game.apk_error = "the install has no APK";
      } catch (const std::exception& e) {
        game.apk_error = e.what();
      }
      auto target = install.plan;
      try {
        if (nh::use_player(current) && paths::safe_package(game.package) &&
            !game.package.starts_with(android::kPlayerPrefix)) {
          const auto player = android::player_package(game.package);
          if (android::find_player(data, player)) target.package = player;
        }
        const auto state = installed(target, data, enabled);
        game.installed_version = state.version;
        game.signed_by_venture = state.ours;
        game.adapted_current = state.current;
        if (state.current && std::ranges::find(current.xr_permissions, pico_scene::permission) != current.xr_permissions.end()) {
          JNIEnv* env = jni::env();
          jni::LocalFrame frame(env);
          const auto granted = env->CallStaticBooleanMethod(jni::classes().installer,
              method(env, "permissionGranted", "(Ljava/lang/String;Ljava/lang/String;)Z"),
              text(env, target.package), text(env, pico_scene::permission));
          if (jni::take_exception(env).empty()) game.spatial_permission = granted;
        }
      } catch (const std::exception& e) {
        game.apk_error += (game.apk_error.empty() ? "" : "; ") + std::string(e.what());
      }
      out.text += describe_game(game, current);
      if (target.package != game.package)
        out.text += "Hosted APK: verified during setup, separate Android game process\n";
      if (game.adapted_current && paths::safe_name(target.package)) {
        const auto obb = game_obb(target.package);
        if (obb.is_absolute()) out.text += describe_activity(obb);
        // Other games can contribute only a cached exit from this run.
        if (target.package != game.package) {
          JNIEnv* env = jni::env();
          jni::LocalFrame frame(env);
          const auto reason = call("playerExit", "(Ljava/lang/String;Z)Ljava/lang/String;",
                                   text(env, target.package), jboolean(package == game.package));
          if (!reason.empty()) out.text += "Android game exit: " + reason + "\n";
        }
      }
    }
    if (installs.empty()) out.text += "\nNo games installed in Venture.\n";
    // The logs the Venture libraries in the game wrote (android_game/game_log.h,
    // and the Quest layer's quest_layer/records.h).
    if (!package.empty() && paths::safe_name(package)) {
      auto selected = std::string(package);
      if (nh::use_player(current) && paths::safe_package(package) && !package.starts_with(android::kPlayerPrefix)) {
        const auto player = android::player_package(package);
        if (android::find_player(data, player)) selected = player;
      }
      const auto folder = game_obb(selected) / "venture";
      if (!folder.is_absolute()) return out;
      for (const char* file : {"vrapi.log", "platform.log", "questlayer.log", "vrapi.prev.log", "platform.prev.log",
                               "questlayer.prev.log"})
        if (std::error_code ec; fs::is_regular_file(folder / file, ec)) out.logs.push_back(folder / file);
    }
  } catch (const std::exception& e) {
    out.text += std::format("The headset check stopped: {}\n", e.what());
  }
  return out;
}

void update_self(const fs::path& apk) {
  JNIEnv* env = jni::env();
  jni::LocalFrame frame(env);
  jobject context = jni::context();
  jclass cls = env->GetObjectClass(context);
  jmethodID name = env->GetMethodID(cls, "getPackageName", "()Ljava/lang/String;");
  auto package = name ? static_cast<jstring>(env->CallObjectMethod(context, name)) : nullptr;
  check(jni::take_exception(env));
  if (!package) throw std::runtime_error("Could not install the update.");
  check(call("install", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", java_path(env, apk), package));
}
}  // namespace venture::launcher::headset
