// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/game_cache.h"
#include "common/environment.h"
#include "common/file_ops.h"
#include "common/library/library.h"
#include "common/log.h"
#include "common/meta/accounts.h"

namespace venture::game_cache {
fs::path location(const Json &settings) {
  const auto value = str(settings, "cacheDirectory");
  if (value.find('\0') != value.npos) return {};
  const auto folder = paths::from_utf8(value);
  return folder.is_absolute() ? folder.lexically_normal() : fs::path{};
}

fs::path saved_location(const fs::path &data) {
  const auto file = data / "settings.json";
  try {
    if (fs::exists(file)) return location(paths::read_json(file));
  } catch (const std::exception &e) {
    log::warn("cache", "Could not read the cache location: {}", e.what());
  }
  return {};
}

namespace {
// A library itself may be reached through a junction, but never follow links
// below it to publish or retire a cache.
void check_path(const fs::path &root, const fs::path &target) {
  const auto relative = target.lexically_relative(root);
  if (relative.empty()) throw std::runtime_error("Invalid game cache path.");
  auto path = root;
  for (const auto &part : relative) {
    path /= part;
    if (part == ".." || is_link(path))
      throw std::runtime_error("Cannot use a linked game cache directory.");
  }
}

// An earlier Venture used the profile for all installations. Move only a
// complete, unlinked cache, never merge with a newer one. Across drives publish
// a staged copy before removing the source. A failed transfer costs a rebuild.
void adopt(const fs::path &root, const fs::path &source, const fs::path &target,
           const fs::path &staging) try {
  if (fs::exists(target) || !fs::is_directory(source)) return;
  check_path(root, source);
  if (fs::exists(source / "plan.json") || paths::within(source, target)) return;
  for (const auto &entry : fs::recursive_directory_iterator(source))
    if (is_link(entry.path()) || (!entry.is_directory() && !entry.is_regular_file())) return;
  fs::create_directories(target.parent_path());
  const auto error = move_directory(source, target);
  if (!error) return;
  if (error != std::errc::cross_device_link) throw std::system_error(error);

  if (!fs::create_directory(staging)) return;
  try {
    fs::copy(source, staging, fs::copy_options::recursive | fs::copy_options::skip_symlinks);
    if (auto ec = move_directory(staging, target)) throw std::system_error(ec);
  } catch (...) {
    remove_tree(staging.parent_path(), staging);
    throw;
  }
  // The source can sit under a profile path supplied with a trailing slash.
  remove_tree(source.parent_path(), source);
} catch (const std::exception &e) {
  log::warn("cache", "Could not move an earlier game cache: {}", e.what());
}

void remove_version(const fs::path &root, const fs::path &version) {
  if (fs::is_directory(version) && !is_link(version) && !fs::exists(version / "plan.json") &&
      !fs::exists(version / name))
    remove_tree(root, version);
}

// New caches go with the installation on uninstall or update. Only the
// old profile layout needs a sweep for orphaned numeric (unpinned) builds.
void retire_old_versions(const fs::path &package, std::string_view current) try {
  if (!fs::is_directory(package) || is_link(package) || is_link(package.parent_path())) return;
  for (const auto &entry : fs::directory_iterator(package)) {
    const auto version = paths::utf8(entry.path().filename());
    if (version != current && digits(version)) remove_version(package, entry.path());
  }
} catch (const std::exception &e) {
  log::warn("cache", "Could not remove an old game cache: {}", e.what());
}
} // namespace

void check_location(const fs::path &folder) {
  if (folder.empty()) return;
  if (!folder.is_absolute())
    throw std::runtime_error("Use an absolute path for the game cache folder.");
  const auto root = folder / name;
  check_path(folder, root);
  fs::create_directories(root);
  const auto probe = root / (".write-" + random_account_key());
  paths::atomic_write(probe, "");
  fs::remove(probe);
}

fs::path directory(const fs::path &install, const fs::path &folder,
                   std::string_view package, std::string_view version) {
  if (folder.empty()) {
    if (install.empty()) throw std::runtime_error("Missing installation for the game cache.");
    return install / name;
  }
  if (!folder.is_absolute() || !paths::safe_package(package) || !paths::version_folder(version))
    throw std::runtime_error("Invalid game cache path.");
  return folder / name / paths::from_utf8(package) / paths::from_utf8(version);
}

fs::path account_directory(const fs::path &cache, std::string_view account) {
  if (account != "local" && !meta::valid_account_key(account))
    throw std::runtime_error("Invalid game cache account.");
  return cache / "users" / paths::from_utf8(account);
}

fs::path headset_directory(const library::Install &install, const fs::path &private_cache) {
  const auto dir = directory(install.directory, private_cache, install.plan.package, install.plan.folder()) / "headset";
  check_path(private_cache.empty() ? install.directory : private_cache, dir / "staging");
  fs::create_directories(dir);
  return dir;
}

fs::path artwork(const fs::path &data, const fs::path &folder, const library::Install &install,
                 const fs::path &previous) {
  const auto &id = install.plan.app_id;
  const auto catalog = data / "cache/art";
  if (!install.complete || (!digits(id, 5) && !paths::safe_package(id))) return catalog;
  const auto art = directory(install.directory, folder, install.plan.package, install.plan.folder()) / "art";
  try {
    check_path(folder.empty() ? install.directory : folder, art);
  } catch (const std::exception &e) {
    log::warn("artwork", "Cannot use the game artwork folder for {}: {}", id, e.what());
    return catalog;
  }
  // Keep covers available offline when installing or updating a game. Only
  // the catalog copy is ours to retire. A previous custom folder stays intact.
  for (const auto *suffix : art_files) try {
    const auto file = paths::from_utf8(id + suffix);
    if (fs::exists(art / file)) continue;
    if (fs::is_regular_file(catalog / file)) {
      check_path(data, catalog / file);
      paths::atomic_write(art / file, paths::read(catalog / file, 20 * 1024 * 1024));
      fs::remove(catalog / file);
    } else if (!previous.empty() && previous != art && fs::is_regular_file(previous / file)) {
      check_path(previous.parent_path(), previous / file);
      paths::atomic_write(art / file, paths::read(previous / file, 20 * 1024 * 1024));
    }
  } catch (const std::exception &e) {
    log::warn("artwork", "Could not move artwork for {}: {}", id, e.what());
  }
  return art;
}

std::vector<fs::path> other_caches(const fs::path &cache, std::string_view package) {
  const bool installed = cache.filename() == name;
  const auto here = installed ? cache.parent_path() : cache;
  const auto root = here.parent_path().parent_path();
  if (!root.is_absolute() || (!installed && root.filename() != name) ||
      !paths::version_folder(paths::utf8(here.filename())) || here.parent_path().filename() != package ||
      !paths::safe_package(package) || is_link(root))
    return {};
  std::vector<fs::path> result;
  std::error_code ec;
  for (const auto &title : fs::directory_iterator(root, ec)) {
    if (!paths::safe_package(paths::utf8(title.path().filename())) || is_link(title.path()) || !title.is_directory(ec))
      continue;
    for (const auto &version : fs::directory_iterator(title, ec)) {
      if (version.path() == here || !paths::version_folder(paths::utf8(version.path().filename())) ||
          is_link(version.path()) || !version.is_directory(ec))
        continue;
      if (installed && !fs::is_regular_file(version.path() / "plan.json", ec)) continue;
      const auto other = installed ? version.path() / name : version.path();
      if (fs::is_directory(other, ec) && !is_link(other)) result.push_back(other);
    }
  }
  return result;
}

fs::path prepare(const fs::path &data, const fs::path &install,
                 std::string_view package, std::string_view version,
                 const fs::path &account_data, std::string_view account) {
  if (!paths::safe_package(package) || !paths::version_folder(version))
    throw std::runtime_error("Invalid game cache path.");
  // The cold-start and performance harnesses run the owner's game against
  // a scratch profile. Keep their caches in the scratch copy too.
  const auto *isolated = environment::getenv("VENTURE_ISOLATED_GAME_CACHE");
  const auto folder = isolated && std::string_view(isolated) == "1" ? data : saved_location(data);
  const auto cache = directory(install, folder, package, version);
  const auto user = account_directory(cache, account);
  check_path(folder.empty() ? install : folder, cache);
  if (std::error_code ec; !fs::create_directories(cache, ec) && ec)
    throw std::runtime_error("Cannot create the game cache. Choose a writable Game cache folder in Settings.");
  // A background preparation and a direct launch can overlap. Only one may
  // publish old caches, or discard an incomplete copy left by an interruption.
  FileLock lock(cache / ".migration.lock");
  const auto staging = cache / ".migrating";
  if (is_link(staging) || fs::exists(staging)) remove_tree(cache, staging);
  const auto legacy = data / "cache" / paths::from_utf8(package);
  if (digits(version)) retire_old_versions(legacy, version);
  check_path(cache, cache / runtime);
  adopt(data, legacy / paths::from_utf8(version), cache / runtime, staging);
  fs::create_directories(cache / runtime);
  for (const auto *part : {"lib/arm64-v8a", "lib/armeabi-v7a", "java", "java-dex", "jit-blocks",
                           "jit-block-lists", "textures", "dlopen-fd", "memfd", "shaders"})
    check_path(cache, cache / runtime / part);
  for (const auto *part : {"cache", "code_cache", "external-data/cache", "volumes/data/cache"}) {
    check_path(cache, user / part);
    adopt(account_data, account_data / part, user / part, staging);
    fs::create_directories(user / part);
  }
  // Only Venture's completed Unity extraction belongs to us. A directory
  // that happens to have the same name could contain persistent game files.
  constexpr auto unity = "external-data/files/il2cpp";
  check_path(cache, user / unity);
  if (fs::is_regular_file(account_data / unity / ".venture-complete"))
    adopt(account_data, account_data / unity, user / unity, staging);
  return cache;
}

void uninstall(const fs::path &data, std::string_view package, std::string_view version) try {
  if (!paths::safe_package(package) || !paths::version_folder(version)) return;
  const auto folder = saved_location(data);
  if (!folder.empty()) remove_version(folder / name, directory({}, folder, package, version));
  remove_version(data / "cache", data / "cache" / paths::from_utf8(package) / paths::from_utf8(version));
} catch (const std::exception &e) {
  log::warn("library", "Could not remove the cache of {}: {}", package, e.what());
}

void remove_account(const fs::path &install, const fs::path &folder, std::string_view package,
                    std::string_view version, std::string_view account) try {
  // A player may have used the installation before choosing a custom disk.
  const auto local = directory(install, {}, package, version);
  const auto user = account_directory(local, account);
  if (fs::exists(user)) remove_tree(local, user);
  if (!folder.empty()) {
    const auto other = account_directory(directory(install, folder, package, version), account);
    if (fs::exists(other)) remove_tree(folder / name, other);
  }
} catch (const std::exception &e) {
  log::warn("library", "Could not remove the account cache of {}: {}", package, e.what());
}
} // namespace venture::game_cache
