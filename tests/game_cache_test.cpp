// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/file_ops.h"
#include "common/game_cache.h"
#include "common/library/library.h"
#include "common/saves_migration.h"
#include <doctest/doctest.h>
#include <future>

using namespace venture;
namespace {
constexpr auto package = "com.example.game";
constexpr auto account = "123456abcdef";
struct Library {
  fs::path root = fs::temp_directory_path() / ("venture-cache-" + random_account_key());
  fs::path data = root / "profile", games = root / "other library";
  fs::path install = games / package / "12";
  fs::path saves = account_data_dir(data, account, package);
  Library() { paths::atomic_write(install / "plan.json", "{}"); }
  ~Library() { remove_tree(root.parent_path(), root); }
  fs::path prepare() { return game_cache::prepare(data, install, package, "12", saves, account); }
};
}

TEST_CASE("A game adopts its profile caches once and leaves saves and other users alone") {
  Library l;
  const auto legacy = l.data / "cache" / package;
  paths::atomic_write(legacy / "12/java/classes.jar", "converted");
  paths::atomic_write(legacy / "12/jit-blocks/test.vpc", "blocks");
  paths::atomic_write(legacy / "11/obsolete", "old");
  paths::atomic_write(legacy / "11-456/pinned", "pinned");
  paths::atomic_write(legacy / "10/plan.json", "{}");
  paths::atomic_write(l.saves / "files/save", "private");
  paths::atomic_write(l.saves / "external-data/files/save", "external");
  paths::atomic_write(l.saves / "external-data/files/il2cpp/.venture-complete", "manifest");
  const auto local = account_data_dir(l.data, "local", package);
  paths::atomic_write(local / "cache/image", "local");
  const auto parts = {"cache", "code_cache", "external-data/cache", "volumes/data/cache", "external-data/files/il2cpp"};
  for (const auto *part : parts) paths::atomic_write(l.saves / part / "entry", part);
  const auto cache = l.prepare();
  CHECK(cache == l.install / ".venture-cache");
  CHECK(paths::read(cache / "runtime/java/classes.jar") == "converted");
  CHECK(paths::read(cache / "runtime/jit-blocks/test.vpc") == "blocks");
  CHECK_FALSE(fs::exists(legacy / "12"));
  CHECK_FALSE(fs::exists(legacy / "11"));
  CHECK(fs::exists(legacy / "11-456/pinned"));
  CHECK(fs::exists(legacy / "10/plan.json"));
  for (const auto *part : parts) {
    CHECK_FALSE(fs::exists(l.saves / part));
    CHECK(paths::read(cache / "users" / account / part / "entry") == part);
  }
  CHECK(paths::read(l.saves / "files/save") == "private");
  CHECK(paths::read(l.saves / "external-data/files/save") == "external");
  CHECK(paths::read(local / "cache/image") == "local");
  CHECK(game_cache::prepare(l.data, l.install, package, "12", local, "local") == cache);
  CHECK(paths::read(cache / "users/local/cache/image") == "local");
  paths::atomic_write(cache / "runtime/java/classes.jar", "updated");
  CHECK(l.prepare() == cache);
  CHECK(paths::read(cache / "runtime/java/classes.jar") == "updated");
  game_cache::remove_account(l.install, {}, package, "12", account);
  CHECK_FALSE(fs::exists(cache / "users" / account));
  CHECK(fs::exists(cache / "users/local/cache/image"));
  CHECK(fs::exists(cache / "runtime/java/classes.jar"));
}

