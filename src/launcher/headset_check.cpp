// SPDX-License-Identifier: GPL-3.0-or-later
#include "launcher/headset_check.h"
#include "quest_layer/startup_calls.h"

#include <algorithm>
#include <format>
#include <fstream>

namespace venture::launcher::headset {
namespace nh = android::native_host;
namespace {
std::string join(const std::vector<std::string>& items, std::string_view separator = ", ") {
  std::string out;
  for (const auto& item : items) out += (out.empty() ? "" : std::string(separator)) + item;
  return out.empty() ? "none" : out;
}
const char* yes(bool value) { return value ? "yes" : "no"; }
const char* supply_name(nh::Supply supply) {
  switch (supply) {
    case nh::Supply::vrintegration: return "Venture's legacy VR scheduling support";
    case nh::Supply::vrapi: return "Venture's VrApi (on the headset's OpenXR runtime)";
    case nh::Supply::openxr_loader: return "the Khronos loader (finds the headset's runtime)";
    case nh::Supply::platform: return "Venture's Platform loader";
    case nh::Supply::platform_alias: return "an alias of Venture's Platform loader";
  }
  return "?";
}
}  // namespace

std::string describe_host(const nh::HostProfile& host, const HostFacts& facts) {
  std::string out;
  if (!facts.device.empty()) out += std::format("Device: {}\n", facts.device);
  out += std::format("Android API {}, page size {}\n", host.android_api, facts.page_size);
  out += std::format("ABIs Venture uses, preferred first: {}\n", join(host.abis));
  out += std::format("32-bit ABIs (Build.SUPPORTED_32_BIT_ABIS): {}\n", join(facts.abis32));
  const bool a32 = std::ranges::find(host.abis, "armeabi-v7a") != host.abis.end();
  out += a32 ? "ARM32 games: run natively with Venture's 32-bit libraries\n"
             : "ARM32 games: cannot run here (the CPU has no 32-bit mode)\n";
  if (facts.runtime.empty())
    out += "OpenXR: no runtime answered through the Khronos loader\n";
  else
    out += std::format("OpenXR: {}, accepts version 1.{}\n", facts.runtime, host.xr_api_minor);
  for (const auto& r : facts.runtimes)
    out += std::format("Runtime broker ({}, {}): {} {}{}\n", r.broker, r.abi, r.package, r.library,
                       r.present ? "" : " (library not found)");
  if (facts.runtimes.empty()) out += "Runtime brokers: none answered\n";
  for (const auto& [abi, library] : host.xr_system_libraries)
    out += std::format("System runtime manifest ({}): {}\n", abi, library);
  std::vector<std::string> providers;
  for (const auto& p : host.layer_providers) providers.push_back(std::format("{} {}", p.package, p.version));
  out += std::format("OpenXR layers offered by installed apps: {}\n", join(providers));
  providers.clear();
  for (const auto& p : host.enabled_layers()) providers.push_back(p.package);
  out += std::format("OpenXR layer providers enabled: {}\n", join(providers));
  std::vector<std::string> extensions;
  for (const auto& [name, version] : host.xr_extensions) extensions.push_back(std::format("{} v{}", name, version));
  out += std::format("OpenXR extensions ({}): {}\n", extensions.size(), join(extensions));
  out += std::format("Meta VrApi on the device: {}; Oculus Platform service: {}\n", yes(host.vrapi),
                     yes(host.platform_service));
  out += std::format("Venture may install apps: {}\n", yes(facts.install_permission));
  out += std::format("Venture may place expansion files in Android/obb: {}\n", yes(facts.obb_access));
  out += std::format("Launch categories its VR apps share: {}\n", join(host.launch_categories));
  std::vector<std::string> metadata;
  for (const auto& [key, value] : host.launch_metadata) metadata.push_back(key + "=" + value);
  out += std::format("Launch meta-data its VR apps share: {}\n", join(metadata));
  return out;
}

std::string describe_linux(const LinuxFacts& facts) {
  std::string out;
  out += std::format("Sandbox: {}\n", facts.sandbox.empty() ? "none" : facts.sandbox);
  if (!facts.session.empty()) out += std::format("Launcher display: {}\n", facts.session);
  if (!facts.runtime.empty()) {
    out += facts.runtime;
    if (out.back() != '\n') out += '\n';
  }
  if (!facts.runtime_error.empty())
    out += std::format("venture-runtime --host-check: {}\n", facts.runtime_error);
  else if (facts.runtime.empty())
    out += "venture-runtime --host-check: printed nothing\n";
  return out;
}

std::string_view install_conflict(std::int64_t installed_version, bool signed_by_venture) {
  if (installed_version < 0 || signed_by_venture) return {};
  return "Venture cannot verify the installed copy with this headset's game key. "
         "The game and its saves were left in place. Uninstalling the game may erase saves.";
}

std::string describe_game(const GameFacts& game, const nh::HostProfile& host) {
  std::string out = std::format("\n--- {} ({}) {} ---\n", game.name.empty() ? game.package : game.name, game.package,
                                game.version);
  if (game.installed_version < 0)
    out += "On the headset: not installed\n";
  else
    out += std::format("On the headset: version code {}, signed by Venture: {}, adapted by this Venture: {}\n",
                       game.installed_version, yes(game.signed_by_venture), yes(game.adapted_current));
  if (const auto reason = install_conflict(game.installed_version, game.signed_by_venture); !reason.empty())
    out += std::format("Blocked before installation: {}\n", reason);
  if (!game.apk) {
    out += std::format("APK: could not be read ({})\n", game.apk_error.empty() ? "missing" : game.apk_error);
    return out;
  }
  const auto& apk = *game.apk;
  std::vector<std::string> slices;
  for (const auto& [abi, libraries] : apk.slices) slices.push_back(std::format("{} ({} libraries)", abi, libraries.size()));
  out += std::format("APK: API {} to {}, native code: {}\n", apk.min_sdk, apk.target_sdk,
                     slices.empty() ? std::string("none") : join(slices));
  const auto plan = nh::plan(apk, host);
  if (plan.pico_scene && game.spatial_permission)
    out += std::format("PICO spatial data permission granted: {}\n", yes(*game.spatial_permission));
  switch (plan.execution) {
    case nh::Execution::native:
      out += plan.abi.empty() ? "Runs: natively (no native code)\n" : std::format("Runs: natively, {}\n", plan.abi);
      break;
    case nh::Execution::translated_a32:
      out += "Runs: not here; its ARM32 code needs a CPU with a 32-bit mode\n";
      break;
    case nh::Execution::unsupported: out += "Runs: not here\n"; break;
  }
  for (const auto& r : plan.replace) out += std::format("Replaced: {} with {}\n", r.library, supply_name(r.with));
  if (plan.quest_layer)
    out += std::format("Quest layer: answers {}{}\n", join(plan.layer_extensions),
                       plan.lower_api_version ? "; runs the game's OpenXR 1.1 on the runtime's 1.0" : "");
  if (plan.meta_java) out += "Meta's Java classes: added where the game lacks them\n";
  if (plan.horizon_audio_fallback) out += "Horizon spatial audio: unavailable on PICO (SDK fallback)\n";
  if (!plan.add_categories.empty()) out += std::format("Launch categories added: {}\n", join(plan.add_categories));
  for (const auto& [key, value] : plan.set_metadata) out += std::format("Meta-data set: {}={}\n", key, value);
  for (const auto& blocker : plan.blockers) out += std::format("Blocked: {}\n", blocker);
  return out;
}

std::string describe_activity(const std::filesystem::path& obb) {
  namespace fs = std::filesystem;
  // Each Play replaces the settings even when all assets are already current.
  // An earlier session's log could otherwise mask a failure before OpenXR.
  auto modified = [](const fs::path& file) -> std::optional<fs::file_time_type> {
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(file, ec))) return {};
    auto time = fs::last_write_time(file, ec);
    if (ec) return {};
    return time;
  };
  const auto start = modified(obb / "venture-settings.json");
  if (!start) return {};
  const auto folder = obb / "venture";
  const auto read_prefix = [](const fs::path& path, std::size_t limit) {
    std::ifstream file(path, std::ios::binary);
    std::string prefix(limit, '\0');
    file.read(prefix.data(), std::streamsize(prefix.size()));
    prefix.resize(std::size_t(file.gcount()));
    return prefix;
  };
  std::vector<std::string> events;
  const auto launch = folder / "launch.log";
  if (modified(launch) >= start) {
    const auto prefix = read_prefix(launch, 4096);
    for (const char* marker : {"resources mounted", "activity created", "activity resumed", "activity destroyed"})
      if (prefix.contains(marker)) events.emplace_back(marker);
  }
  const auto platform = folder / "platform.log";
  if (modified(platform) >= start) {
    events.emplace_back("Platform log");
    // Only the selected title includes a full Platform log. Flag startup
    // failures for other titles without copying arguments, IDs or free text.
    const auto prefix = read_prefix(platform, 16384);
    if (prefix.contains("[ovrplatform] initialization failed error="))
      events.emplace_back("Platform initialization failed");
    for (const char* name : {"ovr_Entitlement_GetIsViewerEntitled", "ovr_User_GetLoggedInUser",
                             "ovr_CloudStorage2_GetUserDirectoryPath", "ovr_User_GetBlockedUsers"}) {
      const auto tag = std::string("[ovrplatform] ") + name + " request=";
      auto lines = std::string_view(prefix);
      for (auto pos = lines.find(tag); pos != lines.npos; pos = lines.find(tag)) {
        lines.remove_prefix(pos + tag.size());
        const auto line = lines.substr(0, lines.find('\n'));
        if (line.contains(" error=")) {
          events.emplace_back(std::string(name) + (line.ends_with(" error=-20000") ? " unsupported" : " failed"));
          break;
        }
      }
    }
  }
  if (modified(folder / "vrapi.log") >= start) events.emplace_back("VrApi log");
  const auto loader = folder / "openxr-loader.log";
  if (modified(loader) >= start) {
    std::ifstream file(loader, std::ios::binary);
    char status[32];
    file.read(status, sizeof status);
    const std::string_view result(status, std::size_t(file.gcount()));
    for (const char* marker : {"initialized", "no application", "initialization failed", "link failed"})
      if (result == marker) events.emplace_back(std::string("OpenXR loader ") + marker);
  }
  const auto xr = folder / "questlayer.log";
  if (modified(xr) >= start) {
    events.emplace_back("OpenXR layer log");
    // Keep other games' logs private. Only the selected game contributes
    // raw logs to the report. Never include a game's text in these markers.
    auto prefix = read_prefix(xr, 32768);
    // OVRPlugin can query the headset and Vulkan extensions in a temporary
    // instance. Its successful calls say nothing about the second startup.
    const auto latest = prefix.rfind("] instance: ");
    if (latest != prefix.npos && prefix.find("] instance destroyed") < latest &&
        prefix.find("] session created") > latest) {
      events.emplace_back("earlier instance closed before session");
      prefix.erase(0, latest);
    }
    // Different engines enumerate views and select their Vulkan device in
    // different orders. Keep the first occurrence of each fixed label in log
    // order, including a failure followed by a successful retry.
    struct Step {
      std::size_t position;
      std::string label;
    };
    std::vector<Step> steps;
    const auto note = [&](std::string_view marker, std::string_view label) {
      const auto pos = prefix.find(marker);
      if (pos == std::string::npos) return false;
      steps.push_back({pos, std::string(label)});
      return true;
    };
    if (note("] instance creation failed", "instance creation failed")) {
      // Games can probe several configurations. Keep the actual OpenXR
      // results without copying extension lists or free text from the log.
      for (const auto* code : {"XR_ERROR_VALIDATION_FAILURE", "XR_ERROR_RUNTIME_FAILURE",
                               "XR_ERROR_OUT_OF_MEMORY", "XR_ERROR_API_VERSION_UNSUPPORTED",
                               "XR_ERROR_INITIALIZATION_FAILED", "XR_ERROR_FUNCTION_UNSUPPORTED",
                               "XR_ERROR_EXTENSION_NOT_PRESENT", "XR_ERROR_LIMIT_REACHED",
                               "XR_ERROR_API_LAYER_NOT_PRESENT", "XR_ERROR_PERMISSION_INSUFFICIENT",
                               "XR_ERROR_EXTENSION_DEPENDENCY_NOT_ENABLED", "XR_ERROR_RUNTIME_UNAVAILABLE",
                               "XR_ERROR_NAME_INVALID"})
        note(std::string("] instance creation failed: ") + code + ";", code);
      note("] instance creation failed: the runtime lacks a core function", "missing core function");
    }
    if (!note("] created on ", "instance created")) note("] created;", "instance created");
    note("] shim: active translated controller /interaction_profiles/bytedance/pico4s_controller", "PICO 4 Ultra controller active");
    note("] shim: active translated controller /interaction_profiles/bytedance/pico_ultra_controller_bd", "PICO Ultra controller active");
    note("] shim: active translated controller /interaction_profiles/bytedance/pico4_controller", "PICO 4 controller active");
    note("] shim: active translated controller /interaction_profiles/bytedance/pico_neo3_controller", "PICO Neo 3 controller active");
    note("] shim: active translated controller /interaction_profiles/khr/simple_controller", "simple controller active");
    for (const char* marker : {"session created",
                               "projection frame accepted", "passthrough frame accepted",
                               "shim: clipped a projection rectangle", "shim: clipped an overlay rectangle",
                               "shim: kept PICO's default Vulkan sampler", "shim: kept PICO's default passthrough style",
                               "shim: using PICO's Android Surface queue", "shim: derived hand outputs from PICO joints",
                               "shim: using PICO hand interaction",
                               "shim: removed duplicate PICO instance extensions", "shim: enabled PICO swapchain dependencies",
                               "shim: protected the Android game looper at OpenXR startup",
                               "shim: disabled eye-tracked foveation on PICO 4 Ultra",
                               "shim: skipped PICO 4 Ultra eye foveation query",
                               "shim: skipped inactive eye foveation query on PICO",
                               "scene: room layout available", "scene: no usable entities", "scene: no complete room layout",
                               "scene: spatial data permission denied", "scene: query failed"})
      note(std::string("] ") + marker, marker);
    for (auto call : quest_layer::kStartupCalls) {
      const auto tag = std::string("] ") + std::string(call);
      const bool failed = note(tag + " returned ", std::string(call) + " failed");
      if (!note(tag + " completed", std::string(call) + " completed") && !failed)
        note(tag + " entered", std::string(call) + " entered");
    }
    for (const char* call : {"xrCreateSwapchainAndroidSurfaceKHR",
                             "xrCreateHandTrackerEXT", "xrLocateHandJointsEXT", "xrGetHandMeshFB", "xrCreatePassthroughFB",
                             "xrCreatePassthroughLayerFB", "xrPassthroughLayerSetStyleFB", "xrUpdateSwapchainFB"})
      note(std::string("] ") + call + " returned ", std::string(call) + " failed");
    note("] xrEndFrame returned XR_ERROR_SWAPCHAIN_RECT_INVALID", "XR_ERROR_SWAPCHAIN_RECT_INVALID");
    std::ranges::stable_sort(steps, {}, &Step::position);
    for (auto& step : steps) events.push_back(std::move(step.label));
  }
  return "Game records since last setup: " + join(events) + "\n";
}
}  // namespace venture::launcher::headset
