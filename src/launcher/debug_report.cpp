#include "launcher/debug_report.h"
#include "launcher/diagnosis.h"
#include "launcher/updater.h"
#include "common/environment.h"
#include "common/http/client.h"
#include "common/injected_modules.h"
#include "common/library/library.h"
#include "common/openxr_layers.h"
#include "common/process.h"
#include "common/saves_migration.h"
#include "common/stall_record.h"
#include "common/standalone.h"
#include "common/library/mods.h"
#include "common/steam_library.h"
#include "common/json.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <unordered_map>
#include <mutex>
#include <optional>
#include <ranges>
#include <regex>
#include <set>
#include <sstream>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#else
#include <sys/statfs.h>
#include <sys/utsname.h>
#include <unistd.h>
extern char **environ;
#endif

namespace venture::launcher {
namespace {
// Each log keeps its end, where a failure is, and a long one its start. The logs share a budget that
// keeps the whole report under the paste service's 1 MB limit, most important
// first; redaction changes the size by a little at most.
constexpr size_t kRuntimeLog = 448 << 10, kSideLog = 128 << 10, kLauncherLog = 128 << 10;
constexpr size_t kReportBudget = 900'000, kPasteLimit = 1'000'000;
constexpr size_t kKeptReports = 10;
constexpr const char *kPasteDays = "90";

std::string read_file(const fs::path &file, size_t limit = 64 << 10) {
  std::ifstream in(file, std::ios::binary);
  std::string text(limit, '\0');
  in.read(text.data(), std::streamsize(limit));
  text.resize(size_t(in.gcount()));
  return text;
}

std::string local_time(std::chrono::system_clock::time_point t, const char *format = "%Y-%m-%d %H:%M:%S") {
  std::time_t time = std::chrono::system_clock::to_time_t(t);
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &time);
#else
  localtime_r(&time, &tm);
#endif
  char text[64];
  return std::string(text, std::strftime(text, sizeof text, format, &tm));
}
std::string local_time(fs::file_time_type t) {
  return local_time(std::chrono::system_clock::now() +
                    std::chrono::duration_cast<std::chrono::system_clock::duration>(t - fs::file_time_type::clock::now()));
}

#ifdef _WIN32
std::string narrow(const std::wstring &s) { return paths::utf8(fs::path(s)); }

// A string value; for REG_MULTI_SZ (multi = true) its first string.
std::wstring reg_string(HKEY root, const wchar_t *key, const wchar_t *value, bool multi = false) {
  const DWORD types = multi ? RRF_RT_REG_SZ | RRF_RT_REG_MULTI_SZ : RRF_RT_REG_SZ;
  DWORD size = 0;
  if (RegGetValueW(root, key, value, types, nullptr, nullptr, &size) != ERROR_SUCCESS || size < 2)
    return {};
  std::wstring out(size / 2, L'\0');
  if (RegGetValueW(root, key, value, types, nullptr, out.data(), &size) != ERROR_SUCCESS) return {};
  out.resize(wcsnlen(out.c_str(), out.size()));
  return out;
}

// A Vulkan driver manifest path, flagged when the file is gone (the loader
// then skips that driver without a message).
std::string manifest(const std::string &path) {
  std::error_code ec;
  return fs::exists(paths::from_utf8(path), ec) ? path : path + " (file missing)";
}

std::optional<DWORD> reg_dword(HKEY root, const wchar_t *key, const wchar_t *value) {
  DWORD v = 0, size = sizeof v;
  if (RegGetValueW(root, key, value, RRF_RT_REG_DWORD, nullptr, &v, &size) != ERROR_SUCCESS) return {};
  return v;
}

// The values of a loader key (layer and runtime lists): manifest path and its
// DWORD (0 = enabled for layers).
std::vector<std::pair<std::string, DWORD>> reg_values(HKEY root, const wchar_t *key) {
  std::vector<std::pair<std::string, DWORD>> out;
  HKEY h;
  if (RegOpenKeyExW(root, key, 0, KEY_READ, &h) != ERROR_SUCCESS) return out;
  for (DWORD i = 0;; ++i) {
    wchar_t name[2048];
    DWORD name_size = DWORD(std::size(name)), type = 0, data = 0, data_size = sizeof data;
    LONG r = RegEnumValueW(h, i, name, &name_size, nullptr, &type, reinterpret_cast<BYTE *>(&data), &data_size);
    if (r == ERROR_NO_MORE_ITEMS) break;
    if (r == ERROR_SUCCESS || r == ERROR_MORE_DATA) out.emplace_back(narrow(name), type == REG_DWORD ? data : 0);
  }
  RegCloseKey(h);
  return out;
}

std::vector<std::wstring> reg_subkeys(HKEY root, const wchar_t *key) {
  std::vector<std::wstring> out;
  HKEY h;
  if (RegOpenKeyExW(root, key, 0, KEY_READ, &h) != ERROR_SUCCESS) return out;
  for (DWORD i = 0;; ++i) {
    wchar_t name[256];
    DWORD size = DWORD(std::size(name));
    if (RegEnumKeyExW(h, i, name, &size, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
    out.emplace_back(name);
  }
  RegCloseKey(h);
  return out;
}

void system_section(std::string &out) {
  const wchar_t *nt = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
  std::string build = narrow(reg_string(HKEY_LOCAL_MACHINE, nt, L"CurrentBuildNumber"));
  auto ubr = reg_dword(HKEY_LOCAL_MACHINE, nt, L"UBR");
  out += std::format("OS: Windows {} build {}{} ({})\n", std::atoi(build.c_str()) >= 22000 ? "11" : "10", build,
                     ubr ? std::format(".{}", *ubr) : "",
                     narrow(reg_string(HKEY_LOCAL_MACHINE, nt, L"DisplayVersion")));
  out += std::format("CPU: {} ({} threads)\n",
                     narrow(reg_string(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                                       L"ProcessorNameString")),
                     std::thread::hardware_concurrency());
  MEMORYSTATUSEX memory{.dwLength = sizeof(MEMORYSTATUSEX)};
  if (GlobalMemoryStatusEx(&memory))
  {
    out += std::format("RAM: {:.1f} GiB, {:.1f} GiB available\n", memory.ullTotalPhys / 1073741824.0,
                       memory.ullAvailPhys / 1073741824.0);
    // The commit limit (RAM plus page file): GPU drivers charge video memory
    // to it, and a small page file fails allocations with RAM still free.
    out += std::format("Commit limit: {:.1f} GiB, {:.1f} GiB available\n", memory.ullTotalPageFile / 1073741824.0,
                       memory.ullAvailPageFile / 1073741824.0);
  }
  {
    // Power: a laptop on battery or a power saver plan runs the CPU and GPU slowly.
    std::string power;
    SYSTEM_POWER_STATUS status{};
    if (GetSystemPowerStatus(&status) && status.BatteryFlag != 128 && status.BatteryFlag != 255)
      power = std::format("{}, battery {}%", status.ACLineStatus == 1 ? "plugged in" : "on battery",
                          status.BatteryLifePercent <= 100 ? int(status.BatteryLifePercent) : -1);
    const auto scheme = narrow(reg_string(HKEY_LOCAL_MACHINE,
                                          L"SYSTEM\\CurrentControlSet\\Control\\Power\\User\\PowerSchemes",
                                          L"ActivePowerScheme"));
    struct Plan {
      const char *guid, *name;
    };
    static constexpr Plan plans[] = {{"381b4222-f694-41f0-9685-ff5bb260df2e", "Balanced"},
                                     {"8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c", "High performance"},
                                     {"a1841308-3541-4fab-bc81-f71556f20b4a", "Power saver"},
                                     {"e9a42b02-d5df-448d-aa00-03f14749eb61", "Ultimate Performance"}};
    std::string plan = scheme.empty() ? "unknown" : scheme;
    for (const auto &p : plans)
      if (scheme == p.guid) plan = p.name;
    out += std::format("Power: plan {}{}\n", plan, power.empty() ? "" : ", " + power);
    // Hardware-accelerated GPU scheduling (HAGS): 2 on, 1 off.
    if (const auto hags = reg_dword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers",
                                    L"HwSchMode"))
      out += std::format("Hardware-accelerated GPU scheduling: {}\n", *hags == 2 ? "on" : *hags == 1 ? "off" : "?");
  }
  const std::wstring display = L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
  for (const auto &sub : reg_subkeys(HKEY_LOCAL_MACHINE, display.c_str())) {
    std::wstring key = display + L"\\" + sub;
    std::string name = narrow(reg_string(HKEY_LOCAL_MACHINE, key.c_str(), L"DriverDesc"));
    if (name.empty()) continue;
    out += std::format("GPU: {}, driver {}\n", name,
                       narrow(reg_string(HKEY_LOCAL_MACHINE, key.c_str(), L"DriverVersion")));
    // The Vulkan loader finds each adapter's driver here. With none usable it has
    // no window-surface support and ANGLE cannot start (no VK_KHR_surface).
    std::string vulkan = narrow(reg_string(HKEY_LOCAL_MACHINE, key.c_str(), L"VulkanDriverName", true));
    if (!vulkan.empty()) out += std::format("  Vulkan driver: {}\n", manifest(vulkan));
  }
}

void xr_section(std::string &out) {
  const wchar_t *xr = L"SOFTWARE\\Khronos\\OpenXR\\1";
  std::string active = narrow(reg_string(HKEY_LOCAL_MACHINE, xr, L"ActiveRuntime"));
  out += std::format("Active OpenXR runtime: {}\n", active.empty() ? "(none registered)" : active);
  for (auto [root, label] : {std::pair{HKEY_LOCAL_MACHINE, "machine"}, std::pair{HKEY_CURRENT_USER, "user"}}) {
    for (const auto &[name, value] : reg_values(root, L"SOFTWARE\\Khronos\\OpenXR\\1\\AvailableRuntimes"))
      out += std::format("OpenXR runtime ({}): {}{}\n", label, name, value ? " (disabled)" : "");
    for (const auto &[name, value] : reg_values(root, L"SOFTWARE\\Khronos\\Vulkan\\Drivers"))
      out += std::format("Vulkan driver ({}): {}{}\n", label, manifest(name), value ? " (disabled)" : "");
    for (const auto &[name, value] : reg_values(root, L"SOFTWARE\\Khronos\\Vulkan\\ImplicitLayers"))
      out += std::format("Vulkan implicit layer ({}): {}{}\n", label, name, value ? " (disabled)" : "");
  }
}
#else
std::string gpu_names();
std::string vr_inputs();
void xr_services(std::string &out);
std::string first_line_with(const fs::path &file, std::string_view prefix) {
  std::ifstream in(file);
  for (std::string line; std::getline(in, line);)
    if (line.starts_with(prefix)) return line.substr(prefix.size());
  return {};
}

void system_section(std::string &out) {
  // In a Flatpak /etc/os-release names its runtime; the host's is in /run/host.
  std::error_code host_ec;
  const bool sandboxed = std::getenv("FLATPAK_ID") && fs::exists("/run/host/os-release", host_ec);
  std::string os = first_line_with(sandboxed ? "/run/host/os-release" : "/etc/os-release", "PRETTY_NAME=");
  std::erase(os, '"');
  utsname u{};
  uname(&u);
  out += std::format("OS: {} (kernel {} {})\n", os, u.release, u.machine);
  const char *desktop = std::getenv("XDG_CURRENT_DESKTOP"), *session = std::getenv("XDG_SESSION_TYPE");
  out += std::format("Desktop: {} ({})\n", desktop ? desktop : "unknown", session ? session : "unknown session");
  std::string cpu = first_line_with("/proc/cpuinfo", "model name\t: ");
  // Arm CPUs have no model name there: the device's name from the device tree or firmware.
  if (cpu.empty()) cpu = read_file("/sys/firmware/devicetree/base/model");
  if (cpu.empty()) cpu = read_file("/sys/devices/virtual/dmi/id/product_name");
  std::erase(cpu, '\0');
  std::erase(cpu, '\n');
  out += std::format("CPU: {} ({} threads)\n", cpu, std::thread::hardware_concurrency());
  // Available as the kernel estimates it (MemAvailable: free plus the page cache
  // and reclaimable memory it can give back). _SC_AVPHYS_PAGES is MemFree, which
  // a busy Linux system keeps near zero: a 16 GB Steam Frame showed "0.4 GiB free".
  long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGE_SIZE);
  double available = double(sysconf(_SC_AVPHYS_PAGES)) * size, swap_total = -1, swap_free = 0;
  {
    std::ifstream meminfo("/proc/meminfo");
    for (std::string line; std::getline(meminfo, line);)
      if (line.starts_with("MemAvailable:")) available = std::strtod(line.c_str() + 13, nullptr) * 1024.0;
      else if (line.starts_with("SwapTotal:")) swap_total = std::strtod(line.c_str() + 10, nullptr) * 1024.0;
      else if (line.starts_with("SwapFree:")) swap_free = std::strtod(line.c_str() + 9, nullptr) * 1024.0;
  }
  out += std::format("RAM: {:.1f} GiB, {:.1f} GiB available\n", double(pages) * size / 1073741824.0,
                     available / 1073741824.0);
  // Little or no swap makes the kernel's OOM killer end the game where Windows would page.
  if (swap_total >= 0)
    out += std::format("Swap: {:.1f} GiB, {:.1f} GiB free\n", swap_total / 1073741824.0, swap_free / 1073741824.0);
  {
    // Power: a laptop on battery or a power-saver profile runs the CPU and GPU slowly.
    std::string power = read_file("/sys/firmware/acpi/platform_profile", 64);
    if (!power.empty()) power = "profile " + power;
    std::erase(power, '\n');
    std::error_code ec;
    for (const auto &supply : fs::directory_iterator("/sys/class/power_supply", ec)) {
      std::string type = read_file(supply.path() / "type", 32), status = read_file(supply.path() / "status", 32),
                  capacity = read_file(supply.path() / "capacity", 8);
      if (!type.starts_with("Battery") || capacity.empty()) continue;
      std::erase(status, '\n');
      std::erase(capacity, '\n');
      power += std::format("{}battery {}% ({})", power.empty() ? "" : ", ", capacity, status);
      break;
    }
    if (!power.empty()) out += std::format("Power: {}\n", power);
  }
  // Names and kernel drivers from lspci, else the PCI ids sysfs gives.
  if (auto gpus = gpu_names(); !gpus.empty()) {
    out += gpus;
  } else {
    std::error_code ec;
    for (const auto &card : fs::directory_iterator("/sys/class/drm", ec)) {
      auto name = card.path().filename().string();
      if (!name.starts_with("card") || name.find('-') != std::string::npos) continue;
      auto device = card.path() / "device";
      std::string vendor = read_file(device / "vendor"), id = read_file(device / "device");
      auto driver = fs::read_symlink(device / "driver", ec).filename().string();
      std::erase(vendor, '\n');
      std::erase(id, '\n');
      out += std::format("GPU: {}:{}, driver {}\n", vendor, id, driver);
    }
  }
  out += std::format("VR input devices: {}\n", vr_inputs());
}

void xr_section(std::string &out) {
  xr_services(out);
  std::vector<fs::path> config;
  // Flatpak moves XDG_CONFIG_HOME into the app's folder; the user's own is in
  // ~/.config, and the host's /etc under /run/host.
  const bool sandboxed = std::getenv("FLATPAK_ID") != nullptr;
  const char *xdg_config = std::getenv("XDG_CONFIG_HOME");
  if (xdg_config && *xdg_config) config.emplace_back(xdg_config);
  if (const char *h = std::getenv("HOME"); h && (sandboxed || !xdg_config || !*xdg_config))
    config.push_back(fs::path(h) / ".config");
  if (sandboxed) config.emplace_back("/run/host/etc/xdg");
  config.emplace_back("/etc/xdg");
  config.emplace_back("/etc");
  std::error_code ec;
  for (const auto &dir : config) {
    auto active = dir / "openxr/1/active_runtime.json";
    if (!fs::exists(active, ec) && !fs::is_symlink(active, ec)) continue;
    // A link whose target the sandbox does not show names that target.
    auto target = fs::canonical(active, ec);
    if (ec) target = fs::read_symlink(active, ec);
    out += std::format("Active OpenXR runtime: {} -> {}{}\n", paths::utf8(active), paths::utf8(target),
                       fs::exists(active, ec) ? "" : " (not visible here)");
    break;
  }
  std::vector<fs::path> data;
  if (const char *d = std::getenv("XDG_DATA_HOME"); d && *d) data.emplace_back(d);
  else if (const char *h = std::getenv("HOME")) data.push_back(fs::path(h) / ".local/share");
  for (auto d : {"/usr/local/share", "/usr/share", "/etc"}) data.emplace_back(d);
  for (const auto &dir : data)
    for (const auto &f : fs::directory_iterator(dir / "vulkan/implicit_layer.d", ec))
      out += std::format("Vulkan implicit layer: {}\n", paths::utf8(f.path()));
}
#endif

// Each implicit OpenXR API layer the loader finds, with the state of its
// manifest and library. `broken` gets the enabled ones whose library the
// loader would try and fail to load: with no other layer loading, that fails
// xrCreateInstance whole (xr/openxr_layers.h).
void openxr_layer_section(std::string &out, std::string &broken) {
  for (const auto &path : openxr_layers::implicit_manifests()) {
    const auto layer = openxr_layers::read(path);
    // The loader passes over an unusable manifest and a library path naming no file.
    const bool unusable = layer.problem.starts_with("the manifest");
    const bool skipped = unusable || (layer.library.has_parent_path() && layer.problem.ends_with(" is missing"));
    const bool enabled = unusable || openxr_layers::enabled(layer);
    std::string state = layer.problem.empty() ? "ok" : layer.problem + (skipped ? " (the loader skips it)" : "");
    if (!enabled) state += std::format(" (disabled by {})", layer.disable_environment);
    // The variable a tester sets to run without it (or VENTURE_OPENXR_LAYERS_OFF=<name>).
    else if (!layer.disable_environment.empty()) state += std::format(" (off with {}=1)", layer.disable_environment);
    out += std::format("OpenXR implicit layer: {} ({}), library {}: {}\n", layer.name.empty() ? "unnamed" : layer.name,
                       paths::utf8(path), layer.library_path.empty() ? "none" : layer.library_path, state);
    if (!layer.problem.empty() && !skipped && enabled)
      broken += std::format("OpenXR API layer broken: {} ({}): {}\n", layer.name, paths::utf8(path), layer.problem);
  }
}

void environment_section(std::string &out) {
  std::vector<std::string> lines;
#ifdef _WIN32
  if (wchar_t *block = GetEnvironmentStringsW()) {
    for (wchar_t *p = block; *p; p += wcslen(p) + 1) lines.push_back(narrow(p));
    FreeEnvironmentStringsW(block);
  }
#else
  for (char **p = environ; *p; ++p) lines.emplace_back(*p);
#endif
  std::ranges::sort(lines);
  // Venture's own, the XR and graphics stacks', and the overlays and GPU
  // selections known to break VR games ("NAME=" matches one variable).
  static constexpr std::string_view wanted[] = {
      "VENTURE_", "XR_", "VK_", "OXR_", "STEAMVR_", "PRESSURE_VESSEL_", "VR_OVERRIDE=", "VR_PATHREG_OVERRIDE=",
      "LD_PRELOAD=", "DRI_PRIME=", "MESA_", "TU_DEBUG=", "TU_AUTOTUNE_FLAGS=", "ANGLE_", "__NV_PRIME_RENDER_OFFLOAD=",
      "__GLX_VENDOR_LIBRARY_NAME=", "AMD_VULKAN_ICD=", "MANGOHUD", "DISABLE_MANGOHUD=", "ENABLE_VKBASALT=",
      "OBS_VKCAPTURE=", "XDG_CURRENT_DESKTOP=", "XDG_SESSION_TYPE=", "WAYLAND_DISPLAY=", "DISPLAY="};
  bool any = false;
  for (const auto &line : lines)
    for (std::string_view prefix : wanted)
      if (line.size() > prefix.size() &&
          std::equal(prefix.begin(), prefix.end(), line.begin(),
                     [](char a, char b) { return a == std::toupper(static_cast<unsigned char>(b)); })) {
        out += line + "\n";
        any = true;
        break;
      }
  if (!any) out += "(none set)\n";
}

// The settings a launch of `app_id` uses (settings.json alone does not say
// which apply): the game's own overrides, each effective value and where it
// comes from, and the environment the launch passes, which
// library::launch_environment builds for the launch itself. Variables a launch
// leaves unset are the runtime's defaults unless the launcher inherited them.
void settings_section(std::string &out, const fs::path &data, const std::string &app_id) {
  library::Settings s;
  try {
    s = library::Settings::load(data);
  } catch (const std::exception &e) {
    out += std::format("settings.json could not be read ({}); the launch used the defaults.\n", e.what());
    s = library::Settings::defaults(data);
  }
  const auto environment = library::launch_environment(s, app_id);
  // A variable's value in the launch: set by it, else inherited by the runtime.
  auto variable = [&](std::string_view name) -> std::pair<std::string, const char *> {
    for (const auto &[key, value] : environment)
      if (key == name) return {value, "set"};
    if (const char *inherited = std::getenv(std::string(name).c_str())) return {inherited, "inherited"};
    return {"", nullptr};
  };
  const auto own_display = s.game_display.find(app_id);
  const library::DisplaySettings *game = own_display == s.game_display.end() ? nullptr : &own_display->second;
  const bool own_controls = s.game_controls.contains(app_id);
  const auto global = library::global_display_defaults();
  const auto defaults = library::Settings::defaults(data);
  auto source = [](bool by_game, bool global_default) {
    return by_game ? "game override" : global_default ? "global default" : "global setting";
  };

  out += "Game overrides:";
  if (app_id.empty()) out += " (game not identified; the global settings apply)\n";
  else {
    std::string lines;
    if (game) {
      if (!game->resolution.empty())
        lines += std::format("  resolution: {}\n", library::resolution_environment(*game));
      if (!game->rate.empty()) lines += std::format("  frame rate: {}\n", library::frame_rate_environment(*game));
      if (!game->mirror.empty()) lines += std::format("  mirror: {}\n", game->mirror);
      if (!game->mirror_eye.empty()) lines += std::format("  mirror eye: {}\n", game->mirror_eye);
      if (!game->mirror_fullscreen.empty()) lines += std::format("  mirror fullscreen: {}\n", game->mirror_fullscreen);
      if (!game->pc_audio.empty()) lines += std::format("  PC audio: {}\n", game->pc_audio);
      if (!game->match_resolution.empty())
        lines += std::format("  match game resolution: {}\n", game->match_resolution);
      if (!game->anisotropy.empty()) lines += std::format("  anisotropic filtering: {}\n", game->anisotropy);
      if (!game->foveation.empty()) lines += std::format("  foveated rendering: {}\n", game->foveation);
      if (!game->overlay.empty()) lines += std::format("  performance overlay: {}\n", game->overlay);
      if (!game->texture_compression.empty())
        lines += std::format("  texture compression: {}\n", game->texture_compression);
      if (game->texture_compression_threshold)
        lines += std::format("  texture compression threshold: {}%\n", game->texture_compression_threshold);
      for (const auto &[id, value] : game->advanced) lines += std::format("  advanced {}: {}\n", id, value);
    }
    if (own_controls) lines += std::format("  controls: {}\n", controls::encode(s.game_controls.at(app_id)));
    out += lines.empty() ? " none (the game follows the global settings)\n" : "\n" + lines;
  }

  out += "Effective settings:\n";
  const auto display = library::effective_display(s.display, game);
  {
    const auto value = library::resolution_environment(display);
    std::string text = value == "runtime" ? "the host runtime's recommended size" : value;
    for (const auto &preset : library::headset_presets)
      if (display.resolution == preset.id) text = std::format("{} ({})", preset.name, value);
    if (display.resolution == "percent") text = value + " of the host runtime's pixel count";
    out += std::format("  resolution: {} ({})\n", text,
                       source(game && !game->resolution.empty(), s.display.resolution == global.resolution));
  }
  {
    const auto value = library::frame_rate_environment(display);
    out += std::format("  frame rate: {} ({})\n", value == "runtime" ? "the host runtime's rate" : value + " Hz",
                       source(game && !game->rate.empty(), s.display.rate == global.rate));
  }
  out += std::format("  mirror: {} ({}), eye {} ({})\n", library::mirror_environment(display),
                     source(game && !game->mirror.empty(), s.display.mirror == global.mirror),
                     library::mirror_eye_environment(display),
                     source(game && !game->mirror_eye.empty(), s.display.mirror_eye == global.mirror_eye));
  out += std::format("  mirror fullscreen: {} ({})\n", library::mirror_fullscreen_environment(display),
                     source(game && !game->mirror_fullscreen.empty(),
                            s.display.mirror_fullscreen == global.mirror_fullscreen));
  out += std::format("  PC audio: {} ({})\n", library::pc_audio_environment(display),
                     source(game && !game->pc_audio.empty(), s.display.pc_audio == global.pc_audio));
  out += std::format("  match game resolution: {} ({})\n", library::eye_scale_environment(display),
                     source(game && !game->match_resolution.empty(),
                            s.display.match_resolution == global.match_resolution));
  out += std::format("  anisotropic filtering: {} ({})\n", library::anisotropy_environment(display),
                     source(game && !game->anisotropy.empty(), s.display.anisotropy == global.anisotropy));
  out += std::format("  foveated rendering: {} ({})\n", library::foveation_environment(display),
                     source(game && !game->foveation.empty(), s.display.foveation == global.foveation));
  out += std::format("  foveation strength, fixed: {} ({})\n", library::foveation_fixed_level_environment(display),
                     source(game && !game->foveation_fixed_level.empty(),
                            s.display.foveation_fixed_level == global.foveation_fixed_level));
  out += std::format("  foveation strength, dynamic: {} ({})\n", library::foveation_dynamic_level_environment(display),
                     source(game && !game->foveation_dynamic_level.empty(),
                            s.display.foveation_dynamic_level == global.foveation_dynamic_level));
  out += std::format("  performance overlay: {} ({})\n", library::overlay_environment(display),
                     source(game && !game->overlay.empty(), s.display.overlay == global.overlay));
  {
    // As the runtime reads them (texture.cpp): unset is always, a threshold
    // outside 1-100 is 50%.
    const auto [mode, mode_from] = variable("VENTURE_TEXTURE_COMPRESSION");
    const auto [threshold, threshold_from] = variable("VENTURE_TEXTURE_COMPRESSION_THRESHOLD");
    const bool by_game = game && !game->texture_compression.empty();
    const char *name = mode == "never" || mode == "0" ? "Off" : mode == "auto" || mode == "2" ? "Automatic" : "Always";
    const char *from = mode_from && std::string_view(mode_from) == "inherited"
                           ? "VENTURE_TEXTURE_COMPRESSION in the launcher's environment"
                           : source(by_game, s.texture_compression == defaults.texture_compression);
    out += std::format("  texture compression: {} ({})", name, from);
    if (std::string_view(name) == "Automatic") {
      const long parsed = threshold.empty() ? 0 : std::strtol(threshold.c_str(), nullptr, 10);
      const char *threshold_source =
          threshold_from && std::string_view(threshold_from) == "inherited"
              ? "VENTURE_TEXTURE_COMPRESSION_THRESHOLD in the launcher's environment"
              : source(by_game && game->texture_compression_threshold,
                       s.texture_compression_threshold == defaults.texture_compression_threshold);
      out += std::format(", threshold {}% ({})", parsed >= 1 && parsed <= 100 ? parsed : 50, threshold_source);
    }
    out += '\n';
  }
  out += std::format("  controls: {}\n", own_controls ? "the game's own" : "the global controls");
  out += std::format("  mixed reality (passthrough): {} ({})\n", s.passthrough ? "on" : "off",
                     source(false, s.passthrough == defaults.passthrough));
  if (s.passthrough && s.color_key) out += std::format("  passthrough color key: #{}\n", s.key_color);
  out += std::format("  game language: {}\n", s.game_language.empty() ? "the system's" : s.game_language);
  out += std::format("  VR runtime: {}\n", s.xr_runtime.empty() ? "the system's active runtime (global default)"
                                                                : s.xr_runtime + " (global setting)");
  out += std::format("  log level: {} ({})\n", s.log_level, source(false, s.log_level == defaults.log_level));

  out += "Runtime toggles:\n";
  {
    // The runtime keeps translated code unless VENTURE_JIT_PTC is 0.
    const auto [ptc, from] = variable("VENTURE_JIT_PTC");
    const bool kept = ptc != "0";
    out += std::format("  keep translated code: {} ({})\n", kept ? "on" : "off",
                       from && std::string_view(from) == "inherited"
                           ? "VENTURE_JIT_PTC in the launcher's environment"
                           : source(false, s.keep_translated_code == defaults.keep_translated_code));
  }
  if (s.vulkan_layers.empty())
    out += "  overlay blocking: on, every third-party implicit Vulkan layer is left out (global default)\n";
  else {
    std::string kept;
    for (const auto &layer : s.vulkan_layers) kept += (kept.empty() ? "" : ", ") + layer;
    out += std::format("  overlay blocking: on, except the kept layers {} (global setting)\n", kept);
  }

  out += "Launch environment from these settings:\n";
  for (const auto &[key, value] : environment) out += std::format("  {}={}\n", key, value);
}

void log_section(std::string &out, const fs::path &file, size_t limit) {
  std::error_code ec;
  auto size = fs::file_size(file, ec);
  if (ec) return;
  constexpr size_t header = 256;
  if (out.size() + header >= kReportBudget) {
    out += std::format("\n=== {} left out: the report is full ===\n", paths::utf8(file.filename()));
    return;
  }
  limit = std::min(limit, kReportBudget - out.size() - header);
  out += std::format("\n=== {} ({} KiB, written {}{}) ===\n", paths::utf8(file.filename()), (size + 1023) / 1024,
                     local_time(fs::last_write_time(file, ec)), size > limit ? ", start and end" : "");
  std::string text;
  if (size > limit) {
    // The start holds the session's setup (device, swapchains, layers), which a
    // game's log spam can push out of a plain tail.
    text = read_file(file, limit / 4);
    text.resize(text.rfind('\n') + 1);
    std::string end = tail_log(file, limit - text.size());
    out += text + std::format("... {} KiB left out ...\n", (size - text.size() - end.size() + 1023) / 1024);
    text = std::move(end);
  } else {
    text = tail_log(file, limit);
  }
  out += text;
  if (!text.empty() && text.back() != '\n') out += '\n';
}

// Sign-in: launcher.log's [auth], [open] and [sign-in-diag] lines from the
// whole file (a plain tail loses a long sign-in's start), newest 256 KiB, and
// the standalone self-test's log (sign_in_diag.h).
void sign_in_section(std::string &out, const fs::path &logs) {
  std::ifstream in(logs / "launcher.log", std::ios::binary);
  std::deque<std::string> kept;
  size_t bytes = 0;
  for (std::string line; std::getline(in, line);) {
    if (line.find("I [auth]") == line.npos && line.find("W [auth]") == line.npos &&
        line.find("[open]") == line.npos && line.find("[sign-in-diag]") == line.npos)
      continue;
    bytes += line.size() + 1;
    kept.push_back(std::move(line));
    while (bytes > (256u << 10) && !kept.empty()) {
      bytes -= kept.front().size() + 1;
      kept.pop_front();
    }
  }
  if (!kept.empty() && out.size() + bytes + 256 < kReportBudget) {
    out += std::format("\n=== Sign-in lines from launcher.log ({} lines) ===\n", kept.size());
    for (auto &line : kept) out += line + '\n';
  }
  log_section(out, logs / "sign-in-selftest.log", 256u << 10);
}

// The runtime's [facts] lines (headset, FOV, audio endpoint, clock rate),
// [eye-scale] lines (the eye size the game was told and rendered, which feed
// the eye scale database) and the implicit OpenXR API layers it left out as
// broken (xr/host_xr.cpp) from the whole log, which the tail section may cut.
std::string session_facts(const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  std::string facts;
  if (!in) return facts;
  // What the game is and what it ran on, from lines logged anyway: the native
  // slice (ARM32 or ARM64), the guest graphics API, the GPU, the controllers.
  static constexpr std::pair<std::string_view, size_t> identity[] = {
      {" [launch] Selected APK native slice ", 200}, {" [launch] Guest device identity: ", 200},
      {" [launch] Android display ", 200},          {" [gfx] Host GPU: ", 300},
      {" [gfx] ANGLE Vulkan EGL ", 200},            {" [gles] Guest GLES ", 260},
      {" [vulkan] Guest device: ", 300},            {" [xr] Controllers: ", 300},
      {" [xr] Bindings for ", 200}};
  size_t controller_lines = 0;
  for (std::string line; std::getline(in, line) && facts.size() < 16 * 1024;) {
    if (line.find(" [facts] ") != std::string::npos || line.find(" [eye-scale] ") != std::string::npos ||
        line.find("OpenXR API layer broken: ") != std::string::npos ||
        line.find("without the broken OpenXR API layers") != std::string::npos) {
      facts += line.substr(0, 1024) + "\n";
      continue;
    }
    for (const auto &[marker, limit] : identity)
      if (line.find(marker) != std::string::npos) {
        // Controllers change during a session: the first few changes are enough.
        if (marker.starts_with(" [xr] ") && ++controller_lines > 12) break;
        facts += line.substr(0, limit) + "\n";
        break;
      }
  }
  return facts;
}
void facts_section(std::string &out, const fs::path &file) {
  if (const auto facts = session_facts(file); !facts.empty()) out += "\n=== Session facts ===\n" + facts;
}

// The runtime's once-a-minute "[timeline]" lines from the whole log, which log_section
// cuts in the middle: a slowdown that starts half an hour in shows when it began and
// what changed with it. A long session keeps 120 lines spread evenly, first and last.
void minute_lines_section(std::string &out, const fs::path &file, std::string_view marker, std::string_view title) {
  // Two passes, counting then taking the chosen lines, so that memory stays at
  // the 120 lines shown however long the session was.
  std::size_t total = 0;
  {
    std::ifstream in(file, std::ios::binary);
    if (!in) return;
    for (std::string line; std::getline(in, line);)
      if (line.find(marker) != std::string::npos) ++total;
  }
  if (!total) return;
  constexpr std::size_t kKeep = 120;
  out += std::format("\n=== {} ({} minutes{}) ===\n", title, total,
                     total > kKeep ? std::format(", {} shown", kKeep) : std::string());
  std::ifstream in(file, std::ios::binary);
  std::size_t index = 0, shown = 0;
  for (std::string line; shown < std::min(total, kKeep) && std::getline(in, line);) {
    if (line.find(marker) == std::string::npos) continue;
    const std::size_t wanted = total <= kKeep ? shown : shown * (total - 1) / (kKeep - 1);
    if (index++ != wanted) continue;
    out += line.substr(0, 1024) + "\n";
    ++shown;
  }
}

void timeline_section(std::string &out, const fs::path &file) {
  minute_lines_section(out, file, " [timeline] ", "Session timeline");
}
// The once-a-minute "[gpu]" lines (core/gpu_frames.h): the GPU time of each
// minute's frames against the display period, and what foveation covered.
void gpu_section(std::string &out, const fs::path &file) {
  minute_lines_section(out, file, " [gpu] ", "GPU time per frame");
  minute_lines_section(out, file, " Foveation: last minute ", "Foveation coverage");
}

// The runtime's once-a-minute "[frame-path]" lines (core/frame_path.h): what held up
// each slow frame, summed over the whole session, costliest first.
void frame_path_section(std::string &out, const fs::path &file) {
  struct Path { std::uint64_t frames = 0; double over_ms = 0, worst_ms = 0; std::string worst; };
  std::map<std::string, Path> paths;
  std::uint64_t slow = 0, minutes = 0;
  double slow_ms = 0;
  std::ifstream in(file, std::ios::binary);
  if (!in) return;
  static const std::regex total(R"( \[frame-path\] (\d+) slow frames, ([\d.]+) ms over)");
  static const std::regex row(R"( \[frame-path\] #\d+ (\d+) frames, ([\d.]+) ms over, mean [\d.]+ ms: (.*) \| worst ([\d.]+) ms: (.*)$)");
  for (std::string line; std::getline(in, line);) {
    if (line.find(" [frame-path] ") == std::string::npos) continue;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::smatch m;
    if (std::regex_search(line, m, row)) {
      auto &p = paths[m[3].str().substr(0, 600)];
      p.frames += std::stoull(m[1].str());
      p.over_ms += std::stod(m[2].str());
      if (const auto worst = std::stod(m[4].str()); worst > p.worst_ms) p.worst_ms = worst, p.worst = m[5].str().substr(0, 600);
    } else if (std::regex_search(line, m, total)) {
      ++minutes;
      slow += std::stoull(m[1].str());
      slow_ms += std::stod(m[2].str());
    }
  }
  if (!minutes) return;
  std::vector<std::pair<std::string, Path>> ranked(paths.begin(), paths.end());
  std::ranges::sort(ranked, std::greater{}, [](const auto &p) { return p.second.over_ms; });
  out += std::format("\n=== Slow frames: what held them up ({} slow frames in {} minutes, {:.0f} ms over their display periods) ===\n",
                     slow, minutes, slow_ms);
  for (std::size_t i = 0; i < ranked.size() && i < 12; ++i) {
    const auto &[key, p] = ranked[i];
    out += std::format("{:.0f} ms over in {} frames: {}\n  worst frame {:.1f} ms: {}\n", p.over_ms, p.frames, key,
                       p.worst_ms, p.worst);
  }
}

// The runtime's once-a-minute "[hot]" lines (core/hot_spots.h): where the busiest
// guest threads ran, summed per thread over the whole session.
void hot_spots_section(std::string &out, const fs::path &file) {
  struct Thread {
    std::uint64_t samples = 0, looks = 0, minutes = 0, efficiency_minutes = 0;
    double efficiency = 0;  // sum of the minutes' percentages
    std::map<std::string, std::uint64_t> places;
    // Each minute's samples and places in order, for the early and late comparison.
    std::vector<std::pair<std::uint64_t, std::map<std::string, std::uint64_t>>> by_minute;
  };
  std::map<std::string, Thread> threads;
  std::ifstream in(file, std::ios::binary);
  if (!in) return;
  static const std::regex line_re(R"( \[hot\] (.*) (\d+) samples \(\d+% of (\d+) looks running(?:, (\d+)% on efficiency cores)?\): (.*)$)");
  static const std::regex place_re(R"((\d+) (.+))");
  for (std::string line; std::getline(in, line);) {
    if (line.find(" [hot] ") == std::string::npos) continue;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::smatch m;
    if (!std::regex_search(line, m, line_re)) continue;
    auto &t = threads[m[1].str()];
    t.samples += std::stoull(m[2].str());
    t.looks += std::stoull(m[3].str());
    ++t.minutes;
    if (m[4].matched) t.efficiency += std::stod(m[4].str()), ++t.efficiency_minutes;
    if (t.by_minute.size() < 600) t.by_minute.emplace_back(std::stoull(m[2].str()), std::map<std::string, std::uint64_t>{});
    const std::string places = m[5].str();
    for (std::size_t at = 0; at < places.size();) {
      auto end = places.find(", ", at);
      if (end == std::string::npos) end = places.size();
      const std::string item = places.substr(at, end - at);
      at = end + 2;
      std::smatch p;
      if (item.ends_with(" elsewhere") || !std::regex_match(item, p, place_re)) continue;
      if (t.places.size() < 4096 || t.places.contains(p[2].str())) t.places[p[2].str()] += std::stoull(p[1].str());
      if (t.by_minute.size() < 600 && t.by_minute.back().second.size() < 256)
        t.by_minute.back().second[p[2].str()] += std::stoull(p[1].str());
    }
  }
  if (threads.empty()) return;
  std::vector<std::pair<std::string, Thread>> ranked(threads.begin(), threads.end());
  std::ranges::sort(ranked, std::greater{}, [](const auto &t) { return t.second.samples; });
  out += "\n=== Where the busiest threads ran (CPU samples, 100 a second) ===\n";
  for (std::size_t i = 0; i < ranked.size() && i < 6; ++i) {
    const auto &[name, t] = ranked[i];
    out += std::format("{}: {} samples in {} minutes, running {:.0f}% of the time it was sampled{}\n", name, t.samples,
                       t.minutes, t.looks ? 100.0 * double(t.samples) / double(t.looks) : 0.0,
                       t.efficiency_minutes ? std::format(", {:.0f}% of its running time on efficiency cores",
                                                          t.efficiency / double(t.efficiency_minutes))
                                            : std::string());
    std::vector<std::pair<std::string, std::uint64_t>> places(t.places.begin(), t.places.end());
    std::ranges::sort(places, std::greater{}, &std::pair<std::string, std::uint64_t>::second);
    for (std::size_t j = 0; j < places.size() && j < 30; ++j)
      out += std::format("  {:5.1f}% {}\n", t.samples ? 100.0 * double(places[j].second) / double(t.samples) : 0.0,
                         places[j].first.substr(0, 300));
  }
  // A session that slows down: what each busy thread did more of late than early.
  // Early skips the first two minutes it was sampled (loading); both spans are five
  // of its minutes.
  bool header = false;
  for (std::size_t i = 0; i < ranked.size() && i < 4; ++i) {
    const auto &[name, t] = ranked[i];
    if (t.by_minute.size() < 14) continue;
    const auto span = [&](std::size_t from, std::size_t to) {
      std::pair<std::uint64_t, std::map<std::string, std::uint64_t>> sum;
      for (std::size_t k = from; k < to; ++k) {
        sum.first += t.by_minute[k].first;
        for (const auto &[place, n] : t.by_minute[k].second) sum.second[place] += n;
      }
      return sum;
    };
    const auto early = span(2, 7), late = span(t.by_minute.size() - 5, t.by_minute.size());
    if (!early.first || !late.first) continue;
    if (!header) {
      out += "\n=== Early versus late in the session (five sampled minutes each) ===\n";
      header = true;
    }
    out += std::format("{}: {:.0f} running samples a minute early, {:.0f} late\n", name, early.first / 5.0,
                       late.first / 5.0);
    // Per-minute samples of each place, late minus early: the places that grew.
    std::map<std::string, double> change;
    for (const auto &[place, n] : late.second) change[place] += n / 5.0;
    for (const auto &[place, n] : early.second) change[place] -= n / 5.0;
    std::vector<std::pair<double, std::string>> grew;
    for (const auto &[place, d] : change)
      if (d >= 1) grew.emplace_back(d, place);
    std::ranges::sort(grew, std::greater{});
    for (std::size_t j = 0; j < grew.size() && j < 12; ++j) {
      const auto e = early.second.contains(grew[j].second) ? early.second.at(grew[j].second) / 5.0 : 0.0;
      out += std::format("  +{:.0f} a minute ({:.0f} -> {:.0f}) {}\n", grew[j].first, e, e + grew[j].first,
                         grew[j].second.substr(0, 300));
    }
  }
}

// The runtime's "[stall]" records (common/stall_record.h) from the whole log: where
// the game's threads were each time its frames stopped for 250 ms or more.
// With its "[stall-op]" lines: calls that ran 500 ms or more while frames kept coming.
struct StallLog {
  std::vector<stall::Record> records;
  std::vector<stall::LongCall> calls;
};
StallLog stall_log(const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  std::string lines, calls;
  // At most 4 MiB of each is held (thousands of records), however long the log.
  constexpr std::size_t kHeld = 4 << 20;
  for (std::string line; (lines.size() < kHeld || calls.size() < kHeld) && std::getline(in, line);) {
    if (line.find(" [stall] #") != std::string::npos) {
      if (lines.size() < kHeld) lines += line.substr(0, 2048) + "\n";
    } else if (line.find(" [stall-op] ") != std::string::npos && calls.size() < kHeld) {
      calls += line.substr(0, 1024) + "\n";
    }
  }
  return {stall::parse_log(lines), stall::parse_calls(calls)};
}
std::vector<stall::Record> stall_records(const fs::path &file) { return stall_log(file).records; }
void stalls_section(std::string &out, const fs::path &file) {
  const auto log = stall_log(file);
  out += stall::report_section(log.records, log.calls);
}

// The game's layer arrangements ("[xr-layers]": what it submits and what the host is
// given), the host session states and the controllers the host reports, from the whole log, which log_section cuts in
// the middle: a menu that shows black has its frame here whenever it opened. More
// than 120 lines keep the first and last 60.
// The diagnostic build's session captures (src/runtime/core/capture.h): the
// newest of the game's, which a tester sends beside this report.
void capture_section(std::string &out, const fs::path &logs, const std::string &base) {
  std::error_code ec;
  std::vector<fs::path> found;
  for (const auto &entry : fs::directory_iterator(logs, ec)) {
    const auto name = paths::utf8(entry.path().filename());
    if (name.starts_with(base + "-") && name.ends_with(".vcap")) found.push_back(entry.path());
  }
  if (found.empty()) return;
  std::ranges::sort(found);
  out += "\n=== Session capture ===\n";
  out += "Please send the newest file below together with this report (attach it to your GitHub issue or Discord "
         "message). It records where the game's time went, in detail, and holds no personal data.\n";
  for (auto it = found.rbegin(); it != found.rend(); ++it)
    out += std::format("{} ({:.1f} MB, written {})\n", paths::utf8(*it), double(fs::file_size(*it, ec)) / 1048576.0,
                       local_time(fs::last_write_time(*it, ec)));
}

void layers_section(std::string &out, const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return;
  // Only the first and last 60 are held while reading: a long session's log can
  // have millions, and the report's memory must not grow with it.
  constexpr std::size_t kKeep = 120;
  std::vector<std::string> first;
  std::deque<std::string> last;
  std::size_t total = 0;
  for (std::string line; std::getline(in, line);)
    if (line.find(" [xr-layers] ") != std::string::npos || line.find(" [xr] Host session state=") != std::string::npos ||
        line.find(" [xr] Controllers: ") != std::string::npos || line.find(" [xr] Player controls of ") != std::string::npos) {
      ++total;
      if (first.size() < kKeep / 2) {
        first.push_back(line.substr(0, 2048));
        continue;
      }
      last.push_back(line.substr(0, 2048));
      if (last.size() > kKeep / 2) last.pop_front();
    }
  if (!total) return;
  out += std::format("\n=== Frame layers and session states ({} lines{}) ===\n", total,
                     total > kKeep ? std::format(", first and last {} shown", kKeep / 2) : std::string());
  for (const auto &line : first) out += line + "\n";
  if (total > kKeep) out += std::format("... {} lines left out ...\n", total - kKeep);
  for (const auto &line : last) out += line + "\n";
}

// The Android framework classes and members the game's Java needs and Venture lacks, from
// the conversion report the runtime log names ("Details: .../report.json"):
// each missing class with how many of the app's classes need it.
void missing_classes_section(std::string &out, const fs::path &log) {
  std::ifstream in(log, std::ios::binary);
  if (!in) return;
  fs::path report;
  const std::string marker = "Details: ";
  for (std::string line; std::getline(in, line);)
    if (auto at = line.find(marker); at != std::string::npos && line.find("report.json") != std::string::npos) {
      auto path = line.substr(at + marker.size());
      while (!path.empty() && (path.back() == '\r' || path.back() == ' ')) path.pop_back();
      report = paths::from_utf8(path);
    }
  if (report.empty()) return;
  Json parsed, failures;
  try {
    parsed = Json::parse(read_file(report, 64 << 20));
    failures = parsed.at("failures");
  } catch (...) {
    std::error_code ec;
    out += std::format("\n=== APK conversion report ===\nCould not read {} ({} bytes).\n", paths::utf8(report),
                       fs::file_size(report, ec));
    return;
  }
  std::map<std::string, std::pair<int, std::string>> missing;  // class -> (users, first user)
  // Failures with no detail (a converter that exited on a DEX file, an error
  // archive): the conversion stopped, and its log in the raw translation's
  // folder says why (4XVR, GitHub #197).
  std::vector<std::string> stopped;
  for (const auto &f : failures) {
    auto name = f.value("detail", std::string());
    if (name.empty()) {
      if (stopped.size() < 20) stopped.push_back(f.dump());
      continue;
    }
    auto &[users, first] = missing[name];
    if (!users++) first = f.value("class", std::string());
  }
  if (!stopped.empty()) {
    out += "\n=== APK conversion stopped ===\n";
    for (const auto &line : stopped) out += line + "\n";
    if (const auto raw = parsed.value("translation_report", std::string()); !raw.empty()) {
      const auto log = paths::from_utf8(raw).parent_path() / "conversion.log";
      if (const auto text = tail_log(log, 16 << 10); !text.empty())
        out += std::format("--- {} (end) ---\n{}\n", paths::utf8(log), text);
    }
  }
  if (missing.empty()) return;
  std::vector<std::pair<std::string, std::pair<int, std::string>>> sorted(missing.begin(), missing.end());
  std::ranges::stable_sort(sorted, [](auto &a, auto &b) { return a.second.first > b.second.first; });
  out += std::format("\n=== Missing Android classes and members ({} needed by {} app classes) ===\n", sorted.size(),
                     failures.size());
  for (std::size_t i = 0; i < sorted.size() && i < 80; ++i)
    out += std::format("{} ({}; e.g. {})\n", sorted[i].first, sorted[i].second.first, sorted[i].second.second);
}

// Keeps the newest few reports.
void prune(const fs::path &dir) {
  std::error_code ec;
  std::vector<fs::directory_entry> reports, bundles;
  for (const auto &e : fs::directory_iterator(dir, ec))
    if (e.path().extension() == ".txt") reports.push_back(e);
    else if (paths::utf8(e.path().filename()).ends_with(".logs.tar.gz")) bundles.push_back(e);
  // Full log bundles are large: the newest two.
  std::ranges::sort(bundles, std::greater{}, [](const auto &e) { return e.last_write_time(); });
  for (size_t i = 2; i < bundles.size(); ++i) fs::remove(bundles[i].path(), ec);
  if (reports.size() <= kKeptReports) return;
  std::ranges::sort(reports, std::greater{}, [](const auto &e) { return e.last_write_time(); });
  for (size_t i = kKeptReports; i < reports.size(); ++i) fs::remove(reports[i].path(), ec);
}

using Clock = std::chrono::system_clock;
std::optional<Clock::time_point> modified(const fs::path &file) {
  std::error_code ec;
  auto t = fs::last_write_time(file, ec);
  if (ec) return std::nullopt;
  return Clock::now() + std::chrono::duration_cast<Clock::duration>(t - fs::file_time_type::clock::now());
}
std::string duration_text(Clock::duration d) {
  auto seconds = std::chrono::duration_cast<std::chrono::seconds>(d).count();
  if (seconds < 60) return std::format("{}s", seconds);
  if (seconds < 3600) return std::format("{}m {}s", seconds / 60, seconds % 60);
  return std::format("{}h {}m", seconds / 3600, seconds / 60 % 60);
}
std::string one_line(std::string_view text, size_t limit = 600) {
  std::string out(text.substr(0, std::min(text.size(), limit)));
  while (!out.empty() && (out.back() == '\r' || out.back() == '\n' || out.back() == ' ')) out.pop_back();
  size_t start = out.find_first_not_of(' ');
  return start == std::string::npos ? std::string() : out.substr(start);
}
std::vector<std::string> lines_of(std::string_view text) {
  std::vector<std::string> out;
  for (size_t at = 0; at < text.size();) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    out.emplace_back(text.substr(at, end - at));
    at = end + 1;
  }
  return out;
}

