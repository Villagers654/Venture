// SPDX-License-Identifier: GPL-3.0-or-later
// Diagnostic test builds only. Observe loaded library origins inside the
// signed test process. No addresses, install paths or game data are logged.
#include <android/log.h>
#include <jni.h>
#include <dlfcn.h>
#include <link.h>

#include <array>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>

namespace {
using namespace std::literals;
constexpr std::array names{
    "libventure_xr_audit.so"sv, "libventure_quest_layer.so"sv, "libvrapi.so"sv, "libopenxr_loader.so"sv,
    "libvrintegrationloader.so"sv, "libovrplatformloader.so"sv, "libovrplatform.so"sv,
    "libOVRPlugin.so"sv, "libOculusXRPlugin.so"sv, "libOVRMrcLib.so"sv, "libOculusPlugin.so"sv,
    "libOVRMrcLib.oculus.so"sv, "libventure_legacy_abi.so"sv, "libUnityOpenXR.so"sv,
    "libunity.so"sv, "libUnreal.so"sv, "libUE4.so"sv, "libil2cpp.so"sv,
    "libopenxr_runtime.so"sv, "libopenxr_runtime_oculus.so"sv, "libvrintegration.so"sv,
    "libossdk.oculus.so"sv, "libossdk.so"sv, "libhzos.meta.so"sv, "libopenxr_forward_loader.so"sv,
    "libovrservice.so"sv, "libOVRKernel.so"sv, "libOculusInitPlugin.so"sv,
    "LibRuntimeOptimizer.so"sv, "libRuntimeOptimizer.so"sv, "libripcclient.oculus.so"sv,
    "libOVRMetricsTool.so"sv, "libloaderimpl.so"sv, "libVkLayer_meta_intercept.so"sv};
static_assert(names.size() <= 64);
struct Audit {
  std::string_view lib, apk;
  std::uint64_t local{}, foreign{};
  bool plugin = false;
  std::set<std::string> vendor;
};
int visit(dl_phdr_info* item, size_t, void* raw) {
  if (!item->dlpi_name) return 0;
  auto& a = *static_cast<Audit*>(raw);
  const std::string_view path(item->dlpi_name);
  auto leaf = path.substr(path.rfind('/') + 1);
  const bool packaged = (path.starts_with(a.lib) && path.substr(a.lib.size()).starts_with("/")) ||
                        (path.starts_with(a.apk) && path.substr(a.apk.size()).starts_with("!/lib/"));
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (leaf != names[i]) continue;
    if (packaged && leaf == "libOVRPlugin.so") a.plugin = true;
    (packaged ? a.local : a.foreign) |= std::uint64_t{1} << i;
    return 0;
  }
  if (!packaged && (leaf.ends_with(".oculus.so") || leaf.ends_with(".meta.so")) &&
      leaf.size() < 120 && (leaf.starts_with("lib") || leaf.starts_with("Lib")) &&
      leaf.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.") == leaf.npos)
    a.vendor.emplace(leaf);
  return 0;
}
bool local_plugin = false;
}  // namespace

extern "C" JNIEXPORT void JNICALL Java_org_venture_1emu_test_RuntimeAudit_sample(
    JNIEnv* env, jclass, jstring lib, jstring apk, jint number) {
  if (!lib || !apk) return;
  const char* dir = env->GetStringUTFChars(lib, nullptr);
  if (!dir) return;
  const char* source = env->GetStringUTFChars(apk, nullptr);
  if (source) {
    Audit audit{dir, source};
    dl_iterate_phdr(visit, &audit);
    // Android's audio framework can already contain the OS audio tap
    // client before the first activity. Record that baseline separately.
    // A new load during gameplay still fails the audit.
    static std::set<std::string> vendor;
    static bool audio_inherited = false;
    if (!number) audio_inherited = audit.vendor.contains("libaudiotapper.oculus.so");
    for (const auto& name : audit.vendor) {
      if (!vendor.insert(name).second) continue;
      if (audio_inherited && name == "libaudiotapper.oculus.so")
        __android_log_print(ANDROID_LOG_INFO, "VentureAudit", "inherited %s", name.c_str());
      else
        __android_log_print(ANDROID_LOG_ERROR, "VentureAudit", "external %s", name.c_str());
    }
    local_plugin = audit.plugin && !audit.foreign && vendor.size() == (audio_inherited ? 1 : 0);
    // Startup runs before the single sampling thread is launched.
    static std::uint64_t local{}, foreign{};
    if (number == 0 || number == 4 || number == 12 || number % 10 == 0)
      __android_log_print(ANDROID_LOG_INFO, "VentureAudit", "sample %d", number);
    for (std::size_t i = 0; i < names.size(); ++i) {
      const auto bit = std::uint64_t{1} << i;
      if ((audit.local & ~local) & bit)
        __android_log_print(ANDROID_LOG_INFO, "VentureAudit", "packaged %s", names[i].data());
      if ((audit.foreign & ~foreign) & bit)
        __android_log_print(ANDROID_LOG_ERROR, "VentureAudit", "external %s", names[i].data());
    }
    local |= audit.local;
    foreign |= audit.foreign;
    env->ReleaseStringUTFChars(apk, source);
  }
  env->ReleaseStringUTFChars(lib, dir);
}

