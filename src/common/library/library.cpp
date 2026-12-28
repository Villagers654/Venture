#include "common/library/library.h"
#include "common/environment.h"
#include "common/game_cache.h"
#include "common/injected_modules.h"
#include "common/log.h"
#include "common/saves_migration.h"
#include "common/file_ops.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <deque>
#include <format>
#include <fstream>
#include <mutex>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
namespace venture::library {
std::vector<std::string> install_problems(const fs::path &directory, const meta::Plan &plan) {
  std::vector<std::string> out;
  for (auto &f : plan.files) {
    if (!f.base()) continue;
    auto target = directory / paths::from_utf8(f.name);
    std::error_code ec;
    if (!paths::within(directory, target) || !fs::is_regular_file(target, ec)) {
      auto part = target;
      part += ".part";
      if (paths::within(directory, part) && fs::is_regular_file(part, ec))
        out.push_back(std::format("{} is still downloading ({} of {} bytes)", f.name, fs::file_size(part, ec), f.size));
      else
        out.push_back(f.name + " is missing");
      continue;
    }
    auto n = fs::file_size(target, ec);
    if (ec || !n)
      out.push_back(f.name + " is empty");
    else if (f.size && f.size != n && !replaced_file(f, n))
      out.push_back(std::format("{} has {} bytes, the manifest says {}", f.name, n, f.size));
  }
  return out;
}
bool replaced_file(const meta::File &file, uint64_t size) {
  return file.base() && file.kind != "apk" && size && file.size && size != file.size;
}
std::vector<std::string> replaced_files(const fs::path &directory, const meta::Plan &plan) {
  std::vector<std::string> out;
  for (auto &f : plan.files) {
    auto target = directory / paths::from_utf8(f.name);
    std::error_code ec;
    if (!paths::within(directory, target) || !fs::is_regular_file(target, ec)) continue;
    const auto n = fs::file_size(target, ec);
    if (!ec && replaced_file(f, n))
      out.push_back(std::format("{} was replaced ({} bytes; the store's file has {})", f.name, n, f.size));
  }
  return out;
}
std::vector<Install> scan(const fs::path &root, bool* authoritative) {
  if (authoritative) *authoritative = false;
  std::vector<Install> result;
  std::error_code missing;
  if (!fs::exists(root, missing) && !missing) {
    // A folder that is simply gone holds no games, so its scan is complete. A
    // folder on a drive that is not connected (its parent is gone too, or it
    // is the drive itself) may still hold games: that scan is not.
    if (authoritative) {
      const auto parent = root.parent_path();
      std::error_code ec;
      *authoritative = root.has_relative_path() && parent != root &&
                       fs::is_directory(parent, ec);
      if (!*authoritative)
        log::warn("library", "Library folder {} is not reachable; its games keep their Steam shortcuts.",
                  paths::utf8(root));
    }
    return result;
  }
  if (missing || (authoritative && !fs::is_directory(root)))
    return result;
  bool reliable = true;
  const auto options = authoritative ? fs::directory_options::none :
      fs::directory_options::skip_permission_denied;
  auto entries = [&](const fs::path& directory) {
    std::error_code error;
    auto iterator = fs::directory_iterator(directory, options, error);
    if (error) {
      if (!authoritative)
        throw fs::filesystem_error("Cannot read installation directory.", directory, error);
      log::warn("library", "Cannot read {}: {}", paths::utf8(directory), error.message());
      reliable = false;
      return fs::directory_iterator{};
    }
    return iterator;
  };
  for (auto &package : entries(root)) {
    if (paths::utf8(package.path().filename()).starts_with("steam-")) continue;
    if (!package.is_directory() ||
        !paths::safe_package(paths::utf8(package.path().filename())) ||
        !paths::within(root, package.path()))
      continue;
    for (auto &version : entries(package.path())) {
      if (!version.is_directory() ||
          !paths::version_folder(paths::utf8(version.path().filename())) ||
          !paths::within(root, version.path()))
        continue;
      // A version folder without a manifest is not an installation: what an
      // interrupted first download or an uninstall that could not remove
      // every file leaves behind. It neither lists a game nor makes the scan
      // incomplete; a manifest that exists but cannot be read does.
      if (std::error_code ec; !fs::exists(version.path() / "plan.json", ec) && !ec) {
        static std::mutex mutex;
        static std::set<fs::path> reported;
        if (std::lock_guard lock(mutex); reported.insert(version.path()).second)
          log::info("library", "{} has no installation manifest; it is not an installation.",
                    paths::utf8(version.path()));
        continue;
      }
      try {
        auto p =
            meta::parse_plan(paths::read_json(version.path() / "plan.json"));
        if (paths::game_dir(root, p.package, p.folder()) != version.path()) {
          log::warn("library", "{} holds a plan for {} version {}.", paths::utf8(version.path()), p.package,
                    p.version_code);
          reliable = false;
          continue;
        }
        // A plan without its asset catalog lists only the APK and OBB; those
        // decide completeness, and the plan keeps the marker for the launcher.
        Install install{p, version.path(), true, 0};
        for (auto &f : p.files) {
          if (!f.base())
            continue;
          auto target = version.path() / paths::from_utf8(f.name);
          if (!paths::within(version.path(), target) ||
              !fs::is_regular_file(target)) {
            install.complete = false;
            // An interrupted download's bytes count toward its progress.
            auto part = target;
            part += ".part";
            std::error_code ec;
            if (paths::within(version.path(), part) && fs::is_regular_file(part, ec)) {
              auto n = fs::file_size(part, ec);
              if (!ec) install.bytes += std::min<uint64_t>(n, f.size);
            }
            continue;
          }
          auto n = fs::file_size(target);
          install.bytes += n;
          if (replaced_file(f, n))
            install.replaced.push_back(f.name);
          else if (!n || (f.size && f.size != n))
            install.complete = false;
        }
        // Say once why an install counts as partly downloaded: a file that
        // changed after it was installed looks the same in the library.
        if (!install.complete) {
          static std::mutex mutex;
          static std::set<fs::path> reported;
          if (std::lock_guard lock(mutex); reported.insert(version.path()).second) {
            auto problems = install_problems(version.path(), p);
            std::string text;
            for (std::size_t i = 0; i < problems.size() && i < 3; ++i) text += (i ? "; " : "") + problems[i];
            log::info("library", "{} is not complete: {}", paths::utf8(version.path()), text);
          }
        }
        result.push_back(std::move(install));
      } catch (const std::exception &e) {
        reliable = false;
        log::warn("library", "Skipped an unreadable installation manifest in {}: {}", paths::utf8(version.path()),
                  e.what());
      } catch (...) {
        reliable = false;
        log::warn("library", "Skipped an unreadable installation manifest.");
      }
    }
  }
  std::sort(result.begin(), result.end(), [](auto &a, auto &b) {
    return number(Json(a.plan.version_code)) >
           number(Json(b.plan.version_code));
  });
  if (authoritative) *authoritative = reliable;
  return result;
}
void merge(std::vector<meta::Game> &games, const meta::Snapshot &s,
           std::string_view account) {
  if (account.empty() || (!s.account_id.empty() && s.account_id != account))
    throw std::runtime_error(
        "Meta account changed. Sign in again before refreshing.");
  std::set<std::string> confirmed;
  for (auto &g : s.games) {
    if (!g.owned || !digits(g.id, 5) || g.platform == "PC")
      throw std::runtime_error("Invalid Quest entitlement snapshot.");
    confirmed.insert(g.id);
  }
  // Without a stable identity, absence is never used to revoke cached entries.
  if (s.complete && !s.account_id.empty())
    for (auto &g : games)
      if (g.ownership_account == account && !confirmed.contains(g.id))
        g.owned = false;
  for (auto g : s.games) {
    g.ownership_account = account;
    auto found = std::ranges::find_if(games, [&](auto &old) {
      return old.id == g.id && old.ownership_account == account;
    });
    // Store text Meta left out of this snapshot: this account's previous entry
    // first, else what another entry for the same app already knows.
    auto known = [&](std::string meta::Game::*member) -> std::string {
      if (found != games.end() && !((*found).*member).empty())
        return (*found).*member;
      for (const auto &old : games)
        if (old.id == g.id && !(old.*member).empty())
          return old.*member;
      return {};
    };
    if (g.description.empty())
      g.description = known(&meta::Game::description);
    if (g.publisher.empty())
      g.publisher = known(&meta::Game::publisher);
    if (g.package.empty())
      g.package = known(&meta::Game::package);
    if (g.live_id.empty() && g.live_version_code.empty()) {
      g.live_id = known(&meta::Game::live_id);
      g.live_version_code = known(&meta::Game::live_version_code);
    }
    // Trial grants Meta did not list this time stay as this account knew them.
    if (!s.trials_known && found != games.end()) {
      g.trial_seconds = found->trial_seconds;
      g.trial_expires = found->trial_expires;
    }
    if (found == games.end())
      games.push_back(g);
    else {
      if (g.image.empty())
        g.image = found->image;
      g.recent = found->recent;
      *found = std::move(g);
    }
  }
}
std::vector<meta::Game> load(const fs::path &file) {
  if (!fs::exists(file))
    return {};
  auto j = paths::read_json(file);
  std::vector<meta::Game> games;
  if (number(j, "version") != 1 || !field(j, "games").is_array())
    throw std::runtime_error(
        "Library cache is unreadable. Refresh your library.");
  for (auto &r : j["games"]) {
    if (!digits(str(r, "id"), 5))
      continue;
    meta::Game g;
    g.id = str(r, "id");
    g.name = str(r, "name");
    g.description = str(r, "description");
    g.publisher = str(r, "publisher");
    g.platform = str(r, "platform");
    if (auto package = str(r, "package"); paths::safe_package(package))
      g.package = package;
    if (auto id = str(r, "liveId"); digits(id))
      g.live_id = id;
    if (auto code = str(r, "liveVersionCode"); digits(code))
      g.live_version_code = code;
    g.ownership_account = str(r, "accountId");
    if (g.ownership_account.starts_with("session:"))
      continue;
    g.owned = field(r, "owned") == true;
    g.system = field(r, "system") == true;
    g.recent = number(r, "recent");
    g.trial_seconds = std::uint32_t(std::min<std::uint64_t>(number(r, "trialSeconds"), UINT32_MAX));
    g.trial_expires = number(r, "trialExpires");
    // Artwork itself lives in the game's or catalog's cache. Never persist expiring
    // signed URLs.
    games.push_back(std::move(g));
  }
  return games;
}
void save(const fs::path &file, const std::vector<meta::Game> &games) {
  Json rows = Json::array();
  for (auto &g : games)
    rows.push_back({{"id", g.id},
                    {"name", g.name},
                    {"description", g.description},
                    {"publisher", g.publisher},
                    {"platform", g.platform},
                    {"package", g.package},
                    {"liveId", g.live_id},
                    {"liveVersionCode", g.live_version_code},
                    {"owned", g.owned},
                    {"system", g.system},
                    {"accountId", g.ownership_account},
                    {"recent", g.recent},
                    {"trialSeconds", g.trial_seconds},
                    {"trialExpires", g.trial_expires}});
  paths::atomic_write(
      file,
      Json{{"version", 1}, {"savedAt", paths::timestamp()}, {"games", rows}}
          .dump(2));
}
void uninstall(const fs::path &library, const Install &install) {
  // A library folder reached through a link (a games folder moved to another
  // drive with a junction) is removed from at its real location; links below
  // it are still refused.
  const auto root = fs::weakly_canonical(library);
  auto target =
      paths::game_dir(root, install.plan.package, install.plan.folder());
  if (fs::weakly_canonical(target) != fs::weakly_canonical(install.directory) ||
      !paths::within(root, target))
    throw std::runtime_error(
        "Installation path changed. Rescan the library first.");
  // Refuse traversing reparse points even when the final target is still inside
  // root.
  for (auto p = target; p != root && paths::within(root, p);
       p = p.parent_path())
    if (fs::is_symlink(p) ||
        fs::weakly_canonical(p) != fs::absolute(p).lexically_normal())
      throw std::runtime_error(
          "Cannot uninstall a linked installation directory.");
  auto manifest = meta::parse_plan(paths::read_json(target / "plan.json"));
  if (manifest.app_id != install.plan.app_id ||
      manifest.binary_id != install.plan.binary_id)
    throw std::runtime_error(
        "Installation changed. Rescan before uninstalling.");
  remove_obb_aliases(paths::data_dir(), install.plan.package, target,
                     install.plan.pinned ? install.plan.folder() : std::string());
  // The manifest goes last: an uninstall that cannot remove a file (the game
  // or a scanner still holds it) leaves an incomplete installation the
  // library still lists and can uninstall again, not anonymous leftovers.
  for (const auto &entry : fs::directory_iterator(target))
    if (entry.path().filename() != "plan.json") remove_tree(root, entry.path());
  remove_tree(root, target);
  game_cache::uninstall(paths::data_dir(), install.plan.package, install.plan.folder());
}
namespace {
std::vector<Install> own_versions(const std::vector<Install> &installs, std::string_view id) {
  std::vector<Install> result;
  for (const auto &i : installs)
    if (!i.plan.pinned && i.id() == id) result.push_back(i);
  std::ranges::stable_sort(result, std::greater<>{},
                           [](const Install &i) { return number(Json(i.plan.version_code)); });
  return result;
}
}  // namespace
std::vector<Install> uninstall_set(const std::vector<Install> &installs, const Install &install) {
  if (install.plan.pinned) return {install};
  auto result = own_versions(installs, install.id());
  // The chosen one first, also when a rescan has not listed it yet.
  std::erase_if(result, [&](const Install &i) { return i.directory == install.directory; });
  result.insert(result.begin(), install);
  return result;
}
std::vector<Install> superseded(const std::vector<Install> &installs) {
  std::vector<Install> result;
  std::set<std::string> seen;
  for (const auto &i : installs) {
    if (i.plan.pinned || !seen.insert(i.id()).second) continue;
    auto versions = own_versions(installs, i.id());
    const auto &newest = versions.front();
    if (!newest.complete) continue;  // an update still downloading: the old version stays playable
    const auto code = number(Json(newest.plan.version_code));
    for (const auto &v : versions)
      if (number(Json(v.plan.version_code)) < code) result.push_back(v);
  }
  return result;
}
std::vector<meta::Game> visible_games(const std::vector<meta::Game> &games,
                                      const meta::AccountIndex &accounts,
                                      const std::vector<Install> &installs) {
  // Ownership can come from a different account's copy of the same listing.
  // Index it once per snapshot instead of searching the catalog for each tile.
  std::unordered_set<std::string_view> owned;
  std::unordered_map<std::string_view, const meta::Game *> listings;
  for (const auto &g : games) {
    listings.try_emplace(g.id, &g);
    if (g.owned && std::ranges::find(accounts.accounts, g.ownership_account, &meta::Account::account_id) !=
                       accounts.accounts.end())
      owned.insert(g.id);
  }
  std::unordered_set<std::string> installed, seen;
  for (const auto &i : installs)
    installed.insert(i.id());
  std::vector<meta::Game> out;
  out.reserve(owned.size() + installs.size());
  for (const auto &g : games)
    if (g.owned && (!g.system || installed.contains(g.id)) && owned.contains(meta::base_app(g.id)) &&
        seen.insert(g.id).second)
      out.push_back(g);
  for (const auto &i : installs)
    if (seen.insert(i.id()).second) {
      auto old = listings.find(i.plan.app_id);
      // A pinned version: its game's listing, named with its version.
      if (i.plan.pinned) {
        meta::Game g;
        if (old != listings.end())
          g = *old->second;
        g.owned = false;
        g.id = i.id();
        g.name = (g.name.empty() ? i.plan.package : g.name) + " (" + i.plan.version + ")";
        out.push_back(std::move(g));
        continue;
      }
      // An import keyed by its package shows its store link's listing.
      if (old == listings.end() && !i.plan.store_app_id.empty())
        if (auto linked = listings.find(i.plan.store_app_id); linked != listings.end()) {
          out.push_back(*linked->second);
          out.back().id = i.id();
          out.back().owned = false;
          continue;
        }
      if (old != listings.end()) {
        out.push_back(*old->second);
        out.back().owned = false;
      } else {
        // The APK's own label, else until a store listing arrives:
        // "com.studio.my_game" -> "My game".
        meta::Game g;
        g.id = i.plan.app_id;
        if (!i.label.empty()) {
          g.name = i.label;
          out.push_back(g);
          continue;
        }
        auto last = i.plan.package.substr(i.plan.package.rfind('.') + 1);
        for (auto &ch : last)
          if (ch == '_' || ch == '-')
            ch = ' ';
        if (!last.empty())
          last[0] = char(std::toupper(static_cast<unsigned char>(last[0])));
        g.name = last.empty() ? i.plan.package : last;
        out.push_back(g);
      }
    }
  return out;
}
bool newer_build(const Install &install, const meta::Details *details, uint64_t catalog_version) {
  if (!install.complete || install.plan.pinned)
    return false;
  const auto current = number(Json(install.plan.version_code));
  if (!details)
    return current && catalog_version > current;
  const auto live = number(Json(details->version_code));
  return live && current ? live > current
                         : (!details->live_id.empty() && details->live_id != install.plan.binary_id);
}
std::vector<std::string> owning_accounts(const std::vector<meta::Game> &games,
                                         const meta::AccountIndex &accounts,
                                         std::string_view app_id) {
  // Accounts that bought the game come before those holding only its trial,
  // so a launch uses a purchase when one is signed in.
  std::vector<std::string> keys, trials;
  for (const auto &account : accounts.accounts)
    for (const auto &g : games)
      if (g.id == app_id && g.owned && g.ownership_account == account.account_id) {
        (g.trial_seconds ? trials : keys).push_back(account.key);
        break;
      }
  keys.insert(keys.end(), trials.begin(), trials.end());
  return keys;
}
LaunchChoice launch_choice(const meta::AccountIndex &accounts,
                           const std::vector<std::string> &owners,
                           std::string_view requested) {
  auto usable = [&](std::string_view key) {
    auto account = accounts.find(key);
    return account && account->signed_in && !account->needs_reauth;
  };
  if (!requested.empty())
    return {usable(requested) ? LaunchStatus::ready : LaunchStatus::reconnect,
            std::string(requested)};
  for (const auto &owner : owners)
    if (usable(owner))
      return {LaunchStatus::ready, owner};
  if (!accounts.active.empty() && usable(accounts.active))
    return {LaunchStatus::ready, accounts.active};
  return {LaunchStatus::ready, {}};
}
bool addon_installed(const Install &install, std::string_view sku) {
  if (std::ranges::find(install.plan.installed_addons, sku) ==
      install.plan.installed_addons.end())
    return false;
  bool found = false;
  for (auto &f : install.plan.files) {
    if (f.sku != sku)
      continue;
    found = true;
    auto path = install.directory / paths::from_utf8(f.name);
    if (!paths::within(install.directory, path) || !fs::is_regular_file(path) ||
        fs::file_size(path) != f.size)
      return false;
  }
  return found;
}
void refresh_catalog(const fs::path &root, const meta::Plan &catalog) {
  auto dir = paths::game_dir(root, catalog.package, catalog.folder());
  if (!paths::within(dir, dir / "plan.json") ||
      !paths::within(dir, dir / "plan.json.tmp"))
    throw std::runtime_error("Unsafe installation manifest path.");
  auto previous = meta::parse_plan(paths::read_json(dir / "plan.json"));
  if (previous.app_id != catalog.app_id ||
      previous.binary_id != catalog.binary_id)
    throw std::runtime_error(
        "Installed build does not match the add-on catalog.");
  if (!meta::catalog_replaces(catalog, previous))
    throw std::runtime_error(meta::catalog_unavailable);
  auto plan = catalog;
  plan.pinned = previous.pinned;
  keep_installed_apk(plan, previous, dir);
  // An import's own data files (no Meta id) and recorded hashes stay.
  for (auto &f : previous.files) {
    auto same = std::ranges::find(plan.files, f.name, &meta::File::name);
    if (same == plan.files.end()) {
      if (f.id.empty())
        plan.files.push_back(f);
    } else if (same->size == f.size && same->sha256.empty()) {
      same->sha256 = f.sha256;
    }
  }
  plan.installed_addons.clear();
  auto addons = meta::group_addons(plan);
  for (auto &addon : addons)
    plan.installed_addons.push_back(addon.sku);
  Install candidate{plan, dir, false, 0};
  std::erase_if(plan.installed_addons,
                [&](auto &sku) { return !addon_installed(candidate, sku); });
  paths::atomic_write(dir / "plan.json", plan.json().dump(2));
}
void keep_installed_apk(meta::Plan &plan, const meta::Plan &installed,
                        const fs::path &directory) {
  if (plan.app_id != installed.app_id || plan.binary_id != installed.binary_id)
    return;
  auto old = std::ranges::find(installed.files, std::string("apk"), &meta::File::kind);
  if (old == installed.files.end() || !old->size)
    return;
  auto apk = std::ranges::find_if(plan.files, [&](const meta::File &f) {
    return f.kind == "apk" && f.name == old->name;
  });
  if (apk == plan.files.end() || apk->size == old->size)
    return;
  auto path = directory / paths::from_utf8(old->name);
  std::error_code ec;
  if (!paths::within(directory, path) || !fs::is_regular_file(path, ec) ||
      fs::file_size(path, ec) != old->size || ec)
    return;
  apk->size = old->size;
  apk->sha256 = old->sha256;
}
void uninstall_addon(const fs::path &root, const Install &install,
                     std::string_view sku) {
  auto target =
      paths::game_dir(root, install.plan.package, install.plan.folder());
  if (fs::weakly_canonical(target) != fs::weakly_canonical(install.directory))
    throw std::runtime_error("Installation path changed. Rescan first.");
  if (!paths::within(target, target / "plan.json") ||
      !paths::within(target, target / "plan.json.tmp"))
    throw std::runtime_error("Unsafe installation manifest path.");
  auto manifest = meta::parse_plan(paths::read_json(target / "plan.json"));
  if (manifest.app_id != install.plan.app_id ||
      manifest.binary_id != install.plan.binary_id)
    throw std::runtime_error(
        "Installation changed. Rescan before removing an add-on.");
  std::vector<fs::path> files;
  for (auto &f : manifest.files) {
    if (f.sku != sku)
      continue;
    if (f.base() || f.kind != "asset")
      throw std::runtime_error("Invalid add-on file.");
    auto path = target / paths::from_utf8(f.name);
    for (auto candidate :
         {path, paths::from_utf8(paths::utf8(path) + ".part")}) {
      if (!paths::within(target, candidate) ||
          (fs::exists(candidate) && !fs::is_regular_file(candidate)))
        throw std::runtime_error("Cannot remove an unsafe add-on file.");
      files.push_back(std::move(candidate));
    }
  }
  if (files.empty())
    throw std::runtime_error("Add-on is absent from the installed catalog.");
  // Remove the published state first; a failed/partial removal remains visibly
  // uninstalled and can be retried without touching the base game's files.
  std::erase(manifest.installed_addons, sku);
  paths::atomic_write(target / "plan.json", manifest.json().dump(2));
  for (auto &path : files)
    fs::remove(path);
}
namespace {
// The last "[xr] Frames submitted=" count in a run's log, 0 when absent.
unsigned long long frames_submitted(std::string_view line, unsigned long long frames) {
  constexpr std::string_view submitted = "[xr] Frames submitted=";
  if (auto at = line.find(submitted); at != std::string_view::npos)
    return std::strtoull(line.data() + at + submitted.size(), nullptr, 10);
  return frames;
}
}  // namespace
std::vector<std::string> missing_expansions(const Install &install) {
  std::vector<std::string> missing;
  for (const auto &f : install.plan.files) {
    if (!f.base() || f.kind != "obb") continue;
    const auto target = install.directory / paths::from_utf8(f.name);
    // Only a file that is not there; an unreadable one is not called missing.
    std::error_code ec;
    if (paths::within(install.directory, target) && fs::status(target, ec).type() == fs::file_type::not_found)
      missing.push_back(f.name);
  }
  return missing;
}
bool needed_meta_sign_in(const fs::path &log) {
  std::ifstream in(log, std::ios::binary);
  bool init_failed = false, crashed_on_reply = false;
  unsigned long long frames = 0;
  double last = 0, refused = -1, first_poll = -1;
  // The newest log lines, true for each one that is an unanswered user poll.
  std::deque<bool> recent;
  for (std::string line; std::getline(in, line);) {
    // log::write lines start with "<seconds>.<ms>"; continuation lines do not.
    char *end = nullptr;
    if (const double at = std::strtod(line.c_str(), &end); end != line.c_str() && at > 0) {
      last = at;
      const bool poll = line.find("[ovrplatform] ovr_GetLoggedInUserID ") != std::string::npos &&
                        line.find(" identity_returned=false") != std::string::npos;
      if (poll && first_poll < 0) first_poll = at;
      recent.push_back(poll);
      if (recent.size() > 200) recent.pop_front();
    }
    if (line.find("[ovrplatform] ovr_User_GetLoggedInUser request=") != std::string::npos ||
        line.find("[ovrplatform] ovr_Entitlement_GetIsViewerEntitled request=") != std::string::npos)
      if (line.find(" error=-20001") != std::string::npos) return true;
    // Synchronous initialization logs its own line; the asynchronous one
    // completes as an ordinary request.
    if (line.find("[ovrplatform] initialization failed error=-20001") != std::string::npos ||
        (line.find("[ovrplatform] ovr_PlatformInitializeAndroidAsynchronous request=") != std::string::npos &&
         line.find(" error=-20001") != std::string::npos))
      init_failed = true;
    if (line.find("[ovrplatform] ") != std::string::npos && line.find(" request=") != std::string::npos &&
        line.find(" error=") != std::string::npos)
      refused = last;
    if (line.find("[libc] Fatal signal ") != std::string::npos && refused >= 0 && last - refused < 10)
      crashed_on_reply = true;
    frames = frames_submitted(line, frames);
  }
  // A failed platform initialization alone is not fatal: many games play on
  // without it. One that quits before rendering past its first frames (Pinball
  // FX, Deadpool VR), or that crashes handling the failed reply of a later
  // platform request (a null user in an IAP callback), needed the account.
  // So did one that rendered on but spent its last lines doing nothing except
  // asking for the user (Pinball FX shows black and polls ~45 times a second).
  const auto polls = std::count(recent.begin(), recent.end(), true);
  const bool waiting_for_user = recent.size() == 200 && polls >= 180 && last - first_poll >= 30;
  return init_failed && (frames < 10 || crashed_on_reply || waiting_for_user);
}
bool refused_entitlement(const fs::path &log) {
  std::ifstream in(log, std::ios::binary);
  double refused = -1, last = 0;
  for (std::string line; std::getline(in, line);) {
    // log::write lines start with "<seconds>.<ms>"; continuation lines do not.
    char *end = nullptr;
    const double at = std::strtod(line.c_str(), &end);
    if (end == line.c_str() || at <= 0) continue;
    last = at;
    if (line.find("[ovrplatform] ovr_Entitlement_GetIsViewerEntitled request=") != std::string::npos) {
      if (line.find(" error=-20002") != std::string::npos) refused = at;
      else if (line.find(" completed") != std::string::npos) refused = -1;  // a later check passed
    }
  }
  // Games that only note the refusal keep playing; one that closes soon after
  // it (H3VR2 quits five seconds after its menu shows) was stopped by it.
  return refused >= 0 && last - refused < 60;
}
bool needed_device_attestation(const fs::path &log) {
  std::ifstream in(log, std::ios::binary);
  double failed = -1, last = 0;
  for (std::string line; std::getline(in, line);) {
    // log::write lines start with "<seconds>.<ms>"; continuation lines do not.
    char *end = nullptr;
    const double at = std::strtod(line.c_str(), &end);
    if (end == line.c_str() || at <= 0) continue;
    last = at;
    if (line.find("[ovrplatform] ovr_DeviceApplicationIntegrity_GetIntegrityToken request=") != std::string::npos &&
        line.find(" error=") != std::string::npos)
      failed = at;
  }
  // Games that only report the token keep playing; one that closes soon after
  // the refusal (VirZOOM FLY shows "Integrity Token could not be retrieved")
  // was stopped by it.
  return failed >= 0 && last - failed < 60;
}
std::string game_dialog(const fs::path &log) {
  std::ifstream in(log, std::ios::binary);
  // Logged by the framework's android.app.Dialog.show().
  constexpr std::string_view marker = " [dialog] Shown without presentation: ";
  std::string text;
  double shown = -1, last = 0;
  unsigned long long frames = 0, frames_at_dialog = 0;
  for (std::string line; std::getline(in, line);) {
    // log::write lines start with "<seconds>.<ms>"; continuation lines do not.
    char *end = nullptr;
    const double at = std::strtod(line.c_str(), &end);
    if (end == line.c_str() || at <= 0) continue;
    last = at;
    frames = frames_submitted(line, frames);
    if (const auto found = line.find(marker); found != std::string::npos) {
      text = line.substr(found + marker.size());
      while (!text.empty() && (text.back() == '\r' || text.back() == ' ')) text.pop_back();
      shown = at;
      frames_at_dialog = frames;
    }
  }
  return shown >= 0 && last - shown < 60 && frames - frames_at_dialog < 10 ? text : std::string{};
}
bool needed_android_2d(const fs::path &log) {
  std::ifstream in(log, std::ios::binary);
  for (std::string line; std::getline(in, line);)
    if (line.find("[launch] Needs Android 2D support: ") != std::string::npos) return true;
  return false;
}
std::string missing_expansion(const fs::path &log) {
  std::ifstream in(log, std::ios::binary);
  std::string name;
  std::vector<std::string> errors;
  unsigned long long frames = 0;
  constexpr std::string_view marker = "[vfs] Missing expansion file: the game looked for ";
  for (std::string line; std::getline(in, line);) {
    if (auto at = line.find(marker); at != std::string::npos) {
      if (name.empty()) {
        name = line.substr(at + marker.size());
        name = name.substr(0, name.find(','));
      }
    } else if (line.find(" E [") != std::string::npos && line.find(".obb") != std::string::npos &&
               errors.size() < 64) {
      errors.push_back(line);
    }
    frames = frames_submitted(line, frames);
  }
  const bool failed = !name.empty() && std::ranges::any_of(errors, [&](const std::string &e) {
    return e.find(name) != std::string::npos;
  });
  // Games probe for optional patch files too (Unity looks for one at every
  // start: Batman: Arkham Shadow ships none). Only a game that reported an
  // error about the file and never got past its first frames was stopped by
  // it (Iron Man VR: "Unable to load GUID for '.../patch...obb'").
  return failed && frames < 10 ? name : std::string{};
}
std::string runtime_failure(std::string_view tail, int code) {
  const auto injected = injected_modules::last_programs(tail);
  // fatal: the last fatal signal; cause: the trap that raised it (an import
  // with no implementation, or an A32 call without an ABI adapter), if any.
  std::string_view last, last_runtime, dump, fatal, cause, trap, guest_fault, guest_cause, session, stall_seconds;
  // java_fatal: the first uncaught Java exception (AppMain logs it as Android's
  // AndroidRuntime does); it closes the app, so later error lines are its fallout.
  std::string_view java_fatal;
  // venture_fatal: the first error with which Venture itself ended the app (a
  // GPU device loss). The device-loss path logs every guest thread's stack as a
  // snapshot first, and later lines are its fallout, so neither is the reason.
  std::string_view venture_fatal;
  // A frame-stall snapshot with no frame after it: the game was hung when it
  // was closed (by the user or the quit backstop). Its thread rows are
  // diagnostics, not an error, and must not be quoted as the reason.
  bool stalled = false;
  // An exit status 128+N is signal N. A guest crash handler (Unity's) that
  // re-raises leaves no libc line; Venture's fault summary still names it.
  const auto fault_marker = code > 128 && code < 160 ? std::format(" signal {} ", code - 128) : std::string{};
  while (!tail.empty()) {
    auto end = tail.find('\n');
    auto line = tail.substr(0, end);
    tail = end == tail.npos ? std::string_view{} : tail.substr(end + 1);
    constexpr std::string_view dump_marker = " I [runtime] Crash dump: ";
    if (auto at = line.find(dump_marker); at != line.npos)
      dump = line.substr(at + dump_marker.size());
    // A session created after a failed one supersedes the failure.
    if (line.find(" I [xr] Host xrCreateSession result=0") != line.npos) session = {};
    if (line.find("[xr] Frames submitted=") != line.npos) {
      stalled = false;  // frames resumed after a stall (a long level load)
      stall_seconds = {};
    }
    // log::write: "<seconds>.<ms> <thread> <level> [<tag>] <message>"
    auto marker = line.find(" E [");
    if (marker == line.npos)
      continue;
    auto close = line.find("] ", marker + 4);
    if (close == line.npos)
      continue;
    auto message = line.substr(close + 2);
    while (!message.empty() && (message.back() == '\r' || message.back() == ' '))
      message.remove_suffix(1);
    if (message.empty())
      continue;
    const auto tag = line.substr(marker + 4, close - marker - 4);
    if (tag == "startup-snapshot") {
      stalled = true;
      constexpr std::string_view no_frame = "No frame submitted for ";
      if (message.starts_with(no_frame)) {
        auto seconds = message.substr(no_frame.size());
        stall_seconds = seconds.substr(0, seconds.find(' '));
      }
      continue;
    }
    last = message;
    if (venture_fatal.empty() && message.find("ending the app as a fatal error") != message.npos)
      venture_fatal = message;
    if (tag == "AndroidRuntime" && message.starts_with("FATAL EXCEPTION: ") && java_fatal.empty())
      java_fatal = message;
    if (tag == "runtime")
      last_runtime = message;
    if ((tag == "a32-abi" && message.starts_with("unsupported ")) ||
        (tag == "hle" && message.starts_with("unimplemented ")))
      trap = message;
    if (tag == "signal" && !fault_marker.empty() && message.starts_with("guest tid ") &&
        message.find(fault_marker) != message.npos) {
      guest_fault = message;
      // Only a trap raises SIGSYS; any other signal is not caused by one.
      guest_cause = code == 128 + 31 ? std::exchange(trap, {}) : std::string_view{};
    }
    if (tag == "xr" && message.starts_with("The VR session could not be created: "))
      session = message;
    if (tag == "libc" && message.starts_with("Fatal signal ")) {
      fatal = message;
      cause = std::exchange(trap, {});
    }
  }
  // main() reports a failed launch as "[runtime] <reason>".
  if (!last_runtime.empty())
    return std::string(last_runtime) + (dump.empty() ? "" : std::format(" Crash dump: {}", dump));
  const auto exit_code = code < 0 || code > 255
      ? std::format("0x{:08X}", static_cast<std::uint32_t>(code)) : std::to_string(code);
  // A game without its VR session crashes on the invalid handle later
  // (OVRPlugin aborts in ovrp_SetupLayer); the failed session is the cause.
  if (!session.empty())
    return std::format("{}. The game stopped after that (exit code {}).", session, exit_code) +
        (dump.empty() ? "" : std::format(" Crash dump: {}", dump));
  // A hung game that was closed did not crash: say so instead of quoting an
  // unrelated error line. A fatal signal still outranks the stall.
  if (stalled && fatal.empty() && guest_fault.empty() && java_fatal.empty() && venture_fatal.empty())
    return std::format("The game stopped responding{} and was closed (exit code {}).",
                       stall_seconds.empty() ? "" : std::format(" (no new frame for {} s)", stall_seconds),
                       exit_code) +
           (dump.empty() ? "" : std::format(" Crash dump: {}", dump));
  // Anything else (a crash) gets the exit code; the last error line is context
  // only, because some subsystems log recoverable errors.
  auto message = std::format("The runtime stopped unexpectedly (exit code {}).", exit_code);
  // A device loss with a capture or overlay tool injected into the game: the
  // tool is the first thing to rule out (Medal on an AMD GPU).
  if (!venture_fatal.empty() && !injected.empty()) message += " " + injected_modules::device_loss_advice(injected);
  // A fatal signal outranks error lines around it: a game's own non-fatal
  // errors (a failed HTTPS request) are often logged last, even after it.
  if (!venture_fatal.empty())
    message += std::format(" Last error: {}", venture_fatal);
  else if (!java_fatal.empty())
    message += std::format(" Last error: {}", java_fatal);
  else if (!fatal.empty())
    message += cause.empty() ? std::format(" Last error: {}", fatal)
                             : std::format(" Last error: {} ({})", cause, fatal);
  else if (!guest_fault.empty())
    message += guest_cause.empty() ? std::format(" Last error: {}", guest_fault)
                                   : std::format(" Last error: {} ({})", guest_cause, guest_fault);
  else if (!last.empty())
    message += std::format(" Last error: {}", last);
  if (!dump.empty()) message += std::format(" Crash dump: {}", dump);
  return message;
}
void rotate_log(const fs::path &log) {
  std::error_code ec;
  if (!fs::exists(log, ec))
    return;
  auto previous = log;
  previous.replace_extension(".prev" + log.extension().string());
  fs::rename(log, previous, ec);
  if (ec) {
    // Still open (an orphaned runtime): at least drop the old contents.
    log::warn("launcher", "Could not move aside {}: {}", paths::utf8(log),
              ec.message());
    fs::resize_file(log, 0, ec);
  }
}
bool Settings::runtime_override() const {
#ifdef _WIN32
  const auto bundled = paths::executable().parent_path() / "venture-runtime.exe";
#else
  const auto bundled = paths::executable().parent_path() / "venture-runtime";
#endif
  return runtime.lexically_normal() != bundled.lexically_normal();
}
std::vector<fs::path> Settings::roots() const {
  std::vector<fs::path> result{games};
  for (const auto &folder : libraries)
    if (std::ranges::find(result, folder) == result.end())
      result.push_back(folder);
  return result;
}
// The runtime beside the launcher, or VENTURE_RUNTIME (an absolute path to a
// venture-runtime build) for development. It is no setting: players put their
// VR runtime's program there (SteamVR's vrstartup.exe), and Play did nothing.
// A runtimeExecutable an older Venture saved is ignored and dropped on save.
Settings Settings::defaults(const fs::path &data) {
#ifdef _WIN32
  Settings s{data / "games",
             paths::executable().parent_path() / "venture-runtime.exe", {}, 2,
             false};
#else
  Settings s{data / "games",
             paths::executable().parent_path() / "venture-runtime", {}, 2, false};
#endif
  if (const auto* value = environment::getenv("VENTURE_RUNTIME"); value && *value) {
    const auto runtime = paths::from_utf8(value);
    if (runtime.is_absolute() && fs::exists(runtime)) s.runtime = runtime.lexically_normal();
  }
  return s;
}
bool Settings::texture_compression_warns(std::string_view before, std::string_view after) {
  return before == "always" && after != "always";
}
const controls::Config& Settings::controls_for(std::string_view app_id) const {
  const auto it = game_controls.find(std::string(app_id));
  return it == game_controls.end() ? controls : it->second;
}
const controls::Config& Settings::gear_controls_for(std::string_view app_id) const {
  const auto it = game_gear_controls.find(std::string(app_id));
  return it == game_gear_controls.end() ? gear_controls : it->second;
}
Settings::Emulated Settings::emulated_for(std::string_view app_id) const {
  Emulated e = emulated;
  if (const auto it = game_emulated.find(std::string(app_id)); it != game_emulated.end()) {
    if (!it->second.headset.empty()) e.headset = it->second.headset;
    if (!it->second.controller.empty()) e.controller = it->second.controller;
    if (!it->second.identity.empty()) e.identity = it->second.identity;
  }
  return e;
}
Settings Settings::load(const fs::path &data) {
  auto s = defaults(data);
  if (!fs::exists(data / "settings.json"))
    return s;
  auto j = paths::read_json(data / "settings.json");
  auto games = paths::from_utf8(str(j, "gamesDirectory"));
  if (games.is_absolute())
    s.games = games.lexically_normal();
  s.cache = game_cache::location(j);
  if (auto adb = paths::from_utf8(str(j, "adbExecutable")); adb.is_absolute())
    s.adb = adb.lexically_normal();
  s.log_level = int(std::min<uint64_t>(4, number(j, "logLevel")));
  if (const auto size = number(j, "interfaceSize"); size >= 100 && size <= 200)
    s.interface_size = int(size);
  if (const auto& controls = field(j, "controls"); controls.is_object()) {
    if (const auto& global = field(controls, "global"); global.is_object()) s.controls = controls::decode(global.dump());
    if (const auto& games = field(controls, "games"); games.is_object())
      for (const auto& [id, config] : games.items())
        if (config.is_object() && id.size() <= 64) s.game_controls[id] = controls::decode(config.dump());
    if (const auto& gear = field(controls, "gearVr"); gear.is_object()) s.gear_controls = controls::decode(gear.dump());
    if (const auto& games = field(controls, "gearVrGames"); games.is_object())
      for (const auto& [id, config] : games.items())
        if (config.is_object() && id.size() <= 64) s.game_gear_controls[id] = controls::decode(config.dump());
  } else {
    // Before the Controls page: Settings > Runtime "Menu from both stick clicks".
    s.controls = controls::migrate_menu_button(int(std::min<uint64_t>(2, number(j, "menuButton"))));
  }
  s.texture_compression = int(std::min<uint64_t>(2, number(j, "textureCompression")));
  if (auto percent = number(j, "textureCompressionThreshold"); percent >= 10 && percent <= 95)
    s.texture_compression_threshold = int(percent);
  if (auto jobs = number(j, "parallelDownloads"); jobs >= 1 && jobs <= 4)
    s.parallel_downloads = int(jobs);
  s.keep_translated_code = field(j, "keepTranslatedCode") != false;
  auto emulated = [](const Json& o) {
    Emulated e;
    if (!o.is_object()) return e;
    if (auto h = str(o, "headset"); controls::emulated_known(controls::kHeadsets, h)) e.headset = h;
    if (auto c = str(o, "controller"); controls::emulated_known(controls::kControllers, c)) e.controller = c;
    if (auto i = str(o, "identity"); i == "headset" || i == "device") e.identity = i;
    return e;
  };
  s.emulated = emulated(field(j, "emulated"));
  if (const auto& games = field(j, "gameEmulated"); games.is_object())
    for (const auto& [id, o] : games.items())
      if (id.size() <= 64)
        if (const auto e = emulated(o); e != Emulated{}) s.game_emulated[id] = e;
  if (auto hmd = str(j, "storeHeadset"); meta::store_headset_known(hmd) && hmd != meta::kDefaultStoreHeadset)
    s.store_headset = hmd;
  meta::set_store_headset(s.store_headset);
  s.xr_runtime = str(j, "xrRuntime");
  if (auto tag = str(j, "gameLanguage"); tag.size() <= 16 && std::ranges::all_of(tag, [](unsigned char c) {
        return std::isalnum(c) || c == '-';
      }))
    s.game_language = tag;
  if (auto code = str(j, "interfaceLanguage"); code.size() <= 16 && std::ranges::all_of(code, [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-';
      }))
    s.interface_language = code;
  // On unless turned off. The earlier opt-in keys ("passthrough",
  // "steamFramePassthrough") only recorded a default-off state and are ignored.
  s.passthrough = field(j, "mixedReality") != false;
  s.color_key = field(j, "passthroughColorKey") == true;
  if (const auto color = str(j, "passthroughKeyColor"); environment::parse_color_key(color))
    s.key_color = color.starts_with('#') ? color.substr(1) : color;
  s.console = field(j, "launchWithConsole") == true;
  s.check_updates = field(j, "checkForUpdates") != false;
  s.shortcut_updates = field(j, "shortcutUpdates") != false;
  s.dismissed_update = str(j, "dismissedUpdate");
  s.experimental_updates = str(j, "updateChannel") == "experimental";
  if (auto version = str(j, "lastRunVersion"); version.size() <= 64) s.last_run_version = version;
  s.add_games_to_steam = field(j, "addGamesToSteam") != false;
  s.steam_add_new = field(j, "steamAddNew") != false;
  // Before install locations, the install dialog only asked about Steam.
  s.install_ask = field(j, j.contains("installAsk") ? "installAsk" : "steamAsk") != false;
  s.lookup_imports_online = field(j, "lookupImportsOnline") != false;
  if (const auto &folders = field(j, "libraryFolders"); folders.is_array())
    for (const auto &folder : folders)
      if (auto path = folder.is_string() ? paths::from_utf8(folder.get<std::string>()) : fs::path();
          path.is_absolute() && path.lexically_normal() != s.games)
        s.libraries.push_back(path.lexically_normal());
  s.display = display_from_json(field(j, "display"), false);
  if (const auto &folders = field(j, "sharedFolders"); folders.is_object())
    for (const auto &[id, folder] : folders.items())
      if (!id.empty() && folder.is_string()) {
        const auto path = paths::from_utf8(folder.get<std::string>()).lexically_normal();
        if (path.is_absolute() && path != path.root_path()) s.shared_folders[id] = paths::utf8(path);
      }
  if (const auto &games_display = field(j, "gameDisplay"); games_display.is_object())
    for (const auto &[id, value] : games_display.items())
      if (auto d = display_from_json(value, true); d != game_display_defaults()) s.game_display[id] = d;
  if (const auto &layers = field(j, "vulkanLayers"); layers.is_array())
    for (const auto &layer : layers)
      if (layer.is_string() && !layer.get<std::string>().empty() &&
          layer.get<std::string>().find_first_of(",;") == std::string::npos)
        s.vulkan_layers.push_back(layer.get<std::string>());
  if (const auto &layers = field(j, "approvedOpenXrLayers"); layers.is_array())
    for (const auto &id : layers)
      if (id.is_string() && !id.get<std::string>().empty()) s.approved_openxr_layers.insert(id.get<std::string>());
  if (const auto &skip = field(j, "steamSkip"); skip.is_array())
    for (const auto &id : skip)
      if (id.is_string())
        s.steam_skip.insert(id.get<std::string>());
  if (const auto &hidden = field(j, "hiddenGames"); hidden.is_array())
    for (const auto &id : hidden)
      if (id.is_string() && !id.get<std::string>().empty() && id.get<std::string>().size() <= 64)
        s.hidden.insert(id.get<std::string>());
  if (const auto &pinned = field(j, "pinnedUpdates"); pinned.is_array())
    for (const auto &id : pinned)
      if (id.is_string() && !id.get<std::string>().empty() && id.get<std::string>().size() <= 64)
        s.pinned_updates.insert(id.get<std::string>());
  if (const auto &days = field(j, "saveBackupDays"); days.is_object())
    for (const auto &[name, value] : days.items())
      if (value == 0 || value == 1 || value == 7) s.save_backup_days[name] = value.get<int>();
  s.show_hidden = field(j, "showHiddenGames") == true;
  s.installed_only = field(j, "libraryInstalledOnly") == true;
  s.sidebar_collapsed = field(j, "sidebarCollapsed") == true;
  return s;
}
void Settings::save(const fs::path &data) const {
  if (!games.is_absolute() || !runtime.is_absolute())
    throw std::runtime_error(
        "Use absolute paths for the games folder and runtime executable.");
  fs::create_directories(games);
  Json j{{"version", 1},
         {"gamesDirectory", paths::utf8(games)},
         {"logLevel", log_level},
         {"interfaceSize", interface_size},
         {"textureCompression", texture_compression},
         {"textureCompressionThreshold", texture_compression_threshold},
         {"parallelDownloads", parallel_downloads},
         {"keepTranslatedCode", keep_translated_code},
         {"xrRuntime", xr_runtime},
         {"gameLanguage", game_language},
         {"interfaceLanguage", interface_language},
         {"mixedReality", passthrough},
         {"passthroughColorKey", color_key},
         {"passthroughKeyColor", key_color},
         {"launchWithConsole", console},
         {"checkForUpdates", check_updates},
         {"shortcutUpdates", shortcut_updates},
         {"dismissedUpdate", dismissed_update},
         {"updateChannel", experimental_updates ? "experimental" : "stable"},
         {"lastRunVersion", last_run_version},
         {"addGamesToSteam", add_games_to_steam},
         {"steamAddNew", steam_add_new},
         {"installAsk", install_ask},
         {"lookupImportsOnline", lookup_imports_online},
         {"approvedOpenXrLayers", approved_openxr_layers},
         {"steamSkip", steam_skip},
         {"hiddenGames", hidden},
         {"pinnedUpdates", pinned_updates},
         {"saveBackupDays", save_backup_days},
         {"showHiddenGames", show_hidden},
         {"libraryInstalledOnly", installed_only},
         {"sidebarCollapsed", sidebar_collapsed}};
  {
    Json games = Json::object();
    for (const auto& [id, config] : game_controls) games[id] = Json::parse(controls::encode(config));
    j["controls"] = Json{{"global", Json::parse(controls::encode(controls))}, {"games", std::move(games)}};
    if (!gear_controls.empty()) j["controls"]["gearVr"] = Json::parse(controls::encode(gear_controls));
    Json gear_games = Json::object();
    for (const auto& [id, config] : game_gear_controls) gear_games[id] = Json::parse(controls::encode(config));
    if (!gear_games.empty()) j["controls"]["gearVrGames"] = std::move(gear_games);
  }
  {
    // The emulated headset and controller: known names only.
    auto emulated_json = [](const Emulated& e) {
      Json o = Json::object();
      if (!e.headset.empty()) o["headset"] = e.headset;
      if (!e.controller.empty()) o["controller"] = e.controller;
      if (!e.identity.empty()) o["identity"] = e.identity;
      return o;
    };
    if (emulated != Emulated{}) j["emulated"] = emulated_json(emulated);
    Json games = Json::object();
    for (const auto& [id, e] : game_emulated)
      if (e != Emulated{}) games[id] = emulated_json(e);
    if (!games.empty()) j["gameEmulated"] = std::move(games);
  }
  if (!store_headset.empty()) j["storeHeadset"] = store_headset;
  j["display"] = display_to_json(display);
  Json games_display = Json::object();
  for (const auto &[id, d] : game_display)
    if (d != game_display_defaults()) games_display[id] = display_to_json(d);
  if (!shared_folders.empty()) j["sharedFolders"] = shared_folders;
  if (!games_display.empty()) j["gameDisplay"] = std::move(games_display);
  if (!vulkan_layers.empty()) j["vulkanLayers"] = vulkan_layers;
  if (!libraries.empty()) {
    Json folders = Json::array();
    for (const auto &folder : libraries)
      folders.push_back(paths::utf8(folder));
    j["libraryFolders"] = std::move(folders);
  }
  if (!adb.empty()) {
    if (!adb.is_absolute())
      throw std::runtime_error("Use an absolute path for adb.");
    j["adbExecutable"] = paths::utf8(adb);
  }
  if (!cache.empty()) {
    if (!cache.is_absolute())
      throw std::runtime_error("Use an absolute path for the game cache folder.");
    j["cacheDirectory"] = paths::utf8(cache.lexically_normal());
  }
  paths::atomic_write(data / "settings.json", j.dump(2));
}
int metavr_os_sdk_from_maven(std::string_view metadata) {
  int newest = 0;
  for (std::size_t at = 0; (at = metadata.find("<version>", at)) != metadata.npos;) {
    at += 9;
    int major = 0;
    const auto *begin = metadata.data() + at, *end = metadata.data() + metadata.size();
    // "207" or "207.1": the OS SDK is the major number.
    if (auto [next, ec] = std::from_chars(begin, end, major); ec == std::errc{} && next < end &&
                                                              (*next == '<' || *next == '.'))
      newest = std::max(newest, major);
  }
  return newest;
}
int cached_metavr_os_sdk(const fs::path &data) {
  std::ifstream in(paths::io_path(data / "metavr-os-sdk.txt"));
  int version = 0;
  return in >> version && version > 0 ? version : 0;
}
void cache_metavr_os_sdk(const fs::path &data, int version) {
  if (version > cached_metavr_os_sdk(data)) paths::atomic_write(data / "metavr-os-sdk.txt", std::to_string(version));
}
std::vector<std::pair<std::string, std::string>> launch_environment(const Settings &s, std::string_view app_id,
                                                                    bool automation) {
  // VENTURE_LOG_LEVEL: the launcher's log level, 0 (trace) to 4 (error).
  std::vector<std::pair<std::string, std::string>> environment{{"VENTURE_LOG_LEVEL", std::to_string(s.log_level)}};
  // Always set, so an inherited value never grants access to another game.
  const auto folder = s.shared_folders.find(std::string(app_id));
  environment.push_back({"VENTURE_SHARED_FOLDER", folder == s.shared_folders.end() ? "" : folder->second});
  environment.push_back({"VENTURE_PASSTHROUGH", s.passthrough ? "1" : "0"});
  // The player's controls (the game's own when it has them).
  environment.push_back({"VENTURE_CONTROLS", controls::encode(s.controls_for(app_id))});
  // A Gear VR era app's (the runtime decides): its own, else the player's Gear VR controls.
  environment.push_back({"VENTURE_GEAR_VR_CONTROLS", controls::encode(s.gear_controls_for(app_id))});
  // The headset and controller the game is told it runs on; unset is automatic.
  const auto emulated = s.emulated_for(app_id);
  if (!emulated.headset.empty()) environment.push_back({"VENTURE_HEADSET", emulated.headset});
  if (!emulated.controller.empty()) environment.push_back({"VENTURE_CONTROLLER", emulated.controller});
  // The color key passthrough color, only when the user chose it; empty otherwise.
  environment.push_back({"VENTURE_PASSTHROUGH_KEY", s.passthrough && s.color_key ? s.key_color : ""});
  if (!s.game_language.empty()) environment.push_back({"VENTURE_LOCALE", s.game_language});
  // The runtime the player chose over the system's active one, while it is still installed.
  if (std::error_code ec; !s.xr_runtime.empty() && fs::is_regular_file(paths::from_utf8(s.xr_runtime), ec))
    environment.push_back({"XR_RUNTIME_JSON", s.xr_runtime});
  // Implicit Vulkan layers the player keeps; the runtime leaves out the rest.
  if (!s.vulkan_layers.empty()) {
    std::string layers;
    for (const auto &layer : s.vulkan_layers) layers += (layers.empty() ? "" : ",") + layer;
    environment.push_back({"VENTURE_VULKAN_LAYERS", layers});
  }
  const auto own = s.game_display.find(std::string(app_id));
  const auto *game = own == s.game_display.end() ? nullptr : &own->second;
  // Texture compression, this game's over the global one; always is the
  // runtime's default and sets nothing.
  const auto [mode, threshold] =
      texture_compression_environment(s.texture_compression, s.texture_compression_threshold, game);
  if (mode != "always") environment.push_back({"VENTURE_TEXTURE_COMPRESSION", mode});
  if (threshold) environment.push_back({"VENTURE_TEXTURE_COMPRESSION_THRESHOLD", std::to_string(threshold)});
  // Keep translated code; on is the runtime's default.
  if (!s.keep_translated_code) {
    environment.push_back({"VENTURE_JIT_PTC", "0"});
    environment.push_back({"VENTURE_JIT_PRETRANSLATE", "0"});
  }
  // Display settings, this game's over the global ones; "runtime" overrides inherited values too.
  const auto display = effective_display(s.display, game);
  environment.push_back({"VENTURE_RESOLUTION", resolution_environment(display)});
  environment.push_back({"VENTURE_FRAME_RATE", frame_rate_environment(display)});
  environment.push_back({"VENTURE_MIRROR", automation ? "off" : mirror_environment(display)});
  environment.push_back({"VENTURE_MIRROR_EYE", mirror_eye_environment(display)});
  environment.push_back({"VENTURE_MIRROR_FULLSCREEN", mirror_fullscreen_environment(display)});
  // The game's audio on the PC too; off by default.
  environment.push_back({"VENTURE_PC_AUDIO", pc_audio_environment(display)});
  // The microphone games record from; the system default unless chosen.
  environment.push_back({"VENTURE_MICROPHONE", microphone_environment(display)});
  // Games that multiply the eye size they are told render at the resolution above.
  environment.push_back({"VENTURE_EYE_SCALE", eye_scale_environment(display)});
  environment.push_back({"VENTURE_XR_ADAPTIVE_RESOLUTION", display.dynamic_resolution == "off" ? "0" : "1"});
  const auto tuning = display.dynamic_resolution == "custom" ? display.dynamic_custom : DynamicResolution{};
  environment.push_back({"VENTURE_XR_ADAPTIVE_MINIMUM", std::to_string(tuning.minimum)});
  environment.push_back({"VENTURE_XR_ADAPTIVE_RESPONSE", tuning.speed()});
  // Anisotropic filtering of the game's textures: 16x unless the player chose otherwise.
  environment.push_back({"VENTURE_ANISOTROPY", anisotropy_environment(display)});
  environment.push_back({"VENTURE_FOVEATION", foveation_environment(display)});
  environment.push_back({"VENTURE_FOVEATION_FIXED_LEVEL", foveation_fixed_level_environment(display)});
  environment.push_back({"VENTURE_FOVEATION_DYNAMIC_LEVEL", foveation_dynamic_level_environment(display)});
  // A game's advanced switches, only those it changed.
  for (auto &variable : advanced_environment(display)) environment.push_back(std::move(variable));
  // The in-headset performance overlay; off by default.
  environment.push_back({"VENTURE_STATS_OVERLAY", overlay_environment(display)});
  return environment;
}
} // namespace venture::library