// What the runtime log says about the run: the runtime logs its wall-clock
// start ("Process started at <UTC>") and its exit code.
struct Run {
  std::optional<Clock::time_point> started, ended;
  std::string result;
  bool failed = false;
  // The Venture that ran, and the VENTURE_ variables it got (the settings it
  // ran with); logs of runs before alpha 21 have neither.
  std::string version, settings;
};
Run read_run(const fs::path &log, const fs::path &console) {
  Run run;
  const std::string text = tail_log(log, 4 << 20);
  run.ended = modified(log);
  if (auto c = modified(console); c && (!run.ended || *c > *run.ended)) run.ended = c;
  std::optional<int> exit;
  bool stopped = false, runtime_error = false, host_quit = false;
  // A guest's fatal signal (libc's line, or Unity's crash handler). The process can end
  // in its crash handler before Venture logs an exit code (Trombone Champ).
  std::optional<int> guest_signal;
  for (const auto &line : lines_of(text)) {
    // The supervisor's start comes first; its worker logs its own after it.
    constexpr std::string_view starting = "] Process started at ";
    if (auto at = line.find(starting); at != std::string::npos && !run.started) {
      int y, mo, d, h, mi, sec;
      if (std::sscanf(line.c_str() + at + starting.size(), "%4d-%2d-%2dT%2d:%2d:%2dZ", &y, &mo, &d, &h, &mi, &sec) ==
          6)
        run.started = std::chrono::sys_days(std::chrono::year(y) / mo / d) + std::chrono::hours(h) +
                      std::chrono::minutes(mi) + std::chrono::seconds(sec);
    }
    constexpr std::string_view version = " [launch] Venture ", settings = " [launch] Run settings: ";
    if (auto at = line.find(version); at != std::string::npos && run.version.empty())
      run.version = one_line(std::string_view(line).substr(at + version.size()), 80);
    if (auto at = line.find(settings); at != std::string::npos && run.settings.empty())
      run.settings = one_line(std::string_view(line).substr(at + settings.size()), 16000);
    if (auto at = line.find("] Exit code: "); at != std::string::npos) {
      exit =std::atoi(line.c_str() + at + 13);
      stopped = line.find("(stop requested)") != std::string::npos;
      host_quit = line.find("(quit from the VR runtime)") != std::string::npos;
    }
    // Before this Venture logged its exit code: a guest's own exit.
    constexpr std::string_view terminal = "] Terminal guest process exit status=";
    if (auto at = line.find(terminal); at != std::string::npos && !exit)
      exit = std::atoi(line.c_str() + at + terminal.size());
    if (line.find(" E [runtime] ") != std::string::npos) runtime_error = true;
    for (std::string_view fatal : {" E [libc] Fatal signal ", " E [CRASH] signal "})
      if (auto at = line.find(fatal); at != std::string::npos)
        if (const int n = std::atoi(line.c_str() + at + fatal.size()); n > 0 && n < 32) guest_signal = n;
  }
  if (auto obb = library::missing_expansion(log); !obb.empty()) {
    run.result = std::format("closed: its install lacks the expansion file {}", obb);
    run.failed = true;
  } else if (library::needed_meta_sign_in(log)) {
    run.result = "closed: it needs a signed-in Meta account that owns it";
    run.failed = true;
  } else if (library::refused_entitlement(log)) {
    run.result = "closed: Meta says the signed-in account does not own it";
    run.failed = true;
  } else if (library::needed_device_attestation(log)) {
    run.result = "closed: it requires Meta device attestation, which only a real Quest can provide";
    run.failed = true;
  } else if (auto dialog = library::game_dialog(log); !dialog.empty() && !stopped) {
    run.result = std::format("closed after showing the message \"{}\"", dialog);
    run.failed = true;
  } else if (stopped) {
    run.result = std::format("stopped from Venture (exit code {})", *exit);
  } else if (host_quit) {
    run.result = "quit from the VR runtime's menu, which ended it before its quit finished";
  } else if (exit && *exit == 0) {
    run.result = "the game exited normally (exit code 0)";
  } else if (exit || runtime_error) {
    // A runtime that failed before opening its log still wrote its console.
    const std::string tail = text.empty() ? tail_log(console) : text;
    run.result = (exit ? "" : "did not start: ") + library::runtime_failure(tail, exit.value_or(1));
    run.failed = true;
  } else if (guest_signal) {
    run.result = library::runtime_failure(text, 128 + *guest_signal);
    run.failed = true;
  } else {
    run.result = "no exit recorded (still running, or Venture was closed while it ran)";
  }
  return run;
}

