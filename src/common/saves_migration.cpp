#include "common/saves_migration.h"
#include "common/file_ops.h"
#include "common/log.h"
#include "common/library/obb_paks.h"
#include "common/meta/accounts.h"
#ifdef _WIN32
#include "common/platform/win32/native_path.h"
#endif
#include <algorithm>
#include <cctype>

namespace venture {
fs::path account_data_dir(const fs::path &data, std::string_view key,
                          std::string_view package, std::string_view pin) {
  if ((key != "local" && !meta::valid_account_key(key)) ||
      !paths::safe_package(package) || (!pin.empty() && !paths::version_folder(pin)))
    throw std::runtime_error("Invalid account save path.");
  auto root = data / "data/users";
  const auto name = pin.empty() ? std::string(package) : std::string(package) + "@" + std::string(pin);
  auto path = root / paths::from_utf8(key) / paths::from_utf8(name);
  if (!paths::within(root, path) || is_link(root.parent_path()) ||
      is_link(root) || is_link(path.parent_path()) || is_link(path))
    throw std::runtime_error(
        "Account save path is linked or escapes its root.");
  return path;
}
SaveMigration migrate_saves(const fs::path &data, std::string_view primary,
                            bool adopt_local) {
  const std::string key = primary.empty() ? "local" : std::string(primary);
  if (key != "local" && !meta::valid_account_key(key))
    throw std::runtime_error("Invalid primary account key.");
  const auto legacy = data / "data", users = legacy / "users";
  if (is_link(legacy) || is_link(users))
    throw std::runtime_error("Cannot migrate saves through a linked root.");
  FileLock lock(users / ".migration.lock");
  auto journal_file = users / "migration.json";
  Json rows = Json::array();
  if (fs::exists(journal_file)) {
    auto journal = paths::read_json(journal_file);
    if (number(journal, "version") != 1 || !field(journal, "moves").is_array())
      throw std::runtime_error(
          "Save migration journal is unreadable; saves have been retained.");
    rows = journal["moves"];
  }
  SaveMigration result;
  auto move_from = [&](const fs::path &source_root, bool local) {
    if (!fs::exists(source_root) || is_link(source_root))
      return;
    for (const auto &entry : fs::directory_iterator(source_root)) {
      auto package = paths::utf8(entry.path().filename());
      if (!paths::safe_package(package) || is_link(entry.path()) ||
          !entry.is_directory())
        continue;
      auto target = account_data_dir(data, key, package);
      fs::create_directories(target.parent_path());
      std::string state;
      int error = 0;
      if (fs::exists(target)) {
        state = "conflict";
        ++result.conflicts;
      } else if (auto ec = move_directory(entry.path(), target)) {
        state = "deferred";
        error = ec.value();
        ++result.deferred;
      } else {
        state = local ? "adopted-local" : "moved";
        ++result.moved;
      }
      auto source = local ? "local" : "legacy";
      auto row = std::ranges::find_if(rows, [&](const auto &j) {
        return str(j, "package") == package && str(j, "source") == source &&
               str(j, "account") == key;
      });
      Json value{{"package", package}, {"source", source},
                 {"account", key},     {"state", state},
                 {"error", error},     {"updatedAt", paths::timestamp()}};
      if (row == rows.end())
        rows.push_back(value);
      else
        *row = value;
      // Persist each move: an interrupted pass resumes from actual directory
      // existence.
      paths::atomic_write(journal_file,
                          Json{{"version", 1}, {"moves", rows}}.dump(2));
    }
  };
  move_from(legacy, false);
  if (adopt_local && key != "local")
    move_from(users / "local", true);
  if (result.moved || result.conflicts || result.deferred)
    log::info("accounts",
              "Save migration moved={} conflicts={} deferred={}",
              result.moved, result.conflicts, result.deferred);
  return result;
}
namespace {
fs::path obb_copy_sidecar(const fs::path& view) {
  return view.parent_path() / (view.filename().string() + ".copies.json");
}
// The names the last sync published in a view: once the plan drops one, its
// view entry goes too, while files the game created there stay.
fs::path obb_published_sidecar(const fs::path& view) {
  return view.parent_path() / (view.filename().string() + ".published.json");
}
Json identity_record(const FileIdentity& id) {
  return Json::array({id.volume, id.file, id.size, id.write_seconds, id.write_nanoseconds});
}
bool matches_copy(const Json& record, const FileIdentity& id) {
  // The game's own copy can change in size and time after detach_obb_file.
  return field(record, "copy") == (field(record, "written") == true
      ? Json::array({id.volume, id.file}) : identity_record(id));
}
// An unmodified source keeps the existing identity format. A generated
// expansion also depends on the ordered names and identities of its PAKs.
Json obb_inputs(const fs::path& source, std::span<const fs::path> paks) {
  const auto id = file_identity(source);
  if (!id) return {};
  auto result = identity_record(*id);
  for (const auto& pak : paks) {
    const auto mod = file_identity(pak);
    if (!mod) return {};
    result.push_back(Json::array({paths::utf8(pak.filename()), identity_record(*mod)}));
  }
  return result;
}
void publish_obb_file_locked(const fs::path& source, const fs::path& view,
                             std::span<const fs::path> paks = {}) {
  const auto target = view / source.filename();
  if (!fs::is_regular_file(source)) {
    remove_tree(view, target);
    return;
  }
  if (!paths::within(source.parent_path(), source)) throw std::runtime_error("Linked OBB source escapes installation");
  std::error_code ec;
  const bool linked = !is_link(target) && fs::equivalent(source, target, ec) && !ec;
  if (linked && paks.empty()) return;
  const auto inputs = obb_inputs(source, paks);
  const auto target_id = file_identity(target);
  const auto sidecar = obb_copy_sidecar(view);
  const auto name = paths::utf8(source.filename());
  Json copies = Json::object();
  if (fs::exists(sidecar) && !is_link(sidecar)) {
    // A missing or malformed cache record repairs the copy, never trusts it.
    copies = Json::parse(paths::read(sidecar), nullptr, false);
    if (!copies.is_object()) copies = Json::object();
  }
  // Bind the record to the destination too: backups/copies of a data directory
  // must repair their view even if they also copied this sidecar.
  const auto& record = field(copies, name);
  if (!linked && !inputs.is_null() && target_id && field(record, "source") == inputs &&
      matches_copy(record, *target_id)) return;
  // Publish outside the enumerated directory so temporary files never leak
  // into getObbDir().list() or native getdents.
  auto temporary = view.parent_path() / (".obb-" + random_account_key());
  struct Cleanup { fs::path path; ~Cleanup() { std::error_code ignored; fs::remove(path, ignored); } } cleanup{temporary};
  const bool generated = !paks.empty() && mods::write_obb_with_paks(source, temporary, paks);
  bool copied = generated;
  if (!generated) {
    if (!paks.empty())
      log::warn("mods", "Skipped {} loose PAK(s): {} has no unique Unreal Content/Paks directory", paks.size(), name);
    if (linked) return;
    fs::create_hard_link(source, temporary, ec);
    copied = bool(ec);
    if (copied) {
      log::info("obb", "Hard links unavailable; copying expansion/asset {}", name);
      fs::copy_file(source, temporary);
    }
  }
  const bool stable = copied && !inputs.is_null() && inputs == obb_inputs(source, paks);
  if (generated && !inputs.is_null() && !stable)
    throw std::runtime_error("The expansion or a PAK mod changed while preparing the game. Launch again.");
  if (fs::is_directory(target) || is_link(target)) remove_tree(view, target);
  paths::replace_file(temporary, target);
  // Do not cache a copy if the source changed while it was being read.
  if (stable) {
    if (const auto copy_id = file_identity(target)) {
      copies[name] = Json{{"source", inputs}, {"copy", identity_record(*copy_id)}};
      paths::atomic_write(sidecar, copies.dump());
    }
  }
}
}
fs::path mods_dir(const fs::path& data, std::string_view package, std::string_view pin) {
  if (!paths::safe_package(package) || (!pin.empty() && !paths::version_folder(pin)))
    throw std::runtime_error("Invalid game package.");
  return data / "mods" / paths::from_utf8(pin.empty() ? std::string(package) : std::string(package) + "@" + std::string(pin));
}
fs::path obb_source(const fs::path& installed, const fs::path& overrides) {
  if (overrides.empty()) return installed;
  auto extension = paths::utf8(installed.extension());
  std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  std::error_code ec;
  if ((extension != ".obb" && extension != ".pak") || !fs::is_regular_file(installed, ec)) return installed;
  const auto file = overrides / installed.filename();
  if (fs::is_regular_file(file, ec) && !is_link(file) && fs::file_size(file, ec) > 0 && !ec) return file;
  return installed;
}
void sync_obb_view(const fs::path& raw_install, const fs::path& raw_view,
                   std::span<const std::string> names, const fs::path& raw_overrides) {
  // Both the per-account view and a player's mod collection can exceed
  // MAX_PATH on Windows, even during the initial canonical path check.
  const auto install = paths::io_path(raw_install), view = paths::io_path(raw_view);
  const auto overrides = raw_overrides.empty() ? fs::path{} : paths::io_path(raw_overrides);
  if (fs::weakly_canonical(install) == fs::weakly_canonical(view))
    throw std::runtime_error("OBB view must be separate from installation");
  for (const auto& name : names)
    if (!paths::safe_name(name)) throw std::runtime_error("Invalid OBB view filename");
  fs::create_directories(view.parent_path());
  FileLock lock(view.parent_path() / (view.filename().string() + ".lock"));
  if (is_link(view)) throw std::runtime_error("Linked OBB view directory");
  fs::create_directories(view);
  // The game owns this directory as on Android (Android/obb/<package> is
  // writable to its app) and may keep its own files here: CRIWARE titles unpack
  // their sound banks beside the OBB. Remove only expansion and asset entries
  // no longer installed: names published before and every other .obb, which
  // also retires views older than the record. Current names are republished
  // below, replacing plain copies a backup left.
  const auto record = obb_published_sidecar(view);
  Json published = Json::array();
  if (fs::exists(record) && !is_link(record)) {
    published = Json::parse(paths::read(record), nullptr, false);
    if (!published.is_array()) published = Json::array();
  }
  for (const auto& entry : fs::directory_iterator(view)) {
    const auto name = paths::utf8(entry.path().filename());
    if (std::ranges::find(names, name) != names.end()) continue;
    if (entry.path().extension() == ".obb" || std::ranges::find(published, Json(name)) != published.end())
      remove_tree(view, entry.path());
  }
  const auto paks = mods::obb_paks(overrides, names);
  for (const auto& name : names) {
    const auto source = obb_source(install / paths::from_utf8(name), overrides);
    publish_obb_file_locked(source, view, name == paks.main ? std::span(paks.files) : std::span<const fs::path>{});
  }
  const Json current(std::vector<std::string>(names.begin(), names.end()));
  if (current != published) paths::atomic_write(record, current.dump());
}
void detach_obb_file(const fs::path& raw_view, std::string_view name) {
  if (!paths::safe_name(name)) throw std::runtime_error("Invalid OBB view filename");
#ifdef _WIN32
  const fs::path view{platform::native_path(raw_view)};
#else
  const auto& view = raw_view;
#endif
  FileLock lock(view.parent_path() / (view.filename().string() + ".lock"));
  const auto target = view / paths::from_utf8(name);
  if (is_link(target) || !fs::is_regular_file(target)) throw std::runtime_error("Expansion file is not a regular file");
  const auto sidecar = obb_copy_sidecar(view);
  Json copies = Json::object();
  if (fs::exists(sidecar) && !is_link(sidecar)) {
    copies = Json::parse(paths::read(sidecar), nullptr, false);
    if (!copies.is_object()) copies = Json::object();
  }
  const auto key = std::string(name);
  // The installed file's identity: the entry's own while it is a hard link,
  // or the one recorded when it was published as a copy.
  // Disabling mods may have restored a hard link in place of an older modded copy.
  const auto& record = field(copies, key);
  Json source;
  if (const auto id = file_identity(target)) {
    if (matches_copy(record, *id)) source = field(record, "source");
    if (!source.is_array()) source = identity_record(*id);
  }
  auto temporary = view.parent_path() / (".obb-" + random_account_key());
  struct Cleanup { fs::path path; ~Cleanup() { std::error_code ignored; fs::remove(path, ignored); } } cleanup{temporary};
  fs::copy_file(target, temporary);
  // POSIX-semantics replace: handles already open keep reading the installed file.
  paths::replace_file(temporary, target);
  log::info("obb", "The game writes to {}: it now has its own copy", key);
  if (const auto copy = file_identity(target); copy && source.is_array()) {
    copies[key] = Json{{"source", source}, {"copy", Json::array({copy->volume, copy->file})}, {"written", true}};
    paths::atomic_write(sidecar, copies.dump());
  }
}
fs::path obb_view_for(const fs::path& install, const fs::path& view, std::string_view account) {
  if (account != "local" && !meta::valid_account_key(account))
    throw std::runtime_error("Invalid account for the OBB view.");
  const auto parent = view.parent_path();
  fs::create_directories(parent);
  const auto probe = parent / (".link-" + random_account_key());
  std::error_code ec;
  fs::create_hard_link(install / "plan.json", probe, ec);
  if (!ec) {
    fs::remove(probe, ec);
    if (is_link(view)) remove_tree(parent, view);  // the games folder is on this drive again
    return view;
  }
  if (fs::exists(view, ec) && !is_link(view)) {
    log::info("obb", "Games folder is on another drive; removing the copied view at {}", paths::utf8(view));
    remove_tree(parent, view);
  }
  for (const auto& sidecar : {obb_copy_sidecar(view), obb_published_sidecar(view)})
    if (fs::exists(sidecar, ec)) remove_tree(parent, sidecar);
  const auto beside = install / ".obb" / paths::from_utf8(account);
  // Java code also looks for expansion files under the external storage root
  // rather than Context.getObbDir() (Google's downloader library in Unreal's
  // GameActivity: "No OBB found"), so the usual place links to this view.
  fs::create_directories(beside);
  try {
    if (is_link(view)) remove_tree(parent, view);
    link_directory(view, beside);
  } catch (const std::exception& e) {
    log::info("obb", "Could not link {} to the expansion files beside the install: {}", paths::utf8(view), e.what());
  }
  return beside;
}
void publish_obb_file(const fs::path& source, const fs::path& raw_view) {
#ifdef _WIN32
  const fs::path view{platform::native_path(raw_view)};
#else
  const auto& view = raw_view;
#endif
  if (!paths::safe_name(paths::utf8(source.filename())) || is_link(view))
    throw std::runtime_error("Invalid OBB publication path");
  fs::create_directories(view);
  FileLock lock(view.parent_path() / (view.filename().string() + ".lock"));
  publish_obb_file_locked(source, view);
}

void remove_cached_obb_aliases(const fs::path& data, std::string_view package) {
  if (!paths::safe_package(package))
    throw std::runtime_error("Invalid game package.");
  const auto cache = data / "cache" / paths::from_utf8(package);
  if (fs::is_directory(cache) && !is_link(cache.parent_path()) && !is_link(cache) && paths::within(data, cache))
    for (const auto& version : fs::directory_iterator(cache)) {
      const auto view = version.path() / "obb";
      if (version.is_directory() && !is_link(version.path()) && paths::version_folder(paths::utf8(version.path().filename())) &&
          !fs::exists(version.path() / "plan.json") && fs::exists(view))
        remove_tree(cache, view);
    }
}
void remove_obb_aliases(const fs::path &data, std::string_view package,
                        const fs::path &install, std::string_view pin) {
  remove_cached_obb_aliases(data, package);
  auto users = data / "data/users";
  if (!fs::exists(users) || is_link(users))
    return;
  for (const auto &account : fs::directory_iterator(users)) {
    auto key = paths::utf8(account.path().filename());
    if ((key != "local" && !meta::valid_account_key(key)) ||
        is_link(account.path()) || !account.is_directory())
      continue;
    auto root = account_data_dir(data, key, package, pin);
    const auto view = root / "external/Android/obb" / paths::from_utf8(package);
    // With the games folder on another drive the view is a junction to the
    // install's own .obb folder (obb_view_for): remove the link itself
    // (remove_tree never follows one), also when its target is already gone.
    if (is_link(view)) remove_tree(root, view);
    else if (fs::exists(view) && paths::within(root, view)) remove_tree(root, view);
    for (const auto& sidecar : {obb_copy_sidecar(view), obb_published_sidecar(view)})
      if (paths::within(root, sidecar)) remove_tree(root, sidecar);
    // Legacy Java OBB aliases are under external-data/files (some engines open
    // them there).
    for (auto aliases :
         {root / "external-data/files"}) {
      if (!fs::exists(aliases) || !paths::within(root, aliases) ||
          is_link(aliases))
        continue;
      for (const auto &file : fs::directory_iterator(install)) {
        if (file.path().extension() != ".obb" || is_link(file.path()) ||
            !file.is_regular_file())
          continue;
        auto alias = aliases / file.path().filename();
        std::error_code ec;
        if (!is_link(alias) && fs::equivalent(alias, file.path(), ec) && !ec)
          fs::remove(alias);
      }
    }
  }
}
} // namespace venture
