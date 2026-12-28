// Host paths returned by the Java framework are aliases of these Android mounts.
#pragma once
#include <array>
#include <optional>
#include "common/paths.h"
#include "core/document_roots.h"
#include "core/process.h"

namespace venture {
// Both the native loader and libc must resolve these mounts before the broader
// app data and storage mounts. Never expose the shared runtime cache as a mount.
struct CacheMount {
  std::string guest;
  fs::path host;
};
inline std::optional<CacheMount> guest_cache_mount(const ProcessConfig& c, std::string_view path) {
  if (c.guest_cache_dir.empty()) return {};
  auto under = [path](std::string_view root) {
    return path == root || (path.starts_with(root) && path[root.size()] == '/');
  };
  if (path.starts_with("/data/")) {
    if (under("/data/cache")) return CacheMount{"/data/cache", c.guest_cache_path("volumes/data/cache")};
    for (const auto& root : {c.guest_data_dir(), "/data/data/" + c.package}) {
      if (under(root + "/cache")) return CacheMount{root + "/cache", c.guest_cache_dir};
      if (under(root + "/code_cache")) return CacheMount{root + "/code_cache", c.guest_cache_path("code_cache")};
    }
  } else if (path.find("/Android/data/") != path.npos) {
    for (const auto* prefix : {"/sdcard", "/storage/emulated/0", "/storage/self/primary", "/mnt/sdcard"}) {
      if (!path.starts_with(prefix)) continue;
      const auto root = std::string(prefix) + "/Android/data/" + c.package;
      if (under(root + "/cache")) return CacheMount{root + "/cache", c.guest_cache_path("external-data/cache")};
      if (under(root + "/files/il2cpp"))
        return CacheMount{root + "/files/il2cpp", c.guest_cache_path("external-data/files/il2cpp")};
    }
  }
  return {};
}

inline std::optional<std::string> host_path_to_guest(std::string_view path) {
  const auto& c = process_config();
  // Every guest path passes here first (vfs resolve_path); it may be any bytes.
  const auto requested = paths::from_utf8(path).lexically_normal();
  if (!requested.is_absolute()) return std::nullopt;
  const std::array<std::pair<std::filesystem::path, std::string>, 13> roots{{
      {c.apk, c.guest_apk_path()},
      {c.native_lib_dir, c.guest_native_lib_dir()},
      {c.obb_dir, c.guest_obb_dir()},
      {c.guest_cache_dir, c.guest_data_dir() + "/cache"},
      {c.guest_cache_path("code_cache"), c.guest_data_dir() + "/code_cache"},
      {c.guest_cache_path("volumes/data/cache"), "/data/cache"},
      {c.guest_cache_path("external-data/cache"), "/storage/emulated/0/Android/data/" + c.package + "/cache"},
      {c.guest_cache_path("external-data/files/il2cpp"), c.guest_external_files_dir() + "/il2cpp"},
      {c.data_dir.empty() ? std::filesystem::path{} : c.data_dir / "external-data", "/storage/emulated/0/Android/data/" + c.package},
      {c.data_dir.empty() ? std::filesystem::path{} : c.data_dir / "external", "/storage/emulated/0"},
      {c.data_dir.empty() ? std::filesystem::path{} : c.data_dir / "volumes/data", "/data"},
      {c.data_dir.empty() ? std::filesystem::path{} : c.data_dir / "volumes/system", "/system"},
      {c.data_dir, c.guest_data_dir()},
  }};
  for (const auto& [host, guest] : roots) {
    if (host.empty()) continue;
    const auto root = std::filesystem::absolute(host).lexically_normal();
    auto p = requested.begin(), r = root.begin();
    for (; p != requested.end() && r != root.end() && *p == *r; ++p, ++r) {}
    if (r != root.end() || (host == c.apk && p != requested.end())) continue;
    const auto relative = paths::generic_utf8(requested.lexically_relative(root));
    if (relative == ".") return guest;
    return guest + "/" + relative;
  }
  // Folders the person picked, mounted as storage volumes.
  for (const auto& [host, guest] : *document_roots::snapshot()) {
    auto p = requested.begin(), r = host.begin();
    for (; p != requested.end() && r != host.end() && *p == *r; ++p, ++r) {}
    if (r != host.end()) continue;
    const auto relative = paths::generic_utf8(requested.lexically_relative(host));
    if (relative == ".") return guest;
    return guest + "/" + relative;
  }
  return std::nullopt;
}
}