// The settings the last run got, from its log, and those a launch now would
// change: a player often changes settings after a failure, before the report.
void run_settings_section(std::string &out, const std::string &logged, const fs::path &data,
                          const std::string &app_id) {
  out += "Settings the last run used: ";
  if (logged.empty()) {
    out += "not recorded (runs before alpha 21 do not log them)\n";
    return;
  }
  out += logged + "\n";
  std::map<std::string, std::string> then;
  for (size_t at = 0; at < logged.size();) {
    // Values hold no spaces except paths; a token without '=' continues the value before it.
    auto end = logged.find(" VENTURE_", at);
    if (end == std::string::npos) end = logged.size();
    const auto token = logged.substr(at, end - at);
    if (const auto eq = token.find('='); eq != std::string::npos) then[token.substr(0, eq)] = token.substr(eq + 1);
    at = end + 1;
  }
  library::Settings s;
  try {
    s = library::Settings::load(data);
  } catch (const std::exception &) {
    s = library::Settings::defaults(data);
  }
  std::string changed;
  for (const auto &[key, value] : library::launch_environment(s, app_id)) {
    const auto it = then.find(key);
    if (it == then.end()) changed += std::format("  {}: unset then, {} now\n", key, value);
    else if (it->second != value) changed += std::format("  {}: {} then, {} now\n", key, it->second, value);
  }
  out += changed.empty() ? "Changed since: nothing a launch sets\n" : "Changed since (a new launch would use these):\n" + changed;
}