TEST_CASE("An offline cover follows a completed installation without claiming it has launched") {
  Library l;
  library::Install game;
  game.plan.package = package;
  game.plan.version_code = "12";
  game.plan.app_id = "123456";
  game.directory = l.install;
  const auto catalog = l.data / "cache/art";
  paths::atomic_write(catalog / "123456.image", "cover");
  paths::atomic_write(catalog / "123456_icon.image", "icon");
  paths::atomic_write(catalog / "999999.image", "uninstalled");
  CHECK(game_cache::artwork(l.data, {}, game) == catalog);
  game.complete = true;
  const auto art = game_cache::artwork(l.data, {}, game);
  CHECK(art == l.install / ".venture-cache/art");
  CHECK(paths::read(art / "123456.image") == "cover");
  CHECK(paths::read(art / "123456_icon.image") == "icon");
  CHECK_FALSE(fs::exists(catalog / "123456.image"));
  CHECK(fs::exists(catalog / "999999.image"));
  CHECK_FALSE(fs::exists(l.install / ".venture-cache/runtime"));
  const auto custom = game_cache::artwork(l.data, l.root / "custom", game, art);
  CHECK(paths::read(custom / "123456.image") == "cover");
  CHECK(paths::read(custom / "123456_icon.image") == "icon");
  game.plan.version_code = "13";
  game.directory = l.games / package / "13";
  const auto update = game_cache::artwork(l.data, {}, game, custom);
  CHECK(paths::read(update / "123456.image") == "cover");
  CHECK(paths::read(custom / "123456.image") == "cover");
  paths::atomic_write(l.data / "cache" / package / "12/java/test", "old");
  CHECK(paths::read(l.prepare() / "runtime/java/test") == "old");
}

TEST_CASE("Only complete Unity extractions move and changing folders preserves other users") {
  Library l;
  const auto asset = l.saves / "external-data/files/il2cpp/user-file";
  paths::atomic_write(asset, "player data");
  const auto local = l.prepare();
  CHECK(paths::read(asset) == "player data");
  CHECK_FALSE(fs::exists(local / "users" / account / "external-data/files/il2cpp"));
  const auto folder = l.root / "selected";
  paths::atomic_write(l.data / "settings.json", Json{{"cacheDirectory", paths::utf8(folder)}}.dump());
  const auto custom = l.prepare();
  REQUIRE(fs::is_directory(custom / "users" / account));
  paths::atomic_write(custom / "users/local/cache/entry", "local");
  game_cache::remove_account(l.install, folder, package, "12", account);
  CHECK_FALSE(fs::exists(local / "users" / account));
  CHECK_FALSE(fs::exists(custom / "users" / account));
  CHECK(paths::read(custom / "users/local/cache/entry") == "local");
  CHECK(paths::read(asset) == "player data");
}

TEST_CASE("Standalone headset preparation stages only inside the game's cache") {
  Library l;
  library::Install game;
  game.directory = l.install;
  const auto root = game_cache::headset_directory(game);
  CHECK(root == l.install / ".venture-cache/headset");
  CHECK(fs::is_directory(root));
  link_directory(root / "staging", l.games);
  CHECK_THROWS(game_cache::headset_directory(game));
  CHECK(fs::is_regular_file(l.install / "plan.json"));
}

TEST_CASE("External PICO games stage verified copies privately and separately for pinned versions") {
  Library l;
  library::Install game;
  game.directory = l.install;
  game.plan.package = package;
  game.plan.version_code = "12";
  const auto cache = l.data / "private";
  const auto current = game_cache::headset_directory(game, cache);
  CHECK(current == cache / ".venture-cache" / package / "12/headset");
  CHECK(fs::is_directory(current));
  CHECK_FALSE(fs::exists(l.install / ".venture-cache"));
  game.plan.pinned = true;
  game.plan.binary_id = "37";
  const auto pinned = game_cache::headset_directory(game, cache);
  CHECK(pinned == cache / ".venture-cache" / package / "12-37/headset");
  link_directory(pinned / "staging", l.games);
  CHECK_THROWS(game_cache::headset_directory(game, cache));
  CHECK(fs::is_regular_file(l.install / "plan.json"));
}

