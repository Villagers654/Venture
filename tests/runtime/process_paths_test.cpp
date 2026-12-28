#include "common/file_ops.h"
#include "common/library/mods.h"
#include "common/saves_migration.h"
#include "core/process_paths.h"
#include "core/process_runtime.h"
#include <doctest/doctest.h>

using namespace venture;
TEST_CASE("account save roots isolate guest writes from shared host caches") {
  auto saved = process_config();
  auto &c = process_config();
  const auto root =
      fs::temp_directory_path() / ("venture-paths-" + random_account_key());
  c = {};
  c.package = "com.example.game";
  c.account_key = "123456abcdef";
  c.data_dir = account_data_dir(root, c.account_key, c.package);
  const auto cache = root / "games/com.example.game/1/.venture-cache";
  c.cache_dir = cache / "runtime";
  const auto user = cache / "users" / c.account_key;
  c.guest_cache_dir = user / "cache";
  c.native_lib_dir = c.cache_dir / "lib/arm64-v8a";
  CHECK(resolve_guest_path(c.guest_data_dir() + "/cache/x") ==
        c.guest_cache_dir / "x");
  CHECK(resolve_guest_path("/data/data/" + c.package + "/cache/x") ==
        c.guest_cache_dir / "x");
  CHECK(host_path_to_guest(paths::utf8(c.guest_cache_dir / "x")) ==
        c.guest_data_dir() + "/cache/x");
  CHECK(resolve_guest_path("/data/data/" + c.package + "/code_cache/shaders") == user / "code_cache/shaders");
  CHECK(host_path_to_guest(paths::utf8(user / "code_cache/shaders")) == c.guest_data_dir() + "/code_cache/shaders");
  CHECK(resolve_guest_path("/data/cache/download") == user / "volumes/data/cache/download");
  CHECK(host_path_to_guest(paths::utf8(user / "volumes/data/cache")) == "/data/cache");
  for (const auto* alias : {"/sdcard", "/storage/emulated/0", "/storage/self/primary", "/mnt/sdcard"}) {
    const auto shared = std::string(alias) + "/Android/data/" + c.package;
    CHECK(resolve_guest_path(shared + "/cache/pic") == user / "external-data/cache/pic");
    CHECK(resolve_guest_path(shared + "/files/il2cpp/file") == user / "external-data/files/il2cpp/file");
  }
  CHECK(host_path_to_guest(paths::utf8(user / "external-data/cache/pic")) ==
        "/storage/emulated/0/Android/data/" + c.package + "/cache/pic");
  CHECK(host_path_to_guest(paths::utf8(user / "external-data/files/il2cpp/file")) ==
        c.guest_external_files_dir() + "/il2cpp/file");
  CHECK(resolve_guest_path(c.guest_data_dir() + "/cacheable/save") == c.data_dir / "cacheable/save");
  CHECK(resolve_guest_path(c.guest_external_files_dir() + "/save") == c.data_dir / "external-data/files/save");
  CHECK_FALSE(host_path_to_guest(paths::utf8(cache / "users/local/cache/x")).has_value());
  CHECK_FALSE(host_path_to_guest(paths::utf8(c.cache_dir / "java/app.jar"))
                  .has_value());
  CHECK(account_data_dir(root, "abcdef123456", c.package) != c.data_dir);
  CHECK_THROWS(account_data_dir(root, "../escape", c.package));
  CHECK_THROWS(account_data_dir(root, c.account_key, "../escape"));
  process_config() = saved;
}
TEST_CASE("Quest storage canonical paths preserve sdcard loader aliases") {
  const auto saved = process_config();
  auto& c = process_config();
  c = {};
  c.package = "test.game";
  c.data_dir = fs::temp_directory_path() / "venture-path-aliases";
  c.obb_dir = c.data_dir / "external/Android/obb/test.game";
  CHECK(c.guest_obb_dir() == "/storage/emulated/0/Android/obb/test.game");
  CHECK(c.guest_external_files_dir() == "/storage/emulated/0/Android/data/test.game/files");
  for (const auto& tail : {"Android/obb/test.game/main.obb", "Android/data/test.game/files/save", "Download/file"}) {
    CHECK(resolve_guest_path(std::string("/sdcard/") + tail) ==
          resolve_guest_path(std::string("/storage/emulated/0/") + tail));
  }
  CHECK(host_path_to_guest(paths::utf8(c.data_dir / "volumes/data")) == "/data");
  CHECK(host_path_to_guest(paths::utf8(c.data_dir / "volumes/system")) == "/system");
  CHECK(host_path_to_guest(paths::utf8(c.obb_dir / "main.obb")) == c.guest_obb_dir() + "/main.obb");
  process_config() = saved;
}
TEST_CASE("guest path aliasing accepts any bytes and non-ASCII host folders") {
  const auto saved = process_config();
  auto& c = process_config();
  c = {};
  c.package = "test.game";
  // A Windows profile such as C:\Users\Jo\xC3\xA3o (Jo\u00e3o).
  c.data_dir = fs::temp_directory_path() / paths::from_utf8("Jo\xC3\xA3o-\xE6\x97\xA5") / "data";
  c.guest_cache_dir = c.data_dir / "cache";
  // Every guest path reaches host_path_to_guest first (vfs resolve_path); a
  // name that is not UTF-8 threw "locale not supported" out of libc.
  for (const char* guest : {"/sdcard/save-\xE9t\xE9.dat", "/data/local/tmp/\xC0\xAF", "\xFF\xFE", "/x\xED\xA0\x80"}) {
    CHECK_NOTHROW((void)host_path_to_guest(guest));
    CHECK_NOTHROW((void)resolve_guest_path(guest));
  }
  CHECK_FALSE(host_path_to_guest("/sdcard/save-\xE9t\xE9.dat").has_value());
  const std::string file = "Usu\xC3\xA1rio/\xF0\x9F\x8E\xAF.sav";
  CHECK(host_path_to_guest(paths::utf8(c.data_dir / "external" / paths::from_utf8(file))) == "/storage/emulated/0/" + file);
  CHECK(host_path_to_guest(paths::utf8(c.guest_cache_dir / paths::from_utf8(file))) == c.guest_data_dir() + "/cache/" + file);
  CHECK(resolve_guest_path(c.guest_data_dir() + "/cache/" + file) == c.guest_cache_dir / paths::from_utf8(file));
  const std::string latin1 = "\xE9t\xE9.sav";
  CHECK(resolve_guest_path(c.guest_data_dir() + "/cache/" + latin1) == c.guest_cache_dir / paths::from_utf8(latin1));
  process_config() = saved;
}
TEST_CASE("save migration preserves hard links and journals conflicts without "
          "overwriting") {
  auto root = fs::temp_directory_path() / ("venture-saves-" + random_account_key());
  fs::create_directories(root / "data/com.example.game");
  paths::atomic_write(root / "installed.obb", "fixture");
  fs::create_hard_link(root / "installed.obb",
                       root / "data/com.example.game/main.obb");
  auto first = migrate_saves(root, "123456abcdef");
  CHECK(first.moved == 1);
  auto target = account_data_dir(root, "123456abcdef", "com.example.game");
  CHECK(fs::equivalent(root / "installed.obb", target / "main.obb"));
  CHECK(migrate_saves(root, "123456abcdef").moved == 0);
  paths::atomic_write(root / "data/com.example.game/save", "legacy");
  auto conflict = migrate_saves(root, "123456abcdef");
  CHECK(conflict.conflicts == 1);
  CHECK(fs::exists(root / "data/com.example.game/save"));
  CHECK(fs::exists(target / "main.obb"));
  CHECK(paths::read(root / "data/users/migration.json").find("conflict") !=
        std::string::npos);
  remove_tree(root.parent_path(), root);
}
TEST_CASE("first account adopts local saves with an explicit journal entry") {
  auto root = fs::temp_directory_path() / ("venture-local-" + random_account_key());
  paths::atomic_write(root / "data/com.example.game/save", "fixture");
  CHECK(migrate_saves(root, {}).moved == 1);
  CHECK(migrate_saves(root, "123456abcdef", true).moved == 1);
  CHECK(fs::exists(account_data_dir(root, "123456abcdef", "com.example.game") /
                   "save"));
  CHECK(paths::read(root / "data/users/migration.json").find("adopted-local") !=
        std::string::npos);
  remove_tree(root.parent_path(), root);
}
TEST_CASE("an OBB view stays in the data folder only where it can link the installed files") {
  const auto root = fs::temp_directory_path() / ("venture-view-" + random_account_key());
  struct Cleanup { fs::path root; ~Cleanup() { remove_tree(root.parent_path(), root); } } cleanup{root};
  const auto install = root / "games/com.example.game/12", view = root / "data/obb/com.example.game";
  paths::atomic_write(install / "plan.json", "{}");
  paths::atomic_write(install / "main.12.com.example.game.obb", "obb");
  CHECK(obb_view_for(install, view, "local") == view);
  // Where no link can be made (another drive), the view moves beside the
  // installation and copies an earlier launch left in the data folder go.
  const auto linkless = root / "games/com.example.game/13";
  fs::create_directories(linkless);
  paths::atomic_write(view / "main.12.com.example.game.obb", "copied");
  const auto moved = obb_view_for(linkless, view, "local");
  CHECK(moved == linkless / ".obb" / "local");
  // The data folder's place links to it for Java code that builds the path
  // from the external storage root (Unreal's "No OBB found").
  CHECK(is_link(view));
  CHECK_FALSE(fs::exists(view / "main.12.com.example.game.obb"));
  paths::atomic_write(linkless / "plan.json", "{}");
  paths::atomic_write(linkless / "main.13.com.example.game.obb", "obb13");
  const std::string moved_names[]{"main.13.com.example.game.obb"};
  sync_obb_view(linkless, moved, moved_names);
  CHECK(fs::exists(view / "main.13.com.example.game.obb"));
  // Back on a drive where the files link: a plain view again, the install kept.
  CHECK(obb_view_for(install, view, "local") == view);
  CHECK_FALSE(is_link(view));
  CHECK(fs::exists(moved / "main.13.com.example.game.obb"));
  const std::string names[]{"main.12.com.example.game.obb"};
  sync_obb_view(install, install / ".obb" / "local", names);
  CHECK(fs::equivalent(install / "main.12.com.example.game.obb", install / ".obb/local/main.12.com.example.game.obb"));
  CHECK_THROWS(obb_view_for(install, view, "../escape"));
}
TEST_CASE("an expansion file left in the old mods folder replaces the installed one once") {
  const auto root = fs::temp_directory_path() / ("venture-mods-" + random_account_key());
  struct Cleanup { fs::path root; ~Cleanup() { remove_tree(root.parent_path(), root); } } cleanup{root};
  const auto install = root / "games/com.example.game/12", view = root / "data/obb/com.example.game";
  const auto mods = mods_dir(root / "data", "com.example.game");
  CHECK(mods == root / "data/mods/com.example.game");
  CHECK_THROWS(mods_dir(root / "data", "../escape"));
  // A pinned version keeps its own mods: they are made for one game version.
  CHECK(mods_dir(root / "data", "com.example.game", "11-345") == root / "data/mods/com.example.game@11-345");
  CHECK_THROWS(mods_dir(root / "data", "com.example.game", "../11"));
  paths::atomic_write(install / "main.12.com.example.game.obb", "original");
  paths::atomic_write(install / "patch.12.com.example.game.obb", "patch");
  paths::atomic_write(mods / "main.12.com.example.game.obb", "modded main");
  paths::atomic_write(mods / "main.11.com.example.game.obb", "another version");
  const std::vector<std::string> names{"main.12.com.example.game.obb", "patch.12.com.example.game.obb"};
  CHECK(mods::adopt_legacy_obbs(install, names, mods) == std::vector<std::string>{"main.12.com.example.game.obb"});
  sync_obb_view(install, view, names);
  CHECK(paths::read(install / "main.12.com.example.game.obb") == "modded main");
  CHECK(paths::read(view / "main.12.com.example.game.obb") == "modded main");
  CHECK(paths::read(view / "patch.12.com.example.game.obb") == "patch");
  CHECK_FALSE(fs::exists(mods / "main.12.com.example.game.obb"));
  // Files under other names are never used; a second launch finds nothing to move.
  CHECK_FALSE(fs::exists(view / "main.11.com.example.game.obb"));
  CHECK(mods::adopt_legacy_obbs(install, names, mods).empty());
}
TEST_CASE("files a game creates in its OBB directory stay while uninstalled expansion files go") {
  const auto root = fs::temp_directory_path() / ("venture-obb-own-" + random_account_key());
  struct Cleanup { fs::path root; ~Cleanup() { remove_tree(root.parent_path(), root); } } cleanup{root};
  const auto install = root / "games/com.example.game/12", view = root / "data/obb/com.example.game";
  paths::atomic_write(install / "main.12.com.example.game.obb", "obb");
  paths::atomic_write(install / "voices.pak", "asset");
  const std::string names[]{"main.12.com.example.game.obb", "voices.pak"};
  sync_obb_view(install, view, names);
  // As on Android, the app writes its own data beside the OBB (CRIWARE's
  // unpacked ACF/ACB banks); a backup's stale expansion of another version goes.
  paths::atomic_write(view / "Freedom.acf0123", "bank");
  paths::atomic_write(view / "cache/CommonSE.acb", "bank");
  paths::atomic_write(view / "main.11.com.example.game.obb", "old version");
  sync_obb_view(install, view, names);
  CHECK(paths::read(view / "Freedom.acf0123") == "bank");
  CHECK(paths::read(view / "cache/CommonSE.acb") == "bank");
  CHECK_FALSE(fs::exists(view / "main.11.com.example.game.obb"));
  CHECK(fs::exists(view / "voices.pak"));
  // An update drops the asset and moves to a new expansion; the game's files stay.
  fs::remove(install / "main.12.com.example.game.obb");
  paths::atomic_write(install / "main.13.com.example.game.obb", "obb13");
  const std::string updated[]{"main.13.com.example.game.obb"};
  sync_obb_view(install, view, updated);
  CHECK_FALSE(fs::exists(view / "voices.pak"));
  CHECK_FALSE(fs::exists(view / "main.12.com.example.game.obb"));
  CHECK(paths::read(view / "main.13.com.example.game.obb") == "obb13");
  CHECK(paths::read(view / "Freedom.acf0123") == "bank");
}