// Optional engine diagnosis. Never load an absent plugin. Only sample the
// process's packaged SDK when the harness explicitly requested this.
extern "C" JNIEXPORT void JNICALL Java_org_venture_1emu_test_RuntimeAudit_pluginState(
    JNIEnv*, jclass) {
  if (!local_plugin) return;
  auto* p = dlopen("libOVRPlugin.so", RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD);
  if (!p) return;
  auto property = [&](const char* name) -> int {
    auto read = reinterpret_cast<int (*)()>(dlsym(p, name));
    return read ? read() : -1;
  };
  const int active = property("ovrp_GetInitialized");
  int vr = -1, input = -1, headset = -1, present = -1;
  if (active > 0) {
    vr = property("ovrp_GetAppHasVrFocus");
    headset = property("ovrp_GetSystemHeadsetType");
    present = property("ovrp_GetUserPresent");
    auto read = reinterpret_cast<int (*)(int*)>(dlsym(p, "ovrp_GetAppHasInputFocus"));
    if (read && read(&input) < 0) input = -1;
    auto controller = [&](const char* name) -> int {
      auto status = reinterpret_cast<int (*)(unsigned*)>(dlsym(p, name));
      unsigned mask{};
      return status && status(&mask) >= 0 ? static_cast<int>(mask) : -1;
    };
    __android_log_print(ANDROID_LOG_INFO, "VentureAudit", "controller state %d %d",
                        controller("ovrp_GetConnectedControllers2"), controller("ovrp_GetActiveController2"));
    // Presence and tracking are separate from the input button masks.
    // Query the bundled plugin's public node API only. Record state bits
    // for left hand, right hand and head, never actual pose coordinates.
    auto nodes = [&](const char* name) -> int {
      auto read_node = reinterpret_cast<int (*)(int)>(dlsym(p, name));
      if (!read_node) return -1;
      return (read_node(3) == 1 ? 1 : 0) | (read_node(4) == 1 ? 2 : 0) | (read_node(9) == 1 ? 4 : 0);
    };
    __android_log_print(ANDROID_LOG_INFO, "VentureAudit", "node state %d %d %d", nodes("ovrp_GetNodePresent"),
                        nodes("ovrp_GetNodePositionTracked"), nodes("ovrp_GetNodeOrientationTracked"));
  }
  __android_log_print(ANDROID_LOG_INFO, "VentureAudit", "plugin state %d %d %d %d %d",
                      active, vr, input, headset, present);
  dlclose(p);
  if (active <= 0) return;
  auto* xr = dlopen("libOculusXRPlugin.so", RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD);
  if (!xr) return;
  auto flag = [&](const char* name) -> int {
    auto get = reinterpret_cast<bool (*)()>(dlsym(xr, name));
    return get ? static_cast<int>(get()) : -1;
  };
  __android_log_print(ANDROID_LOG_INFO, "VentureAudit", "display state %d %d %d %d",
                      flag("GetIsSupportedDevice"), flag("GetAppHasInputFocus"),
                      flag("GetAppShouldQuit"), flag("GetShouldRestartSession"));
  dlclose(xr);
}