#ifdef __linux__
TEST_CASE("A cache on another volume is published before the old copy is retired") {
  Library l;
  const auto volume = fs::path("/dev/shm") / ("venture-cache-" + random_account_key());
  std::error_code ec;
  if (!fs::create_directory(volume, ec)) return; // unavailable on some builders
  struct Cleanup { fs::path root; ~Cleanup() { remove_tree(root.parent_path(), root); } } cleanup{volume};
  l.install = volume / package / "12";
  paths::atomic_write(l.install / "plan.json", "{}");
  const auto before = l.data / "cache" / package / "12";
  paths::atomic_write(l.install / ".venture-cache/.migrating/partial", "interrupted copy");
  paths::atomic_write(before / "textures/pack", "texture bytes");
  paths::atomic_write(l.saves / "code_cache/shaders", "shader bytes");
  auto background = std::async(std::launch::async, [&] { return l.prepare(); });
  const auto cache = l.prepare();
  CHECK(background.get() == cache);
  CHECK(paths::read(cache / "runtime/textures/pack") == "texture bytes");
  CHECK(paths::read(cache / "users" / account / "code_cache/shaders") == "shader bytes");
  CHECK_FALSE(fs::exists(before));
  CHECK_FALSE(fs::exists(cache / ".migrating"));
  CHECK_FALSE(fs::exists(cache / "runtime/partial"));
  CHECK_FALSE(fs::exists(l.saves / "code_cache"));
}
#endif

TEST_CASE("Choosing the games folder for caches never sweeps the installed games") {
  Library l;
  paths::atomic_write(l.data / "settings.json", Json{{"cacheDirectory", paths::utf8(l.games)}}.dump());
  const auto other = l.games / package / "11";
  paths::atomic_write(other / "plan.json", "{}");
  const auto cache = l.prepare();
  CHECK(cache == l.games / ".venture-cache" / package / "12");
  CHECK_FALSE(fs::exists(l.install / ".venture-cache"));
  const auto pinned = game_cache::directory({}, l.games, package, "12-567");
  paths::atomic_write(pinned / "runtime/java/test", "pinned");
  paths::atomic_write(l.games / "other.file", "user");
  CHECK(game_cache::other_caches(cache, package) == std::vector<fs::path>{pinned});
  game_cache::uninstall(l.data, package, "12");
  CHECK_FALSE(fs::exists(cache));
  CHECK(fs::exists(l.install / "plan.json"));
  CHECK(fs::exists(other / "plan.json"));
  CHECK(paths::read(pinned / "runtime/java/test") == "pinned");
  CHECK(paths::read(l.games / "other.file") == "user");
}

TEST_CASE("Cache accounting considers only real game installations in the same library") {
  Library l;
  const auto cache = l.prepare();
  const auto pinned = l.games / package / "11-456";
  paths::atomic_write(pinned / "plan.json", "{}");
  fs::create_directories(pinned / ".venture-cache");
  fs::create_directories(l.games / package / "10/.venture-cache");
  fs::create_directories(l.root / "other/9/.venture-cache");
  CHECK(game_cache::other_caches(cache, package) == std::vector<fs::path>{pinned / ".venture-cache"});
  CHECK(game_cache::other_caches(l.root / "other/9", package).empty());
}

TEST_CASE("Invalid cache paths and linked directories do not redirect writes or removals") {
  Library l;
  CHECK_THROWS(game_cache::check_location("relative"));
  CHECK_THROWS(game_cache::directory({}, {}, package, "12"));
  CHECK_THROWS(game_cache::directory({}, l.root, "../bad", "12"));
  CHECK_THROWS(game_cache::directory({}, l.root, package, "../12"));
  CHECK_THROWS(game_cache::account_directory(l.root, "../escape"));
  const auto outside = l.root / "outside";
  paths::atomic_write(outside / package / "12/keep", "private");
  link_directory(l.install / ".venture-cache", outside);
  CHECK_THROWS(l.prepare());
  CHECK_THROWS(game_cache::check_location(l.install));
  paths::atomic_write(l.data / "settings.json", Json{{"cacheDirectory", paths::utf8(l.install)}}.dump());
  game_cache::uninstall(l.data, package, "12");
  CHECK(paths::read(outside / package / "12/keep") == "private");
  CHECK_FALSE(fs::exists(outside / "users"));
}

TEST_CASE("A redirected user cache cannot affect persistent files or another account") {
  Library l;
  const auto cache = l.prepare();
  const auto other = cache / "users/local";
  paths::atomic_write(l.saves / "files/save", "keep");
  link_directory(other, l.saves);
  CHECK_THROWS(game_cache::prepare(l.data, l.install, package, "12", l.saves, "local"));
  game_cache::remove_account(l.install, {}, package, "12", "local");
  CHECK(paths::read(l.saves / "files/save") == "keep");
  CHECK(fs::is_directory(cache / "users" / account / "cache"));
}