// The game's earlier runs (runs.tsv, which the runtime's supervisor writes at
// each exit) and the run before the last (its .prev.log): whether the game
// worked before, and on which Venture.
void earlier_runs_section(std::string &out, const fs::path &logs, const std::string &package) {
  std::vector<std::string> rows;
  {
    const std::string text = tail_log(logs / "runs.tsv", 128 << 10);
    for (const auto &line : lines_of(text)) {
      std::vector<std::string> f;
      for (size_t at = 0;;) {
        const auto tab = line.find('\t', at);
        f.push_back(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
        if (tab == std::string::npos) break;
        at = tab + 1;
      }
      if (f.size() < 5 || f[2] != package) continue;
      const int code = std::atoi(f[4].c_str());
      std::string what = code == 0 ? "exited normally" : library::runtime_failure("", code);
      if (f.size() > 5 && !f[5].empty() && f[5] != "\r") what += " (" + one_line(f[5], 80) + ")";
      rows.push_back(std::format("  {} to {}  Venture {}  exit {}: {}", f[0], f[1].size() > 11 ? f[1].substr(11) : f[1],
                                 f[3], code, one_line(what, 200)));
    }
  }
  std::string previous;
  const auto prev_log = logs / ("runtime-" + package + ".prev.log");
  std::error_code ec;
  if (fs::exists(prev_log, ec)) {
    const auto prev = read_run(prev_log, logs / ("runtime-" + package + ".console.prev.log"));
    previous = std::format("The run before the last{}{}: {}\n",
                           prev.started ? " (started " + local_time(*prev.started) + ")" : std::string(),
                           prev.version.empty() ? std::string() : ", Venture " + prev.version, prev.result);
  }
  if (rows.empty() && previous.empty()) return;
  out += "\n=== Earlier runs of this game ===\n" + previous;
  if (!rows.empty()) {
    constexpr size_t kShown = 20;
    out += std::format("Runs recorded on this PC ({}{}, UTC, newest last):\n", rows.size(),
                       rows.size() > kShown ? std::format(", the last {} shown", kShown) : std::string());
    for (size_t i = rows.size() > kShown ? rows.size() - kShown : 0; i < rows.size(); ++i) out += rows[i] + "\n";
  }
}

// After a device loss: the one-switch tests that tell whether something
// Venture adds to the game's GPU work caused it, from the settings the run
// used and what its log shows was on.
std::vector<std::string> device_loss_tests(const std::string &log) {
  std::vector<std::string> steps;
  // gfx/foveation_vulkan.cpp logs the first pass it foveates: the setting
  // alone does not say (a GPU without shading-rate attachments renders at full rate).
  if (log.find(" [gfx] Foveation: first ") != std::string::npos)
    steps.push_back("If it happens again, set Foveated rendering to Off for this game (its Settings > Display), play "
                    "until it would have failed, and send a report from that run: it shows whether foveation is the "
                    "cause.");
  // The game's own Vulkan device: the troubleshooting switches apply to it.
  if (log.find(" [vulkan] Guest device: ") != std::string::npos)
    steps.push_back("If it still happens, turn GPU bounds checks the other way in the game's Settings > Advanced and "
                    "send a report from that run too.");
  return steps;
}

// The log's most repeated lines, numbers and addresses folded: one message
// written thousands of times (a 6 GB log in four minutes once) slows the game
// and pushes everything else out of the log, and its text names the source.
void repeated_lines_section(std::string &out, const fs::path &file) {
  const std::string text = tail_log(file, 24u << 20);
  if (text.empty()) return;
  struct Seen {
    size_t count = 0;
    std::string example;
  };
  std::unordered_map<std::string, Seen> seen;
  size_t lines = 0;
  for (size_t at = 0; at < text.size();) {
    auto end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    std::string_view line(text.data() + at, end - at);
    at = end + 1;
    // "   12.345  6789 I [tag] message": the time and thread go.
    const auto tag = line.find(" [");
    if (tag == std::string_view::npos || tag > 24) continue;
    ++lines;
    const auto body = line.substr(tag - 1);
    std::string key;
    key.reserve(body.size());
    for (size_t i = 0; i < body.size() && key.size() < 160; ++i) {
      const char c = body[i];
      if (std::isdigit(static_cast<unsigned char>(c))) {
        // A number, a hex run ("7f3a") or a 0x address all fold to one '#'.
        if (c == '0' && i + 2 < body.size() && body[i + 1] == 'x' && std::isxdigit(static_cast<unsigned char>(body[i + 2])))
          ++i;
        while (i + 1 < body.size() && std::isxdigit(static_cast<unsigned char>(body[i + 1]))) ++i;
        key += '#';
      } else key += c;
    }
    auto &entry = seen[key];
    if (!entry.count++) entry.example = one_line(body, 240);
  }
  std::vector<std::pair<size_t, const Seen *>> top;
  for (const auto &[key, entry] : seen)
    if (entry.count >= 2000) top.emplace_back(entry.count, &entry);
  if (top.empty()) return;
  std::ranges::sort(top, std::greater{}, &std::pair<size_t, const Seen *>::first);
  if (top.size() > 8) top.resize(8);
  std::error_code ec;
  const auto size = fs::file_size(file, ec);
  out += std::format("\n=== Most repeated log lines ({} lines read{}) ===\n", lines,
                     ec ? std::string() : std::format(" of a {} KiB log", (size + 1023) / 1024));
  for (const auto &[count, entry] : top)
    out += std::format("{:>8}x {}\n", count, entry->example);
}

// The host XR trace (runtime xr/host_trace.h, the compositor diagnostic build):
// the session's milestones, every runtime event, failed call and BAD layer,
// the frames around the last session state changes, the last two minutes of
// once-a-second lines and the trace's end, within 160 KiB.
void xr_trace_section(std::string &out, const fs::path &log) {
  const auto trace = fs::path(log).concat(".xrtrace");
  std::error_code ec;
  if (!fs::exists(trace, ec)) return;
  constexpr size_t kKeys = 300, kSeconds = 120, kEnd = 250, kBefore = 40, kAfter = 80, kEvents = 6;
  constexpr size_t kCap = 160 << 10;
  std::deque<std::string> keys, seconds, end, recent;
  std::deque<std::vector<std::string>> windows;  // around each state change, newest last
  size_t after = 0, lines = 0;
  static constexpr std::string_view milestones[] = {
      " EVENT ",          "BAD(",           " FAIL",           " STALL ",          " NOTE ",
      " xrCreateSession", " xrBeginSession", " xrEndSession",   " xrDestroySession", " xrRequestExitSession",
      " xrCreateSwapchain", " xrDestroySwapchain", " xrCreateInstance", " xrDestroyInstance", "# "};
  for (const auto &file : {fs::path(trace).concat(".1"), trace}) {
    std::ifstream in(file, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
      ++lines;
      if (line.size() > 1500) line = line.substr(0, 1500) + " ...";
      const bool second = line.find(" SECOND ") != std::string::npos;
      if (second) {
        seconds.push_back(line);
        if (seconds.size() > kSeconds) seconds.pop_front();
      }
      if (!second && std::ranges::any_of(milestones, [&](auto m) { return line.find(m) != std::string::npos; })) {
        keys.push_back(line);
        if (keys.size() > kKeys) keys.pop_front();
      }
      if (after) {
        windows.back().push_back(line);
        --after;
      }
      if (line.find(" EVENT session_state=") != std::string::npos) {
        windows.emplace_back(recent.begin(), recent.end());
        windows.back().push_back(line);
        if (windows.size() > kEvents) windows.pop_front();
        after = kAfter;
      }
      recent.push_back(line);
      if (recent.size() > kBefore) recent.pop_front();
      end.push_back(line);
      if (end.size() > kEnd) end.pop_front();
    }
  }
  if (!lines) return;
  std::string text = std::format("\n=== Host XR trace ({} lines, {} KiB{}) ===\n", lines,
                                 (fs::file_size(trace, ec) + 1023) / 1024,
                                 fs::exists(fs::path(trace).concat(".1"), ec) ? " plus an earlier part" : "");
  text += "Milestones, events, failures and BAD layers:\n";
  for (const auto &k : keys) text += k + "\n";
  for (const auto &w : windows) {
    text += "Around a session state change:\n";
    for (const auto &l : w) text += l + "\n";
  }
  text += "Once a second, the last two minutes:\n";
  for (const auto &s : seconds) text += s + "\n";
  text += "End of the trace:\n";
  for (const auto &e : end) text += e + "\n";
  if (text.size() > kCap) {
    // Keep the start (milestones) and the end, which hold the failure.
    const auto head = text.substr(0, kCap / 3);
    const auto tail = text.substr(text.size() - (kCap - head.size()));
    text = head.substr(0, head.rfind('\n') + 1) + "... left out ...\n" + tail.substr(tail.find('\n') + 1);
  }
  out += text;
}

// The span system logs are matched against: the run, with a little margin.
struct Window {
  Clock::time_point from, to;
  bool contains(Clock::time_point t) const { return t >= from && t <= to; }
};

#ifndef _WIN32
fs::path which(std::string_view name) {
#ifdef __ANDROID__
  // The desktop tools (lspci, systemctl, journalctl...) are not run on a
  // headset: its Headset section says what matters, and an app's child
  // blocks signals until it execs, so a child stuck before exec (seen under
  // ARM translation) would hold the report past its timeout.
  (void)name;
#else
  const char *path = std::getenv("PATH");
  for (auto dir : std::views::split(std::string_view(path ? path : "/usr/bin:/bin"), ':')) {
    fs::path candidate = fs::path(std::string(dir.begin(), dir.end())) / name;
    if (access(candidate.c_str(), X_OK) == 0) return candidate;
  }
#endif
  return {};
}
#else
fs::path which(std::wstring_view name) {
  wchar_t dir[MAX_PATH];
  UINT n = GetSystemDirectoryW(dir, MAX_PATH);
  if (!n || n >= MAX_PATH) return {};
  return fs::path(std::wstring(dir, n)) / name;
}
#endif
// A tool's standard output, or nothing when it is missing, fails to start or
// takes longer than `timeout`.
std::string capture(const fs::path &program, const std::vector<std::string> &args,
                    std::chrono::seconds timeout = std::chrono::seconds(5)) {
  if (program.empty()) return {};
  std::string out;
  std::stop_source stop;
  std::jthread timer([&](std::stop_token done) {
    std::mutex m;
    std::unique_lock lock(m);
    std::condition_variable_any().wait_for(lock, done, timeout, [] { return false; });
    stop.request_stop();
  });
  try {
    run_tool(program, args, [&](std::string_view chunk) {
      if (out.size() < (1 << 20)) out += chunk;
    }, nullptr, stop.get_token());
  } catch (...) {
  }
  return out;
}

// Error lines from a log's end (the last `keep`), else its last lines when
// `tail` is set.
std::vector<std::string> log_errors(const fs::path &file, size_t keep, bool tail) {
  std::vector<std::string> errors, last;
  for (const auto &line : lines_of(tail_log(file, 512 << 10))) {
    auto text = one_line(line);
    if (text.empty() || noisy_line(text)) continue;
    if (error_line(text)) errors.push_back(text);
    last.push_back(text);
  }
  auto &chosen = errors.empty() && tail ? last : errors;
  if (chosen.size() > keep) chosen.erase(chosen.begin(), chosen.end() - std::ptrdiff_t(keep));
  return chosen;
}
// The newest files in `directory` written during the run whose names pass `wanted`.
std::vector<fs::path> files_in_window(const fs::path &directory, const Window &window, size_t keep,
                                      const std::function<bool(const fs::path &)> &wanted) {
  std::vector<std::pair<Clock::time_point, fs::path>> found;
  std::error_code ec;
  for (const auto &e : fs::directory_iterator(directory, ec))
    if (e.is_regular_file(ec) && wanted(e.path()))
      if (auto t = modified(e.path()); t && window.contains(*t)) found.emplace_back(*t, e.path());
  std::ranges::sort(found, std::greater{});
  std::vector<fs::path> out;
  for (size_t i = 0; i < found.size() && i < keep; ++i) out.push_back(found[i].second);
  return out;
}
std::string lower_name(const fs::path &p) {
  auto n = paths::utf8(p.filename());
  std::ranges::transform(n, n.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return n;
}

// Programs that matter to a VR launch: Venture, VR runtimes and compositors, Steam.
bool relevant_process(std::string name) {
  std::ranges::transform(name, name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  for (auto key : {"venture", "openxr", "wivrn", "monado", "steamvr", "vrserver", "vrcompositor", "vrmonitor",
                   "vrstartup", "vrdashboard", "gamescope", "envision", "alvr", "ovrserver", "virtualdesktop",
                   "oculusclient", "pimax", "pressure-vessel"})
    if (name.find(key) != std::string::npos) return true;
  return false;
}
#ifdef _WIN32
void busiest_processes_section(std::string &out);
void processes_section(std::string &out) {
  std::vector<std::string> found;
  if (HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); snapshot != INVALID_HANDLE_VALUE) {
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    for (bool more = Process32FirstW(snapshot, &entry); more && found.size() < 30;
         more = Process32NextW(snapshot, &entry))
      if (auto name = narrow(entry.szExeFile); relevant_process(name) && entry.th32ProcessID != GetCurrentProcessId())
        found.push_back(std::format("{} {}", entry.th32ProcessID, name));
    CloseHandle(snapshot);
  }
  out += "\n=== VR processes running now ===\n";
  for (const auto &p : found) out += p + "\n";
  if (found.empty()) out += "(none)\n";
  busiest_processes_section(out);
}
// The programs using the most CPU over half a second as the report is made:
// a background capture, sync or update job competes with the game for the
// CPU (and its overlay or capture for the GPU).
void busiest_processes_section(std::string &out) {
  struct Sample {
    std::string name;
    std::uint64_t cpu = 0, memory = 0;
  };
  auto sample = [] {
    std::unordered_map<DWORD, Sample> samples;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return samples;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    for (bool more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
      HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
      if (!process) continue;
      FILETIME created, exited, kernel, user;
      if (GetProcessTimes(process, &created, &exited, &kernel, &user)) {
        auto value = [](FILETIME t) { return (std::uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
        PROCESS_MEMORY_COUNTERS memory{};
        GetProcessMemoryInfo(process, &memory, sizeof memory);
        samples[entry.th32ProcessID] = {narrow(entry.szExeFile), value(kernel) + value(user), memory.WorkingSetSize};
      }
      CloseHandle(process);
    }
    CloseHandle(snapshot);
    return samples;
  };
  const auto before = sample();
  const auto started = std::chrono::steady_clock::now();
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  const auto after = sample();
  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() * 1e7;
  std::vector<std::pair<double, const Sample *>> busy;
  for (const auto &[pid, s] : after)
    if (auto it = before.find(pid); it != before.end() && pid != GetCurrentProcessId() && s.cpu >= it->second.cpu)
      if (const double share = double(s.cpu - it->second.cpu) / wall * 100; share >= 3) busy.emplace_back(share, &s);
  std::ranges::sort(busy, std::greater{}, &std::pair<double, const Sample *>::first);
  if (busy.size() > 8) busy.resize(8);
  out += "\n=== Busiest programs now (CPU over 0.5 s; 100% is one thread) ===\n";
  for (const auto &[share, s] : busy) out += std::format("{:.0f}% {} ({} MiB)\n", share, s->name, s->memory >> 20);
  if (busy.empty()) out += "(none above 3%)\n";
}
// Windows' own record of the run: application crashes (Application Error,
// Windows Error Reporting) of Venture and the VR runtime, and display driver
// resets. wevtutil's text is the system code page; anything else is dropped.
void windows_events(std::string &out, std::string &evidence, const Window &window) {
  auto utc = [](Clock::time_point t) { return std::format("{:%FT%T}Z", std::chrono::floor<std::chrono::seconds>(t)); };
  const auto when = std::format("TimeCreated[@SystemTime>='{}' and @SystemTime<='{}']", utc(window.from), utc(window.to));
  static const std::regex relevant(R"((venture|vrserver|vrcompositor|vrmonitor|vrdashboard|openxr|wivrn|vulkan|nvoglv|amdvlk|igvk))",
                                   std::regex::icase);
  struct Query {
    const char *log;
    std::string filter;
    bool all;  // every event of the filter, not only those naming a relevant program
  };
  // A PC that reset or powered off during the run logs it at the next boot,
  // after the run's window: Kernel-Power 41 (rebooted without a clean
  // shutdown), EventLog 6008 (unexpected shutdown), WHEA hardware errors (CPU,
  // memory, PCIe), and BugCheck 1001 (a blue screen and its code).
  const auto since_run = std::format("TimeCreated[@SystemTime>='{}' and @SystemTime<='{}']", utc(window.from),
                                     utc(window.to + std::chrono::minutes(30)));
  const Query queries[] = {
      {"Application", std::format("*[System[(Level=1 or Level=2) and {}]]", when), false},
      {"System",
       std::format("*[System[((Provider[@Name='Microsoft-Windows-Kernel-Power'] and EventID=41) or "
                   "(Provider[@Name='EventLog'] and EventID=6008) or Provider[@Name='Microsoft-Windows-WHEA-Logger'] "
                   "or (Provider[@Name='Microsoft-Windows-WER-SystemErrorReporting'] and EventID=1001)) and {}]]",
                   since_run),
       true},
      // Application Hang (1002): Windows saw Venture's window stop responding.
      {"Application",
       std::format("*[System[Provider[@Name='Application Hang'] and {}]]", when), false},
      {"System",
       std::format("*[System[Provider[@Name='Display' or @Name='nvlddmkm' or @Name='amdkmdag' or @Name='amdwddmg' "
                   "or @Name='igfx'] and (Level=1 or Level=2 or Level=3) and {}]]",
                   when),
       true}};
  std::vector<std::string> found;
  for (const auto &query : queries) {
    const auto text = capture(which(L"wevtutil.exe"),
                              {"qe", query.log, "/q:" + query.filter, "/f:text", "/c:100", "/rd:true"});
    // The same events as XML, in the same order, for their raw data: a driver
    // whose messages Windows cannot format (nvlddmkm's Xid reports read "N/A")
    // still records what happened there.
    std::vector<std::string> data;
    if (query.all) {
      const auto xml = capture(which(L"wevtutil.exe"),
                               {"qe", query.log, "/q:" + query.filter, "/f:xml", "/c:100", "/rd:true"});
      for (size_t at = xml.find("<Event "); at != std::string::npos;) {
        const size_t next = xml.find("<Event ", at + 7);
        const auto event = xml.substr(at, next == std::string::npos ? std::string::npos : next - at);
        at = next;
        std::string values;
        for (size_t d = event.find("<Data"); d != std::string::npos; d = event.find("<Data", d + 5)) {
          const auto open = event.find('>', d);
          if (open == std::string::npos || event[open - 1] == '/') continue;
          const auto close = event.find("</Data>", open);
          if (close == std::string::npos) break;
          auto value = event.substr(open + 1, close - open - 1);
          if (value.empty() || value.size() > 300) continue;
          if (values.size() < 400) values += (values.empty() ? "" : " | ") + value;
        }
        data.push_back(std::move(values));
      }
    }
    std::size_t index = 0;
    // Blocks of "Event[n]:" followed by indented "Name: value" lines and a description.
    for (size_t at = text.find("Event["); at != std::string::npos; ++index) {
      size_t next = text.find("Event[", at + 6);
      std::string block = text.substr(at, next == std::string::npos ? std::string::npos : next - at);
      at = next;
      if (!query.all && !std::regex_search(block, relevant)) continue;
      std::string date, source, id, description;
      bool in_description = false;
      for (const auto &raw : lines_of(block)) {
        auto line = one_line(raw, 300);
        if (line.starts_with("Date: ")) date = line.substr(6);
        else if (line.starts_with("Source: ")) source = line.substr(8);
        else if (line.starts_with("Event ID: ")) id = line.substr(10);
        else if (line.starts_with("Description:")) in_description = true;
        else if (in_description && !line.empty() && description.size() < 400) description += (description.empty() ? "" : " ") + line;
      }
      if ((description.empty() || description == "N/A") && index < data.size() && !data[index].empty())
        description = data[index];
      std::string entry = std::format("{} {}{}: {}", date, source, id.empty() ? "" : " event " + id, description);
      std::erase_if(entry, [](char c) { return static_cast<unsigned char>(c) >= 0x80; });
      found.push_back(std::move(entry));
      if (found.size() >= 20) break;
    }
  }
  if (found.empty()) return;
  out += "Windows event log:\n";
  for (const auto &f : found) out += "  " + f + "\n", evidence += f + "\n";
}
#else
void processes_section(std::string &out) {
  std::vector<std::string> found;
  std::error_code ec;
  for (const auto &e : fs::directory_iterator("/proc", ec)) {
    auto pid = e.path().filename().string();
    if (pid.empty() || !std::ranges::all_of(pid, [](unsigned char c) { return std::isdigit(c); })) continue;
    std::string name = read_file(e.path() / "comm", 256);
    std::erase(name, '\n');
    if (relevant_process(name) && pid != std::to_string(getpid())) found.push_back(pid + " " + name);
    if (found.size() >= 30) break;
  }
  out += "\n=== VR processes running now ===\n";
  // Flatpak gives the sandbox its own process list: the host's SteamVR or Steam is not in it.
  if (std::getenv("FLATPAK_ID")) out += "(inside the Flatpak sandbox: host processes are not visible)\n";
  for (const auto &p : found) out += p + "\n";
  if (found.empty()) out += "(none)\n";
  // The programs using the most CPU over half a second, as on Windows.
  struct Sample {
    std::string name;
    std::uint64_t ticks = 0, rss = 0;
  };
  auto sample = [] {
    std::unordered_map<std::string, Sample> samples;
    std::error_code ec;
    for (const auto &e : fs::directory_iterator("/proc", ec)) {
      auto pid = e.path().filename().string();
      if (pid.empty() || !std::ranges::all_of(pid, [](unsigned char c) { return std::isdigit(c); })) continue;
      // "pid (comm) state ppid ... utime(14) stime(15) ... rss(24)": comm may hold spaces, so split after the last ')'.
      const auto stat = read_file(e.path() / "stat", 1024);
      const auto close = stat.rfind(')');
      if (close == std::string::npos) continue;
      std::istringstream fields(stat.substr(close + 2));
      std::vector<std::string> f{std::istream_iterator<std::string>(fields), {}};
      if (f.size() < 22) continue;
      const auto open = stat.find('(');
      samples[pid] = {stat.substr(open + 1, close - open - 1), std::stoull(f[11]) + std::stoull(f[12]),
                      std::stoull(f[21]) * std::uint64_t(sysconf(_SC_PAGESIZE))};
    }
    return samples;
  };
  const auto before = sample();
  const auto started = std::chrono::steady_clock::now();
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  const auto after = sample();
  const double ticks = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() * sysconf(_SC_CLK_TCK);
  std::vector<std::pair<double, const Sample *>> busy;
  for (const auto &[pid, s] : after)
    if (auto it = before.find(pid); it != before.end() && pid != std::to_string(getpid()) && s.ticks >= it->second.ticks)
      if (const double share = double(s.ticks - it->second.ticks) / ticks * 100; share >= 3) busy.emplace_back(share, &s);
  std::ranges::sort(busy, std::greater{}, &std::pair<double, const Sample *>::first);
  if (busy.size() > 8) busy.resize(8);
  out += "\n=== Busiest programs now (CPU over 0.5 s; 100% is one thread) ===\n";
  for (const auto &[share, s] : busy) out += std::format("{:.0f}% {} ({} MiB)\n", share, s->name, s->rss >> 20);
  if (busy.empty()) out += "(none above 3%)\n";
}
// GPU names and their kernel drivers, from lspci when it is installed.
std::string gpu_names() {
  std::string out;
  auto lines = lines_of(capture(which("lspci"), {"-nnk"}, std::chrono::seconds(3)));
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto &line = lines[i];
    if (line.find("VGA compatible controller") == std::string::npos && line.find("3D controller") == std::string::npos &&
        line.find("Display controller") == std::string::npos)
      continue;
    std::string driver;
    for (size_t j = i + 1; j < lines.size() && !lines[j].empty() && std::isspace(static_cast<unsigned char>(lines[j][0])); ++j)
      if (auto at = lines[j].find("Kernel driver in use: "); at != std::string::npos) driver = lines[j].substr(at + 22);
    // "03:00.0 VGA compatible controller [0300]: AMD ... [1002:7480]"
    auto name = line.substr(line.find(": ") == std::string::npos ? 0 : line.find(": ") + 2);
    out += std::format("GPU: {}{}\n", name, driver.empty() ? "" : ", driver " + driver);
  }
  return out;
}
// Headsets and controllers the kernel sees.
std::string vr_inputs() {
  std::ifstream in("/proc/bus/input/devices");
  std::set<std::string> names;
  // "touch" as a word: Meta's Touch controllers, not touchpads or touchscreens.
  static const std::regex vr(R"((controller|gamepad|sense|oculus|rift|vive|index|quest|vr2|psvr|knuckles|\btouch\b|tracker|lighthouse|watchman|pico|bigscreen))",
                             std::regex::icase);
  for (std::string line; std::getline(in, line);)
    if (line.starts_with("N: Name=")) {
      auto name = line.substr(8);
      std::erase(name, '"');
      if (std::regex_search(name, vr)) names.insert(name);
    }
  std::string out;
  for (const auto &n : names) out += (out.empty() ? "" : ", ") + n;
  return out.empty() ? "none detected" : out;
}
// The user services and Flatpak installs of the common Linux VR runtimes.
void xr_services(std::string &out) {
  const auto systemctl = which("systemctl");
  for (auto service : {"monado.service", "wivrn.service", "wivrn-server.service"}) {
    auto load = one_line(capture(systemctl, {"--user", "show", service, "-p", "LoadState", "--value"}, std::chrono::seconds(2)));
    if (load != "loaded") continue;
    auto state = one_line(capture(systemctl, {"--user", "is-active", service}, std::chrono::seconds(2)));
    out += std::format("{}: {}\n", service, state.empty() ? "unknown" : state);
  }
  std::error_code ec;
  if (const char *home = std::getenv("HOME"))
    for (auto app : {"io.github.wivrn.wivrn", "org.monado.Monado", "org.gabmus.envision"})
      if (fs::is_directory(fs::path(home) / ".var/app" / app, ec)) out += std::format("Flatpak app data: {}\n", app);
}
#endif

// Free space, file system and placement of a folder Venture writes to. A full
// drive fails imports and cache writes; cloud-synced, network and FAT drives
// and non-ASCII paths have each broken launches before. No path is printed.
std::string storage_line(std::string_view label, const fs::path &path) {
  std::error_code ec;
  auto existing = path;
  while (existing.has_relative_path() && !fs::exists(existing, ec)) existing = existing.parent_path();
  const auto space = fs::space(existing, ec);
  if (ec || path.empty()) return std::format("{}: unknown\n", label);
  const double free_gib = double(space.available) / 1073741824.0;
  std::string line = std::format("{}: {:.1f} GiB free of {:.1f} GiB{}", label, free_gib,
                                 double(space.capacity) / 1073741824.0, free_gib < 5 ? " (low)" : "");
  const auto text = paths::utf8(path);
  if (std::ranges::any_of(text, [](unsigned char c) { return c >= 0x80; })) line += ", non-ASCII path";
#ifdef _WIN32
  const auto root = existing.root_path().wstring();
  wchar_t file_system[MAX_PATH + 1]{};
  if (GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr, nullptr, file_system, MAX_PATH + 1))
    line += ", " + narrow(file_system);
  switch (GetDriveTypeW(root.c_str())) {
  case DRIVE_REMOTE: line += ", network drive"; break;
  case DRIVE_REMOVABLE: line += ", removable drive"; break;
  default: break;
  }
  for (auto name : {L"OneDrive", L"OneDriveConsumer", L"OneDriveCommercial"})
    if (const wchar_t *value = _wgetenv(name); value && *value) {
      const auto synced = fs::path(value).lexically_normal().wstring();
      const auto here = existing.lexically_normal().wstring();
      if (here.size() >= synced.size() && _wcsnicmp(here.c_str(), synced.c_str(), synced.size()) == 0) {
        line += ", inside OneDrive";
        break;
      }
    }
#else
  struct statfs info {};
  if (statfs(existing.c_str(), &info) == 0) {
    struct Kind {
      unsigned long magic;
      const char *name;
    };
    static constexpr Kind kinds[] = {{0xEF53, "ext4"},       {0x9123683E, "btrfs"}, {0x58465342, "xfs"},
                                     {0x01021994, "tmpfs"},  {0x6969, "nfs"},       {0xFF534D42, "cifs"},
                                     {0x65735546, "fuse"},   {0x7366746E, "ntfs3"}, {0x4D44, "vfat"},
                                     {0x2011BAB0, "exfat"},  {0x794C7630, "overlay"}, {0x2FC12FC1, "zfs"},
                                     {0xF2F52010, "f2fs"},   {0xCA451A4E, "bcachefs"}};
    std::string name = std::format("fs 0x{:x}", static_cast<unsigned long>(info.f_type));
    for (const auto &k : kinds)
      if (static_cast<unsigned long>(info.f_type) == k.magic) name = k.name;
    line += ", " + name;
  }
#endif
  return line + "\n";
}

void evidence_from(std::string &out, std::string_view label, const fs::path &file,
                   const std::vector<std::string> &lines) {
  if (lines.empty()) return;
  out += std::format("{}{}{}:\n", label, label.empty() ? "" : " ", paths::utf8(file));
  for (const auto &line : lines) out += "  " + line + "\n";
}

// The errors in every other log written during the run: SteamVR's, the Linux
// VR runtimes', the system journal and crash records, Windows' event log.
// Returns the evidence text for the likely-cause rules.
// `traced`: the run has a host XR trace (the compositor diagnostic build), which
// also wants the VR runtime's own log ends and every program that crashed.
std::string evidence_section(std::string &out, const Window &window, [[maybe_unused]] bool failed, bool traced) {
  std::string evidence;
  auto add = [&](std::string_view label, const fs::path &file, std::vector<std::string> lines) {
    for (const auto &l : lines) evidence += l + "\n";
    evidence_from(out, label, file, lines);
  };
  // SteamVR's logs (vrserver, vrcompositor, vrclient_*, vrmonitor...), and the
  // client's own where VR_LOG_PATH moves it (the Flatpak's entry point does
  // when Steam's logs are not writable there).
  {
    static const std::regex steam_log(R"(^(vr|xr|openxr|vulkan|console|stderr|connection))", std::regex::icase);
    std::vector<fs::path> dirs;
    if (auto steam = steam_library::discover_root(); !steam.empty()) dirs.push_back(steam / "logs");
    if (const char *log = std::getenv("VR_LOG_PATH"); log && *log) dirs.push_back(paths::from_utf8(log));
    for (const auto &dir : dirs)
      for (const auto &file : files_in_window(dir, window, 6, [&](const fs::path &p) {
             auto n = lower_name(p);
             return (n.ends_with(".txt") || n.ends_with(".log")) && std::regex_search(n, steam_log);
           }))
        add("SteamVR", file, log_errors(file, 5, false));
    // Which app SteamVR took the game for, and its bindings: a game named like a Steam app
    // can get that app's bindings (H3VR2's SteamVR bindings were the PC game's legacy ones).
    static const std::regex app_line(R"((app.?key|SetApplicationPid|action manifest|bindings? (for|from|loaded))|interaction profile)",
                                     std::regex::icase);
    for (const auto &dir : dirs)
      for (const auto &file : files_in_window(dir, window, 1, [](const fs::path &p) {
             return lower_name(p).starts_with("vrserver") && lower_name(p).ends_with(".txt");
           })) {
        std::vector<std::string> lines;
        for (const auto &line : lines_of(tail_log(file, 512 << 10)))
          if (auto text = one_line(line); !text.empty() && std::regex_search(text, app_line)) lines.push_back(text);
        if (lines.size() > 12) lines.erase(lines.begin(), lines.end() - 12);
        if (!lines.empty()) evidence_from(out, "SteamVR app", file, lines);
      }
    // With a host XR trace: the end of the compositor's and the server's logs, and
    // their previous ones (SteamVR moves a log to .previous when it restarts).
    if (traced)
      for (const auto &dir : dirs)
        for (const auto &file : files_in_window(dir, window, 4, [](const fs::path &p) {
               const auto n = lower_name(p);
               return n == "vrcompositor.txt" || n == "vrcompositor.previous.txt" || n == "vrserver.txt" ||
                      n == "vrserver.previous.txt";
             })) {
          std::vector<std::string> last;
          for (const auto &line : lines_of(tail_log(file, 128 << 10)))
            if (auto text = one_line(line, 400); !text.empty()) last.push_back(text);
          if (last.size() > 80) last.erase(last.begin(), last.end() - 80);
          evidence_from(out, "SteamVR log end", file, last);
        }
  }
#ifdef _WIN32
  windows_events(out, evidence, window);
#else
  if (const char *home = std::getenv("HOME")) {
    const fs::path h(home);
    const char *cache = std::getenv("XDG_CACHE_HOME");
    std::vector<fs::path> runtime_logs{(cache && *cache ? fs::path(cache) : h / ".cache") / "envision/logs",
                                       h / ".local/state/wivrn/wivrn-dashboard",
                                       h / ".var/app/io.github.wivrn.wivrn/.local/state/wivrn/wivrn-dashboard",
                                       h / ".var/app/org.gabmus.envision/cache/envision/logs"};
    for (const auto &dir : runtime_logs)
      for (const auto &file : files_in_window(dir, window, 2, [](const fs::path &) { return true; })) add("VR runtime", file, log_errors(file, 10, failed));
  }
  // The system journal for the run: the user's services, the kernel (GPU
  // resets, out of memory) and crashed programs.
  const auto journalctl = which("journalctl");
  const auto since = local_time(window.from), until = local_time(window.to);
  // With a host XR trace (the compositor diagnostic build) every matching line of
  // the run, not only the last errors: a GPU hang's first fault, the process the
  // kernel blamed for each, and the desktop compositor's own restarts.
  auto journal = [&](std::string_view title, std::vector<std::string> args) {
    std::vector<std::string> found;
    for (const auto &line : lines_of(capture(journalctl, args)))
      if (auto text = one_line(line); traced ? !text.empty() : error_line(text) && !noisy_line(text))
        found.push_back(text);
    const size_t keep = traced ? 300 : 10;
    if (found.size() > keep) found.erase(found.begin(), found.end() - keep);
    if (found.empty()) return;
    out += std::format("{}:\n", title);
    for (const auto &f : found) out += "  " + f + "\n", evidence += f + "\n";
  };
  journal("User journal", {"--user", "--since=" + since, "--until=" + until, "--no-pager", "-o", "short-iso", "-n",
                           "600", "--grep=(venture|openxr|wivrn|monado|envision|steamvr|vrserver|vrcompositor|gamescope|"
                           "vulkan|pipewire|xdg-desktop-portal|secret|keyring|kwin|xwayland|plasma|wayland|"
                           "gpu|drm|hang|crash|segfault|abort)"});
  if (traced)
    journal("System journal (desktop and display)",
            {"--since=" + since, "--until=" + until, "--no-pager", "-o", "short-iso", "-n", "600",
             "--grep=(kwin|xwayland|plasma|gamescope|sddm|steamos|wayland|drm|gpu|hang|coredump|vrcompositor|vrserver)"});
  journal("Kernel", {"-k", "--since=" + since, "--until=" + until, "--no-pager", "-o", "short-iso", "-n", "400",
                     "--grep=(amdgpu|nouveau|nvidia|nvrm|i915|xe |msm|kgsl|adreno|freedreno|drm|gpu|vulkan|xid|oom)"});
  std::vector<std::string> dumps;
  static const std::regex relevant(R"((venture|steam|openxr|wivrn|monado|envision|vrserver|vrcompositor|gamescope))",
                                   std::regex::icase);
  for (const auto &line : lines_of(capture(which("coredumpctl"), {"--since=" + since, "--until=" + until,
                                                                  "--no-pager", "--no-legend", "list"})))
    if (line.find("steamwebhelper") == std::string::npos && (traced || std::regex_search(line, relevant)))
      dumps.push_back(one_line(line));
  if (dumps.size() > 6) dumps.erase(dumps.begin(), dumps.end() - 6);
  if (!dumps.empty()) {
    out += "Crashed programs (coredumpctl):\n";
    for (const auto &d : dumps) out += "  " + d + "\n", evidence += "coredump " + d + "\n";
  }
  // Why each crashed: systemd-coredump's message and stack (kept even when the core
  // itself is not), and for a SteamVR process the end of its own log, which says what
  // it gave up on (a compositor abort leaves no error line to find).
  static const std::regex pid_exe(R"(\s(\d+)\s+\d+\s+\d+\s+SIG\w+\s+\S+\s+(\S+))");
  std::vector<fs::path> steam_logs;
  if (auto steam = steam_library::discover_root(); !steam.empty()) steam_logs.push_back(steam / "logs");
  if (const char *log = std::getenv("VR_LOG_PATH"); log && *log) steam_logs.push_back(paths::from_utf8(log));
  for (const auto &d : dumps) {
    std::smatch m;
    if (!std::regex_search(d, m, pid_exe)) continue;
    const auto pid = m[1].str(), exe = paths::utf8(fs::path(m[2].str()).filename());
    std::vector<std::string> info;
    bool body = false;
    for (const auto &line : lines_of(capture(which("coredumpctl"), {"info", "--no-pager", pid}))) {
      auto text = one_line(line);
      body = body || text.starts_with("Message:");
      if (body && !text.empty() && info.size() < 24) info.push_back(text);
    }
    if (!info.empty()) {
      out += std::format("Crash of {} (pid {}):\n", exe, pid);
      for (const auto &i : info) out += "  " + i + "\n", evidence += i + "\n";
    }
    if (!exe.starts_with("vr")) continue;
    for (const auto &dir : steam_logs)
      for (const auto &file : files_in_window(dir, window, 2, [&](const fs::path &p) {
             const auto n = lower_name(p);
             return n == exe + ".txt" || n == exe + ".previous.txt";
           })) {
        std::vector<std::string> last;
        for (const auto &line : lines_of(tail_log(file, 64 << 10)))
          if (auto text = one_line(line); !text.empty()) last.push_back(text);
        if (last.size() > 20) last.erase(last.begin(), last.end() - 20);
        evidence_from(out, "SteamVR log end", file, last);
      }
  }
#endif
  return evidence;
}
} // namespace

std::string redact(std::string text, const std::vector<std::string> &private_text) {
  struct Name {
    std::string text, replacement;
    bool word;  // a name, matched only as a whole word
  };
  std::vector<Name> names;
#ifdef _WIN32
  const char *home = std::getenv("USERPROFILE");
  const char *user = std::getenv("USERNAME");
  const char *host = std::getenv("COMPUTERNAME");
#else
  const char *home = std::getenv("HOME");
  const char *user = std::getenv("USER");
  char host_buffer[256] = {};
  const char *host = gethostname(host_buffer, sizeof host_buffer - 1) == 0 ? host_buffer : nullptr;
#endif
  if (home && *home) {
    std::string h = home;
    names.push_back({h, "~", false});
    std::ranges::replace(h, '\\', '/');
    names.push_back({h, "~", false});
    std::string escaped;  // as JSON writes it
    for (char c : std::string(home)) escaped += c == '\\' ? std::string("\\\\") : std::string(1, c);
    names.push_back({escaped, "~", false});
    // Resolved paths name the real home (rpm-ostree: /var/home/<user> behind
    // /home); it is replaced whole, before the shorter HOME it ends with.
    std::error_code ec;
    if (auto real = paths::utf8(fs::canonical(paths::from_utf8(home), ec)); !ec && real != home) {
      names.push_back({real, "~", false});
      std::ranges::replace(real, '\\', '/');
      names.push_back({real, "~", false});
    }
#ifndef _WIN32
    // A path recorded by another process (the host, outside a container)
    // may name the resolved home even where this one cannot resolve it.
    if (std::string_view(home).starts_with("/home/")) names.push_back({"/var" + std::string(home), "~", false});
#endif
  }
  // A user or computer named after its system (SteamOS's default user, a
  // headset or handheld's stock host name, bazzite, fedora) says nothing about
  // the person, and replacing it would also hide the OS line and every
  // ordinary word it spells. The system names itself in os-release and its
  // firmware's model name.
  std::string system_names;
#ifndef _WIN32
  for (const char *file : {"/etc/os-release", "/sys/firmware/devicetree/base/model",
                           "/sys/devices/virtual/dmi/id/product_name", "/sys/devices/virtual/dmi/id/product_family"}) {
    std::ifstream in(file, std::ios::binary);
    for (std::string line; std::getline(in, line);) system_names += line + " ";
  }
  for (char &c : system_names) c = char(std::tolower(static_cast<unsigned char>(c)));
#endif
  auto system_name = [&](const char *name) {
    std::string low(name);
    for (char &c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
    return !low.empty() && system_names.find(low) != std::string::npos;
  };
  // Short names would also match ordinary words.
  if (user && std::strlen(user) >= 3 && !system_name(user)) names.push_back({user, "<user>", true});
  if (host && std::strlen(host) >= 3 && !system_name(host)) names.push_back({host, "<computer>", true});
  for (const auto &p : private_text)
    if (p.size() >= 3) names.push_back({p, "<account>", true});
  std::ranges::sort(names, std::greater{}, [](const auto &n) { return n.text.size(); });
  // Paths and names compare without case, as Windows does.
  auto lower = [](std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
  };
  auto alnum = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
  for (const auto &name : names) {
    std::string low = lower(text), key = lower(name.text);
    std::string out;
    size_t at = 0;
    for (size_t hit = 0; (hit = low.find(key, hit)) != std::string::npos;) {
      size_t end = hit + key.size();
      if (name.word && ((hit > 0 && alnum(low[hit - 1])) || (end < low.size() && alnum(low[end])))) {
        hit = end;
        continue;
      }
      out.append(text, at, hit - at).append(name.replacement);
      at = hit = end;
    }
    if (at == 0) continue;
    out.append(text, at);
    text = std::move(out);
  }
  // Anything shaped like a credential, line by line so ordinary lines skip
  // the expressions.
  static const std::regex token(R"(\b(OC|FRL)[A-Za-z0-9]{40,}|eyJ[\w-]{8,}\.[\w-]{8,}\.[\w-]*)");
  static const std::regex keyword(
      R"(((bearer|access_token|refresh_token|password|nonce)(["']?\s*[:=]\s*["']?|\s+))[^\s"',&]{8,})",
      std::regex::icase);
  std::string out;
  out.reserve(text.size());
  for (size_t at = 0; at < text.size();) {
    size_t end = text.find('\n', at);
    end = end == std::string::npos ? text.size() : end + 1;
    std::string_view line(text.data() + at, end - at);
    std::string low = lower(std::string(line));
    if (line.find("OC") != line.npos || line.find("FRL") != line.npos || line.find("eyJ") != line.npos ||
        low.find("bearer") != std::string::npos || low.find("token") != std::string::npos ||
        low.find("password") != std::string::npos || low.find("nonce") != std::string::npos)
      out += std::regex_replace(std::regex_replace(std::string(line), token, "<removed>"), keyword, "$1<removed>");
    else
      out += line;
    at = end;
  }
  return out;
}

