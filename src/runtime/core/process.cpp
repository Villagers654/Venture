#include "common/environment.h"
#include "common/android/manifest.h"
#include "common/layoutlib_component.h"
#include "core/process_runtime.h"
#include "core/launch_payload.h"
#include "core/java_script_loader.h"
#include "core/a32_coverage.h"
#include "core/linker_runtime.h"
#include "core/linker.h"
#include "core/elf.h"
#include "core/low_address_space.h"
#include "cpu/cpu.h"
#include "platform/environment.h"
#include "platform/low_memory.h"
#include "common/log.h"
#include "common/paths.h"
#include "common/file_ops.h"
#include "common/library/mods.h"
#include "common/saves_migration.h"
#include <nlohmann/json.hpp>
#include <miniz.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <iostream>
#include <optional>
#include <set>
#include <stdexcept>

namespace venture {
std::uint64_t guest_physical_memory() {
  const auto model = process_config().device_identity->manifest_name;
  const unsigned gib = model == "quest" ? 4 : model == "quest2" ? 6 : model == "questpro" ? 12 : 8;
  return std::uint64_t(gib) << 30;
}
std::uint64_t guest_usable_memory() {
  auto nominal = guest_physical_memory();
  // Linux sysinfo.totalram is usable RAM (si_meminfo/totalram_pages), not
  // the installed DIMM capacity. A32's identity-addressed backing excludes
  // the null guard and foreign host ranges; those bytes cannot be guest RAM.
  // In particular, advertising exactly 4 GiB as usable ARMv7 memory wraps
  // size_t consumers to zero even though the nominal Quest profile is 4 GiB.
  return process_config().isa() == GuestIsa::a32 && low32::active()
      ? std::min(nominal, low32::layout().total) : nominal;
}
ProcessConfig& process_config() { static ProcessConfig config; return config; }
namespace {
std::optional<GuestIsa> frozen_isa;
bool below(std::string_view path, std::string_view prefix) {
  return path == prefix || (path.starts_with(prefix) && path.size() > prefix.size() && path[prefix.size()] == '/');
}
std::uint32_t file_crc(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::array<unsigned char, 65536> data{};
  mz_ulong crc = MZ_CRC32_INIT;
  while (in) { in.read(reinterpret_cast<char*>(data.data()), data.size()); crc = mz_crc32(crc, data.data(), static_cast<std::size_t>(in.gcount())); }
  return static_cast<std::uint32_t>(crc);
}
}  // namespace
void select_process_isa(GuestIsa isa) {
  if (frozen_isa) throw std::runtime_error("process ISA is immutable after HLE registration");
  // APK native-ABI selection precedes ANGLE, driver and HotSpot startup. A64
  // must restore the host's ordinary allocation choices at this boundary.
  if (isa == GuestIsa::a64 && !low32::active()) platform::release_pre_reserved_low_memory();
  auto& c = process_config();
  c.abi = isa == GuestIsa::a32 ? "armeabi-v7a" : "arm64-v8a";
  c.native_lib_suffix = isa == GuestIsa::a32 ? "/lib/arm" : "/lib/arm64";
  c.system_lib_path = isa == GuestIsa::a32 ? "/system/lib" : "/system/lib64";
  c.properties["ro.product.cpu.abi"] = c.abi;
  c.properties["ro.product.cpu.abilist"] = c.abi;
}
void freeze_process_isa() {
  auto isa = process_config().isa();
  if (frozen_isa && *frozen_isa != isa) throw std::runtime_error("process ISA changed after selection");
  frozen_isa = isa;
}
void configure_game(const std::filesystem::path& install, std::string package_override) {
  configure_game(install, std::move(package_override), "local");
}
void configure_game(const std::filesystem::path& install,
                    std::string package_override, std::string account_key) {
  if (frozen_isa) throw std::runtime_error("cannot configure another game after process ISA is sealed");
  std::ifstream stream(install / "plan.json");
  if (!stream) throw std::runtime_error("install directory has no plan.json");
  auto plan = nlohmann::json::parse(stream);
  auto& config = process_config();
  config = {};
  config.account_key = std::move(account_key);
  config.source = plan.value("source", "meta");
  config.package = package_override.empty() ? plan.value("package", "") : std::move(package_override);
  if (config.package.empty() || config.package.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._") != std::string::npos)
    throw std::runtime_error("invalid or absent game package");
  config.version_name = plan.value("version", "");
  config.version_code = plan.value("versionCode", std::int64_t{});
  for (auto& file : plan.at("files")) if (file.value("kind", "") == "apk") {
    auto filename = paths::from_utf8(file.at("name").get<std::string>());
    if (filename.has_parent_path()) throw std::runtime_error("APK filename in plan must be a basename");
    config.apk = std::filesystem::absolute(install / filename); break;
  }
  if (config.apk.empty() || !std::filesystem::is_regular_file(config.apk)) throw std::runtime_error("APK from plan is absent");
  // A version pinned beside the game's own install (meta::Plan::pinned) keeps
  // its own app data, saves and caches, named by its folder
  // ("<version code>-<binary id>"), so it never reads or downgrades the
  // current save and the two never evict each other's translated code.
  std::string pin;
  if (plan.contains("pinned") && plan["pinned"] == true) {
    pin = paths::utf8((std::filesystem::absolute(install) / "plan.json").lexically_normal().parent_path().filename());
    const auto& binary = plan.contains("binaryId") ? plan["binaryId"] : nlohmann::json();
    if (!binary.is_string() || pin != std::to_string(config.version_code) + "-" + binary.get<std::string>())
      throw std::runtime_error("pinned version's folder does not match its plan");
  }
  const auto base = paths::data_dir();
  const auto mod_root = mods_dir(base, config.package, pin);
  config.mod_folder = mods::override_folder(mod_root);
  const auto& overrides = config.mod_folder;
  config.apk = mods::override_apk(overrides, config.apk, config.package, config.version_code);
  mz_zip_archive zip{};
  if (!mz_zip_reader_init_file(&zip, paths::utf8(paths::io_path(config.apk)).c_str(), 0)) throw std::runtime_error("cannot open APK ZIP");
  struct End { mz_zip_archive* zip; ~End() { mz_zip_reader_end(zip); } } end{&zip};
  bool a64 = false, a32 = false, other = false;
  for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
    mz_zip_archive_file_stat entry{};
    if (!mz_zip_reader_file_stat(&zip, i, &entry)) throw std::runtime_error("invalid APK ZIP entry");
    std::string_view member(entry.m_filename);
    if (!member.ends_with(".so") || !member.starts_with("lib/")) continue;
    a64 |= member.starts_with("lib/arm64-v8a/");
    a32 |= member.starts_with("lib/armeabi-v7a/");
    other = true;
  }
  config.has_code = mz_zip_reader_locate_file(&zip, "classes.dex", nullptr, 0) >= 0;
  // Android's package manager gives an APK without native libraries the
  // device's primary ABI (a Quest's arm64-v8a) and extracts nothing; one whose
  // libraries are all for other machines does not install.
  config.no_native_code = !other && config.has_code;
  if (!a64 && !a32 && !config.no_native_code)
    throw std::runtime_error(other ? "APK has no supported ARM native library slice"
                                   : "APK has neither Java nor native code");
  select_process_isa(a64 || config.no_native_code ? GuestIsa::a64 : GuestIsa::a32);
  if (config.no_native_code)
    log::info("launch", "APK has no native code; using the device's primary ABI {}", config.abi);
  else
    log::info("launch", "Selected APK native slice {}", config.abi);
  const auto index = mz_zip_reader_locate_file(&zip, "AndroidManifest.xml", nullptr, 0);
  mz_zip_archive_file_stat stat{};
  if (index < 0 || !mz_zip_reader_file_stat(&zip, index, &stat) || stat.m_uncomp_size > 16*1024*1024)
    throw std::runtime_error("APK manifest absent or oversized");
  std::vector<std::byte> manifest(stat.m_uncomp_size);
  if (!mz_zip_reader_extract_to_mem(&zip, index, manifest.data(), manifest.size(), 0))
    throw std::runtime_error("cannot read APK manifest");
  config.device_identity = &select_device_identity(manifest_supported_devices(manifest));
  // The headset the player chose for this game, over Horizon's compatibility mode.
  bool chosen = false;
  if (const char* headset = environment::getenv("VENTURE_HEADSET"); headset && *headset) {
    if (const auto* named = named_device_identity(headset)) config.device_identity = named, chosen = true;
    else log::warn("launch", "Unknown VENTURE_HEADSET {}; ignored", headset);
  }
  const auto started_activity = launch_payload::activity(launch_payload::peek());
  config.starts_on_panel = config.has_code && manifest_launches_2d(manifest, started_activity);
  if (const char* forced = environment::getenv("VENTURE_ANDROID_2D"); forced && *forced)
    config.starts_on_panel = config.launches_2d = std::string_view(forced) != "0";
  else
    // An app whose launch activity is 2D keeps AOSP's views in every process:
    // its VR activities are view-based too (a 2D menu that starts an AppCompat
    // VR activity in a new task). A restart into a 2D activity of a VR game
    // gets them as well.
    // An immersive app whose own code draws Android views gets them too
    // (android::uses_android_views: 4XVR's menus are LinearLayouts it renders
    // into VR textures).
    // A game whose main thread died on API only they have gets them as well
    // (layoutlib_component::needs_2d).
    config.launches_2d = config.has_code && (manifest_launches_2d(manifest) || config.starts_on_panel ||
                                             android::uses_android_views(config.apk, config.package) ||
                                             layoutlib_component::needs_2d(paths::data_dir(), config.package));
  log::info("launch", "Guest device identity: {} ({}){}", config.device_identity->model,
            config.device_identity->device,
            chosen ? " (player's choice)"
            : config.device_identity == &native_device_identity() ? "" : " via Horizon compatibility mode");
  config.passthrough = environment::passthrough_enabled();
  config.passthrough_key = environment::passthrough_color_key();
  config.data_dir = account_data_dir(base, config.account_key, config.package, pin);
  config.guest_cache_dir = config.data_dir / "cache";
  config.cache_dir = base / "cache" / config.package / (pin.empty() ? std::to_string(config.version_code) : pin);
  config.native_lib_dir = config.cache_dir / "lib" / config.abi;
  // Extracted libraries and converted Java of earlier versions are only disk
  // use once the game updated; one still in use stays until a later launch.
  // Pinned versions' caches ("<code>-<binary>") are theirs and stay.
  if (std::error_code ec; pin.empty() && std::filesystem::is_directory(config.cache_dir.parent_path(), ec))
    for (const auto& entry : std::filesystem::directory_iterator(config.cache_dir.parent_path(), ec)) {
      const auto name = paths::utf8(entry.path().filename());
      if (name == std::to_string(config.version_code) || name.empty() ||
          name.find_first_not_of("0123456789") != std::string::npos)
        continue;
      try {
        remove_tree(base / "cache", entry.path());
        log::info("launch", "Removed the cache of version {}", name);
      } catch (const std::exception&) {
      }
    }
  std::filesystem::create_directories(config.data_dir);
  // NativeActivity receives these paths before Java Context getters can create
  // them. Android supplies existing files directories even on the first launch.
  std::filesystem::create_directories(config.data_dir / "files");
  std::filesystem::create_directories(config.data_dir / "external-data" / "files");
  std::filesystem::create_directories(config.guest_cache_dir);
  std::filesystem::create_directories(config.native_lib_dir);
  // JDK File/ZipFile I/O needs a real host directory. Use one dedicated view
  // for Context, Environment and native VFS, with cross-volume copy fallback.
  // Retire all legacy versioned views so updates cannot retain multi-GB files.
  remove_cached_obb_aliases(base, config.package);
  config.obb_dir = obb_view_for(std::filesystem::absolute(install),
                                config.data_dir / "external/Android/obb" / config.package, config.account_key);
  std::vector<std::string> obb_names;
  for (const auto& file : plan.at("files")) {
    const auto kind = file.value("kind", "");
    if (kind != "obb" && kind != "asset") continue;
    const auto name = paths::from_utf8(file.at("name").get<std::string>());
    if (name.empty() || name.has_parent_path() || name == "." || name == ".." ||
        (kind == "obb" && name.extension() != ".obb"))
      throw std::runtime_error("Expansion/asset filename in plan must be a valid basename");
    const auto source = std::filesystem::absolute(install / name);
    if (!std::filesystem::is_regular_file(source)) {
      if (kind == "obb")
        throw std::runtime_error(std::format("The install lacks the expansion file {} that its plan requires",
                                             paths::utf8(name)));
    }
    obb_names.push_back(paths::utf8(name));
  }
  // Expansion files an earlier Venture used from the mods folder replace the
  // installed ones once; that folder is not read for them any more.
  try {
    if (overrides.empty()) mods::adopt_legacy_obbs(std::filesystem::absolute(install), obb_names, mod_root);
  } catch (const std::exception& e) {
    log::warn("mods", "Could not move the expansion files from the mods folder: {}", e.what());
  }
  const auto expansion_start = std::chrono::steady_clock::now();
  log::info("launch", "Preparing {} expansion and asset files", obb_names.size());
  sync_obb_view(std::filesystem::absolute(install), config.obb_dir, obb_names, overrides);
  log::info("launch", "Expansion view ready in {:.3f} s",
            std::chrono::duration<double>(std::chrono::steady_clock::now() - expansion_start).count());
  if (config.package == "com.rustltd.h3vr2") {
    const auto archive = config.obb_dir / "footlong.base.hdog";
    std::error_code ec;
    const bool same = std::filesystem::equivalent(archive, install / "footlong.base.hdog", ec);
    const int identity_error = ec.value();
    const auto size = std::filesystem::file_size(archive, ec);
    log::info("bundle-io", "guest archive size={} stat_error={} same_file_as_install={} identity_error={} overrides={}",
              size, ec.value(), same, identity_error, !overrides.empty());
  }
  // Installed mods (.qmod) and their loader at the /sdcard paths the loader reads.
  try {
    mods::sync(mod_root, config.package, config.data_dir);
  } catch (const std::exception& e) {
    log::warn("mods", "Could not put the mods in place: {}", e.what());
  }
  config.expansion_files = std::move(obb_names);
  config.properties = {{"ro.build.version.sdk", std::to_string(config.sdk_level)}, {"ro.product.cpu.abi", config.abi},
      {"ro.product.cpu.abilist", config.abi}};
}
std::vector<std::filesystem::path> extract_native_libraries() {
  auto& config = process_config();
  if (config.no_native_code) return {};
  const auto started = std::chrono::steady_clock::now();
  mz_zip_archive zip{};
  if (!mz_zip_reader_init_file(&zip, paths::utf8(paths::io_path(config.apk)).c_str(), 0)) throw std::runtime_error("cannot open APK ZIP");
  struct End { mz_zip_archive* zip; ~End() { mz_zip_reader_end(zip); } } end{&zip};
  std::vector<std::filesystem::path> files;
  const std::string prefix = "lib/" + config.abi + "/";
  for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
    mz_zip_archive_file_stat stat{};
    if (!mz_zip_reader_file_stat(&zip, i, &stat)) throw std::runtime_error("invalid APK ZIP entry");
    std::string_view member(stat.m_filename);
    if (!member.starts_with(prefix) || !member.ends_with(".so")) continue;
    auto basename = member.substr(prefix.size());
    if (basename.empty() || basename.find_first_of("/\\:") != std::string_view::npos || basename == "..") throw std::runtime_error("unsafe APK library path");
    auto path = paths::io_path(config.native_lib_dir / paths::from_utf8(basename));
    files.push_back(path);
    // Android's installer copies every lib/<abi>/*.so without inspecting it: a
    // non-ELF member (a loader's config file, e.g. libscript.config.so) is data,
    // and an ELF for another machine (Hellsweeper VR's desktop libsteam_api.so)
    // only fails if the game dlopens it. Such members are kept and noted.
    auto note_wrong_slice = [&](const std::filesystem::path& file) {
      std::ifstream in(file, std::ios::binary);
      char magic[4]{};
      if (!in.read(magic, 4)) return;
      if (std::memcmp(magic, "\177ELF", 4)) {
        // Named on every launch, not only at extraction, so any run's log shows it.
        in.seekg(0);
        std::string text(4096, '\0');
        in.read(text.data(), std::streamsize(text.size()));
        text.resize(std::size_t(in.gcount()));
        const auto first = text.find_first_not_of(" \t\r\n");
        if (first != std::string::npos && text[first] == '{' && text.find("\"interaction\"") != std::string::npos)
          log::info("apk", "{} is a JSON configuration with an interaction, not a library", member);
        return;
      }
      try {
        if (elf::detect_isa(file) == config.isa()) return;
      } catch (const std::exception&) {}
      log::warn("apk", "{} is not a library for this slice; kept as on Android, where loading it fails", member);
    };
    // Replace only an existing Android library. Copy to the guest cache so
    // writes cannot reach the mod source. With the override removed the normal
    // APK size/CRC check below restores the original on the next launch.
    if (const auto mod = mods::override_library(config.mod_folder, config.abi, basename); !mod.empty()) {
      auto temporary = path;
      temporary += ".mod-" + random_account_key();
      try {
        std::filesystem::copy_file(mod, temporary);
        if (elf::detect_isa(temporary) != config.isa())
          throw std::runtime_error("Wrong Android ABI for mod library " + std::string(basename));
        paths::replace_file(temporary, path);
      } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
      }
      log::info("mods", "Using replacement library {}", basename);
      continue;
    }
    if (std::filesystem::is_regular_file(path) && std::filesystem::file_size(path) == stat.m_uncomp_size && file_crc(path) == stat.m_crc32) {
      note_wrong_slice(path);
      continue;
    }
    auto temporary = path; temporary += ".extracting";
    log::info("apk", "extracting {} ({} bytes)", basename, stat.m_uncomp_size);
    if (!mz_zip_reader_extract_to_file(&zip, i, paths::utf8(temporary).c_str(), 0)) {
      std::filesystem::remove(temporary); throw std::runtime_error("APK extraction or CRC validation failed: " + std::string(member));
    }
    note_wrong_slice(temporary);
    std::filesystem::remove(path);
    std::filesystem::rename(temporary, path);
  }
  if (files.empty()) throw std::runtime_error("APK has no lib/" + config.abi + " shared objects");
  std::sort(files.begin(), files.end());
  log::info("launch", "{} native libraries ready in {:.3f} s", files.size(),
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
  config.embedded_java_scripts = prepare_java_script_loaders(files, resolve_guest_path) > 0;
  return files;
}
std::filesystem::path resolve_guest_path(std::string_view path) {
  const auto& config = process_config();
  if (path == config.guest_apk_path()) return config.apk;
  const std::array<std::pair<std::string, std::filesystem::path>, 13> mappings{{
      {config.guest_native_lib_dir(), config.native_lib_dir},
      {config.guest_data_dir() + "/cache", config.guest_cache_dir},
      {"/data/data/" + config.package + "/cache", config.guest_cache_dir},
      {config.guest_data_dir(), config.data_dir},
      {"/data/data/" + config.package, config.data_dir},
      {config.guest_obb_dir(), config.obb_dir},
      {"/sdcard/Android/data/" + config.package, config.data_dir / "external-data"},
      {"/sdcard/Android/obb/" + config.package, config.obb_dir},
      {"/storage/emulated/0/Android/data/" + config.package, config.data_dir / "external-data"},
      {"/storage/emulated/0", config.data_dir / "external"},
      {"/data", config.data_dir / "volumes/data"},
      {"/system", config.data_dir / "volumes/system"},
      {"/sdcard", config.data_dir / "external"}}};
  for (const auto& [prefix, root] : mappings) if (!root.empty() && below(path, prefix)) {
    auto suffix = path.substr(prefix.size());
    if (!suffix.empty()) suffix.remove_prefix(1);
    std::string escaped;
    for (std::size_t start = 0; start <= suffix.size();) {
      const auto end = std::min(suffix.find('/', start), suffix.size());
      escaped += (start ? "/" : "") + paths::host_name(suffix.substr(start, end - start));
      start = end + 1;
    }
    auto relative = paths::from_utf8(escaped).lexically_normal();
    if (relative.has_root_path()) return {};
    for (const auto& component : relative) if (component == "..") return {};
    return root / relative;
  }
  // Explicit host paths are accepted by the runtime CLI and test runner.
  auto host = paths::from_utf8(path);
  if (std::filesystem::is_regular_file(host)) return host;
  return {};
}
void write_inspection_report(const std::filesystem::path& output) {
  nlohmann::json json = {{"package", process_config().package}, {"versionCode", process_config().version_code},
      {"abi", process_config().abi},
      {"backend", cpu_backend().info().name}, {"hwcap", cpu_backend().info().hwcap}, {"hwcap2", cpu_backend().info().hwcap2},
      {"initializers_run", false}, {"libraries", nlohmann::json::array()}};
  std::uint64_t bytes = 0, relocation_count = 0, aps2 = 0, relr = 0, unresolved = 0, deferred = 0;
  std::map<std::string, std::set<std::string>> by_provider;
  for (const auto& report : linker_reports()) {
    nlohmann::json missing = nlohmann::json::object();
    for (const auto& symbol : report.unresolved) {
      missing[symbol.provider].push_back({{"name", symbol.name}, {"version", symbol.version}, {"weak", symbol.weak}, {"type", symbol.type}});
      by_provider[symbol.provider].insert(symbol.name);
    }
    json["libraries"].push_back({{"soname", report.library}, {"path", report.path}, {"mapped_bytes", report.size},
        {"needed", report.needed}, {"relocations", report.relocations}, {"aps2_count", report.aps2_count},
        {"relr_count", report.relr_count}, {"deferred_resolvers", report.deferred_resolvers}, {"unresolved", missing}});
    if (!report.imports.empty()) {
      auto& imports = json["libraries"].back()["imports"] = nlohmann::json::array();
      for (const auto& symbol : report.imports)
        imports.push_back({{"name", symbol.name}, {"version", symbol.version}, {"provider", symbol.provider},
                          {"weak", symbol.weak}, {"type", symbol.type}, {"symbol_index", symbol.symbol_index},
                          {"address", symbol.address}, {"resolution", symbol.resolution}, {"coverage", symbol.coverage}});
    }
    std::uint64_t count = 0;
    for (auto& [type, n] : report.relocations) count += n;
    std::cout << report.library << ": " << report.size << " bytes, " << count << " relocations, " << report.unresolved.size() << " unresolved\n";
    std::cout << "  needed:"; for (const auto& name : report.needed) std::cout << ' ' << name; std::cout << '\n';
    std::cout << "  relocations:"; for (const auto& [type, n] : report.relocations) std::cout << ' ' << type << '=' << n; std::cout << '\n';
    for (const auto& [provider, symbols] : missing.items()) std::cout << "  " << provider << ": " << symbols.size() << " unresolved\n";
    if (process_config().isa() == GuestIsa::a32) for (const auto& symbol : report.unresolved)
      std::cout << "    " << symbol.provider << '!' << symbol.name << (symbol.version.empty() ? "" : "@" + symbol.version)
                << (symbol.weak ? " (weak, zero)" : "") << " type=" << unsigned(symbol.type) << '\n';
    bytes += report.size; relocation_count += count; aps2 += report.aps2_count; relr += report.relr_count;
    unresolved += report.unresolved.size(); deferred += report.deferred_resolvers;
  }
  json["summary"] = {{"images", json["libraries"].size()}, {"mapped_bytes", bytes}, {"relocations", relocation_count},
      {"aps2_count", aps2}, {"relr_count", relr}, {"unresolved_imports", unresolved}, {"deferred_resolvers", deferred}};
  for (const auto& [provider, names] : by_provider) json["providers"][provider] = {{"unique_symbols", names.size()}, {"symbols", names}};
  json["provider_attribution"] =
      "ELF VERNEED when present; otherwise symbol-family inference; ambiguous "
      "imports are unknown";
  if (process_config().isa() == GuestIsa::a32 || venture::environment::getenv("VENTURE_INSPECT_A32_ABI"))
    json["a32_coverage"] = hle::a32::inspection_report();
  std::ofstream stream(output);
  if (!stream || !(stream << json.dump(2) << '\n')) throw std::runtime_error("cannot write inspection report");
  std::cout << "TOTAL: " << json["libraries"].size() << " images, " << bytes << " bytes, " << relocation_count
            << " relocations (APS2 " << aps2 << ", RELR " << relr << "), " << unresolved << " unresolved imports\n";
  std::cout << "JSON: " << output.string() << '\n';
}
}  // namespace venture
