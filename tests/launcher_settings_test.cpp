#include <map>
#include "common/library/library.h"
#include "common/paths.h"
#include "common/environment.h"
#include "common/game_cache.h"
#include <doctest/doctest.h>
#include <chrono>

using namespace venture;
namespace {
struct Profile {
  fs::path root = fs::temp_directory_path() / ("venture-settings-" + std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count()));
  Profile() { fs::create_directories(root); }
  ~Profile() { std::error_code error; fs::remove_all(root, error); }
};
}
TEST_CASE("Game caches follow the installation unless a separate absolute folder is saved") {
  Profile profile;
  const auto file = profile.root / "settings.json";
  auto settings = library::Settings::load(profile.root);
  CHECK(settings.cache.empty());
  settings.cache = profile.root / paths::from_utf8("Jeux installés") / "other" / ".." / "cache";
  settings.save(profile.root);
  const auto expected = settings.cache.lexically_normal();
  CHECK(library::Settings::load(profile.root).cache == expected);
  CHECK(game_cache::saved_location(profile.root) == expected);
  settings.cache.clear();
  settings.save(profile.root);
  CHECK_FALSE(paths::read_json(file).contains("cacheDirectory"));
  CHECK(game_cache::saved_location(profile.root).empty());
  settings.cache = "relative";
  CHECK_THROWS(settings.save(profile.root));
  for (const auto& value : {Json("../cache"), Json(nullptr), Json(42), Json::array(),
                            Json(paths::utf8(expected) + std::string("\0bad", 4))}) {
    paths::atomic_write(file, Json{{"cacheDirectory", value}}.dump());
    CHECK(library::Settings::load(profile.root).cache.empty());
    CHECK(game_cache::saved_location(profile.root).empty());
  }
}
TEST_CASE("Mixed reality is on unless the saved settings turn it off") {
  Profile profile;
  CHECK(library::Settings::load(profile.root).passthrough);
  paths::atomic_write(profile.root / "settings.json", Json{{"mixedReality", false}}.dump());
  CHECK_FALSE(library::Settings::load(profile.root).passthrough);
  for (const auto& value : {Json(true), Json(nullptr), Json(0), Json("false"), Json::array()}) {
    paths::atomic_write(profile.root / "settings.json", Json{{"mixedReality", value}}.dump());
    CHECK(library::Settings::load(profile.root).passthrough);
  }
  // The earlier opt-in keys recorded a default-off choice; they do not turn it off now.
  for (const auto* key : {"passthrough", "steamFramePassthrough"}) {
    paths::atomic_write(profile.root / "settings.json", Json{{key, false}}.dump());
    CHECK(library::Settings::load(profile.root).passthrough);
  }
}
TEST_CASE("Mixed reality on and off survive a fresh settings load without changing other choices") {
  Profile profile;
  auto settings = library::Settings::defaults(profile.root);
  CHECK(settings.passthrough);
  settings.console = true;
  settings.controls = controls::migrate_menu_button(2);
  settings.texture_compression = 1;
  settings.game_language = "de-DE";
  for (const bool enabled : {false, true, false}) {
    settings.passthrough = enabled;
    settings.save(profile.root);
    const auto loaded = library::Settings::load(profile.root);
    const auto saved = paths::read_json(profile.root / "settings.json");
    CHECK(loaded.passthrough == enabled);
    CHECK(saved["mixedReality"] == enabled);
    CHECK_FALSE(saved.contains("passthrough"));
    CHECK_FALSE(saved.contains("steamFramePassthrough"));
    CHECK(loaded.games == settings.games);
    CHECK(loaded.console);
    CHECK(loaded.controls == settings.controls);
    CHECK(loaded.texture_compression == 1);
    CHECK(loaded.game_language == "de-DE");
  }
}
TEST_CASE("Kept Vulkan layers survive a settings round trip; separators are refused") {
  Profile profile;
  paths::atomic_write(profile.root / "settings.json",
                      Json{{"vulkanLayers", {"VK_LAYER_reshade*", "", "a,b", 3, "*foveabridge*"}}}.dump());
  auto settings = library::Settings::load(profile.root);
  CHECK(settings.vulkan_layers == std::vector<std::string>{"VK_LAYER_reshade*", "*foveabridge*"});
  settings.save(profile.root);
  CHECK(library::Settings::load(profile.root).vulkan_layers == settings.vulkan_layers);
  settings.vulkan_layers.clear();
  settings.save(profile.root);
  CHECK_FALSE(paths::read_json(profile.root / "settings.json").contains("vulkanLayers"));
}
TEST_CASE("Controls are saved globally and per game, and the old menu setting migrates once") {
  Profile profile;
  // Settings > Runtime "Menu from both stick clicks: Always" becomes the two-button menu.
  paths::atomic_write(profile.root / "settings.json", Json{{"menuButton", 1}}.dump());
  auto settings = library::Settings::load(profile.root);
  CHECK(settings.controls == controls::migrate_menu_button(1));
  CHECK_FALSE(settings.controls.empty());
  // Saved without menuButton; a later load keeps the player's edits.
  settings.controls["/interaction_profiles/valve/index_controller"].menu.mode = controls::MenuMode::off;
  settings.game_controls["1234"]["/interaction_profiles/htc/vive_controller"].rows[0][0] = controls::Inputs{"/input/menu/click"};
  settings.save(profile.root);
  const auto json = paths::read_json(profile.root / "settings.json");
  CHECK_FALSE(json.contains("menuButton"));
  const auto loaded = library::Settings::load(profile.root);
  CHECK(loaded.controls == settings.controls);
  CHECK(loaded.game_controls == settings.game_controls);
  CHECK(&loaded.controls_for("1234") == &loaded.game_controls.at("1234"));
  CHECK(&loaded.controls_for("999") == &loaded.controls);
  // Off migrates too; automatic leaves the defaults.
  paths::atomic_write(profile.root / "settings.json", Json{{"menuButton", 2}}.dump());
  CHECK(library::Settings::load(profile.root).controls == controls::migrate_menu_button(2));
  paths::atomic_write(profile.root / "settings.json", Json{{"menuButton", 0}}.dump());
  CHECK(library::Settings::load(profile.root).controls.empty());
  // A settings file that has controls ignores a stale menuButton.
  paths::atomic_write(profile.root / "settings.json", Json{{"menuButton", 1}, {"controls", Json::object()}}.dump());
  CHECK(library::Settings::load(profile.root).controls.empty());
}
TEST_CASE("Gear VR controls and the emulated headset are saved globally and per game") {
  Profile profile;
  auto settings = library::Settings::load(profile.root);
  settings.gear_controls["/interaction_profiles/valve/index_controller"].rows[0][0] = controls::Inputs{"/input/a/click"};
  settings.game_gear_controls["1234"]["/interaction_profiles/htc/vive_controller"].rows[0][0] = controls::Inputs{"/input/menu/click"};
  settings.emulated = {"quest2", "touch"};
  settings.game_emulated["1234"] = {"questpro", ""};
  settings.game_emulated["5678"] = {"nope", "touch_pro"};
  settings.save(profile.root);
  const auto loaded = library::Settings::load(profile.root);
  CHECK(loaded.gear_controls == settings.gear_controls);
  CHECK(loaded.game_gear_controls == settings.game_gear_controls);
  CHECK(&loaded.gear_controls_for("1234") == &loaded.game_gear_controls.at("1234"));
  CHECK(&loaded.gear_controls_for("999") == &loaded.gear_controls);
  // A game's own choice wins field by field; an unknown name is dropped.
  CHECK(loaded.emulated_for("1234") == library::Settings::Emulated{"questpro", "touch"});
  CHECK(loaded.emulated_for("5678") == library::Settings::Emulated{"quest2", "touch_pro"});
  CHECK(loaded.emulated_for("999") == library::Settings::Emulated{"quest2", "touch"});
  std::map<std::string, std::string> env;
  for (const auto &[key, value] : library::launch_environment(loaded, "1234")) env[key] = value;
  CHECK(env["VENTURE_HEADSET"] == "questpro");
  CHECK(env["VENTURE_CONTROLLER"] == "touch");
  CHECK(env.contains("VENTURE_GEAR_VR_CONTROLS"));
}
TEST_CASE("The headset the Meta store is told is Quest 3 unless chosen, and loading settings applies it") {
  Profile profile;
  auto settings = library::Settings::load(profile.root);
  CHECK(settings.store_headset.empty());
  CHECK(meta::store_headset() == "EUREKA");
  settings.store_headset = "PANTHER";
  settings.save(profile.root);
  CHECK(library::Settings::load(profile.root).store_headset == "PANTHER");
  CHECK(meta::store_headset() == "PANTHER");
  paths::atomic_write(profile.root / "settings.json", Json{{"storeHeadset", "VISOR"}}.dump());
  CHECK(library::Settings::load(profile.root).store_headset.empty());
  CHECK(meta::store_headset() == "EUREKA");
}
TEST_CASE("Color key passthrough is off unless chosen and keeps a valid key color") {
  Profile profile;
  auto loaded = library::Settings::load(profile.root);
  CHECK_FALSE(loaded.color_key);
  CHECK(loaded.key_color == "FF00FF");
  paths::atomic_write(profile.root / "settings.json",
                      Json{{"passthroughColorKey", true}, {"passthroughKeyColor", "#00ff00"}}.dump());
  loaded = library::Settings::load(profile.root);
  CHECK(loaded.color_key);
  CHECK(loaded.key_color == "00ff00");
  for (const auto& bad : {Json("00ff0"), Json("GG0000"), Json(12), Json(nullptr)}) {
    paths::atomic_write(profile.root / "settings.json", Json{{"passthroughKeyColor", bad}}.dump());
    CHECK(library::Settings::load(profile.root).key_color == "FF00FF");
  }
  auto settings = library::Settings::defaults(profile.root);
  settings.color_key = true;
  settings.key_color = "0000FF";
  settings.save(profile.root);
  loaded = library::Settings::load(profile.root);
  CHECK(loaded.color_key);
  CHECK(loaded.key_color == "0000FF");
  CHECK(loaded.passthrough);
}
TEST_CASE("Color key values parse as six hex digits only") {
  CHECK(environment::parse_color_key("FF00FF") == std::array<std::uint8_t, 3>{255, 0, 255});
  CHECK(environment::parse_color_key("#99007f") == std::array<std::uint8_t, 3>{153, 0, 127});
  for (const auto* bad : {"", "#", "FF00F", "FF00FF0", "FF00FG", " FF00FF"})
    CHECK_FALSE(environment::parse_color_key(bad));
}
TEST_CASE("Hidden library entries and Show hidden survive a settings round trip") {
  Profile profile;
  auto settings = library::Settings::load(profile.root);
  CHECK(settings.hidden.empty());
  CHECK_FALSE(settings.show_hidden);
  CHECK(settings.listed("1234567890"));
  settings.hidden = {"1234567890", "com.example.import", "2345678901@abc"};
  settings.steam_skip = {"1234567890"};
  settings.save(profile.root);
  auto loaded = library::Settings::load(profile.root);
  CHECK(loaded.hidden == settings.hidden);
  CHECK(loaded.steam_skip == settings.steam_skip);  // hiding and Steam are separate choices
  CHECK_FALSE(loaded.show_hidden);
  CHECK_FALSE(loaded.listed("1234567890"));
  CHECK(loaded.listed("3456789012"));
  loaded.show_hidden = true;
  loaded.save(profile.root);
  loaded = library::Settings::load(profile.root);
  CHECK(loaded.show_hidden);
  CHECK(loaded.listed("1234567890"));
  // Malformed entries are dropped, not fatal.
  paths::atomic_write(profile.root / "settings.json",
                      Json{{"hiddenGames", Json::array({"1234567890", 5, "", std::string(65, '1'), nullptr})},
                           {"showHiddenGames", "yes"}}
                          .dump());
  loaded = library::Settings::load(profile.root);
  CHECK(loaded.hidden == std::set<std::string>{"1234567890"});
  CHECK_FALSE(loaded.show_hidden);
}
TEST_CASE("Sidebar collapsed state survives a settings round trip") {
  Profile profile;
  auto settings = library::Settings::load(profile.root);
  CHECK_FALSE(settings.sidebar_collapsed);
  settings.sidebar_collapsed = true;
  settings.save(profile.root);
  CHECK(library::Settings::load(profile.root).sidebar_collapsed);
  settings.sidebar_collapsed = false;
  settings.save(profile.root);
  CHECK_FALSE(library::Settings::load(profile.root).sidebar_collapsed);
}
TEST_CASE("A shared PC folder follows just its library entry until revoked") {
  Profile profile;
  auto settings = library::Settings::load(profile.root);
  const auto folder = paths::utf8(profile.root / "3D Movies");
  settings.shared_folders["player"] = folder;
  settings.shared_folders["invalid"] = "../outside";
  settings.shared_folders["drive"] = paths::utf8(profile.root.root_path());
  settings.save(profile.root);
  auto loaded = library::Settings::load(profile.root);
  REQUIRE(loaded.shared_folders.size() == 1);
  auto share = [&](std::string_view id) {
    for (const auto &[key, value] : library::launch_environment(loaded, id))
      if (key == "VENTURE_SHARED_FOLDER") return value;
    return std::string("missing");
  };
  CHECK(share("player") == folder);
  CHECK(share("other").empty());
  loaded.shared_folders.clear();
  loaded.save(profile.root);
  loaded = library::Settings::load(profile.root);
  CHECK(share("player").empty());
}
TEST_CASE("Pinned game updates survive a settings round trip") {
  Profile profile;
  auto settings = library::Settings::load(profile.root);
  CHECK(settings.pinned_updates.empty());
  settings.pinned_updates = {"26291709480509388", "2448060205267927"};
  settings.save(profile.root);
  const auto loaded = library::Settings::load(profile.root);
  CHECK(loaded.pinned_updates == std::set<std::string>{"26291709480509388", "2448060205267927"});
}
TEST_CASE("Meta Store developer posts parse from storefront HTML and GraphQL responses") {
  const std::string html = R"({"label":"MDCAppStoreV2ParityAppDevposts_app","data":{"id":"26291709480509388",)"
                           R"("grouping":{"posts":{"count_up_to":3,"nodes":[)"
                           R"({"id":"1125297213670110","title":"Patch 2","publish_time":1795554000,)"
                           R"("tile_landscape_image":{"uri":"https://scontent-dfw5-1.oculuscdn.com/v/t64/a.webp"}},)"
                           R"({"id":"1291259603205685","title":"Update 1","publish_time":1796332500,)"
                           R"("tile_landscape_image":{"uri":"https://scontent-dfw6-1.oculuscdn.com/v/t64/b.webp"}})"
                           R"(]}}})";
  const auto posts = meta::parse_developer_posts_from_page(html);
  REQUIRE(posts.size() == 2);
  CHECK(posts[0].id == "1291259603205685");
  CHECK(posts[0].title == "Update 1");
  CHECK(posts[0].publish_time == 1796332500);
  CHECK(posts[0].url() == "https://www.meta.com/experiences/app/developer-post/1291259603205685/");
  CHECK(posts[1].id == "1125297213670110");

  const Json reply = Json::parse(R"({
    "data": {
      "post": {
        "id": "1291259603205685",
        "title": "H3VR2 - Update 1 is now LIVE!!!",
        "publish_time": 1796332500,
        "body_text_with_markdown": "Greetings!\n\n- New gun\n- Economy rebalance",
        "organization": { "builder_profile": { "name": "RUST LTD." } }
      }
    }
  })");
  const auto full = meta::parse_developer_post_response(reply);
  CHECK(full.id == "1291259603205685");
  CHECK(full.author == "RUST LTD.");
  CHECK(full.body_markdown.find("New gun") != std::string::npos);
}
TEST_CASE("SteamVR runtime manifests are recognised by path, link or contents") {
  CHECK(environment::steamvr_manifest("/home/u/.local/share/Steam/steamapps/common/SteamVR/steamxr_linux64.json", ""));
  CHECK(environment::steamvr_manifest("/home/u/.config/openxr/1/active_runtime.json /x/SteamVR/steamxr_linux64.json", ""));
  CHECK(environment::steamvr_manifest("/tmp/active_runtime.json",
                                      R"({"runtime":{"library_path":"../bin/linux64/vrclient.so","name":"SteamVR"}})"));
  CHECK_FALSE(environment::steamvr_manifest("/usr/share/openxr/1/openxr_monado.json",
                                            R"({"runtime":{"library_path":"../../../lib/libopenxr_monado.so"}})"));
  CHECK_FALSE(environment::steamvr_manifest("/home/u/.config/openxr/1/active_runtime.json",
                                            R"({"runtime":{"name":"WiVRn","library_path":"libopenxr_wivrn.so"}})"));
}
TEST_CASE("A runtime manifest's library resolves beside the manifest") {
  const std::string manifest = "/nonexistent/SteamVR/steamxr_linux64.json";
  CHECK(environment::steamvr_library(manifest, R"({"runtime":{"library_path" : "bin/linux64/vrclient.so"}})") ==
        "/nonexistent/SteamVR/bin/linux64/vrclient.so");
  CHECK(environment::steamvr_library(manifest, R"({"runtime":{"library_path":"/opt/x/libxr.so"}})") ==
        "/opt/x/libxr.so");
  CHECK(environment::steamvr_library(manifest, R"({"runtime":{"name":"none"}})").empty());
}