// The runtime log's lines about modules injected into the game, from the
// whole log: the first check runs as the GPU device is created.
std::string module_lines(const fs::path &log) {
  std::ifstream in(paths::io_path(log), std::ios::binary);
  std::string out;
  for (std::string line; std::getline(in, line);)
    if (line.find("[modules] ") != std::string::npos) out += line + "\n";
  return out;
}

std::string latest_launched_package(const fs::path &data) {
  std::error_code ec;
  std::string package;
  // libstdc++'s file clock epoch is in 2174, so present times are negative.
  auto newest = fs::file_time_type::min();
  for (const auto &e : fs::directory_iterator(data / "logs", ec)) {
    std::string name = paths::utf8(e.path().filename());
    if (!name.starts_with("runtime-") || !name.ends_with(".log") || name.ends_with(".prev.log") ||
        name.ends_with(".console.log") || name.find("-hs_err-") != std::string::npos)
      continue;
    if (auto t = e.last_write_time(ec); !ec && t > newest) {
      newest = t;
      package = name.substr(8, name.size() - 12);
    }
  }
  return package;
}

fs::path write_debug_report(const DebugReport &request) {
  const fs::path logs = request.data / "logs";
  std::error_code ec;
  // The game: the one asked for, else the most recently written runtime log.
  std::string package = request.package.empty() ? latest_launched_package(request.data) : request.package;

  auto now = std::chrono::system_clock::now();
  std::string out = "Venture debug report\n";
  out += std::format("Created: {}\n", local_time(now, "%Y-%m-%d %H:%M:%S %z"));
  out += std::format("Venture: {} ({} build)\n", request.version,
                     update::prerelease(request.version) ? "experimental" : "stable");
  try {
    const auto settings = library::Settings::load(request.data);
    out += std::format("Update channel: {}{}\n", settings.experimental_updates ? "experimental" : "stable",
                       settings.check_updates ? "" : " (update checks off)");
  } catch (const std::exception &e) {
    out += std::format("Update channel: unknown (settings.json could not be read: {})\n", e.what());
  }
  if (package.empty()) out += "Game: none launched yet\n";
  else if (request.game.empty()) out += std::format("Game: {}\n", package);
  else out += std::format("Game: {} ({})\n", request.game, package);

  // What happened, then why: the summary a reader needs first.
  const std::string base = "runtime-" + package;
  const fs::path runtime_log = logs / (base + ".log"), console_log = logs / (base + ".console.log");
  std::optional<Run> run;
  std::optional<Window> window;
  if (!package.empty() && fs::exists(runtime_log, ec)) {
    run = read_run(runtime_log, console_log);
    const auto end = run->ended.value_or(now);
    auto start = run->started;
    // A log from before the runtime recorded its start: the previous run ended before this one began.
    if (!start) start = modified(logs / (base + ".prev.log"));
    if (!start || *start > end || end - *start > std::chrono::hours(6)) start = end - std::chrono::hours(1);
    window = Window{*start - std::chrono::seconds(5), end + std::chrono::seconds(5)};
    out += std::format("Last run: {} to {} ({}{})\n", local_time(*start), local_time(end),
                       run->started ? "" : "start estimated, ", duration_text(end - *start));
    out += std::format("Result: {}\n", run->result);
    if (!run->version.empty() && run->version != request.version)
      out += std::format("Ran on: Venture {}, not this Venture ({}); it may behave differently here.\n", run->version,
                         request.version);
  }
  // Gathered before the summary is written, which they inform.
  std::string evidence_text, evidence;
  std::error_code trace_ec;
  const bool traced = fs::exists(fs::path(runtime_log).concat(".xrtrace"), trace_ec);
  if (window) evidence = evidence_section(evidence_text, *window, run->failed, traced);
  std::string layer_lines, broken_layers;
  openxr_layer_section(layer_lines, broken_layers);
  std::vector<std::string> steps;
  const std::string modules = run ? module_lines(runtime_log) : std::string{};
  out += "\n=== Likely cause ===\n";
  if (!run && !request.runtime) {
    // Each game is the device's own app: its run is in the Headset section
    // (the check, and the logs of Venture's libraries inside the game).
    out += "Games run as their own apps on this headset. The Headset section below has what this headset offers, "
           "how each game is set up for it, and what Venture's libraries inside the game logged.\n";
    steps.push_back("If a game has the problem, start it from Venture, reproduce the problem, then send a new report.");
  } else if (!run) {
    out += package.empty() ? "No game has been started with this Venture yet.\n"
                           : std::format("{} has no run to report yet.\n", request.game.empty() ? package : request.game);
    steps.push_back("Start the game that has the problem, then send a new report.");
  } else if (!run->failed &&
             tail_log(runtime_log, 512 << 10).find("Application credentials received without a user: error -20001") !=
                 std::string::npos) {
    // Games that need a Meta user (Pinball FX VR) wait on a black screen without one.
    out += "The game ran without a Meta user: no Meta account was signed in for it. Games that need one can "
           "stay on a black or loading screen.\n";
    steps.push_back("Sign in with Meta in Venture (the account that owns the game), then start the game again.");
  } else if (!run->failed) {
    // A run that did not fail but froze: clear evidence of a Venture-side cause names it.
    const auto records = stall_records(runtime_log);
    if (const auto stalls = stall::venture_cause(records)) {
      out += stalls->cause + "\n";
      steps.push_back(stalls->advice);
    } else if (const auto freezes = stall::freeze_cause(records)) {
      out += freezes->cause + "\n";
      steps.push_back(freezes->advice);
    } else if (const auto hang = evidence.find("hangcheck recover"); hang != std::string::npos ||
               evidence.find("gpu fault") != std::string::npos || evidence.find("GPU reset") != std::string::npos) {
      // The kernel's own words: the GPU hung during the run (a frozen picture, then the VR compositor gone).
      out += "The GPU hung during the run and the kernel reset it. The Kernel lines below name the process "
             "whose work was running each time.\n";
    } else {
      out += "The last run did not fail. If the problem happened in an earlier run, start the game again, "
             "reproduce it, then send a new report.\n";
    }
  } else if (!library::missing_expansion(runtime_log).empty()) {
    // Not a log signature: games probe for optional patch OBBs at every start
    // (UE4 and Unity), so only a probe the game then failed on counts.
    out += "The game looked for an expansion file (OBB) that its install does not have.\n";
    steps.push_back("Install the game again, or import it again together with its OBB file.");
  } else if (library::needed_meta_sign_in(runtime_log)) {
    // The run's result already names it; a crash in launcher.log from another game's run is not it.
    if (tail_log(runtime_log, 512 << 10).find("Application credentials received without a user: error -20001") !=
        std::string::npos) {
      out += "No Meta account was signed in for the game, so its ownership check failed and it closed.\n";
      steps.push_back("Sign in with Meta in Venture (the account that owns the game), then start the game again.");
    } else {
      out += "Meta refused the game's ownership check: the signed-in account may not own it.\n";
      steps.push_back("Sign in with the Meta account that owns the game, then start it again.");
    }
  } else if (library::refused_entitlement(runtime_log)) {
    out += "Meta answered the game's ownership check with \"not entitled\": the signed-in Meta account does not "
           "own this game, so the game closed itself. This is not a crash.\n";
    steps.push_back("Sign in with the Meta account that bought the game, then start it again.");
  } else if (const auto layer = openxr_layers::crashed_layer(tail_log(runtime_log, 512 << 10))) {
    // Another program's implicit OpenXR layer loads into every game, and a
    // crash inside it is not Venture's to fix (XRFrameTools' D3D11 layer in a
    // Vulkan game): name it and where its files are.
    const auto name = layer->name.empty() ? paths::utf8(layer->library.filename()) : layer->name;
    out += std::format("The game crashed inside the OpenXR layer {}, which another program installed on this PC "
                       "({}). OpenXR layers load into every VR game, and Venture cannot fix a crash inside one.\n",
                       name, paths::utf8(layer->manifest));
    steps.push_back(std::format("Update or uninstall the program that installed the layer (its files are in {}), "
                                "then start the game again.",
                                paths::utf8(layer->library.has_parent_path() ? layer->library.parent_path()
                                                                             : layer->manifest.parent_path())));
  } else if (auto d = [&] {
               // The run's own logs first: launcher.log also holds earlier runs, whose
               // failures (a runtime that was still closing) are not this run's.
               // The facts (the host runtime among them) from the whole log: some causes depend on them.
               auto own = diagnose(tail_log(runtime_log, 512 << 10) + "\n" + tail_log(console_log, 128 << 10) +
                                   "\n" + evidence + "\n" + session_facts(runtime_log) + "\n" + broken_layers);
               if (own) return own;
               // Another game's "<game> stopped: <why>" line is not this run's cause (Table Troopers'
               // crash was reported for I Am Cat).
               std::string launcher;
               // A launcher start that failed (no Wayland display) and a later one that
               // ran the game: the old failure is not this run's cause.
               std::istringstream lines(without_recovered_startup_failures(tail_log(logs / "launcher.log", 64 << 10)));
               for (std::string line; std::getline(lines, line);) {
                 const auto at = line.find("[launcher] "), stop = line.find(" stopped: ");
                 if (at != std::string::npos && stop != std::string::npos && stop > at) {
                   const std::string_view who = std::string_view(line).substr(at + 11, stop - at - 11);
                   if (who != package && (request.game.empty() || who != request.game)) continue;
                 }
                 launcher += line + "\n";
               }
               return diagnose(launcher);
             }()) {
    out += d->cause + "\n";
    // A capture or overlay tool in the game's process first: closing it fixed
    // the device losses of an AMD user's runs (Medal).
    if (const auto programs = injected_modules::last_programs(modules); d->device_lost && !programs.empty())
      steps.push_back(injected_modules::device_loss_advice(programs));
    steps.push_back(d->advice);
    // The test a developer would ask for next: one run with what Venture adds
    // to the game's GPU work turned off. A report from that run says whether
    // it was the cause.
    if (d->device_lost)
      for (auto &step : device_loss_tests(tail_log(runtime_log, 4 << 20))) steps.push_back(step);
  } else {
    out += "No known failure signature: the errors below are the closest leads.\n";
    steps.push_back("Send this report with an issue.");
  }
  // A run that failed for another reason may have frozen first.
  if (run && run->failed)
    if (const auto note = stall::freeze_note(stall_records(runtime_log)); !note.empty()) out += note + "\n";
  if (!steps.empty()) {
    out += "\n=== Next steps ===\n";
    for (const auto &s : steps) out += "- " + s + "\n";
  }

  out += "\n=== System ===\n";
  system_section(out);
  out += std::format("Standalone headset: {}\n", standalone::detect().reason);
  out += storage_line("Venture data drive", request.data);
  if (!request.plan.empty()) out += storage_line("Game install drive", request.plan.parent_path());
  if (!request.headset.empty()) out += "\n=== Headset ===\n" + request.headset;
  // The PC's VR runtime and Venture's runtime settings, where games run in it.
  if (request.runtime) {
    out += "\n=== VR runtime ===\n";
    xr_section(out);
    out += layer_lines;
    processes_section(out);
    if (run) {
      // Libraries other programs injected into the game, as the runtime found them.
      out += "\n=== Injected modules ===\n";
      const auto programs = injected_modules::last_programs(modules);
      const auto details = injected_modules::details(modules);
      if (modules.empty()) out += "Not recorded for this run.\n";
      else if (details.empty())
        out += "None: no other program had put a library into the game's process.\n";
      else {
        // Modules from the program that started Venture (Steam's overlay) are listed but never named.
        out += std::format("At the last check: {}\n",
                           !programs.empty() ? programs
                           : std::ranges::any_of(details, [](const std::string &line) {
                               return line.find(injected_modules::kFromStarter) != std::string::npos;
                             })
                               ? "none apart from the program that started Venture"
                               : "none loaded");
        for (const auto &line : details) out += line + "\n";
      }
    }
    out += "\n=== Environment ===\n";
    environment_section(out);
    out += "\n=== Settings for this game ===\n";
    settings_section(out, request.data, request.app_id);
    if (run) run_settings_section(out, run->settings, request.data, request.app_id);
  }
  if (!package.empty()) earlier_runs_section(out, logs, package);
  for (const char *name : {"settings.json", "host-displays.json", "passthrough.json"}) {
    if (!request.runtime && std::string_view(name) != "settings.json") continue;
    std::string text = read_file(request.data / name);
    if (text.empty()) continue;
    out += std::format("\n=== {} ===\n{}", name, text);
    if (text.back() != '\n') out += '\n';
  }
  if (!request.plan.empty()) {
    std::string text = read_file(request.plan);
    if (!text.empty()) out += std::format("\n=== Installed game (plan.json) ===\n{}\n", text);
    // A library card says "Partly downloaded" for any of these.
    try {
      const auto plan = meta::parse_plan(paths::read_json(request.plan));
      auto problems = library::install_problems(request.plan.parent_path(), plan);
      const auto replaced = library::replaced_files(request.plan.parent_path(), plan);
      out += "\n=== Installed files ===\n";
      if (problems.empty())
        out += replaced.empty() ? "All required files are present with their recorded sizes.\n"
                                : "All required files are present.\n";
      for (auto &p : problems) out += p + "\n";
      for (auto &r : replaced) out += r + "\n";
    } catch (const std::exception &) {
    }
  }
  if (!package.empty() && paths::safe_package(package)) {
    // Installed mod packages (.qmod), the files they took, the loader and
    // whether the APK is a patched one.
    try {
      // A pinned version keeps its own, named by its folder.
      std::string pin;
      if (!request.plan.empty()) try {
          if (meta::parse_plan(paths::read_json(request.plan)).pinned) pin = paths::utf8(request.plan.parent_path().filename());
        } catch (const std::exception &) {
        }
      const auto folder = mods_dir(request.data, package, pin);
      std::string installed;
      for (const auto &m : venture::mods::list(folder))
        installed += std::format("{} {} ({}{}{})\n", m.manifest.id, m.manifest.version,
                                 venture::mods::loader_name(m.manifest.loader), m.enabled ? "" : ", off",
                                 m.dependency ? ", dependency" : "");
      for (const auto &item : venture::mods::items(folder)) installed += "file for mods: " + item.name + "\n";
      if (!venture::mods::loader_file(folder).empty()) installed += "Scotland2 loader: present\n";
      if (!request.plan.empty()) {
        std::string apk;
        for (const auto &f : meta::parse_plan(paths::read_json(request.plan)).files)
          if (f.kind == "apk") apk = f.name;
        if (const auto loader = apk.empty() ? std::nullopt
                                            : venture::mods::apk_loader(request.plan.parent_path() / paths::from_utf8(apk)))
          installed += std::format("APK patched with the {} mod loader\n", venture::mods::loader_name(*loader));
        if (!venture::mods::original_apk(request.plan.parent_path()).empty()) installed += "Original APK kept\n";
      }
      if (!installed.empty()) out += "\n=== Mods ===\n" + installed;
    } catch (const std::exception &e) {
      out += std::format("\n=== Mods ===\nunreadable: {}\n", e.what());
    }
  }

  if (!package.empty()) {
    // Crash dumps hold memory from the game and stay on this PC; listing them
    // tells a developer to ask for one.
    std::string dumps;
    for (const auto &e : fs::directory_iterator(logs, ec)) {
      std::string name = paths::utf8(e.path().filename());
      if (name.starts_with("runtime-" + package + "-") && name.ends_with(".dmp"))
        dumps += std::format("{} ({} KiB)\n", name, (e.file_size(ec) + 1023) / 1024);
    }
    if (!dumps.empty()) out += "\n=== Crash dumps on this PC (not included) ===\n" + dumps;
    // HotSpot's report of the newest native crash, cut to what names it (a few
    // KiB of the budget): the summary, the crashing thread and its native
    // stack (which driver or layer). Registers, memory and the module and
    // environment tables are left out.
    fs::path crash;
    auto crash_time = fs::file_time_type::min();
    for (const auto &e : fs::directory_iterator(logs, ec)) {
      std::string name = paths::utf8(e.path().filename());
      if (name.starts_with(base + "-hs_err-") && name.ends_with(".log"))
        if (auto t = e.last_write_time(ec); !ec && t > crash_time) {
          crash = e.path();
          crash_time = t;
        }
    }
    if (!crash.empty()) {
      const std::string full = read_file(crash, 256 << 10);
      std::string text;
      bool frames = false;
      for (size_t at = 0; at < full.size() && text.size() < (8 << 10);) {
        size_t end = full.find('\n', at);
        if (end == std::string::npos) end = full.size();
        std::string_view line(full.data() + at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.starts_with("Native frames:") || line.starts_with("Java frames:")) frames = true;
        else if (frames && line.empty()) frames = false;
        if (frames || (line.starts_with("#") && line.size() > 2) || line.starts_with("Current thread")) {
          text += line;
          text += '\n';
        }
      }
      out += std::format("\n=== {} (written {}) ===\n{}", paths::utf8(crash.filename()), local_time(crash_time), text);
      if (!text.empty() && text.back() != '\n') out += '\n';
    }
    facts_section(out, logs / (base + ".log"));
    timeline_section(out, logs / (base + ".log"));
    gpu_section(out, logs / (base + ".log"));
    frame_path_section(out, logs / (base + ".log"));
    hot_spots_section(out, logs / (base + ".log"));
    stalls_section(out, logs / (base + ".log"));
    capture_section(out, logs, base);
    layers_section(out, logs / (base + ".log"));
    missing_classes_section(out, logs / (base + ".log"));
    repeated_lines_section(out, logs / (base + ".log"));
    xr_trace_section(out, logs / (base + ".log"));
    if (window) {
      out += std::format("\n=== Errors logged during the last run ({} to {}) ===\n", local_time(window->from),
                         local_time(window->to));
      out += evidence_text.empty() ? "No other log written during the run reports an error.\n" : evidence_text;
    }
    log_section(out, logs / (base + ".log"), kRuntimeLog);
    log_section(out, logs / (base + ".console.log"), kSideLog);
    log_section(out, logs / (base + ".prev.log"), kSideLog);
    log_section(out, logs / (base + ".console.prev.log"), kSideLog);
  }
  for (const auto &file : request.headset_logs) log_section(out, file, kSideLog);
  sign_in_section(out, logs);
  log_section(out, logs / "launcher.log", kLauncherLog);
  // A game started from Steam or a shortcut logs its launcher separately.
  fs::path direct;
  auto direct_time = fs::file_time_type::min();
  for (const auto &e : fs::directory_iterator(logs, ec))
    if (paths::utf8(e.path().filename()).starts_with("launcher-direct-"))
      if (auto t = e.last_write_time(ec); !ec && t > direct_time) {
        direct = e.path();
        direct_time = t;
      }
  if (!direct.empty()) log_section(out, direct, kSideLog);

  const fs::path dir = request.data / "reports";
  fs::create_directories(dir);
  fs::path file = dir / std::format("venture-report-{}{}.txt", package.empty() ? "" : package + "-",
                                    local_time(now, "%Y%m%d-%H%M%S"));
  // The logs keep to kReportBudget; whatever else grew past the upload limit is
  // cut at a line, so that a report always uploads.
  std::string text = redact(std::move(out), request.private_text);
  if (text.size() > kPasteLimit) {
    constexpr std::string_view cut = "... the report is cut here: it reached 1 MB ...\n";
    text.resize(kPasteLimit - cut.size());
    if (auto line = text.rfind('\n'); line != std::string::npos) text.resize(line + 1);
    text += cut;
  }
  std::ofstream(file, std::ios::binary) << text;
#ifndef _WIN32
  // The compositor diagnostic build: every log the report quotes from, whole,
  // in a .tar.gz beside it, for what a 1 MB paste cannot hold (the full host
  // XR trace, the run's whole journal and kernel log, SteamVR's logs).
  if (traced && window) {
    const auto bundle = fs::path(file).replace_extension(".logs.tar.gz");
    const auto staging = dir / (paths::utf8(file.stem()) + "-logs");
    fs::create_directories(staging, ec);
    auto copy = [&](const fs::path &from) {
      if (fs::exists(from, ec)) fs::copy_file(from, staging / from.filename(), fs::copy_options::overwrite_existing, ec);
    };
    for (const auto *suffix : {".log", ".prev.log", ".console.log", ".console.prev.log", ".log.xrtrace", ".log.xrtrace.1"})
      copy(logs / (base + suffix));
    copy(logs / "launcher.log");
    const auto journalctl = which("journalctl");
    const auto since = local_time(window->from - std::chrono::minutes(2)), until = local_time(window->to);
    auto dump = [&](const char *name, std::vector<std::string> args) {
      args.insert(args.end(), {"--since=" + since, "--until=" + until, "--no-pager", "-o", "short-precise"});
      std::ofstream(staging / name, std::ios::binary) << capture(journalctl, args, std::chrono::seconds(20));
    };
    dump("journal-user.txt", {"--user"});
    dump("journal-system.txt", {});
    dump("journal-kernel.txt", {"-k"});
    std::ofstream(staging / "coredumps.txt", std::ios::binary)
        << capture(which("coredumpctl"), {"--since=" + since, "--until=" + until, "--no-pager", "info"},
                   std::chrono::seconds(20));
    if (const char *home = std::getenv("HOME"))
      for (const auto &steamvr : {fs::path(home) / ".steam/steam/logs", fs::path(home) / ".local/share/Steam/logs"})
        for (const auto *name : {"vrcompositor.txt", "vrcompositor.previous.txt", "vrserver.txt", "vrserver.previous.txt",
                                 "vrcompositor-linux.txt", "vrmonitor.txt"})
          if (!fs::exists(staging / name, ec)) copy(steamvr / name);
    capture(which("tar"), {"-czf", paths::utf8(bundle), "-C", paths::utf8(dir), paths::utf8(staging.filename())},
            std::chrono::seconds(120));
    fs::remove_all(staging, ec);  // a directory of copies this function made
    if (fs::exists(bundle, ec))
      std::ofstream(file, std::ios::binary | std::ios::app)
          << std::format("\n=== Full logs ===\nSaved beside this report: {}\n", paths::utf8(bundle));
  }
#endif
  prune(dir);
  return file;
}

std::string upload_debug_report(const fs::path &file, std::stop_token stop) {
  std::string text = read_file(file, kPasteLimit + 1);
  if (text.empty()) throw std::runtime_error("The report is empty.");
  if (text.size() > kPasteLimit) throw std::runtime_error("The report is too large to upload.");
  auto r = http::post("https://dpaste.com/api/v2/",
                      {{"content", text}, {"title", paths::utf8(file.filename())}, {"expiry_days", kPasteDays}},
                      stop);
  std::string url = r.body.substr(0, r.body.find_first_of("\r\n"));
  if (r.status != 201 || !url.starts_with("https://dpaste.com/"))
    throw std::runtime_error(std::format("The upload service answered {}.", r.status));
  return url;
}
} // namespace venture::launcher
