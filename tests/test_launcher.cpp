#include "common/standalone.h"
#include "common/environment.h"
#include "common/first_launch.h"
#include "launcher/exit_report.h"
#include "launcher/debug_report.h"
#include "launcher/drives.h"
#include "launcher/updater.h"
#include "common/library/library.h"
#include "common/library/save_import.h"
#include "common/library/trial.h"
#include "common/meta/accounts.h"
#include "common/download/manager.h"
#include "launcher/options.h"
#include "http_loopback.h"
#include "common/meta/auth.h"
#include "common/meta/store.h"
#include "common/process.h"
#include "common/secret_store.h"
#include "common/openxr_layers.h"
#include "common/injected_modules.h"
#include "common/log.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <doctest/doctest.h>
#include <format>
#include <fstream>
#include <thread>

#include "async_wait.h"

using namespace venture;
namespace {
Json title(std::string id = "123456") {
  return {{"id", id},
          {"display_name", "Test Quest game"},
          {"platform", "ANDROID_6DOF"}};
}
Json library_response(Json list, bool terminal = true) {
  return {{"data",
           {{"viewer",
             {{"user",
               {{"id", "777777"},
                {"alias", "Fixture user"},
                {"active_entitlements",
                 {{"nodes", list},
                  {"page_info", {{"has_next_page", !terminal}}}}}}}}}}}};
}
Json binary() {
  return parse_json(
      R"({"id":"456789","package_name":"com.example.game","version":"1.2","version_code":12,"platform":"ANDROID_6DOF","size":4,"obb_binary":{"id":"111111","file_name":"main.12.com.example.game.obb","size":3},"asset_files":{"nodes":[{"id":"222222","file_name":"required.dat","size":2,"is_required":true},{"id":"333333","file_name":"optional.dat","size":1,"is_required":false},{"id":"444444","file_name":"paid.dat","size":1,"iap_item":{"id":"999999"}}],"count":3}})");
}
struct Directory {
  fs::path root =
      paths::executable().parent_path() / "test-artifacts" /
      ("launcher-" +
       std::to_string(
           std::chrono::steady_clock::now().time_since_epoch().count()));
  Directory() { fs::create_directories(root); }
  ~Directory() {
    auto base = paths::executable().parent_path() / "test-artifacts";
    if (paths::within(base, root)) {
      std::error_code ec;
      fs::remove_all(root, ec);
    }
  }
};
} // namespace
TEST_CASE("idle preparation refreshes only recent played versions with stale code") {
  Directory temp;
  const auto runtime = temp.root / "runtime", plan = temp.root / "plan.json", cache = temp.root / "cache";
  paths::atomic_write(runtime, "build 1");
  paths::atomic_write(plan, "{}");
  constexpr uint64_t now = 1800000000;
  const auto rank = [&](uint64_t recent) { return first_launch::pending_priority(cache, plan, recent, now); };
  const auto state = [&] { return first_launch::stamp_state(cache, runtime); };
  CHECK(rank(0) == first_launch::kInstall);
  fs::last_write_time(plan, fs::file_time_type::clock::now() - std::chrono::days(15));
  CHECK(rank(0) == 0);
  fs::create_directories(cache);
  CHECK(rank(now) == 0);
  const auto stamp = [&](bool complete, bool refresh) {
    paths::atomic_write(cache / "prepared.json",
                        Json{{"runtime", first_launch::runtime_identity(runtime)}, {"complete", complete},
                             {"refresh", refresh}}.dump());
  };
  stamp(false, false);
  CHECK(state() == first_launch::State::started);
  fs::create_directories(cache / "jit-block-lists");
  stamp(true, false);
  CHECK(state() == first_launch::State::complete);
  paths::atomic_write(runtime, "new build");
  CHECK(state() == first_launch::State::none);
  CHECK(rank(now) > rank(now - 60));
  CHECK(rank(now - 60) > 0);
  CHECK(rank(0) == 0);
  CHECK(rank(now - 14 * 86400) == 0);
  CHECK(rank(now + 1) == 0);
  stamp(false, true);
  CHECK(state() == first_launch::State::refreshing);
  CHECK(rank(now) == now);
  CHECK(rank(0) == 0);
  stamp(true, true);
  CHECK(state() == first_launch::State::complete);
}

TEST_CASE("native SSO callbacks bind to one challenge and reject duplicate "
          "parameters") {
  auto q = "?token=" + meta::sha256("fixture challenge").substr(0, 16) +
           "&blob=fixture%2Bblob";
  CHECK(meta::validate_callback("oculus://success" + q, "fixture challenge") ==
        "fixture+blob");
  CHECK(meta::validate_callback("oculus-client://success" + q,
                                "fixture challenge") == "fixture+blob");
  CHECK_THROWS(
      meta::validate_callback("https://meta.com/" + q, "fixture challenge"));
  CHECK_THROWS(
      meta::validate_callback("oculus://success" + q, "another challenge"));
  CHECK_THROWS(meta::validate_callback(
      "oculus://success" + q + "&token=duplicate", "fixture challenge"));
  CHECK_THROWS(meta::validate_callback(
      "oculus://success" + q + "&blob=duplicate", "fixture challenge"));
  CHECK_THROWS(meta::validate_callback("oculus://success?token=short&blob=x",
                                       "fixture challenge"));
  CHECK_THROWS(meta::validate_callback(
      "oculus://success?token=" + meta::sha256("x").substr(0, 16) + "&blob=",
      "x"));
}
TEST_CASE("auth navigation accepts only HTTPS Meta domain boundaries") {
  for (auto url : {"https://auth.meta.com/native_sso/confirm",
                   "https://facebook.com/", "https://m.facebook.com/login",
                   "https://www.oculus.com/", "https://instagram.com/"})
    CHECK(meta::auth_navigation_allowed(url));
  for (auto url : {"http://meta.com/", "https://meta.com.evil.test/",
                   "https://notmeta.com/", "https://meta.com@evil.test/",
                   "https://user@meta.com/", "file:///test",
                   "https://meta.com:444/", "javascript:alert(1)"})
    CHECK_FALSE(meta::auth_navigation_allowed(url));
  CHECK(meta::auth_navigation_allowed("https://www.fbsbx.com/captcha/recaptcha/iframe/"));
}
TEST_CASE("entitlements support nodes and edges while retaining completeness") {
  auto j = library_response(Json::array({Json{{"item", title()}}}));
  auto s = meta::parse_library(j);
  REQUIRE(s.games.size() == 1);
  CHECK(s.games[0].owned);
  CHECK(s.complete);
  CHECK(s.account_id == "777777");
  auto &c = j["data"]["viewer"]["user"]["active_entitlements"];
  c.erase("nodes");
  c["edges"] = Json::array({Json{{"node", {{"item", title()}}}}});
  CHECK(meta::parse_library(j).games.size() == 1);
  c.erase("page_info");
  CHECK_FALSE(meta::parse_library(j).complete);
  c["page_info"] = {{"has_next_page", true}};
  CHECK_FALSE(meta::parse_library(j).complete);
  c["page_info"] = {{"has_next_page", "false"}};
  CHECK_THROWS(meta::parse_library(j));
}
TEST_CASE("large libraries retain the first listing per owned game and installed variants") {
  meta::AccountIndex accounts;
  accounts.accounts.emplace_back().account_id = "current";
  std::vector<meta::Game> games;
  for (int i = 0; i < 537; ++i) {
    auto& g = games.emplace_back();
    g.id = std::to_string(100000 + i);
    g.name = "Game " + std::to_string(i);
    g.owned = true;
    g.ownership_account = "current";
  }
  games.front().ownership_account = "removed";
  games.push_back(games.front());
  games.back().ownership_account = "current";
  games.back().name = "Duplicate";
  games[1].system = games[2].system = true;
  games[3].ownership_account = "removed";
  games[4].owned = false;

  library::Install system, pinned, linked;
  system.plan.app_id = "100002";
  pinned.plan.app_id = "100000";
  pinned.plan.pinned = true;
  pinned.plan.binary_id = "123456";
  pinned.plan.version = "v1";
  linked.plan.app_id = "com.example.import";
  linked.plan.store_app_id = "100004";
  const auto visible = library::visible_games(games, accounts, {system, pinned, linked});
  REQUIRE(visible.size() == 536);
  CHECK(visible[0].name == "Game 0");
  CHECK(visible[1].id == "100002");
  CHECK(visible[2].id == "100005");
  CHECK(visible[533].id == "100536");
  CHECK(visible[534].id == pinned.id());
  CHECK(visible[534].name == "Game 0 (v1)");
  CHECK_FALSE(visible[534].owned);
  CHECK(visible.back().id == linked.id());
  CHECK(visible.back().name == "Game 4");
  CHECK_FALSE(visible.back().owned);
}

TEST_CASE("library update badges prefer live details and skip incomplete or versioned installs") {
  library::Install install;
  install.plan.version_code = "20";
  install.plan.binary_id = "100000";
  install.complete = true;
  CHECK(library::newer_build(install, nullptr, 21));
  CHECK_FALSE(library::newer_build(install, nullptr, 20));
  meta::Details details;
  details.version_code = "19";
  details.live_id = "200000";
  CHECK_FALSE(library::newer_build(install, &details, 21));
  details.version_code = "22";
  CHECK(library::newer_build(install, &details, 19));
  install.plan.version_code.clear();
  CHECK_FALSE(library::newer_build(install, nullptr, 21));
  CHECK(library::newer_build(install, &details, 0));
  details.live_id = install.plan.binary_id;
  CHECK_FALSE(library::newer_build(install, &details, 0));
  install.plan.version_code = "20";
  install.plan.pinned = true;
  CHECK_FALSE(library::newer_build(install, &details, 21));
  install.plan.pinned = false;
  install.complete = false;
  CHECK_FALSE(library::newer_build(install, nullptr, 21));
}

TEST_CASE("the library lists Gear VR and Go apps, never Rift ones") {
  auto gear = Json{{"id", "1091161604315290"}, {"display_name", "Gear"}, {"platform", "ANDROID"},
                   {"latest_supported_binary", {{"__typename", "AndroidBinary"}, {"package_name", "com.example.gear"}, {"id", "1172913769473406"}}}};
  auto go = Json{{"id", "929143807179080"}, {"display_name", "Go"}, {"platform", "ANDROID_3DOF"}};
  auto rift = Json{{"id", "1368187813209608"}, {"display_name", "Rift"}, {"platform", "PC"},
                   {"latest_supported_binary", {{"__typename", "PCBinary"}}}};
  auto s = meta::parse_library(library_response(Json::array({Json{{"item", gear}}, Json{{"item", go}}, Json{{"item", rift}}})));
  REQUIRE(s.games.size() == 2);
  CHECK(s.games[0].package == "com.example.gear");
  CHECK(s.games[0].live_id == "1172913769473406");
  CHECK(s.games[1].id == "929143807179080");
  CHECK(s.complete);
}
TEST_CASE("malformed entitlements reject the whole snapshot") {
  for (auto items :
       {Json::array({Json{{"item", {{"id", "bad"}}}}}),
        Json::array({Json{{"missing", "item"}}}), Json::array({nullptr})})
    CHECK_THROWS(meta::parse_library(library_response(items)));
  CHECK_THROWS(meta::parse_library(Json::object()));
  auto j = library_response(Json::array());
  j["data"]["viewer"]["user"]["active_entitlements"] = {
      {"edges", Json::array({Json{{"node", nullptr}}})}};
  CHECK_THROWS(meta::parse_library(j));
}
TEST_CASE("the library listing's latest build is kept for update badges") {
  auto item = title();
  item["latest_supported_binary"] = Json{{"__typename", "AndroidBinary"}, {"id", "456789"}, {"version_code", 34060}};
  auto g = meta::card(item);
  CHECK(g.live_id == "456789");
  CHECK(g.live_version_code == "34060");
  item["latest_supported_binary"] = Json{{"__typename", "PCBinary"}, {"id", "456789"}, {"version_code", 12}};
  CHECK(meta::card(item).live_version_code.empty());
  CHECK(meta::card(title()).live_id.empty());

  // A snapshot without them keeps what the cache knew; the cache keeps them.
  g.owned = true;
  g.ownership_account = "777777";
  std::vector<meta::Game> games{g};
  meta::Snapshot s;
  s.account_id = "777777";
  auto bare = meta::card(title());
  bare.owned = true;
  s.games = {bare};
  library::merge(games, s, "777777");
  CHECK(games[0].live_version_code == "34060");
  Directory dir;
  library::save(dir.root / "library.json", games);
  auto loaded = library::load(dir.root / "library.json");
  REQUIRE(loaded.size() == 1);
  CHECK(loaded[0].live_id == "456789");
  CHECK(loaded[0].live_version_code == "34060");
}
TEST_CASE("library reconciliation is conservative and account scoped") {
  auto g = meta::card(title());
  g.owned = true;
  g.ownership_account = "777777";
  g.recent = 123;
  g.image = "https://meta.com/cover";
  std::vector<meta::Game> games{g};
  meta::Snapshot s;
  s.account_id = "777777";
  s.complete = false;
  library::merge(games, s, "777777");
  CHECK(games[0].owned);
  s.complete = true;
  library::merge(games, s, "777777");
  CHECK_FALSE(games[0].owned);
  g.owned = true;
  s.games = {g};
  library::merge(games, s, "777777");
  CHECK(games[0].owned);
  CHECK(games[0].recent == 123);
  CHECK_THROWS(library::merge(games, s, "888888"));
  s.account_id = "888888";
  s.games.clear();
  library::merge(games, s, "888888");
  CHECK(games[0].owned);
  s.account_id.clear();
  library::merge(games, s, "777777");
  CHECK(games[0].owned);
}
TEST_CASE("unsafe or incomplete plans cannot start an installation") {
  auto b = binary();
  b["asset_files"]["count"] = 9;
  CHECK_THROWS(meta::build_plan("123456", b));
  b = binary();
  b["asset_files"]["nodes"][0]["file_name"] = "../escape";
  CHECK_THROWS(meta::build_plan("123456", b));
  b = binary();
  b["package_name"] = "../../escape";
  CHECK_THROWS(meta::build_plan("123456", b));
  b = binary();
  b["binary_application"] = {{"id", "888888"}};
  CHECK_THROWS(meta::build_plan("123456", b));
  b = binary();
  b["size"] = nullptr;
  CHECK_THROWS(meta::build_plan("123456", b));
  b = binary();
  b["uri"] = "https://evil.test/apk";
  CHECK_THROWS(meta::build_plan("123456", b));
  b = binary();
  b["platform"] = "PC";
  CHECK_THROWS(meta::build_plan("123456", b));
}

TEST_CASE("binary metadata fallback posts the official APK and OBB query over loopback") {
  test::Server server;
  auto item = title(); item["latest_supported_binary"] = Json{{"id", "456789"}, {"version", "1.2"}};
  server.push(Json{{"data", {{"item", item}}}}.dump());
  for (int attempt = 0; attempt < 3; ++attempt) server.push("{}", 500);
  auto apk = binary(); apk.erase("asset_files"); apk["__typename"] = "AndroidBinary";
  apk["obb_binary"] = {{"id", "111111"}};
  server.push(Json{{"data", {{"metadata", apk}}}}.dump());
  auto obb = binary()["obb_binary"]; obb["__typename"] = "OBBBinary";
  server.push(Json{{"data", {{"metadata", obb}}}}.dump());
  Json assets{{"count", 1}, {"page_info", {{"has_next_page", false}}},
              {"nodes", Json::array({{{"id", "222222"}, {"file_name", "puzzle.pak"}, {"size", 5}}})}};
  server.push(Json{{"data", {{"node", {{"id", "456789"}, {"asset_files", assets}}}}}}.dump());
  meta::Store store("fixture", {}, [&](std::string_view, const http::Fields& fields) {
    auto reply = http::post_loopback(server.port, "/graphql", fields);
    if (reply.status != 200) throw meta::RequestError(reply.status, "Fixture HTTP error");
    return parse_json(reply.body);
  });
  auto plan = store.details("123456").plan;
  REQUIRE(plan.files.size() == 3);
  CHECK(plan.size() == 7); // optional assets are not part of the base install
  CHECK(plan.version == "1.2");
  CHECK(plan.files[0].kind == "apk"); CHECK(plan.files[1].kind == "obb");
  // The reduced asset list still names every downloadable asset.
  CHECK(plan.files[2].kind == "asset"); CHECK(plan.files[2].name == "puzzle.pak");
  // The reduced catalog is marked, and the marker survives plan.json.
  CHECK(plan.json()["assetCatalog"] == "unavailable");
  CHECK(meta::parse_plan(plan.json()).json()["assetCatalog"] == "unavailable");
  auto requests = server.requests(); REQUIRE(requests.size() == 7);
  for (std::size_t i = 1; i < 7; ++i) {
    auto fields = http::query(requests[i].substr(requests[i].find("\r\n\r\n") + 4));
    std::map<std::string, std::string> values(fields.begin(), fields.end());
    CHECK(values["doc_id"] == (i < 4 ? "4734929166632773" : i < 6 ? "9973165429396704" : "24072064135771905"));
    if (i == 6)
      CHECK(parse_json(values["variables"]) == Json{{"binaryID", "456789"}});
    else if (i >= 4)
      CHECK(parse_json(values["variables"]) == Json{{"binary_id", i == 4 ? "456789" : "111111"}});
  }
}

TEST_CASE("reduced asset list names files through the delivery server and drops unusable names") {
  std::atomic<int> exchanges = 0;
  meta::Store store(
      "fixture", {},
      [&](std::string_view url, const http::Fields& fields) -> Json {
        if (http::parse_url(url).path == "/authenticate_application") {
          ++exchanges;
          return Json{{"access_token", "fixture-delivery"}};
        }
        std::map<std::string, std::string> values(fields.begin(), fields.end());
        if (values["doc_id"] == "6549406941839522") {
          auto item = title(); item["latest_supported_binary"] = Json{{"id", "456789"}, {"version", "1.2"}};
          return Json{{"data", {{"item", item}}}};
        }
        if (values["doc_id"] == "4734929166632773") throw meta::RequestError(500, "Fixture error");
        if (values["doc_id"] == "9973165429396704") {
          auto apk = binary(); apk.erase("asset_files"); apk.erase("obb_binary");
          apk["__typename"] = "AndroidBinary";
          return Json{{"data", {{"metadata", apk}}}};
        }
        REQUIRE(values["doc_id"] == "24072064135771905");
        Json nodes = Json::array({{{"id", "300001"}, {"size", 5}}, {{"id", "300002"}, {"size", 6}},
                                  {{"id", "300003"}, {"file_name", "A.PAK"}, {"size", 7}}});
        return Json{{"data", {{"node", {{"id", "456789"}, {"asset_files",
                    {{"count", 3}, {"page_info", {{"has_next_page", false}}}, {"nodes", nodes}}}}}}}};
      },
      {}, {},
      [](std::string_view url) -> std::string {
        CHECK(url.ends_with("access_token=fixture-delivery"));
        return url.find("id=300001") != url.npos ? "a.pak" : "../escape.pak";
      });
  auto plan = store.details("123456").plan;
  CHECK(exchanges == 1);
  CHECK_FALSE(plan.assets_complete);
  std::vector<std::string> assets;
  for (auto& f : plan.files)
    if (f.kind == "asset") assets.push_back(f.name);
  // The unsafe name and the case-insensitive duplicate are left out.
  CHECK(assets == std::vector<std::string>{"a.pak"});
}

TEST_CASE("a reduced catalog replaces only a reduced catalog with no more assets") {
  auto plan = [](bool complete, int assets) {
    meta::Plan p; p.assets_complete = complete;
    for (int i = 0; i < assets; ++i) { meta::File f; f.kind = "asset"; p.files.push_back(f); }
    return p;
  };
  CHECK(meta::catalog_replaces(plan(true, 0), plan(true, 5)));
  CHECK_FALSE(meta::catalog_replaces(plan(false, 9), plan(true, 1)));
  CHECK(meta::catalog_replaces(plan(false, 2), plan(false, 2)));
  CHECK_FALSE(meta::catalog_replaces(plan(false, 1), plan(false, 2)));
}

TEST_CASE("binary metadata fallback is bounded and never handles authorization or malformed replies") {
  for (auto status : {401, 403, 429, 500}) {
    unsigned calls = 0;
    meta::Store store("fixture", {}, [&](std::string_view, const http::Fields& fields) -> Json {
      ++calls;
      std::map<std::string, std::string> values(fields.begin(), fields.end());
      if (values["doc_id"] == "6549406941839522") {
        auto item = title(); item["latest_supported_binary"] = binary();
        return Json{{"data", {{"item", item}}}};
      }
      throw meta::RequestError(status, "Fixture error");
    });
    CHECK_THROWS(store.details("123456"));
    CHECK(calls == (status == 500 ? 5 : 2));
  }
  auto b = binary(); b["asset_files"]["nodes"][0].erase("is_required");
  auto plan = meta::build_plan("123456", b);
  CHECK_FALSE(plan.files[2].base());
  CHECK(plan.size() == 7);
}

TEST_CASE(
    "delivery exchanges once and never replaces the library access token") {
  int exchanges = 0;
  meta::Store store(
      "fixture-profile", {},
      [&](std::string_view url, const http::Fields &fields) {
        if (http::parse_url(url).path == "/authenticate_application") {
          ++exchanges;
          auto args = http::query(http::parse_url(url).query);
          std::map<std::string, std::string> values(args.begin(), args.end());
          CHECK(values["app_id"] == "1481000308606657");
          CHECK(values["access_token"] == "fixture-profile");
          return Json{{"access_token", "fixture-delivery"}};
        }
        std::map<std::string, std::string> values(fields.begin(), fields.end());
        CHECK(values["access_token"] == "fixture-profile");
        return library_response(Json::array());
      });
  meta::File file{"123456", "test.apk", {}, "apk", 4};
  CHECK(store.download_url(file).ends_with("access_token=fixture-delivery"));
  CHECK(store.download_url(file).ends_with("access_token=fixture-delivery"));
  CHECK(exchanges == 1);
  CHECK(store.library().games.empty());
}

TEST_CASE("sign-in identity comes from the account alone, and a failing library is retried, then explained") {
  meta::Store who("fixture", {}, [&](std::string_view url, const http::Fields& fields) -> Json {
    CHECK(http::parse_url(url).path == "/me");
    std::map<std::string, std::string> values(fields.begin(), fields.end());
    CHECK(values["method"] == "GET");
    CHECK(values["fields"] == "id,alias,display_name");
    return Json{{"id", "123456789"}, {"display_name", "Fixture Name"}};
  });
  auto identity = who.identity();
  CHECK(identity.account_id == "123456789");
  CHECK(identity.alias == "Fixture Name");
  meta::Store bad("fixture", {}, [](std::string_view, const http::Fields&) -> Json { return Json{{"id", "x1"}}; });
  CHECK_THROWS(bad.identity());

  for (auto status : {401, 500}) {
    unsigned calls = 0;
    meta::Store store("fixture", {}, [&](std::string_view, const http::Fields&) -> Json {
      ++calls;
      throw meta::RequestError(status, "Meta graphql failed (HTTP " + std::to_string(status) +
                                           " code 1). Try signing in again.");
    });
    try {
      store.library();
      FAIL("library() should throw");
    } catch (const meta::RequestError& e) {
      CHECK(e.status == status);
      if (status == 500) CHECK(std::string(e.what()).find("Refresh") != std::string::npos);
    }
    // A 500 also tries the headset's library, which fails here too.
    CHECK(calls == (status == 500 ? 4 : 1));
  }
}

TEST_CASE("a library Meta keeps failing is listed a page at a time from the headset's library") {
  auto entitlement = [](std::string id, std::string package, bool restricted = false) {
    return Json{{"node",
                 {{"item",
                   {{"id", id},
                    {"display_name", "Game " + id},
                    {"platform", "ANDROID_6DOF"},
                    {"package_name", package},
                    {"uninstall_restricted", restricted},
                    {"latest_supported_binary", {{"__typename", "AndroidBinary"}, {"id", "9" + id}}}}}}}};
  };
  std::vector<std::string> cursors;
  meta::Store store("fixture", {}, [&](std::string_view url, const http::Fields& fields) -> Json {
    std::map<std::string, std::string> f(fields.begin(), fields.end());
    if (http::parse_url(url).path == "/me") return Json{{"id", "777777"}, {"alias", "fixture"}};
    if (f["doc_id"] == "4850747515044496") throw meta::RequestError(500, "Meta graphql failed (HTTP 500 code 1).");
    CHECK(f["client_doc_id"] == "412097616712440770934752951129");
    auto vars = parse_json(f["variables"]);
    auto cursor = vars["cursorID"].is_null() ? std::string() : vars["cursorID"].get<std::string>();
    cursors.push_back(cursor);
    Json edges = cursor.empty() ? Json::array({entitlement("123456", "com.example.one"),
                                               entitlement("234567", "com.oculus.shell", true)})
                                : Json::array({entitlement("345678", "com.example.two"), entitlement("123456", "com.example.one")});
    return Json{{"data",
                 {{"entitlements",
                   {{"active_android_entitlements",
                     {{"edges", edges},
                      {"page_info", {{"has_next_page", cursor.empty()}, {"end_cursor", cursor.empty() ? "page2" : "page3"}}}}}}}}}};
  });
  auto snapshot = store.library();
  CHECK(cursors == std::vector<std::string>{"", "page2"});
  CHECK(snapshot.complete);
  CHECK(snapshot.account_id == "777777");
  REQUIRE(snapshot.games.size() == 3);
  CHECK(snapshot.games[0].id == "123456");
  CHECK(snapshot.games[0].package == "com.example.one");
  CHECK(snapshot.games[0].owned);
  CHECK(snapshot.games[1].system);
  CHECK(snapshot.games[2].id == "345678");
}

TEST_CASE("free trials come from the headset's library and end as a Quest ends them") {
  // The library query has no trial grants; the headset's lists them with each
  // app's allowed play time.
  unsigned headset_queries = 0;
  meta::Store store("fixture", {}, [&](std::string_view url, const http::Fields& fields) -> Json {
    std::map<std::string, std::string> f(fields.begin(), fields.end());
    if (http::parse_url(url).path == "/me") return Json{{"id", "777777"}, {"alias", "fixture"}};
    if (f["doc_id"] == "4850747515044496")
      return library_response(Json::array({Json{{"item", title("123456")}}, Json{{"item", title("234567")}}}));
    CHECK(f["client_doc_id"] == "412097616712440770934752951129");
    CHECK(parse_json(f["variables"])["fetchAchievementBasedTrialInfo"] == true);
    ++headset_queries;
    auto node = [](std::string id, Json extra, Json item_extra) {
      Json item{{"id", id}, {"display_name", "Game " + id}, {"platform", "ANDROID_6DOF"},
                {"package_name", "com.example.g" + id}};
      item.update(item_extra);
      Json n{{"item", item}};
      n.update(extra);
      return Json{{"node", n}};
    };
    Json edges = Json::array({node("123456", {{"grant_reason", "TRIAL_OFFER"}, {"expiration_time", 1900000000}},
                                   {{"allowed_play_time", 1800}}),
                              node("234567", {{"grant_reason", "PAID_OFFER"}}, Json::object())});
    return Json{{"data",
                 {{"entitlements",
                   {{"active_android_entitlements",
                     {{"edges", edges}, {"page_info", {{"has_next_page", false}}}}}}}}}};
  });
  auto snapshot = store.library();
  CHECK(headset_queries == 1);
  CHECK(snapshot.trials_known);
  REQUIRE(snapshot.games.size() == 2);
  const auto trial = std::ranges::find(snapshot.games, std::string("123456"), &meta::Game::id);
  const auto bought = std::ranges::find(snapshot.games, std::string("234567"), &meta::Game::id);
  REQUIRE(trial != snapshot.games.end());
  REQUIRE(bought != snapshot.games.end());
  CHECK(trial->trial_seconds == 1800);
  CHECK(trial->trial_expires == 1900000000);
  CHECK(bought->trial_seconds == 0);

  // library.json keeps them, and a listing without trial grants keeps the known ones.
  Directory d;
  std::vector<meta::Game> games;
  library::merge(games, snapshot, "777777");
  library::save(d.root / "library.json", games);
  games = library::load(d.root / "library.json");
  auto saved = std::ranges::find(games, std::string("123456"), &meta::Game::id);
  REQUIRE(saved != games.end());
  CHECK(saved->trial_seconds == 1800);
  auto unknown = snapshot;
  for (auto& g : unknown.games) g.trial_seconds = 0, g.trial_expires = 0;
  unknown.trials_known = false;
  library::merge(games, unknown, "777777");
  CHECK(std::ranges::find(games, std::string("123456"), &meta::Game::id)->trial_seconds == 1800);
  // Bought since: Meta lists it without a trial.
  unknown.trials_known = true;
  library::merge(games, unknown, "777777");
  CHECK(std::ranges::find(games, std::string("123456"), &meta::Game::id)->trial_seconds == 0);

  // A purchase on another account is played before a trial.
  meta::AccountIndex accounts;
  accounts.accounts = {meta::Account{}, meta::Account{}};
  accounts.accounts[0].key = "aaaaaaaaaaaa";
  accounts.accounts[0].account_id = "111";
  accounts.accounts[1].key = "bbbbbbbbbbbb";
  accounts.accounts[1].account_id = "222";
  auto held = meta::card(title("123456"));
  held.owned = true;
  held.ownership_account = "111";
  held.trial_seconds = 1800;
  auto purchase = held;
  purchase.ownership_account = "222";
  purchase.trial_seconds = 0;
  CHECK(library::owning_accounts({held, purchase}, accounts, "123456") ==
        std::vector<std::string>{"bbbbbbbbbbbb", "aaaaaaaaaaaa"});

  // The trial ends with its play time, 30 days after its first launch, or with Meta's grant.
  const std::uint64_t now = 1800000000;
  CHECK_FALSE(library::trial_status(purchase, {}, now).trial);
  auto fresh = library::trial_status(held, {}, now);
  CHECK(fresh.trial);
  CHECK_FALSE(fresh.ended);
  CHECK(fresh.seconds_left == 1800);
  CHECK(library::trial_status(held, {now - 60, 1799001}, now).seconds_left == 1);
  CHECK(library::trial_status(held, {now - 60, 1800000}, now).ended);
  CHECK(library::trial_status(held, {now - library::kTrialWindowSeconds, 0}, now).ended);
  held.trial_expires = now;
  CHECK(library::trial_status(held, {}, now).ended);

  const auto file = library::trial_file(d.root, "aaaaaaaaaaaa", "123456");
  CHECK(library::read_trial(file).started == 0);
  library::write_trial(file, {now, 4242});
  CHECK(library::read_trial(file).played_ms == 4242);
  CHECK(library::read_trial(file).started == now);
  CHECK_THROWS(library::trial_file(d.root, "../escape", "123456"));
  CHECK_THROWS(library::trial_file(d.root, "aaaaaaaaaaaa", "../1"));
}

TEST_CASE("plans reject collisions with manifests and partial files") {
  for (auto name :
       {"plan.json", "PLAN.JSON", "plan.json.tmp", "payload.part"}) {
    auto b = binary();
    b["asset_files"]["nodes"][0]["file_name"] = name;
    CHECK_THROWS(meta::build_plan("123456", b));
  }
  auto b = binary();
  auto duplicate = b["asset_files"]["nodes"][0];
  duplicate["id"] = "989898";
  b["asset_files"]["nodes"].push_back(duplicate);
  CHECK_THROWS(meta::build_plan("123456", b));
}
TEST_CASE("delivery token is restricted to exact securecdn binary endpoints") {
  auto url =
      http::with_delivery_token("https://securecdn-us.oculus.com/binaries/"
                                "download/?id=123456&access_token=old",
                                "fixture");
  CHECK(url == "https://securecdn-us.oculus.com/binaries/download/"
               "?id=123456&access_token=fixture");
  CHECK(http::with_delivery_token(
            "https://scontent.fbcdn.net/image?signature=sample", "fixture") ==
        "https://scontent.fbcdn.net/image?signature=sample");
  CHECK_FALSE(http::secure_binary(
      "https://securecdn.oculus.com.evil.test/binaries/download/"));
  CHECK_FALSE(http::secure_binary("https://securecdn.oculus.com/other/"));
  CHECK_THROWS(http::with_delivery_token(
      "http://securecdn.oculus.com/binaries/download/", "fixture"));
  CHECK_FALSE(http::allowed_delivery("https://user@meta.com/file"));
}
TEST_CASE("resume checks restart on 200 and validate range and total on 206") {
  auto fresh = http::check_range(200, 40, 100, "", 100);
  CHECK(fresh.offset == 0);
  CHECK(fresh.total == 100);
  auto resume = http::check_range(206, 40, 100, "bytes 40-99/100", 60);
  CHECK(resume.offset == 40);
  CHECK(resume.total == 100);
  const auto slice = http::check_range(206, 10000000, 0, "bytes 10000000-10008191/186252107", 8192);
  CHECK(slice.offset == 10000000);
  CHECK(slice.total == 186252107);
  CHECK_THROWS(http::check_range(206, 10000000, 0, "bytes 0-8191/186252107", 8192));
  CHECK_THROWS(http::check_range(206, 10000000, 0, "", 8192));
  CHECK_THROWS(http::check_range(206, 40, 100, "bytes 0-99/100", 100));
  CHECK_THROWS(http::check_range(206, 40, 100, "bytes 40-99/101", 60));
  CHECK_THROWS(http::check_range(206, 40, 100, "bytes 40-99/100", 59));
  CHECK_THROWS(http::check_range(206, 40, 100, "bytes */100", 0));
  CHECK_THROWS(http::check_range(416, 40, 100, "bytes */100", 0));
  CHECK_THROWS(http::check_range(403, 0, 100, "", 0));
  // Meta refuses a headset-granted copy with 404; signing in again would not help.
  CHECK(http::refusal(404).find("came with the headset") != std::string::npos);
  CHECK(http::refusal(404).find("Sign in again") == std::string::npos);
  CHECK(http::refusal(401).find("Sign in again") != std::string::npos);
  CHECK(http::refusal(429).find("Sign in again") == std::string::npos);
  // A 404 from Venture's releases (the 2D component of a diagnostic build) is not Meta's refusal.
  CHECK(http::refusal(404, false).find("Meta") == std::string::npos);
}
TEST_CASE("cross platform filenames and path containment") {
  for (auto name : {"../escape", "a/b", "a\\b", "C:drive", "CON", "aux.txt",
                    "LPT1.txt", "trailing.", "trailing ", ""})
    CHECK_FALSE(paths::safe_name(name));
  CHECK(paths::safe_name("main.12.com.example.obb"));
  CHECK(paths::safe_package("com.example.game"));
  // Guest names with characters NTFS forbids round-trip through their host form.
  for (const char *name : {"prefs:id.xml", "a*b?c\"d<e>f|g", "tab\tname", "plain.txt"}) {
    CHECK(paths::guest_name(paths::host_name(name)) == name);
#ifdef _WIN32
    CHECK(paths::host_name(name).find_first_of(":*?\"<>|\t") == std::string::npos);
#else
    CHECK(paths::host_name(name) == name);
#endif
  }
  CHECK(paths::guest_name("plain\xEF\x80\xBA") == "plain" + std::string(paths::host_name(":") == ":" ? "\xEF\x80\xBA" : ":"));
  Directory d;
  CHECK(paths::within(d.root, d.root / "games"));
  CHECK_FALSE(paths::within(d.root, d.root));
  CHECK_FALSE(paths::within(d.root, d.root / ".." / "escape"));
  CHECK_THROWS(paths::game_dir(d.root, "com.example.game", "../1"));
  CHECK_THROWS(paths::game_dir(d.root, "../game", "1"));
  CHECK(paths::from_utf8(
            paths::utf8(d.root / paths::from_utf8("Unicode-\xc3\xa9"))) ==
        d.root / paths::from_utf8("Unicode-\xc3\xa9"));
}
TEST_CASE(
    "scanner recognizes Python plan format and rejects partial installs") {
  Directory d;
  auto p = meta::build_plan("123456", binary());
  auto dir = paths::game_dir(d.root, p.package, p.version_code);
  auto j = p.json();
  j["versionCode"] = 12;
  paths::atomic_write(dir / "plan.json", j.dump());
  paths::atomic_write(dir / p.files[0].name, "ABCD");
  auto result = library::scan(d.root);
  REQUIRE(result.size() == 1);
  CHECK_FALSE(result[0].complete);
  CHECK(result[0].bytes == 4);
  // An interrupted download's partial file counts toward its progress.
  paths::atomic_write(dir / (p.files[1].name + ".part"), "AB");
  CHECK(library::scan(d.root)[0].bytes == 6);
  fs::remove(dir / (p.files[1].name + ".part"));
  paths::atomic_write(dir / p.files[1].name, "ABC");
  paths::atomic_write(dir / p.files[2].name, "AB");
  result = library::scan(d.root);
  CHECK(result[0].complete);
  CHECK(result[0].bytes == 9);
  paths::atomic_write(dir / p.files[2].name, "");
  CHECK_FALSE(library::scan(d.root)[0].complete);
}
TEST_CASE("replaced OBB and asset files keep the install complete and are named, the APK is still size-checked") {
  Directory d;
  auto p = meta::build_plan("123456", binary());
  auto dir = paths::game_dir(d.root, p.package, p.version_code);
  paths::atomic_write(dir / "plan.json", p.json().dump());
  REQUIRE(p.files[1].kind == "obb");
  paths::atomic_write(dir / p.files[0].name, "ABCD");
  paths::atomic_write(dir / p.files[1].name, "MODDED OBB");
  paths::atomic_write(dir / p.files[2].name, "AB");
  auto result = library::scan(d.root);
  REQUIRE(result.size() == 1);
  CHECK(result[0].complete);
  CHECK(result[0].replaced == std::vector<std::string>{p.files[1].name});
  CHECK(library::install_problems(dir, p).empty());
  const auto replaced = library::replaced_files(dir, p);
  REQUIRE(replaced.size() == 1);
  CHECK(replaced[0] == p.files[1].name + " was replaced (10 bytes; the store's file has 3)");
  // An empty OBB is damage, not a replacement.
  paths::atomic_write(dir / p.files[1].name, "");
  CHECK_FALSE(library::scan(d.root)[0].complete);
  CHECK(library::replaced_files(dir, p).empty());
  // An asset file the player edited (H3VR2's .hdog files) is a replacement too.
  paths::atomic_write(dir / p.files[1].name, "OBB");
  REQUIRE(p.files[2].kind == "asset");
  paths::atomic_write(dir / p.files[2].name, "MODDED ASSET");
  CHECK(library::scan(d.root)[0].complete);
  CHECK(library::scan(d.root)[0].replaced == std::vector<std::string>{p.files[2].name});
  paths::atomic_write(dir / p.files[2].name, "AB");
  // The APK keeps its size check.
  paths::atomic_write(dir / p.files[0].name, "ABCDE");
  CHECK_FALSE(library::scan(d.root)[0].complete);
  CHECK(library::scan(d.root)[0].replaced.empty());
}
TEST_CASE("the runtime is never a setting: a saved runtimeExecutable is ignored and dropped") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  CHECK_FALSE(settings.runtime_override());
  // An older Venture saved a player's choice (SteamVR's vrstartup.exe), and
  // Play started that program instead of Venture's runtime.
  auto steamvr = d.root / "vrstartup.exe";
  paths::atomic_write(steamvr, "fixture");
  paths::atomic_write(d.root / "settings.json",
                      Json{{"runtimeExecutable", paths::utf8(steamvr)}}.dump());
  auto loaded = library::Settings::load(d.root);
  CHECK(loaded.runtime == settings.runtime);
  CHECK_FALSE(loaded.runtime_override());
  loaded.save(d.root);
  CHECK_FALSE(paths::read_json(d.root / "settings.json").contains("runtimeExecutable"));
}
TEST_CASE("library folders are saved, and the install dialog's ask setting "
          "reads the older Steam-only one") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  CHECK(settings.roots() == std::vector<fs::path>{settings.games});
  auto other = (d.root / "other").lexically_normal();
  settings.libraries = {other, settings.games};
  settings.install_ask = false;
  settings.game_language = "zh-Hans-CN";
  settings.interface_language = "pt_BR";
  settings.save(d.root);
  auto loaded = library::Settings::load(d.root);
  CHECK(loaded.game_language == "zh-Hans-CN");
  CHECK(loaded.interface_language == "pt_BR");
  CHECK(loaded.libraries == std::vector<fs::path>{other});
  CHECK(loaded.roots() == std::vector<fs::path>{settings.games, other});
  CHECK_FALSE(loaded.install_ask);

  auto json = paths::read_json(d.root / "settings.json");
  json.erase("installAsk");
  json["steamAsk"] = false;
  paths::atomic_write(d.root / "settings.json", json.dump());
  CHECK_FALSE(library::Settings::load(d.root).install_ask);
  json.erase("steamAsk");
  paths::atomic_write(d.root / "settings.json", json.dump());
  CHECK(library::Settings::load(d.root).install_ask);
}
TEST_CASE("OpenXR layers require explicit approval and can be disabled again") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  CHECK(settings.approved_openxr_layers.empty());
  settings.approved_openxr_layers.insert("org.example.layers:7");
  settings.save(d.root);
  CHECK(library::Settings::load(d.root).approved_openxr_layers == settings.approved_openxr_layers);
  settings.approved_openxr_layers.clear();
  settings.save(d.root);
  CHECK(library::Settings::load(d.root).approved_openxr_layers.empty());
  auto json = paths::read_json(d.root / "settings.json");
  json.erase("approvedOpenXrLayers");
  paths::atomic_write(d.root / "settings.json", json.dump());
  CHECK(library::Settings::load(d.root).approved_openxr_layers.empty());
}
TEST_CASE("looking up imported games online is on by default, and turning it off is saved") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  CHECK(settings.lookup_imports_online);
  settings.save(d.root);
  CHECK(library::Settings::load(d.root).lookup_imports_online);
  settings.lookup_imports_online = false;
  settings.save(d.root);
  CHECK_FALSE(library::Settings::load(d.root).lookup_imports_online);
  // Settings from before the option look up.
  auto json = paths::read_json(d.root / "settings.json");
  json.erase("lookupImportsOnline");
  paths::atomic_write(d.root / "settings.json", json.dump());
  CHECK(library::Settings::load(d.root).lookup_imports_online);
}
TEST_CASE("display settings save globally and per game, migrate unknown values and "
          "give the runtime its environment") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  CHECK(settings.display == library::global_display_defaults());
  CHECK(library::resolution_environment(settings.display) == "runtime");
  CHECK(library::frame_rate_environment(settings.display) == "runtime");
  settings.display.resolution = "percent";
  settings.display.percent = 150;
  settings.display.rate = "120";
  auto game = library::game_display_defaults();
  game.resolution = "custom";
  game.width = 2064;
  game.height = 2208;
  settings.game_display["1"] = game;
  settings.game_display["2"] = library::game_display_defaults();  // all "Use global setting"
  settings.save(d.root);
  auto json = paths::read_json(d.root / "settings.json");
  CHECK(json["gameDisplay"].size() == 1);
  auto loaded = library::Settings::load(d.root);
  CHECK(loaded.display == settings.display);
  REQUIRE(loaded.game_display.contains("1"));
  CHECK(loaded.game_display["1"] == game);
  CHECK_FALSE(loaded.game_display.contains("2"));

  // A game's choice replaces the global one per setting; "Use global setting" keeps it.
  auto effective = library::effective_display(loaded.display, &loaded.game_display["1"]);
  CHECK(library::resolution_environment(effective) == "2064x2208");
  CHECK(library::frame_rate_environment(effective) == "120");
  CHECK(library::resolution_environment(library::effective_display(loaded.display, nullptr)) == "150%");
  game = library::game_display_defaults();
  game.resolution = "quest3";
  game.rate = "custom";
  game.custom_rate = 100;
  effective = library::effective_display(loaded.display, &game);
  CHECK(library::resolution_environment(effective) == "1680x1760");
  CHECK(library::frame_rate_environment(effective) == "100");

  // Values from older builds or edited by hand fall back to the default:
  // the mockup's "Quest 3" frame rate, unknown presets, a custom size without one.
  json["display"] = {{"resolution", "quest9"}, {"frameRate", "quest3"}, {"percent", 1234}};
  json["gameDisplay"] = {{"1", {{"resolution", "custom"}, {"frameRate", "quest3"}}},
                         {"2", {{"resolution", "go"}, {"frameRate", "72"}}}};
  paths::atomic_write(d.root / "settings.json", json.dump());
  loaded = library::Settings::load(d.root);
  CHECK(loaded.display == library::global_display_defaults());
  CHECK_FALSE(loaded.game_display.contains("1"));
  REQUIRE(loaded.game_display.contains("2"));
  CHECK(library::resolution_environment(loaded.game_display["2"]) == "1024x1024");
  CHECK(library::frame_rate_environment(loaded.game_display["2"]) == "72");
}
TEST_CASE("the desktop mirror follows the host default and allows global and per-game overrides") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
#if defined(__linux__) && defined(__aarch64__) && !defined(__ANDROID__)
  CHECK(library::automatic_mirror() == "off");
#else
  CHECK(library::automatic_mirror() == (standalone::detect().standalone ? "off" : "cropped"));
#endif
  CHECK(settings.display.mirror == "auto");
  CHECK(library::mirror_environment(settings.display) == library::automatic_mirror());
  settings.display.mirror = "full";
  auto off = library::game_display_defaults();
  off.mirror = "off";
  settings.game_display["1"] = off;
  settings.game_display["2"] = library::game_display_defaults();
  settings.save(d.root);
  auto loaded = library::Settings::load(d.root);
  CHECK(library::mirror_environment(loaded.display) == "full");
  CHECK(library::mirror_environment(library::effective_display(loaded.display, &loaded.game_display["1"])) == "off");
  CHECK_FALSE(loaded.game_display.contains("2"));
  CHECK(library::mirror_environment(library::effective_display(loaded.display, nullptr)) == "full");
  // Settings from before the mirror, and unknown values, keep the default.
  auto json = paths::read_json(d.root / "settings.json");
  json["display"] = {{"resolution", "runtime"}, {"mirror", "both"}};
  json["gameDisplay"] = {{"1", {{"resolution", "go"}}}};
  paths::atomic_write(d.root / "settings.json", json.dump());
  loaded = library::Settings::load(d.root);
  CHECK(loaded.display.mirror == "auto");
  CHECK(loaded.game_display["1"].mirror.empty());
  // "cropped" saved before "auto" existed was the old default: automatic now.
  // Once saved again, a chosen "cropped" stays.
  json["display"] = {{"resolution", "runtime"}, {"mirror", "cropped"}};
  paths::atomic_write(d.root / "settings.json", json.dump());
  loaded = library::Settings::load(d.root);
  CHECK(loaded.display.mirror == "auto");
  loaded.display.mirror = "cropped";
  loaded.save(d.root);
  CHECK(library::Settings::load(d.root).display.mirror == "cropped");
}
TEST_CASE("a standalone headset is one whose only displays are built-in DSI panels") {
  using standalone::classify;
  CHECK(classify({{"DSI-1", true}, {"DSI-2", true}, {"HDMI-A-1", false}}).standalone);
  // The Steam Frame: its panel and a writeback (capture) connector, which is no display.
  CHECK(classify({{"DSI-1", true}, {"Writeback-1", true}}).standalone);
  CHECK_FALSE(classify({{"Writeback-1", true}}).standalone);
  // An Arm or x86 laptop's own panel is eDP; any external monitor rules it out.
  CHECK_FALSE(classify({{"eDP-1", true}}).standalone);
  CHECK_FALSE(classify({{"DSI-1", true}, {"DP-1", true}}).standalone);
  CHECK_FALSE(classify({{"HDMI-A-1", true}}).standalone);
  // Nothing visible: not a headset.
  CHECK_FALSE(classify({}).standalone);
  CHECK_FALSE(classify({{"DSI-1", false}}).standalone);
  CHECK(classify({{"DSI-1", true}}).reason.find("DSI-1") != std::string::npos);
}
TEST_CASE("the desktop mirror shows the left eye by default, the right globally or per game") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  CHECK(settings.display.mirror_eye == "left");
  CHECK(library::mirror_eye_environment(settings.display) == "left");
  CHECK(library::game_display_defaults().mirror_eye.empty());
  settings.display.mirror_eye = "right";
  auto left = library::game_display_defaults();
  left.mirror_eye = "left";
  settings.game_display["1"] = left;
  settings.game_display["2"] = library::game_display_defaults();
  settings.save(d.root);
  auto json = paths::read_json(d.root / "settings.json");
  CHECK(json["display"]["mirrorEye"] == "right");
  auto loaded = library::Settings::load(d.root);
  CHECK(loaded.display.mirror_eye == "right");
  CHECK(library::mirror_eye_environment(library::effective_display(loaded.display, nullptr)) == "right");
  CHECK(library::mirror_eye_environment(library::effective_display(loaded.display, &loaded.game_display["1"])) == "left");
  CHECK_FALSE(loaded.game_display.contains("2"));
  // A game following the global eye but with its own mirror mode.
  auto full = library::game_display_defaults();
  full.mirror = "full";
  CHECK(library::mirror_eye_environment(library::effective_display(loaded.display, &full)) == "right");
  // Settings from before the eye choice, and unknown values, keep the default.
  json["display"] = {{"mirror", "full"}, {"mirrorEye", "both"}};
  json["gameDisplay"] = {{"1", {{"mirror", "off"}}}};
  paths::atomic_write(d.root / "settings.json", json.dump());
  loaded = library::Settings::load(d.root);
  CHECK(loaded.display.mirror == "full");
  CHECK(loaded.display.mirror_eye == "left");
  REQUIRE(loaded.game_display.contains("1"));
  CHECK(loaded.game_display["1"].mirror_eye.empty());
}
TEST_CASE("anisotropic filtering is 16x by default on a PC and off on a standalone headset, off or a level globally or per game") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  const std::string expected = standalone::detect().standalone ? "off" : "16";
  CHECK(library::automatic_anisotropy() == expected);
  CHECK(settings.display.anisotropy == expected);
  CHECK(library::anisotropy_environment(settings.display) == expected);
  CHECK_FALSE(library::valid_anisotropy("auto"));
  CHECK(library::game_display_defaults().anisotropy.empty());
  settings.display.anisotropy = "8";
  auto off = library::game_display_defaults();
  off.anisotropy = "off";
  settings.game_display["1"] = off;
  settings.save(d.root);
  auto json = paths::read_json(d.root / "settings.json");
  CHECK(json["display"]["anisotropy"] == "8");
  CHECK(json["display"]["anisotropyChosen"] == true);
  CHECK(json["gameDisplay"]["1"]["anisotropy"] == "off");
  auto loaded = library::Settings::load(d.root);
  CHECK(library::anisotropy_environment(library::effective_display(loaded.display, nullptr)) == "8");
  CHECK(library::anisotropy_environment(library::effective_display(loaded.display, &loaded.game_display["1"])) == "off");
  // Unknown values (and the former "auto") use the host default globally and the
  // global choice per game.
  json["display"]["anisotropy"] = "auto";
  json["gameDisplay"] = {{"1", {{"anisotropy", "on"}, {"mirror", "full"}}}};
  paths::atomic_write(d.root / "settings.json", json.dump());
  loaded = library::Settings::load(d.root);
  CHECK(loaded.display.anisotropy == expected);
  CHECK(loaded.game_display["1"].anisotropy.empty());
}
TEST_CASE("the sidebar starts expanded") {
  Directory d;
  CHECK_FALSE(library::Settings::defaults(d.root).sidebar_collapsed);
  // Settings saved without the key (older versions) load it expanded too.
  paths::atomic_write(d.root / "settings.json", "{}");
  CHECK_FALSE(library::Settings::load(d.root).sidebar_collapsed);
}
TEST_CASE("dynamic resolution follows the global setting unless a game overrides it") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  auto adaptive = [&](const std::string& id) {
    for (const auto& [key, value] : library::launch_environment(settings, id))
      if (key == "VENTURE_XR_ADAPTIVE_RESOLUTION") return value;
    return std::string{};
  };
  CHECK(adaptive("1") == "1");
  auto game = library::game_display_defaults();
  CHECK(game.dynamic_resolution.empty());
  game.dynamic_resolution = "off";
  settings.game_display["1"] = game;
  settings.save(d.root);
  settings = library::Settings::load(d.root);
  CHECK(adaptive("1") == "0");
  CHECK(adaptive("2") == "1");

  settings.display.dynamic_resolution = "off";
  settings.game_display.at("1").dynamic_resolution = "auto";
  settings.save(d.root);
  settings = library::Settings::load(d.root);
  CHECK(adaptive("1") == "1");
  CHECK(adaptive("2") == "0");

  auto json = paths::read_json(d.root / "settings.json");
  json["gameDisplay"]["1"]["dynamicResolution"] = "unknown";
  paths::atomic_write(d.root / "settings.json", json.dump());
  settings = library::Settings::load(d.root);
  CHECK(!settings.game_display.contains("1"));
  CHECK(adaptive("1") == "0");
}
TEST_CASE("custom dynamic resolution saves and inherits both parameters as a unit") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  auto tuning = [&](const std::string& id) {
    std::map<std::string, std::string> env;
    for (const auto& [key, value] : library::launch_environment(settings, id)) env[key] = value;
    CHECK(env["VENTURE_XR_ADAPTIVE_RESOLUTION"] == "1");
    return DynamicResolution::parse(env.at("VENTURE_XR_ADAPTIVE_MINIMUM").c_str(),
                                    env.at("VENTURE_XR_ADAPTIVE_RESPONSE").c_str());
  };
  settings.display.dynamic_resolution = "custom";
  settings.display.dynamic_custom = DynamicResolution::parse("65", "fast");
  auto game = library::game_display_defaults();
  game.dynamic_resolution = "custom";
  game.dynamic_custom = DynamicResolution::parse("95", "slow");
  settings.game_display["1"] = game;
  settings.save(d.root);
  settings = library::Settings::load(d.root);
  CHECK(tuning("1") == game.dynamic_custom);
  CHECK(tuning("2") == DynamicResolution::parse("65", "fast"));
  settings.game_display.at("1").dynamic_resolution = "auto";
  CHECK(tuning("1") == DynamicResolution{});
  settings.game_display.at("1") = library::game_display_defaults();
  CHECK(tuning("1") == tuning("2"));
  auto invalid = library::display_from_json({{"dynamicResolution", "custom"}, {"dynamicMinimum", 67},
                                             {"dynamicResponse", "invalid"}}, false);
  CHECK(invalid.dynamic_custom == DynamicResolution{});
  CHECK(DynamicResolution::parse("50x", "invalid") == DynamicResolution{});
}

TEST_CASE("foveation strength is kept for fixed and dynamic apart, globally or per game") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  CHECK(library::foveation_fixed_level_environment(settings.display) == "medium");
  CHECK(library::foveation_dynamic_level_environment(settings.display) == "high");
  CHECK(library::game_display_defaults().foveation_fixed_level.empty());
  CHECK(library::game_display_defaults().foveation_dynamic_level.empty());
  settings.display.foveation_fixed_level = "low";
  auto game = library::game_display_defaults();
  game.foveation_dynamic_level = "medium";
  settings.game_display["1"] = game;
  settings.save(d.root);
  auto json = paths::read_json(d.root / "settings.json");
  CHECK(json["display"]["foveationFixedLevel"] == "low");
  CHECK(json["display"]["foveationDynamicLevel"] == "high");
  CHECK(json["gameDisplay"]["1"]["foveationDynamicLevel"] == "medium");
  auto loaded = library::Settings::load(d.root);
  const auto own = library::effective_display(loaded.display, &loaded.game_display["1"]);
  CHECK(library::foveation_fixed_level_environment(own) == "low");
  CHECK(library::foveation_dynamic_level_environment(own) == "medium");
  // Unknown values load as the default: the mode's own globally, the global choice per game.
  json["display"]["foveationFixedLevel"] = "max";
  json["gameDisplay"]["1"]["foveationDynamicLevel"] = "auto";
  paths::atomic_write(d.root / "settings.json", json.dump());
  loaded = library::Settings::load(d.root);
  CHECK(loaded.display.foveation_fixed_level == "medium");
  // Nothing valid left for the game, so it keeps no entry of its own.
  CHECK(!loaded.game_display.contains("1"));
}
TEST_CASE("foveated rendering is dynamic by default, fixed or off globally or per game") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  CHECK(settings.display.foveation == "dynamic");
  CHECK(library::foveation_environment(settings.display) == "dynamic");
  CHECK(library::game_display_defaults().foveation.empty());
  settings.display.foveation = "fixed";
  auto off = library::game_display_defaults();
  off.foveation = "off";
  settings.game_display["1"] = off;
  settings.save(d.root);
  auto json = paths::read_json(d.root / "settings.json");
  CHECK(json["display"]["foveation"] == "fixed");
  CHECK(json["gameDisplay"]["1"]["foveation"] == "off");
  auto loaded = library::Settings::load(d.root);
  CHECK(library::foveation_environment(library::effective_display(loaded.display, nullptr)) == "fixed");
  CHECK(library::foveation_environment(library::effective_display(loaded.display, &loaded.game_display["1"])) == "off");
  // Unknown values load as the default: dynamic globally, the global choice per game.
  json["display"]["foveation"] = "eye";
  json["gameDisplay"] = {{"1", {{"foveation", "on"}}}};
  paths::atomic_write(d.root / "settings.json", json.dump());
  loaded = library::Settings::load(d.root);
  CHECK(loaded.display.foveation == "dynamic");
  CHECK_FALSE(loaded.game_display.contains("1"));  // nothing of its own left: it follows the global setting
}
TEST_CASE("the game's audio on the PC is off by default, on globally or per game") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  CHECK(settings.display.pc_audio == "off");
  CHECK(library::pc_audio_environment(settings.display) == "off");
  CHECK(library::game_display_defaults().pc_audio.empty());
  settings.display.pc_audio = "on";
  auto off = library::game_display_defaults();
  off.pc_audio = "off";
  settings.game_display["1"] = off;
  settings.game_display["2"] = library::game_display_defaults();
  settings.save(d.root);
  auto json = paths::read_json(d.root / "settings.json");
  CHECK(json["display"]["pcAudio"] == "on");
  CHECK(json["gameDisplay"]["1"]["pcAudio"] == "off");
  auto loaded = library::Settings::load(d.root);
  CHECK(loaded.display.pc_audio == "on");
  CHECK(library::pc_audio_environment(library::effective_display(loaded.display, nullptr)) == "on");
  CHECK(library::pc_audio_environment(library::effective_display(loaded.display, &loaded.game_display["1"])) == "off");
  CHECK_FALSE(loaded.game_display.contains("2"));
  // A game following the global choice but with its own mirror.
  auto full = library::game_display_defaults();
  full.mirror = "full";
  CHECK(library::pc_audio_environment(library::effective_display(loaded.display, &full)) == "on");
  // Globally off, one game on.
  loaded.display.pc_audio = "off";
  auto on = library::game_display_defaults();
  on.pc_audio = "on";
  CHECK(library::pc_audio_environment(library::effective_display(loaded.display, &on)) == "on");
  // Settings from before the choice, and unknown values, load as off.
  json["display"] = {{"mirror", "full"}, {"mirrorEye", "right"}};
  json["gameDisplay"] = {{"1", {{"mirror", "off"}}}, {"3", {{"pcAudio", "loud"}, {"mirror", "full"}}}};
  paths::atomic_write(d.root / "settings.json", json.dump());
  loaded = library::Settings::load(d.root);
  CHECK(loaded.display.pc_audio == "off");
  CHECK(loaded.display.mirror_eye == "right");
  REQUIRE(loaded.game_display.contains("1"));
  CHECK(loaded.game_display["1"].pc_audio.empty());
  REQUIRE(loaded.game_display.contains("3"));
  CHECK(loaded.game_display["3"].pc_audio.empty());
  CHECK(library::pc_audio_environment(library::effective_display(loaded.display, &loaded.game_display["3"])) == "off");
  json["display"] = {{"pcAudio", true}};
  paths::atomic_write(d.root / "settings.json", json.dump());
  CHECK(library::Settings::load(d.root).display.pc_audio == "off");
}
TEST_CASE("a game's advanced switches pass only the variables it changed") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  auto variables = [&](const std::string& id) {
    std::map<std::string, std::string> out;
    for (const auto& [key, value] : library::launch_environment(settings, id))
      if (key.starts_with("VENTURE_VULKAN_")) out[key] = value;
    return out;
  };
  // Defaults pass nothing, so a variable in the launcher's environment still applies.
  CHECK(variables("1").empty());
  auto game = library::game_display_defaults();
  game.advanced = {{"gpu-bounds-checks", "off"}, {"sampled-subpass-inputs", "on"}};
  settings.game_display["1"] = game;
  CHECK(variables("1") == std::map<std::string, std::string>{{"VENTURE_VULKAN_ROBUST_ACCESS", "0"},
                                                             {"VENTURE_VULKAN_SAMPLED_INPUTS", "1"}});
  CHECK(variables("2").empty());
  settings.game_display["2"] = library::game_display_defaults();
  settings.save(d.root);
  auto json = paths::read_json(d.root / "settings.json");
  CHECK(json["gameDisplay"]["1"]["advanced"]["gpu-bounds-checks"] == "off");
  CHECK_FALSE(json["gameDisplay"].contains("2"));
  // Unknown switches and values (other versions) load as the default.
  json["gameDisplay"]["1"]["advanced"]["future-switch"] = "off";
  json["gameDisplay"]["1"]["advanced"]["density-maps"] = "maybe";
  paths::atomic_write(d.root / "settings.json", json.dump());
  auto loaded = library::Settings::load(d.root);
  CHECK(loaded.game_display["1"] == game);
}
TEST_CASE("the performance overlay is off by default, on globally or per game") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  CHECK(settings.display.overlay == "off");
  CHECK(library::overlay_environment(settings.display) == "off");
  CHECK(library::game_display_defaults().overlay.empty());
  settings.display.overlay = "on";
  auto off = library::game_display_defaults();
  off.overlay = "off";
  settings.game_display["1"] = off;
  settings.game_display["2"] = library::game_display_defaults();
  settings.save(d.root);
  auto json = paths::read_json(d.root / "settings.json");
  CHECK(json["display"]["overlay"] == "on");
  CHECK(json["gameDisplay"]["1"]["overlay"] == "off");
  auto loaded = library::Settings::load(d.root);
  CHECK(library::overlay_environment(library::effective_display(loaded.display, nullptr)) == "on");
  CHECK(library::overlay_environment(library::effective_display(loaded.display, &loaded.game_display["1"])) == "off");
  CHECK_FALSE(loaded.game_display.contains("2"));
  // Globally off, one game on.
  loaded.display.overlay = "off";
  auto on = library::game_display_defaults();
  on.overlay = "on";
  CHECK(library::overlay_environment(library::effective_display(loaded.display, &on)) == "on");
  // Settings from before the choice, and unknown values, load as off.
  json["display"] = {{"mirror", "full"}};
  json["gameDisplay"] = {{"3", {{"overlay", "maybe"}, {"mirror", "full"}}}};
  paths::atomic_write(d.root / "settings.json", json.dump());
  loaded = library::Settings::load(d.root);
  CHECK(loaded.display.overlay == "off");
  REQUIRE(loaded.game_display.contains("3"));
  CHECK(loaded.game_display["3"].overlay.empty());
  json["display"] = {{"overlay", true}};
  paths::atomic_write(d.root / "settings.json", json.dump());
  CHECK(library::Settings::load(d.root).display.overlay == "off");
}
TEST_CASE("a game's texture compression follows the global one unless it picks its own") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  using Choice = std::pair<std::string, int>;
  CHECK(settings.texture_compression == 0);
  CHECK(settings.texture_compression_for("1") == Choice{"always", 0});
  CHECK(library::game_display_defaults().texture_compression.empty());
  CHECK(library::game_display_defaults().texture_compression_threshold == 0);
  settings.texture_compression = 2;
  auto own_auto = library::game_display_defaults();
  own_auto.texture_compression = "auto";
  own_auto.texture_compression_threshold = 75;
  auto global_threshold = library::game_display_defaults();
  global_threshold.texture_compression = "auto";
  auto always = library::game_display_defaults();
  always.texture_compression = "always";
  settings.game_display["1"] = own_auto;
  settings.game_display["2"] = global_threshold;
  settings.game_display["3"] = always;
  settings.game_display["4"] = library::game_display_defaults();
  settings.save(d.root);
  auto json = paths::read_json(d.root / "settings.json");
  CHECK(json["textureCompression"] == 2);
  CHECK_FALSE(json["display"].contains("textureCompression"));
  CHECK(json["gameDisplay"]["1"]["textureCompression"] == "auto");
  CHECK(json["gameDisplay"]["1"]["textureCompressionThreshold"] == 75);
  CHECK_FALSE(json["gameDisplay"]["2"].contains("textureCompressionThreshold"));
  auto loaded = library::Settings::load(d.root);
  CHECK(loaded.game_display["1"] == own_auto);
  CHECK(loaded.game_display["2"] == global_threshold);
  CHECK(loaded.game_display["3"] == always);
  CHECK_FALSE(loaded.game_display.contains("4"));
  CHECK(loaded.texture_compression_for("1") == Choice{"auto", 75});
  CHECK(loaded.texture_compression_for("2") == Choice{"auto", 50});
  CHECK(loaded.texture_compression_for("3") == Choice{"always", 0});
  CHECK(loaded.texture_compression_for("4") == Choice{"never", 0});
  // A global Automatic gives its threshold to games following it.
  loaded.texture_compression = 1;
  loaded.texture_compression_threshold = 25;
  CHECK(loaded.texture_compression_for("4") == Choice{"auto", 25});
  CHECK(loaded.texture_compression_for("2") == Choice{"auto", 25});
  // Compare values as launched, including a threshold inherited by Automatic.
  const auto running = loaded.texture_compression_for("2");
  loaded.game_display["2"].texture_compression_threshold = 25;
  CHECK(loaded.texture_compression_for("2") == running);
  loaded.texture_compression_threshold = 90;
  CHECK(loaded.texture_compression_for("2") == running);
  loaded.game_display["2"].texture_compression_threshold = 0;
  CHECK(loaded.texture_compression_for("2") != running);
  loaded.texture_compression_threshold = 25;
  CHECK(loaded.texture_compression_for("2") == running);
  CHECK_FALSE(loaded.game_display.contains("4"));
  // A game's threshold counts only with its own Automatic.
  auto never = library::game_display_defaults();
  never.texture_compression = "never";
  never.texture_compression_threshold = 90;
  loaded.game_display["5"] = never;
  CHECK(loaded.texture_compression_for("5") == Choice{"never", 0});
  // Settings from before the choice, and unknown values, follow the global setting.
  json = paths::read_json(d.root / "settings.json");
  json["display"] = {{"mirror", "full"}, {"textureCompression", "never"}};
  json["gameDisplay"] = {{"1", {{"mirror", "off"}}},
                         {"3", {{"textureCompression", "sometimes"}, {"textureCompressionThreshold", 99}, {"mirror", "full"}}},
                         {"6", {{"textureCompression", 2}, {"textureCompressionThreshold", 5}}}};
  paths::atomic_write(d.root / "settings.json", json.dump());
  loaded = library::Settings::load(d.root);
  CHECK(loaded.texture_compression == 2);
  CHECK(loaded.display.texture_compression.empty());
  CHECK(loaded.display.mirror == "full");
  REQUIRE(loaded.game_display.contains("1"));
  CHECK(loaded.game_display["1"].texture_compression.empty());
  REQUIRE(loaded.game_display.contains("3"));
  CHECK(loaded.game_display["3"].texture_compression.empty());
  CHECK(loaded.game_display["3"].texture_compression_threshold == 0);
  CHECK_FALSE(loaded.game_display.contains("6"));
  CHECK(loaded.texture_compression_for("3") == Choice{"never", 0});
}
TEST_CASE("turning texture compression down from Always warns every time") {
  CHECK(library::Settings::texture_compression_warns("always", "auto"));
  CHECK(library::Settings::texture_compression_warns("always", "never"));
  CHECK_FALSE(library::Settings::texture_compression_warns("always", "always"));
  CHECK_FALSE(library::Settings::texture_compression_warns("auto", "never"));
  CHECK_FALSE(library::Settings::texture_compression_warns("never", "always"));
}
TEST_CASE("the runtime's recorded host display gives the percent size, clamped to its maximum") {
  Directory d;
  CHECK_FALSE(library::load_host_display(d.root));
  paths::atomic_write(d.root / "host-display.json",
                      R"({"runtime":"SteamVR/OpenXR","system":"Quest 3","recommended":[2016,2112],)"
                      R"("max":[4032,4224],"rate":90,"rates":[72,80,90,120]})");
  const auto host = library::load_host_display(d.root);
  REQUIRE(host);
  CHECK(host->runtime == "SteamVR/OpenXR");
  CHECK(host->width == 2016);
  CHECK(host->max_height == 4224);
  CHECK(host->rate == doctest::Approx(90));
  CHECK(host->rates == std::vector<double>{72, 80, 90, 120});
  // Each side by the square root of the pixel-count percent.
  CHECK(library::percent_size(*host, 100) == std::pair{2016, 2112});
  CHECK(library::percent_size(*host, 50) == std::pair{1426, 1493});
  CHECK(library::percent_size(*host, 400) == std::pair{4032, 4224});
  auto small = *host;
  small.max_width = 2400;
  small.max_height = 0;  // unknown: only the width limits
  CHECK(library::percent_size(small, 200) == std::pair{2400, 2514});
  CHECK(library::fit_eye_size(8, 8, 0, 0) == std::pair{library::min_custom_side, library::min_custom_side});
  paths::atomic_write(d.root / "host-display.json", R"({"recommended":[0,10]})");
  CHECK_FALSE(library::load_host_display(d.root));
  paths::atomic_write(d.root / "host-display.json", "not json");
  CHECK_FALSE(library::load_host_display(d.root));
}
TEST_CASE("install locations list library folders first, then a new folder on "
          "each other drive") {
#ifdef _WIN32
  const fs::path c = "C:\\", d = "D:\\", e = "E:\\";
  const fs::path games = "c:\\Users\\me\\AppData\\Local\\Venture\\games";
  const fs::path library = "D:\\Games";
#else
  const fs::path c = "/home", d = "/run/media/me/Data", e = "/run/media/me/Data2";
  const fs::path games = "/home/me/.local/share/venture/games";
  const fs::path library = "/run/media/me/Data/Games";
#endif
  library::Settings settings;
  settings.games = games;
  settings.libraries = {library};
  auto locations = launcher::install_locations(settings, {{c, "C"}, {d, "D"}, {e, "E"}});
  REQUIRE(locations.size() == 3);
  CHECK(locations[0].folder == games);
  CHECK(locations[0].drive == "C");
  CHECK(locations[0].library);
  CHECK(locations[1].folder == library);
  CHECK(locations[1].drive == "D");
  // Data2 is its own drive, not inside Data.
  CHECK(locations[2].folder == e / "Venture Games");
  CHECK(locations[2].drive == "E");
  CHECK_FALSE(locations[2].library);
}
TEST_CASE("Windows process command line preserves spaces quotes and trailing "
          "slashes") {
  CHECK(quote_windows_arg(L"") == L"\"\"");
  CHECK(quote_windows_arg(L"a b") == L"\"a b\"");
  CHECK(quote_windows_arg(L"x\"y") == L"\"x\\\"y\"");
  CHECK(quote_windows_arg(L"C:\\games\\") == L"\"C:\\games\\\\\"");
}
#ifdef _WIN32
#endif

TEST_CASE("debug reports keep the last launch and leave out names, folders and tokens") {
#ifdef _WIN32
  const std::string home = std::getenv("USERPROFILE");
#else
  const std::string home = std::getenv("HOME");
#endif
  std::string slashed = home;
  std::ranges::replace(slashed, '\\', '/');
  const std::string token = "OC" + std::string(60, 'a');
  std::string text = launcher::redact(
      "game " + home + "/a and " + slashed + "/b\n"
      "Polar Bridge by Bri, account 1234567890123456\n"
      "auth " + token + " access_token=abcdefghijkl done\n",
      {"Bri", "1234567890123456"});
  CHECK(text.find(home) == std::string::npos);
  CHECK(text.find("game ~/a and ~/b") != std::string::npos);
  CHECK(text.find("Polar Bridge by <account>, account <account>") != std::string::npos);
  CHECK(text.find(token) == std::string::npos);
  CHECK(text.find("access_token=<removed> done") != std::string::npos);
  CHECK(launcher::redact("OculusAccountIDProvider ready\n", {}) == "OculusAccountIDProvider ready\n");
#ifndef _WIN32
  {
    // rpm-ostree: HOME=/home/<user> while resolved paths read /var/home/<user>.
    const auto base = fs::temp_directory_path() / ("venture-home-" + std::to_string(current_process_id()));
    fs::remove_all(base);
    fs::create_directories(base / "var" / "home" / "pat");
    fs::create_directory_symlink(base / "var" / "home", base / "home");
    const auto real = fs::canonical(base / "var" / "home" / "pat").string();
    setenv("HOME", (base / "home" / "pat").c_str(), 1);
    const auto redacted = launcher::redact("runtime -> " + real + "/.local/share/x\n", {});
    setenv("HOME", home.c_str(), 1);
    fs::remove_all(base);
    CHECK(redacted == "runtime -> ~/.local/share/x\n");
  }
#endif

  auto data = fs::temp_directory_path() / ("venture-report-test-" + std::to_string(current_process_id()));
  fs::remove_all(data);
  fs::create_directories(data / "logs");
  fs::create_directories(data / "accounts");
  std::ofstream(data / "accounts" / "index.json") << "secret-account-file";
  std::ofstream(data / "logs" / "runtime-com.example.old.log") << "old game\n";
  fs::last_write_time(data / "logs" / "runtime-com.example.old.log",
                      fs::file_time_type::clock::now() - std::chrono::hours(1));
  // The conversion report a launch names lists the Android classes the game lacks.
  std::ofstream(data / "report.json")
      << R"({"failures": [{"class": "com.example.Main", "detail": "android/media/audiofx/AudioEffect"},
                          {"class": "com.example.Mic", "detail": "android/media/audiofx/AudioEffect"},
                          {"class": "com.example.Other", "detail": "android/os/ResultReceiver"}]})";
  std::ofstream(data / "logs" / "runtime-com.example.game.log")
      << "started from " << home << "\nW [launch] APK has unresolved dependencies. Details: "
      << paths::utf8(data / "report.json") << "\r\nfailed\n";
  std::ofstream(data / "logs" / "runtime-com.example.game-20260101-000000-1-2.dmp") << "dump bytes";
  std::ofstream(data / "logs" / "runtime-com.example.game-hs_err-77.log")
      << "#\n# A fatal error has been detected by the Java Runtime Environment:\n#\n"
         "#  EXCEPTION_ACCESS_VIOLATION (0xc0000005) at pc=0x00007ffb71c15fe0\n#\n"
         "---------------  T H R E A D  ---------------\n\n"
         "Current thread (0x1): JavaThread \"main\"\n\nRegisters:\nRAX=0x1234\n\n"
         "Native frames: (J=compiled Java code)\nC  [vulkan-1.dll+0x45fe0]\nC  [SomeLayer.dll+0x10]\n\n"
         "---------------  P R O C E S S  ---------------\nDynamic libraries:\n0x1 C:\\x.dll\n";
  std::ofstream(data / "settings.json") << "{\"logLevel\": 2}";
  auto file = launcher::write_debug_report({.data = data, .version = "9.9.9", .private_text = {"secretalias"}});
  std::ifstream in(file, std::ios::binary);
  std::string report((std::istreambuf_iterator<char>(in)), {});
  CHECK(file.parent_path() == data / "reports");
  CHECK(report.find("Venture: 9.9.9 (stable build)") != std::string::npos);
  CHECK(report.find("Update channel: stable\n") != std::string::npos);
  CHECK(report.find("Game: com.example.game") != std::string::npos);
  CHECK(report.find("started from ~") != std::string::npos);
  CHECK(report.find("runtime-com.example.game-20260101-000000-1-2.dmp") != std::string::npos);
  CHECK(report.find("dump bytes") == std::string::npos);
  // The JVM's crash report: summary and native stack, not registers or modules.
  CHECK(report.find("=== runtime-com.example.game-hs_err-77.log") != std::string::npos);
  CHECK(report.find("EXCEPTION_ACCESS_VIOLATION (0xc0000005)") != std::string::npos);
  CHECK(report.find("Current thread (0x1)") != std::string::npos);
  CHECK(report.find("C  [SomeLayer.dll+0x10]") != std::string::npos);
  CHECK(report.find("RAX=0x1234") == std::string::npos);
  CHECK(report.find("Dynamic libraries") == std::string::npos);
  CHECK(report.find("old game") == std::string::npos);
  CHECK(report.find("secret-account-file") == std::string::npos);
  CHECK(report.find("\"logLevel\": 2") != std::string::npos);
  CHECK(report.find("=== Missing Android classes and members (2 needed by 3 app classes) ===\n"
                    "android/media/audiofx/AudioEffect (2; e.g. com.example.Main)\n") != std::string::npos);
  in.close();

  // Long logs keep their ends and the report stays under the paste service's 1 MB.
  const std::string line(99, 'x');
  for (const char *name : {"runtime-com.example.game.log", "runtime-com.example.game.console.log",
                           "runtime-com.example.game.prev.log", "launcher.log", "launcher-direct-1.log"}) {
    std::ofstream log(data / "logs" / name, std::ios::binary);
    log << "     1.000  42 I [facts] Host runtime: Fixture XR in " << name << '\n';
    for (int i = 0; i < 30000; ++i) log << line << '\n';
    log << "last line of " << name << '\n';
  }
  file = launcher::write_debug_report({.data = data, .version = "9.9.9", .package = "com.example.game"});
  CHECK(fs::file_size(file) < 1'000'000);
  in.open(file, std::ios::binary);
  report.assign(std::istreambuf_iterator<char>(in), {});
  CHECK(report.find("last line of runtime-com.example.game.log") != std::string::npos);
  CHECK(report.find("last line of launcher.log") != std::string::npos);
  // Their starts too, where the session's setup is.
  CHECK(report.find("I [facts] Host runtime: Fixture XR in launcher.log") != std::string::npos);
  CHECK(report.find(" KiB left out ...\n") != std::string::npos);
  // The runtime's facts survive the cut at the log's start.
  CHECK(report.find("=== Session facts ===\n     1.000  42 I [facts] Host runtime: Fixture XR in "
                    "runtime-com.example.game.log") != std::string::npos);
  in.close();
  fs::remove_all(data);
}

TEST_CASE("save backups keep both areas, rotate only automatic copies and respect the schedule") {
  Directory d;
  const std::string package = "com.example.game";
  auto settings = library::Settings::defaults(d.root);
  CHECK(settings.save_backup_days.empty());
  settings.save_backup_days["local/" + package] = 0;
  settings.save_backup_days["local/com.example.other"] = 7;
  settings.save(d.root);
  CHECK(library::Settings::load(d.root).save_backup_days == settings.save_backup_days);

  const auto game = d.root / "data/users/local" / package;
  paths::atomic_write(game / "cache/junk", "skip");
  CHECK(saves::backup_local(d.root, "local", package).backup.empty());
  paths::atomic_write(game / "files/slot", "private");
  paths::atomic_write(game / "external-data/files/slot", "shared");
  auto manual = saves::backup_local(d.root, "local", package);
  REQUIRE(manual.files == 2);
  CHECK(manual.bytes == 13);
  CHECK_FALSE(fs::exists(manual.backup / "private/cache"));
  auto priv = saves::find_local(manual.backup / "private", package);
  auto shared = saves::find_local(manual.backup / "Android-data", package);
  REQUIRE(priv);
  REQUIRE(shared);
  CHECK(priv->area == saves::Area::internal);
  CHECK(shared->area == saves::Area::external);
  paths::atomic_write(game / "files/slot", "new");
  auto replaced = saves::import_local(d.root, "local", package, *priv);
  CHECK(fs::file_size(game / "files/slot") == 7);
  CHECK(fs::file_size(game / "external-data/files/slot") == 6);

  auto first = saves::backup_local(d.root, "local", package, 1);
  REQUIRE(first.files == 2);
  CHECK(saves::backup_local(d.root, "local", package, 1).backup.empty());
  fs::last_write_time(first.backup / ".venture-auto", fs::file_time_type::clock::now() - std::chrono::days(2));
  CHECK(saves::backup_local(d.root, "local", package, 7).backup.empty());
  CHECK(saves::backup_local(d.root, "local", package, 1).files == 2);
  for (int i = 0; i < 4; ++i) CHECK(saves::backup_local(d.root, "local", package, 0).files == 2);
  CHECK_FALSE(fs::exists(first.backup));
  CHECK(fs::exists(manual.backup / "private/files/slot"));
  CHECK(fs::exists(replaced.backup / "private/files/slot"));
  std::stop_source cancel;
  cancel.request_stop();
  CHECK_THROWS(saves::backup_local(d.root, "local", package, {}, cancel.get_token()));
  CHECK(std::ranges::distance(fs::directory_iterator(manual.backup.parent_path())) == 7);
}

TEST_CASE("Venture backup history restores both save areas together and can undo a restore") {
  Directory d;
  const std::string package = "com.example.restore";
  const auto game = d.root / "data/users/local" / package;
  const auto root = saves::backups_dir(d.root, "local", package);
  const auto priv = game / "files/slot";
  const auto shared = game / "external-data/files/slot";
  paths::atomic_write(priv, "old");
  paths::atomic_write(shared, "first");
  const auto original = saves::backup_local(d.root, "local", package);
  paths::atomic_write(priv, "changed");
  paths::atomic_write(shared, "next");
  paths::atomic_write(game / "cache/keep", "cache");
  paths::atomic_write(root / "2026-01-01 00-00-00.partial/private/files/slot", "partial");
  paths::atomic_write(root / "2026-01-01 00-00-01/headset-Android-data/files/slot", "headset");
  auto history = saves::list_backups(d.root, "local", package);
  REQUIRE(history.size() == 1);
  CHECK(history.front().folder == original.backup);
  CHECK(history.front().kind == saves::BackupKind::manual);
  CHECK_THROWS(saves::restore_backup(d.root, "local", "com.example.other", original.backup));
  std::stop_source cancel;
  cancel.request_stop();
  CHECK_THROWS(saves::restore_backup(d.root, "local", package, original.backup, cancel.get_token()));
  CHECK(fs::file_size(priv) == 7);
  CHECK(fs::file_size(shared) == 4);

  auto restored = saves::restore_backup(d.root, "local", package, original.backup);
  CHECK(restored.files == 2);
  CHECK(fs::file_size(priv) == 3);
  CHECK(fs::file_size(shared) == 5);
  CHECK(fs::exists(game / "cache/keep"));
  history = saves::list_backups(d.root, "local", package);
  REQUIRE(history.size() == 2);
  CHECK(history.front().kind == saves::BackupKind::before_restore);
  CHECK(history.front().folder == restored.backup);
  saves::restore_backup(d.root, "local", package, restored.backup);
  CHECK(fs::file_size(priv) == 7);
  CHECK(fs::file_size(shared) == 4);
  CHECK(fs::exists(original.backup / "private/files/slot"));
  CHECK_THROWS(saves::restore_backup(d.root, "local", package, root / "2026-01-01 00-00-00.partial"));
}

TEST_CASE("save data imports find the game's folder and replace what they bring, keeping a backup") {
  auto root = fs::temp_directory_path() / ("venture-saves-test-" + std::to_string(current_process_id()));
  fs::remove_all(root);
  const std::string package = "com.example.game";
  auto write = [](const fs::path& file, std::string_view text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
  };
  // A copy of the headset's /sdcard, a copy of private storage, a files folder.
  auto sdcard = root / "sdcard";
  write(sdcard / "Android/data" / package / "files/save.dat", "imported");
  write(sdcard / "Android/data" / package / "cache/junk", "cache");
  auto found = saves::find_local(sdcard, package);
  REQUIRE(found);
  CHECK(found->area == saves::Area::external);
  CHECK(found->folder == sdcard / "Android/data" / package);
  write(root / "private/shared_prefs/prefs.xml", "<map/>");
  found = saves::find_local(root / "private", package);
  REQUIRE(found);
  CHECK(found->area == saves::Area::internal);
  write(root / "picked/files/slot1.sav", "slot");
  CHECK(saves::find_local(root / "picked" / "files", package)->entry == "files");
  CHECK_FALSE(saves::find_local(root / "sdcard" / "Android", package));

  auto data = root / "data";
  auto game = data / "data/users/local" / package;
  write(game / "external-data/files/save.dat", "current");
  write(game / "external-data/files/extracted.bin", "unity");
  write(game / "external-data/other/keep.txt", "kept");
  auto n = saves::import_local(data, "local", package, *saves::find_local(sdcard, package));
  CHECK(n.files == 1);
  std::ifstream in(game / "external-data/files/save.dat");
  std::string text((std::istreambuf_iterator<char>(in)), {});
  CHECK(text == "imported");
  CHECK_FALSE(fs::exists(game / "external-data/files/extracted.bin"));  // files/ was replaced whole
  CHECK(fs::exists(game / "external-data/other/keep.txt"));
  CHECK_FALSE(fs::exists(game / "external-data/cache"));
  REQUIRE(!n.backup.empty());
  CHECK(fs::exists(n.backup / "Android-data/files/extracted.bin"));
  CHECK(n.backup.parent_path() == saves::backups_dir(data, "local", package));
  // Private storage never brings the folders of the other storage areas.
  write(root / "private/external-data/files/x", "no");
  n = saves::import_local(data, "local", package, *saves::find_local(root / "private", package));
  CHECK(n.files == 1);
  CHECK(fs::exists(game / "shared_prefs/prefs.xml"));
  CHECK(fs::exists(game / "external-data/files/save.dat"));
  in.close();
  fs::remove_all(root);
}

TEST_CASE("an install names only the expansion files its plan requires and lacks") {
  auto dir = fs::temp_directory_path() / ("venture-obb-plan-test-" + std::to_string(current_process_id()));
  fs::create_directories(dir);
  library::Install install;
  install.directory = dir;
  install.plan.package = "com.example.game";
  install.plan.files = {{{}, "game.apk", {}, "apk"},
                        {{}, "main.7.com.example.game.obb", {}, "obb"},
                        {{}, "dlc.obb", {}, "obb", 0, true, "dlc-sku"}};
  std::ofstream(dir / "game.apk") << "apk";
  // The patch OBB Unity probes for is not in the plan, so it is never named.
  CHECK(library::missing_expansions(install) == std::vector<std::string>{"main.7.com.example.game.obb"});
  std::ofstream(dir / "main.7.com.example.game.obb") << "obb";
  CHECK(library::missing_expansions(install).empty());
  fs::remove_all(dir);
}

TEST_CASE("a game that asked Meta for its user without a sign-in is recognised from its log") {
  auto dir = fs::temp_directory_path() / ("venture-signin-test-" + std::to_string(current_process_id()));
  fs::create_directories(dir);
  auto write = [&](const char* name, std::string_view text) {
    std::ofstream(dir / name, std::ios::binary) << text;
    return dir / name;
  };
  CHECK(library::needed_meta_sign_in(write("none.log",
      "  1.0 1 W [ovrplatform] ovr_User_GetLoggedInUser request=1 type=0x436f345d error=-20001\n")));
  CHECK(library::needed_meta_sign_in(write("entitlement.log",
      "  1.0 1 I [launch] Process started\n  2.0 1 W [ovrplatform] ovr_Entitlement_GetIsViewerEntitled "
      "request=2 type=0x186b58b1 error=-20001\n")));
  CHECK_FALSE(library::needed_meta_sign_in(write("other.log",
      "  2.0 1 W [ovrplatform] ovr_User_GetLoggedInUser request=1 type=0x436f345d error=-20003\n"
      "  3.0 1 W [ovrplatform] ovr_Leaderboard_Get request=4 type=0x1 error=-20001\n")));
  CHECK(library::needed_meta_sign_in(write("init.log",
      "  1.0 1 W [ovrplatform] initialization failed error=-20001\n"
      "  2.0 1 I [xr] Frames submitted=1 xrEndFrame_errors=0 submission_fps=0.00 runtime_period_hz=72.00\n")));
  CHECK_FALSE(library::needed_meta_sign_in(write("init-played.log",
      "  1.0 1 W [ovrplatform] initialization failed error=-20001\n"
      "  9.0 1 I [xr] Frames submitted=5400 xrEndFrame_errors=0 submission_fps=72.00 runtime_period_hz=72.00\n")));
  CHECK(library::needed_meta_sign_in(write("init-async.log",
      "  1.0 1 W [ovrplatform] ovr_PlatformInitializeAndroidAsynchronous request=1 type=0x1ad307b4 error=-20001\n"
      "  2.0 1 I [xr] Frames submitted=1 xrEndFrame_errors=0 submission_fps=0.00 runtime_period_hz=72.00\n"
      "  3.0 1 I [launch] Terminal guest process exit status=0\n")));
  const auto played = std::string("  1.0 1 W [ovrplatform] initialization failed error=-20001\n"
      "  60.0 1 I [xr] Frames submitted=4300 xrEndFrame_errors=0 submission_fps=72.00 runtime_period_hz=72.00\n"
      "  61.0 1 W [ovrplatform] ovr_IAP_GetProductsBySKU request=1 type=0x7e9acaf5 error=-20007\n");
  CHECK(library::needed_meta_sign_in(write("init-callback-crash.log", played +
      "  61.2 1003 E [libc] Fatal signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x148 in tid 1003\n"
      "  61.3 1 I [launch] Terminal guest process exit status=139\n")));
  CHECK_FALSE(library::needed_meta_sign_in(write("init-later-crash.log", played +
      "  900.0 1 I [xr] Frames submitted=60000 xrEndFrame_errors=0 submission_fps=72.00 runtime_period_hz=72.00\n"
      "  901.0 1003 E [libc] Fatal signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x0 in tid 1003\n")));
  // Renders on, but ends polling for a user it never gets (Pinball FX, #94).
  std::string polling = "  1.0 1 W [ovrplatform] initialization failed error=-20001\n"
      "  20.0 1 I [xr] Frames submitted=2100 xrEndFrame_errors=0 submission_fps=89.71 runtime_period_hz=90.00\n";
  for (int i = 0; i < 250; ++i)
    polling += std::format("  {:.2f} 1 I [ovrplatform] ovr_GetLoggedInUserID caller=0x7f001234 "
                           "identity_returned=false\n", 30.0 + i * 0.2);
  CHECK(library::needed_meta_sign_in(write("init-polling.log", polling)));
  std::string playing = polling;
  for (int i = 0; i < 60; ++i)
    playing += std::format("  {:.1f} 1 I [xr] Frames submitted={} xrEndFrame_errors=0 submission_fps=90.00 "
                           "runtime_period_hz=90.00\n", 90.0 + i, 8000 + i * 90);
  CHECK_FALSE(library::needed_meta_sign_in(write("init-polling-then-played.log", playing)));
  CHECK_FALSE(library::needed_meta_sign_in(dir / "missing.log"));
  // An account that does not own the game: H3VR2 quits soon after "not entitled" (-20002).
  const auto not_owned = std::string("  8615.2 1 I [ovrplatform] ovr_Entitlement_GetIsViewerEntitled request=2 type=0x186b58b1\n"
      "  8616.9 2 W [ovrplatform] ovr_Entitlement_GetIsViewerEntitled request=2 type=0x186b58b1 error=-20002\n");
  CHECK(library::refused_entitlement(write("refused.log", not_owned + "  8617.2 1 I [Unity] Quit requested\n"
      "  8619.1 3 I [launch] Exit code: 0\n")));
  CHECK_FALSE(library::needed_meta_sign_in(dir / "refused.log"));
  CHECK_FALSE(library::refused_entitlement(write("refused-played.log", not_owned +
      "  9000.0 1 I [xr] Frames submitted=30000 xrEndFrame_errors=0 submission_fps=90.00 runtime_period_hz=90.00\n")));
  CHECK_FALSE(library::refused_entitlement(write("refused-then-owned.log", not_owned +
      "  8620.0 2 I [ovrplatform] ovr_Entitlement_GetIsViewerEntitled request=3 type=0x186b58b1 completed\n")));
  CHECK_FALSE(library::refused_entitlement(dir / "missing.log"));
  const auto missing_line = std::string("  1.0 1 W [vfs] Missing expansion file: the game looked for "
                                        "patch.42.com.example.game.obb, which this install does not have\n");
  const auto unity_error = std::string("  2.0 1 E [Unity] Unable to load GUID for '/storage/emulated/0/Android/obb/"
                                       "com.example.game/patch.42.com.example.game.obb'\n");
  CHECK(library::missing_expansion(write("obb.log", missing_line + unity_error)) == "patch.42.com.example.game.obb");
  CHECK(library::missing_expansion(write("obb-error-first.log", unity_error + missing_line)) ==
        "patch.42.com.example.game.obb");
  CHECK(library::needed_android_2d(write("android-2d.log", "  3.0 1 E [launch] Needs Android 2D support: the game "
                                         "uses android/widget/Switch, which only Android 2D support has\n")));
  CHECK_FALSE(library::needed_android_2d(write("android-2d-other.log", unity_error)));
  CHECK_FALSE(library::needed_android_2d(dir / "missing.log"));
  // A probe for an optional file the game never complains about is not the cause.
  CHECK(library::missing_expansion(write("obb-probe.log", missing_line)).empty());
  CHECK(library::missing_expansion(write("obb-played.log", missing_line + unity_error +
      "  9.0 1 I [xr] Frames submitted=5400 xrEndFrame_errors=0 submission_fps=72.00 runtime_period_hz=72.00\n")).empty());
  const auto refused = std::string("  100.0 1 W [ovrplatform] ovr_DeviceApplicationIntegrity_GetIntegrityToken "
                                   "request=6 type=0x3271abda error=-20000\n");
  CHECK(library::needed_device_attestation(write("attest.log", refused +
      "Unity stack line\n  111.0 1 I [launch] Terminal guest process exit status=0\n")));
  CHECK_FALSE(library::needed_device_attestation(write("attest-played.log", refused +
      "  900.0 1 I [launch] Terminal guest process exit status=0\n")));
  CHECK_FALSE(library::needed_device_attestation(write("attest-none.log",
      "  1.0 1 I [launch] Process started\n")));
  // Issue 92: Unity's graphics warning, answered by Venture, then the game quit.
  const auto dialog = std::string("  15989.612 79632 W [dialog] Shown without presentation: Warning: Your device does "
                                  "not match the hardware requirements of this application.\n"
                                  "  15989.613 79632 W [dialog] Buttons: Continue, Abort; Venture answers \"Abort\"\n");
  CHECK(library::game_dialog(write("dialog.log", "  15985.0 1 I [launch] Process started\n" + dialog +
        "  15990.0 1 I [launch] Terminal guest process exit status=1\n")) ==
        "Warning: Your device does not match the hardware requirements of this application.");
  // A game that played on after a dialog, or showed none, was not closed by one.
  CHECK(library::game_dialog(write("dialog-played.log", dialog +
        "  15999.0 1 I [xr] Frames submitted=720 xrEndFrame_errors=0 submission_fps=72.00 runtime_period_hz=72.00\n"
        "  16000.0 1 I [launch] Terminal guest process exit status=0\n")).empty());
  CHECK(library::game_dialog(write("dialog-late.log", dialog +
        "  16100.0 1 I [launch] Terminal guest process exit status=0\n")).empty());
  CHECK(library::game_dialog(write("dialog-none.log", "  1.0 1 I [launch] Process started\n")).empty());
  fs::remove_all(dir);
}

TEST_CASE("a runtime that ends on a fatal signal reports the signal and its trap, not a later error line") {
  // Issue 58: Unity's non-fatal HTTPS error was logged after the crash that ended the run.
  const std::string ssl = "  5.9 1 E [Unity] javax.net.ssl.SSLHandshakeException: (handshake_failure) Received fatal alert\n";
  const std::string trap = "  8.5 2 E [a32-abi] unsupported libmediandk.so!AMediaExtractor_new() -> unknown; "
                           "descriptor missing; adapter required\n";
  const std::string signal = "  8.5 2 E [libc] Fatal signal 31 (SIGSYS), code 1 (SYS_SECCOMP) in tid 1013, pid 1000 (game)\n"
                             "  8.5 2 E [signal]     r0  f7fa7540  r1  04772de0\n";
  auto failure = library::runtime_failure(ssl + trap + signal + ssl, 159);
  CHECK(failure == "The runtime stopped unexpectedly (exit code 159). Last error: unsupported "
                   "libmediandk.so!AMediaExtractor_new() -> unknown; descriptor missing; adapter required "
                   "(Fatal signal 31 (SIGSYS), code 1 (SYS_SECCOMP) in tid 1013, pid 1000 (game))");
  CHECK(library::runtime_failure(ssl + "  9.0 2 E [hle] unimplemented libfoo.so!bar called from x+0x1 (y+0x1)\n" +
                                     signal, 159).find("Last error: unimplemented libfoo.so!bar") != std::string::npos);
  // A plain crash names its signal; a trap logged before an earlier, handled signal is not the cause.
  const std::string segv = "  9.0 3 E [libc] Fatal signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x0 in tid 1003\n";
  CHECK(library::runtime_failure(ssl + segv + ssl, 139) ==
        "The runtime stopped unexpectedly (exit code 139). Last error: Fatal signal 11 (SIGSEGV), code 1 "
        "(SEGV_MAPERR), fault addr 0x0 in tid 1003");
  CHECK(library::runtime_failure(trap + signal + segv, 139).ends_with("Last error: Fatal signal 11 (SIGSEGV), code 1 "
                                                                       "(SEGV_MAPERR), fault addr 0x0 in tid 1003"));
  // A guest crash handler that re-raises logs no libc line: the guest fault summary for the exit's signal names it.
  const std::string unity = "  7.0 1 E [signal] guest tid 1000 signal 11 code 1 at PC 0x0, fault 0x0\n"
                            "  7.0 1 E [CRASH] Cause: null pointer dereference\n"
                            "  7.1 1 E [signal]   exidx unwind stopped: EXIDX_CANTUNWIND\n";
  CHECK(library::runtime_failure(ssl + unity, 139).ends_with("Last error: guest tid 1000 signal 11 code 1 at PC 0x0, fault 0x0"));
  CHECK(library::runtime_failure(ssl + unity, 1).ends_with("exidx unwind stopped: EXIDX_CANTUNWIND"));
  // A re-raised SIGSYS keeps the unimplemented import that raised it; other signals do not take a trap as cause.
  const std::string missing = "  6.0 1 E [hle] unimplemented libfoo.so!bar called from x+0x1 (y+0x1)\n";
  const std::string sys = "  6.1 1 E [signal] guest tid 1000 signal 31 code 1 at PC 0x1618, fault 0x1614, "
                          "terminated by the default action\n";
  CHECK(library::runtime_failure(missing + sys + ssl, 159).ends_with(
      "Last error: unimplemented libfoo.so!bar called from x+0x1 (y+0x1) (guest tid 1000 signal 31 code 1 at PC "
      "0x1618, fault 0x1614, terminated by the default action)"));
  CHECK(library::runtime_failure(missing + unity, 139).ends_with("Last error: guest tid 1000 signal 11 code 1 at PC 0x0, fault 0x0"));
  // Without a fatal signal the last error line stays the context.
  CHECK(library::runtime_failure(ssl, 1).ends_with("Last error: javax.net.ssl.SSLHandshakeException: "
                                                   "(handshake_failure) Received fatal alert"));
  // A game whose VR session was not created crashes later on the invalid
  // handle (Batman: Arkham Shadow aborted in OVRPlugin); the session is the cause.
  const std::string session = "  9.2 1 E [xr] The VR session could not be created: Oculus refused it "
                              "(XR_ERROR_GRAPHICS_DEVICE_INVALID)\n";
  const std::string abort = "  9.9 1 E [libc] Fatal signal 6 (SIGABRT), code -1 (SI_QUEUE) in tid 1001\n";
  CHECK(library::runtime_failure(session + ssl + abort, 134) ==
        "The VR session could not be created: Oculus refused it (XR_ERROR_GRAPHICS_DEVICE_INVALID). "
        "The game stopped after that (exit code 134).");
  CHECK(library::runtime_failure(session, -1073741819).ends_with("(exit code 0xC0000005)."));
  // A session created after the failure supersedes it.
  CHECK(library::runtime_failure(session + "  9.5 1 I [xr] Host xrCreateSession result=0\n" + abort, 134) ==
        "The runtime stopped unexpectedly (exit code 134). Last error: Fatal signal 6 (SIGABRT), code -1 "
        "(SI_QUEUE) in tid 1001");
}

TEST_CASE("an optional library probe is never the stop reason; a fail-fast stop names its record") {
  // A user report (H3VR2, 0.2.5): the launcher blamed Unity's probe for
  // liblibhaptics_sdk.so, which it follows by loading libhaptics_sdk.so. The
  // runtime logs an absent requested library as a warning, as Android logs nothing.
  const std::string probe = "  12202.583 13404 I [java] Loading guest library liblibhaptics_sdk.so\n"
                            "  12202.583 13404 W [linker] library not found: liblibhaptics_sdk.so\n"
                            "  12202.583 13404 W [java] load_guest_library: library not found: liblibhaptics_sdk.so\n"
                            "  12202.584 13404 I [java] Loading guest library libhaptics_sdk.so\n"
                            "  12202.661 13404 I [xr] Guest instance created for com.rustltd.h3vr2 on SteamVR/OpenXR\n";
  constexpr int fail_fast = -1073740791;  // 0xC0000409
  CHECK(library::runtime_failure(probe, fail_fast) == "The runtime stopped unexpectedly (exit code 0xC0000409).");
  // A __fastfail in a host library: the supervisor quotes Windows Error Reporting's record.
  const std::string wer = "  12211.283 30416 E [runtime] The app process ended with status 0xC0000409 (a fail-fast "
                          "stop, which no crash handler sees). Windows Error Reporting: exception 0xc0000409 in "
                          "vrclient_x64.dll+0x1a2b3\n";
  CHECK(library::runtime_failure(probe + wer, fail_fast) ==
        "The app process ended with status 0xC0000409 (a fail-fast stop, which no crash handler sees). Windows "
        "Error Reporting: exception 0xc0000409 in vrclient_x64.dll+0x1a2b3");
  // Venture's own deliberate stop (a failed JIT assertion, then std::terminate) names its cause and dump.
  const std::string abort = "  12205.1 428 E [jit] JIT assertion failed: false (Unreachable code!)\n"
                            " E [runtime] Host abort: std::terminate was called: JIT assertion failed: false "
                            "(Unreachable code!) (thread 428)\n"
                            " E [host-stack]   #0 venture-runtime.exe+0x1234\n"
                            " I [runtime] Crash dump: C:\\logs\\runtime-com.rustltd.h3vr2.dmp\n";
  CHECK(library::runtime_failure(probe + abort, fail_fast) ==
        "Host abort: std::terminate was called: JIT assertion failed: false (Unreachable code!) (thread 428) "
        "Crash dump: C:\\logs\\runtime-com.rustltd.h3vr2.dmp");
}

TEST_CASE("an uncaught Java exception that closed the app is the stop reason, not a later error line") {
  // Pinball FX VR: ProfileInstaller's NoClassDefFoundError closed the app; the
  // report quoted an unrelated error line logged before it, then ones logged after.
  const std::string fatal = "  30398.1 9 E [AndroidRuntime] FATAL EXCEPTION: pool-3-thread-1: "
                            "java.lang.NoClassDefFoundError: android/content/pm/PackageManager$PackageInfoFlags\n";
  const std::string after = "  30400.7 1 E [OVRPlugin] InitializePerfMetricsUpdateMask() failed\n"
                            "  30401.0 1 E [AndroidRuntime] FATAL EXCEPTION: main: java.lang.IllegalStateException\n";
  CHECK(library::runtime_failure("  30393.2 1 E [framework] some earlier error\n" + fatal + after, 1) ==
        "The runtime stopped unexpectedly (exit code 1). Last error: FATAL EXCEPTION: pool-3-thread-1: "
        "java.lang.NoClassDefFoundError: android/content/pm/PackageManager$PackageInfoFlags");
}

TEST_CASE("a game closed while hung reports that it stopped responding, not a stall snapshot line") {
  // A user report (Max Mustard, 0.1.4.2): the game froze, the user closed it, and the
  // launcher quoted the stall snapshot's last thread row as "Last error".
  const std::string frames = "  667.3 1 I [xr] Frames submitted=2100 xrEndFrame_errors=0 submission_fps=83.36 "
                             "runtime_period_hz=90.00\n";
  const std::string header = "  672.8 9 E [startup-snapshot] No frame submitted for 5 s while the game has focus; "
                             "capturing thread state\n";
  const std::string rows = "  672.8 9 E [startup-snapshot] raw guest stacks reason=frame-stall registry_available=true "
                           "dropped=0 state=last-saved\n"
                           "  672.8 9 E [startup-snapshot] guest tid=1035 pc=0x7ef43b6a27d8 (host call "
                           "libvulkan.so!vkWaitForFences) lr=0x7ef43d16038c sp=0x7ef4fc900a00\n"
                           "  672.8 9 E [startup-snapshot] guest tid=1055 pc=0x0 lr=0x0 sp=0x7ef52fc8c000\n";
  const std::string freeze = "  697.8 9 E [startup-snapshot] No frame submitted for 30 s while the game has focus; "
                             "capturing thread state and a native dump\n";
  const std::string unity = "  697.8 9 E [Unity] A scripted object has a different serialization layout when loading.\n";
  const std::string quit = "  15672.8 9 I [launch] Shutdown requested; posting Android lifecycle teardown\n"
                           "  15683.2 9 W [launch] Stopping app worker after shutdown request or teardown grace expired\n";
  CHECK(library::runtime_failure(frames + unity + header + rows + quit, 124) ==
        "The game stopped responding (no new frame for 5 s) and was closed (exit code 124).");
  CHECK(library::runtime_failure(frames + header + rows + unity + freeze + rows, -1) ==
        "The game stopped responding (no new frame for 30 s) and was closed (exit code 0xFFFFFFFF).");
  // The snapshot can be longer than the log tail the launcher reads: its rows alone still mean a hang.
  CHECK(library::runtime_failure(rows, 124) == "The game stopped responding and was closed (exit code 124).");
  // Frames after a stall (a long level load): the run did not end hung, and snapshot rows are never the error.
  CHECK(library::runtime_failure(header + rows + frames + unity, 1) ==
        "The runtime stopped unexpectedly (exit code 1). Last error: A scripted object has a different "
        "serialization layout when loading.");
  CHECK(library::runtime_failure(header + rows + frames, 1) == "The runtime stopped unexpectedly (exit code 1).");
  // A crash outranks the stall.
  const std::string segv = "  700.0 3 E [libc] Fatal signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x0 in tid 1003\n";
  CHECK(library::runtime_failure(header + rows + segv, 139).ends_with("Last error: Fatal signal 11 (SIGSEGV), code 1 "
                                                                       "(SEGV_MAPERR), fault addr 0x0 in tid 1003"));
}

TEST_CASE("a GPU device loss is reported as the reason, not as a hang") {
  // A Pavlov report (0.2.5, RX 6750 XT): the device-loss path logs every guest
  // thread's stack as a snapshot before ending the app, so the launcher said the
  // game stopped responding, and a repeated error summary came after the loss.
  const std::string lost =
      "  537.552 3 W [vulkan-fault] lost device: AMD Radeon RX 6750 XT (vendor=0x1002, device=0x73df)\n"
      "  537.557 3 E [signal] guest tid 1024: vkQueueSubmit returned VK_ERROR_DEVICE_LOST; guest registers and "
      "frames:\n"
      "  537.574 3 E [startup-snapshot] raw guest stacks reason=vulkan-device-lost registry_available=true "
      "dropped=0 state=last-saved\n"
      "  537.575 3 E [startup-snapshot] guest tid=1000 pc=0x100000009f28 (host call libc.so!usleep) lr=0x0 "
      "sp=0x1000044045f0\n"
      "  537.696 3 E [vulkan-fault] Native Vulkan device lost on guest tid 1024; ending the app as a fatal error\n"
      "  537.704 5 E [bhaptics] getBondedDevices: Need android.permission.BLUETOOTH_CONNECT permission (3 times "
      "in the last 9.5 s)\n";
  CHECK(library::runtime_failure(lost, 1) ==
        "The runtime stopped unexpectedly (exit code 1). Last error: Native Vulkan device lost on guest tid 1024; "
        "ending the app as a fatal error");
  // #236: shutdown flushed more than a live log tail of repeated stack rows.
  const auto path = fs::temp_directory_path() / ("venture-loss-" + std::to_string(current_process_id()));
  {
    std::ofstream out(path, std::ios::binary);
    out << lost;
    for (int i = 0; i < 300; ++i)
      out << "  537.705 5 E [startup-snapshot] guest tid=1054 frame=3 pc=0x30000ef774 (1 times in the last 0.3 s)\n";
  }
  const auto failure = library::runtime_failure(runtime_failure_tail(path, {}), 1);
  fs::remove(path);
  CHECK(failure == library::runtime_failure(lost, 1));
  // ANGLE's GL_CONTEXT_LOST ends the app the same way.
  const std::string angle =
      "  12.0 3 E [startup-snapshot] guest tid=1000 pc=0x0 lr=0x0 sp=0x0\n"
      "  12.1 3 E [gfx] ANGLE: GL_CONTEXT_LOST (glGetError); the GPU device was lost, ending the app as a fatal "
      "error\n";
  CHECK(library::runtime_failure(angle, 1).ends_with(
      "Last error: ANGLE: GL_CONTEXT_LOST (glGetError); the GPU device was lost, ending the app as a fatal error"));

  // A capture tool injected into the game (Medal on an AMD RX 6750 XT): the
  // launcher names it before the device loss, from the runtime's last check.
  const std::string medal =
      "  2.0 1 W [modules] Injected modules: Medal\n"
      "  500.0 3 I [modules] Injected module: C:\\Users\\u\\AppData\\Local\\Medal\\MedalHook_x64.dll (product "
      "\"Medal\")\n"
      "  537.0 3 W [modules] Injected modules: Medal, OBS Studio\n";
  CHECK(library::runtime_failure(medal + lost, 1) ==
        "The runtime stopped unexpectedly (exit code 1). Capture or overlay programs (Medal, OBS Studio) were loaded "
        "into the game. Close them fully, then try again. Last error: Native Vulkan device lost on guest tid 1024; "
        "ending the app as a fatal error");
  CHECK(library::runtime_failure("  2.0 1 W [modules] Injected modules: Medal\n" + angle, 1)
            .starts_with("The runtime stopped unexpectedly (exit code 1). A capture or overlay program (Medal) was "
                         "loaded into the game. Close it fully, then try again. Last error: ANGLE: GL_CONTEXT_LOST"));
  // The last check found none: nothing to name.
  CHECK(library::runtime_failure(medal + "  537.5 3 I [modules] Injected modules: none\n" + lost, 1) ==
        "The runtime stopped unexpectedly (exit code 1). Last error: Native Vulkan device lost on guest tid 1024; "
        "ending the app as a fatal error");
  // A crash that is not a device loss is not blamed on them.
  const std::string segv = "  700.0 3 E [libc] Fatal signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x0 in tid 3\n";
  CHECK(library::runtime_failure(medal + segv, 139).find("overlay") == std::string::npos);
}

TEST_CASE("injected modules: what counts as injected, its program name and the log lines") {
  using namespace venture::injected_modules;
  const std::vector<std::string> roots = {"C:\\Windows\\System32", "C:\\Windows\\SysWOW64", "C:\\Windows\\WinSxS",
                                          "C:\\Program Files\\Venture\\", "D:\\Steam\\steamapps\\common\\SteamVR"};
  // Windows' folders (the DriverStore is in System32), Venture's install and the runtime: case and separators aside.
  CHECK(inside("C:\\WINDOWS\\system32\\kernel32.dll", roots, true));
  CHECK(inside("c:/windows/System32/DriverStore/FileRepository/u0401234.inf_amd64/B401/amdvlk64.dll", roots, true));
  CHECK(inside("C:\\Windows\\WinSxS\\amd64_microsoft.windows.common-controls\\comctl32.dll", roots, true));
  CHECK(inside("C:\\Program Files\\Venture\\java\\bin\\server\\jvm.dll", roots, true));
  CHECK(inside("C:\\Program Files\\Venture\\libEGL.dll", roots, true));
  CHECK(inside("D:\\Steam\\steamapps\\common\\SteamVR\\bin\\win64\\vrclient_x64.dll", roots, true));
  // Not a prefix of a different folder, and not elsewhere.
  CHECK_FALSE(inside("C:\\Program Files\\Venture Tools\\hook.dll", roots, true));
  CHECK_FALSE(inside("C:\\Windows\\System32", roots, true));
  CHECK_FALSE(inside("C:\\Users\\u\\AppData\\Local\\Medal\\app-4.2\\MedalHook_x64.dll", roots, true));
  CHECK_FALSE(inside("C:\\Windows\\Temp\\hook.dll", roots, true));
  // Linux paths compare exactly.
  const std::vector<std::string> posix = {"/usr/lib"};
  CHECK(inside("/usr/lib/libc.so.6", posix, false));
  CHECK_FALSE(inside("/USR/lib/libc.so.6", posix, false));

  // The program a user knows: product, else description, else file name.
  const Module medal{"C:\\Users\\u\\AppData\\Local\\Medal\\MedalHook_x64.dll", "Medal", "Medal B.V.", "Medal hook",
                     "4.2.0.0"};
  const Module described{"C:\\Tools\\capture64.dll", "", "Example Co", "Example Capture Hook", ""};
  const Module bare{"C:\\Tools\\inject64.dll"};
  const Module comma{"/opt/x/libhook.so", "Hook, Inc. Overlay"};
  CHECK(program_name(medal) == "Medal");
  CHECK(program_name(described) == "Example Capture Hook");
  CHECK(program_name(bare) == "inject64.dll");
  CHECK(program_name(comma) == "Hook Inc. Overlay");
  const Module medal_overlay{"C:\\Users\\u\\AppData\\Local\\Medal\\MedalOverlay.dll", "Medal"};
  CHECK(summary(std::vector<Module>{medal, medal_overlay, bare}) == "Medal, inject64.dll");
  CHECK(summary(std::vector<Module>{}) == "none");
  CHECK(detail(medal) == "C:\\Users\\u\\AppData\\Local\\Medal\\MedalHook_x64.dll (product \"Medal\", company "
                         "\"Medal B.V.\", version \"4.2.0.0\")");
  CHECK(detail(described) == "C:\\Tools\\capture64.dll (company \"Example Co\", description \"Example Capture Hook\")");
  CHECK(detail(bare) == "C:\\Tools\\inject64.dll");

  // Read back from a runtime log: the last summary, every detail once.
  const std::string log = "  1.0 1 I [modules] Injected module: C:\\a.dll\r\n"
                          "  1.0 1 W [modules] Injected modules: A\r\n"
                          "  2.0 1 I [other] Injected modules: not a module line\n"
                          "  3.0 1 I [modules] Injected module: C:\\b.dll (product \"B\")\n"
                          "  3.0 1 I [modules] Injected module: C:\\a.dll\n"
                          "  3.0 1 W [modules] Injected modules: A, B\n";
  CHECK(last_programs(log) == "A, B");
  CHECK(details(log) == std::vector<std::string>{"C:\\a.dll", "C:\\b.dll (product \"B\")"});
  CHECK(last_programs(log + "  4.0 1 I [modules] Injected modules: none\n").empty());
  CHECK(last_programs("").empty());
  // The program that started Venture (Steam, from a library shortcut): the folders of its
  // ancestors, not the system's or Venture's own, and its modules listed but never named.
  const std::vector<std::string> ancestors = {"C:\\Program Files\\Venture\\venture.exe",
                                              "D:\\Steam\\steam.exe", "C:\\WINDOWS\\explorer.exe",
                                              "C:\\Windows\\System32\\svchost.exe", "d:/steam/steamwebhelper.exe"};
  const std::vector<std::string> excluded = {"C:\\Windows", "C:\\Program Files\\Venture"};
  CHECK(starter_folders(ancestors, excluded, true) == std::vector<std::string>{"D:\\Steam"});
  CHECK(starter_folders(std::vector<std::string>{"/usr/bin/bash", "/home/u/.steam/steam/ubuntu12_32/steam"},
                        std::vector<std::string>{"/usr"}, false) ==
        std::vector<std::string>{"/home/u/.steam/steam/ubuntu12_32"});
  CHECK(starter_folders(std::vector<std::string>{"steam.exe", "/init"}, excluded, true).empty());
  Module overlay{"D:\\Steam\\gameoverlayrenderer64.dll", "Steam", "Valve Corporation"};
  overlay.from_starter = inside(overlay.path, starter_folders(ancestors, excluded, true), true);
  CHECK(overlay.from_starter);
  CHECK(summary(std::vector<Module>{overlay}) == "none");
  CHECK(summary(std::vector<Module>{overlay, medal}) == "Medal");
  CHECK(detail(overlay) == "D:\\Steam\\gameoverlayrenderer64.dll (product \"Steam\", company \"Valve Corporation\", "
                           "from the program that started Venture)");
  CHECK(detail(Module{"D:\\Steam\\x.dll", "", "", "", "", true}) ==
        "D:\\Steam\\x.dll (from the program that started Venture)");
  CHECK(device_loss_advice("Medal") ==
        "A capture or overlay program (Medal) was loaded into the game. Close it fully, then try again.");

  // A forced check is logged, also when it finds nothing (the runtime tests in this
  // process may have made the first check already).
  {
    const auto path = fs::temp_directory_path() / ("venture-modules-log-" + std::to_string(current_process_id()));
    const auto level = log::level();  // other tests may have raised it
    log::set_level(log::Level::info);
    log::set_file(paths::utf8(path));
    log_loaded(true);
    log::set_file("");
    log::set_level(level);
    std::ifstream in(path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    in.close();
    fs::remove(path);
    CHECK(text.find("[modules] Injected modules: ") != std::string::npos);
  }

  // This process: whatever is listed comes from none of the system's folders.
  const auto modules = scan();
  for (const auto &module : modules) {
    INFO(module.path);
    CHECK_FALSE(module.path.empty());
#ifdef _WIN32
    std::string low = module.path;
    for (auto &c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
    CHECK(low.find("\\system32\\") == std::string::npos);
    CHECK(low.find("\\winsxs\\") == std::string::npos);
#endif
  }
}

TEST_CASE("a HotSpot fatal error report names the native crash like Venture's crash reporter") {
  // AC Nexus on AMD: a crash in the Vulkan loader on Unity's Java render thread
  // went to HotSpot's handler, which exits 1; the launcher showed a missing
  // library logged earlier as the reason.
  const std::string windows =
      "#\n# A fatal error has been detected by the Java Runtime Environment:\n#\n"
      "#  EXCEPTION_ACCESS_VIOLATION (0xc0000005) at pc=0x00007ff890c486d0, pid=16840, tid=32948\r\n#\n"
      "# JRE version: OpenJDK Runtime Environment Temurin-21.0.12.1+1 (21.0.12.1+1)\n"
      "# Problematic frame:\n# C  [vulkan-1.dll+0x486d0]\n#\n"
      "---------------  T H R E A D  ---------------\n\n"
      "Current thread (0x00000264a1392dc0):  JavaThread \"UnityMain\"        [_thread_in_native, id=32948]\n";
  CHECK(venture::hotspot_fatal_summary(windows) ==
        "Host exception 0xc0000005 at vulkan-1.dll+0x486d0 (Java thread UnityMain)");
  const std::string linux_report =
      "# A fatal error has been detected by the Java Runtime Environment:\n"
      "#  SIGSEGV (0xb) at pc=0x00007f3c2a3b4000, pid=4242, tid=4250\n"
      "# Problematic frame:\n# C  [libvulkan.so.1+0x2a3b4]  vkQueueSubmit+0x14\n"
      "Current thread (0x00007f3c00001000):  VMThread \"VM Thread\" [stack: 0x1,0x2] [id=4250]\n";
  CHECK(venture::hotspot_fatal_summary(linux_report) ==
        "Host exception 0xb at libvulkan.so.1+0x2a3b4 (vkQueueSubmit+0x14) (VMThread \"VM Thread\")");
  CHECK(venture::hotspot_fatal_summary(
            "# A fatal error has been detected by the Java Runtime Environment:\n"
            "#  Internal Error (g1PageBasedVirtualSpace.cpp:42), pid=1, tid=2\n") ==
        "Java runtime fatal error: Internal Error (g1PageBasedVirtualSpace.cpp:42), pid=1, tid=2");
  CHECK(venture::hotspot_fatal_summary(
            "#\n# There is insufficient memory for the Java Runtime Environment to continue.\n"
            "# Native memory allocation (mmap) failed to map 65536 bytes.\n") ==
        "Java runtime fatal error: There is insufficient memory for the Java Runtime Environment to continue.");
  CHECK(venture::hotspot_fatal_summary("  1.0 1 E [linker] library not found: libMemoryPolling.so\n").empty());
}

TEST_CASE("shortcut update prompts default on and can be disabled independently") {
  Directory d;
  paths::atomic_write(d.root / "settings.json", R"({"checkForUpdates":true})");
  auto settings = library::Settings::load(d.root);
  CHECK(settings.shortcut_updates);
  settings.shortcut_updates = false;
  settings.save(d.root);
  const auto saved = library::Settings::load(d.root);
  CHECK_FALSE(saved.shortcut_updates);
  CHECK(saved.check_updates);
}

TEST_CASE("updates pick this platform's release file and its checksum") {
  using namespace venture::launcher;
  const auto release = Json::parse(R"({"assets": [
    {"name": "SHA256SUMS", "size": 300, "browser_download_url": "https://github.com/Villagers654/Venture/releases/download/v9/SHA256SUMS"},
    {"name": "Venture-9-linux-x86_64.AppImage", "size": 7, "browser_download_url": "https://github.com/Villagers654/Venture/releases/download/v9/Venture-9-linux-x86_64.AppImage"},
    {"name": "Venture-9-linux-aarch64.AppImage", "size": 7, "browser_download_url": "https://github.com/Villagers654/Venture/releases/download/v9/Venture-9-linux-aarch64.AppImage"},
    {"name": "Venture-windows64-setup.exe", "size": 9, "browser_download_url": "https://evil.example/Venture-windows64-setup.exe"},
    {"name": "Venture-windows64.zip", "size": 8, "browser_download_url": "https://github.com/Villagers654/Venture/releases/download/v9/Venture-windows64.zip"},
    {"name": "venture-9-android-arm64.apk", "size": 6, "browser_download_url": "https://github.com/Villagers654/Venture/releases/download/v9/venture-9-android-arm64.apk"}]})");
  const auto apk = update::pick(release, update::Method::apk);
  REQUIRE(apk);
  CHECK(apk->name == "venture-9-android-arm64.apk");
  const auto image = update::pick(release, update::Method::appimage);
  REQUIRE(image);
#if defined(__aarch64__) || defined(_M_ARM64)
  CHECK(image->name == "Venture-9-linux-aarch64.AppImage");
#else
  CHECK(image->name == "Venture-9-linux-x86_64.AppImage");
#endif
  CHECK(image->size == 7);
  // Only GitHub serves Venture's releases.
  CHECK_FALSE(update::pick(release, update::Method::installer));
  CHECK_FALSE(update::pick(release, update::Method::page));
  CHECK(update::sums(release));
  const std::string a(64, 'A'), b(64, 'b');
  const auto text = a + "  Venture-windows64-setup.exe\r\n" + b + " *Venture-9-linux-x86_64.AppImage\n" + "zz  bad\n";
  CHECK(update::expected_sum(text, "Venture-windows64-setup.exe") == std::string(64, 'a'));
  CHECK(update::expected_sum(text, "Venture-9-linux-x86_64.AppImage") == b);
  CHECK(update::expected_sum(text, "Venture-windows64.zip").empty());
}

TEST_CASE("update check compares versions, pre-releases before their release") {
  using namespace venture::launcher;
  CHECK(update::newer_version("v0.3.0", "0.2.5"));
  CHECK(update::newer_version("v0.2.5.1", "0.2.5"));
  CHECK_FALSE(update::newer_version("v0.2.5", "0.2.5"));
  CHECK_FALSE(update::newer_version("v0.2.5", "0.3.0-alpha"));
  // A pre-release moves on to its release and later ones, never back.
  CHECK(update::newer_version("v0.3.0", "0.3.0-alpha.1"));
  CHECK(update::newer_version("v0.3.1", "0.3.0-alpha"));
  CHECK_FALSE(update::newer_version("v0.3.0-alpha", "0.3.0"));
  // Pre-releases of one version in semantic versioning's order: numbers
  // numerically, below words, and a longer suffix after its prefix.
  CHECK(update::newer_version("v0.3.0-alpha.2", "0.3.0-alpha.1"));
  CHECK(update::newer_version("v0.3.0-alpha.10", "0.3.0-alpha.9"));
  CHECK(update::newer_version("v0.3.0-alpha.1", "0.3.0-alpha"));
  CHECK(update::newer_version("v0.3.0-alpha.beta", "0.3.0-alpha.1"));
  CHECK(update::newer_version("v0.3.0-beta", "0.3.0-alpha.7"));
  CHECK(update::newer_version("v0.3.0-rc.1", "0.3.0-beta.2"));
  CHECK_FALSE(update::newer_version("v0.3.0-alpha.2", "0.3.0-alpha.2"));
  CHECK_FALSE(update::newer_version("v0.3.0-alpha.1", "0.3.0-alpha.2"));
  CHECK(update::compare_versions("0.3.0-alpha.02", "0.3.0-alpha.2") == 0);
  CHECK(update::compare_versions("v0.3", "0.3.0.0") == 0);
  CHECK(update::newer_version("v0.3.0-alpha.1", "0.2.5.1"));
  CHECK_FALSE(update::newer_version("v0.3.x", "0.2.5"));
  CHECK_FALSE(update::newer_version("v0..3", "0.2.5"));
  CHECK_FALSE(update::newer_version("v0.3.0-", "0.2.5"));
  CHECK_FALSE(update::newer_version("v0.3.0-alpha..1", "0.2.5"));
  CHECK_FALSE(update::newer_version("", "0.2.5"));
  CHECK_FALSE(update::compare_versions("0.3.0", "nightly"));
  CHECK(update::prerelease("0.3.0-alpha.2"));
  CHECK(update::prerelease("v0.3.0-rc"));
  CHECK_FALSE(update::prerelease("0.2.5.1"));
  CHECK_FALSE(update::prerelease("0.3.0-"));
}

TEST_CASE("update channels: what each offers, and when Stable goes back") {
  using namespace venture::launcher;
  using update::Channel;
  // Stable: full releases that are later; never a pre-release.
  CHECK(update::offered("v0.2.5.1", "0.2.5", Channel::stable));
  CHECK_FALSE(update::offered("v0.3.0-alpha.2", "0.2.5.1", Channel::stable));
  // A release build is never offered an older or the same release.
  CHECK_FALSE(update::offered("v0.2.5", "0.2.5.1", Channel::stable));
  CHECK_FALSE(update::offered("v0.2.5.1", "0.2.5.1", Channel::stable));
  // Experimental: anything later, pre-release or not; never older.
  CHECK(update::offered("v0.3.0-alpha.2", "0.2.5.1", Channel::experimental));
  CHECK(update::offered("v0.3.0-alpha.3", "0.3.0-alpha.2", Channel::experimental));
  CHECK(update::offered("v0.3.0", "0.3.0-alpha.3", Channel::experimental));
  CHECK_FALSE(update::offered("v0.2.5.1", "0.3.0-alpha.2", Channel::experimental));
  CHECK_FALSE(update::offered("v0.3.0-alpha.1", "0.3.0-alpha.2", Channel::experimental));
  // A pre-release build on Stable is offered the latest stable release, older or newer.
  CHECK(update::offered("v0.2.5.1", "0.3.0-alpha.2", Channel::stable));
  CHECK(update::offered("v0.3.0", "0.3.0-alpha.2", Channel::stable));
  CHECK(update::offered("v0.3.1", "0.3.0-alpha.2", Channel::stable));
  CHECK_FALSE(update::offered("v0.3.0-alpha.3", "0.3.0-alpha.2", Channel::stable));
  CHECK_FALSE(update::offered("nightly", "0.3.0-alpha.2", Channel::stable));
  // Android refuses an APK whose version code (major.minor.patch) is lower.
  CHECK(update::android_refuses("v0.2.5.1", "0.3.0-alpha.2"));
  CHECK_FALSE(update::android_refuses("v0.3.0", "0.3.0-alpha.2"));  // same code
  CHECK_FALSE(update::android_refuses("v0.3.1", "0.3.0-alpha.2"));
  CHECK_FALSE(update::android_refuses("v0.2.5.1", "0.2.5"));
}

TEST_CASE("a new version takes its own build's update channel; a choice holds until then") {
  using namespace venture::launcher;
  using update::Channel;
  CHECK(update::channel_of("0.3.0-alpha.2") == Channel::experimental);
  CHECK(update::channel_of("0.3.0") == Channel::stable);
  CHECK(update::channel_for_run("", "0.2.5") == Channel::stable);
  CHECK(update::channel_for_run("0.2.5", "0.3.0-alpha.1") == Channel::experimental);
  CHECK_FALSE(update::channel_for_run("0.3.0-alpha.1", "0.3.0-alpha.1"));

  Directory d;
  auto settings = library::Settings::defaults(d.root);
  CHECK_FALSE(settings.experimental_updates);
  // A first run (or an upgrade from a version that kept no record) of a pre-release.
  CHECK(update::adopt_build_channel(settings, "0.3.0-alpha.1"));
  CHECK(settings.experimental_updates);
  CHECK(settings.last_run_version == "0.3.0-alpha.1");
  // The user picks Stable; running the same build again keeps that choice.
  settings.experimental_updates = false;
  settings.save(d.root);
  settings = library::Settings::load(d.root);
  CHECK_FALSE(settings.experimental_updates);
  CHECK(settings.last_run_version == "0.3.0-alpha.1");
  CHECK_FALSE(update::adopt_build_channel(settings, "0.3.0-alpha.1"));
  CHECK_FALSE(settings.experimental_updates);
  // Another pre-release (an update, another AppImage file) sets experimental again.
  CHECK(update::adopt_build_channel(settings, "0.3.0-alpha.2"));
  CHECK(settings.experimental_updates);
  // A stable build installed over it switches back to stable.
  CHECK(update::adopt_build_channel(settings, "0.3.0"));
  CHECK_FALSE(settings.experimental_updates);
  // The user picks Experimental on a stable build; it holds for that build.
  settings.experimental_updates = true;
  CHECK_FALSE(update::adopt_build_channel(settings, "0.3.0"));
  CHECK(settings.experimental_updates);
  settings.save(d.root);
  CHECK(paths::read_json(d.root / "settings.json").value("updateChannel", "") == "experimental");
  CHECK(library::Settings::load(d.root).experimental_updates);
}

TEST_CASE("the experimental channel takes the newest non-draft release of a release list") {
  using namespace venture::launcher;
  using update::Channel;
  // GitHub's /releases, newest first by date, which is not trusted for order.
  const auto list = Json::parse(R"([
    {"tag_name": "v0.3.1-alpha.1", "draft": true, "prerelease": true},
    {"tag_name": "v0.3.0-alpha.3", "draft": false, "prerelease": true},
    {"tag_name": "v0.2.5.1", "draft": false, "prerelease": false},
    {"tag_name": "v0.3.0-alpha.10", "draft": false, "prerelease": true},
    {"tag_name": "nightly", "draft": false, "prerelease": true},
    {"tag_name": "v0.2.5", "draft": false, "prerelease": false},
    "junk"])");
  const Json* newest = update::newest_release(list, Channel::experimental);
  REQUIRE(newest);
  CHECK(newest->value("tag_name", "") == "v0.3.0-alpha.10");
  const Json* stable = update::newest_release(list, Channel::stable);
  REQUIRE(stable);
  CHECK(stable->value("tag_name", "") == "v0.2.5.1");
  // A full release that overtakes the pre-releases is the newest.
  auto later = list;
  later.push_back(Json{{"tag_name", "v0.3.0"}, {"draft", false}, {"prerelease", false}});
  CHECK(update::newest_release(later, Channel::experimental)->value("tag_name", "") == "v0.3.0");
  // GitHub's flag marks a pre-release even without a suffix.
  const auto flagged = Json::parse(R"([{"tag_name": "v0.4.0", "draft": false, "prerelease": true}])");
  CHECK(update::newest_release(flagged, Channel::experimental));
  CHECK_FALSE(update::newest_release(flagged, Channel::stable));
  CHECK_FALSE(update::newest_release(Json::parse(R"([{"tag_name": "v1.0.0", "draft": true}])"), Channel::experimental));
  CHECK_FALSE(update::newest_release(Json::parse("[]"), Channel::experimental));
  CHECK_FALSE(update::newest_release(Json::parse("{}"), Channel::experimental));
}

TEST_CASE("pre-release assets are picked for each update method and processor") {
  using namespace venture::launcher;
  const std::string base = "https://github.com/Villagers654/Venture/releases/download/v0.3.0-alpha.2/";
  auto asset = [&](std::string name) {
    return Json{{"name", name}, {"size", 5}, {"browser_download_url", base + name}};
  };
  // Packages carry the plain numbers; a suffix in a name is accepted too.
  const Json release{{"tag_name", "v0.3.0-alpha.2"}, {"prerelease", true},
                     {"assets", Json::array({asset("SHA256SUMS"), asset("Venture-windows64-setup.exe"),
                                             asset("Venture-0.3.0-linux-x86_64.AppImage"),
                                             asset("Venture-0.3.0-alpha.2-linux-aarch64.AppImage"),
                                             asset("Venture-0.3.0-linux-aarch64.tar.gz"),
                                             asset("venture-0.3.0-android-arm64.apk")})}};
  CHECK(update::pick(release, update::Method::installer)->name == "Venture-windows64-setup.exe");
  CHECK(update::pick(release, update::Method::apk)->name == "venture-0.3.0-android-arm64.apk");
  CHECK(update::pick(release, update::Method::appimage, "x86_64")->name == "Venture-0.3.0-linux-x86_64.AppImage");
  CHECK(update::pick(release, update::Method::appimage, "aarch64")->name ==
        "Venture-0.3.0-alpha.2-linux-aarch64.AppImage");
  CHECK_FALSE(update::pick(release, update::Method::page));
  CHECK(update::sums(release));
#ifndef _WIN32
  // An extracted tarball updates from this processor's tarball.
  CHECK(update::pick(release, update::Method::folder, "aarch64")->name == "Venture-0.3.0-linux-aarch64.tar.gz");
  CHECK_FALSE(update::pick(release, update::Method::folder, "x86_64"));
#endif
  // A release without this processor's AppImage falls back to the page (no file).
  const Json x86_only{{"assets", Json::array({asset("Venture-0.3.0-linux-x86_64.AppImage")})}};
  CHECK_FALSE(update::pick(x86_only, update::Method::appimage, "aarch64"));
}

TEST_CASE("a folder update replaces the launcher and removes obsolete files at the next start") {
  using namespace venture::launcher;
  const std::string base = "https://github.com/Villagers654/Venture/releases/download/v0.3.0-alpha.19/";
  const Json release{{"assets", Json::array({Json{{"name", "Venture-windows64.zip"}, {"size", 5},
                                                  {"browser_download_url", base + "Venture-windows64.zip"}}})}};
#ifdef _WIN32
  CHECK(update::pick(release, update::Method::folder)->name == "Venture-windows64.zip");
#endif
  const auto dir = fs::temp_directory_path() / ("venture-folder-update-" + std::to_string(current_process_id()));
  std::error_code ec;
  fs::remove_all(dir, ec);
  const auto root = dir / "Venture", staged = dir / "staged";
  auto write = [](const fs::path &file, std::string_view text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
  };
  auto read = [](const fs::path &file) { return venture::paths::read(file); };
  std::string launcher;
  bool use_array = false;
  SUBCASE("Windows ZIP with metadata map") { launcher = "venture.exe"; }
  SUBCASE("Linux tarball with metadata map") { launcher = "venture"; }
  SUBCASE("Windows ZIP with path array") {
    launcher = "venture.exe";
    use_array = true;
  }
  SUBCASE("Linux tarball with path array") {
    launcher = "venture";
    use_array = true;
  }
  // Published releases used the metadata map directly. New packages also
  // supply a path array so launchers already in the field can update.
  auto manifest = [&](std::string_view extra) {
    Json files = Json::object();
    for (const auto &name : {launcher, std::string("lib/kept.dll"), std::string(extra)})
      files[name] = {{"bytes", 7}, {"sha256", std::string(64, 'a')}};
    return Json{{"files", files}}.dump();
  };
  write(root / "release-files.json", manifest("lib/old.dll"));
  write(root / launcher, "old exe");
  write(root / "lib/old.dll", "dropped");
  write(root / "lib/kept.dll", "old kept");
  write(root / "settings-of-the-user.txt", "mine");
  const auto cached = root / ".venture-cache/com.example.game/7/users/local/cache/data.old-update";
  write(cached, "game data");
  auto incoming = Json::parse(manifest("lib/new/added.dll"));
  if (use_array) {
    incoming["metadata"] = incoming.at("files");
    incoming["files"] = Json::array({launcher, "lib/kept.dll", "lib/new/added.dll"});
  }
  write(staged / "release-files.json", incoming.dump());
  write(staged / launcher, "new exe");
  write(staged / "lib/kept.dll", "new kept");
  write(staged / "lib/new/added.dll", "added");
  update::swap_folder(staged, root, launcher);
  CHECK(read(root / launcher) == "new exe");
  CHECK(read(root / "lib/kept.dll") == "new kept");
  CHECK(read(root / "lib/new/added.dll") == "added");
  CHECK(read(root / "release-files.json").find("added.dll") != std::string::npos);
  CHECK_FALSE(fs::exists(root / "lib/old.dll"));
  // The replaced files wait aside (a running one cannot be deleted) until the next start.
  CHECK(read(root / (launcher + ".old-update")) == "old exe");
  CHECK(read(root / "lib/old.dll.old-update") == "dropped");
  update::finish_folder_update(root);
  CHECK_FALSE(fs::exists(root / (launcher + ".old-update")));
  CHECK_FALSE(fs::exists(root / "lib/old.dll.old-update"));
  CHECK_FALSE(fs::exists(root / "lib/kept.dll.old-update"));
  CHECK(read(root / "settings-of-the-user.txt") == "mine");
  CHECK(read(cached) == "game data");
  // A launcher present on disk but missing from the manifest used to restart the old build.
  write(staged / launcher, "next exe");
  const auto installed = read(root / "release-files.json");
  for (auto invalid : {"{", R"({"files":{}})", R"({"files":{"lib/kept.dll":{}}})"}) {
    write(staged / "release-files.json", invalid);
    CHECK_THROWS(update::swap_folder(staged, root, launcher));
    CHECK(read(root / "release-files.json") == installed);
    CHECK(read(root / launcher) == "new exe");
  }
  // A layout naming a file outside its folder is refused, and nothing changes.
  write(staged / "release-files.json", manifest("../escape.dll"));
  CHECK_THROWS(update::swap_folder(staged, root, launcher));
  CHECK(read(root / launcher) == "new exe");
  fs::remove_all(dir, ec);
}

TEST_CASE("store catalogs keep Meta's asset type and name language packs by file") {
  auto b = binary();
  auto &nodes = b["asset_files"]["nodes"];
  nodes[0]["asset_file_type"] = "DEFAULT";
  nodes[1]["asset_file_type"] = "LANGUAGE_PACK";
  nodes[1]["file_name"] = "ko.lang";
  nodes[2]["asset_file_type"] = "LANGUAGE_PACK";
  nodes[2]["file_name"] = "voices_all.pak";
  auto plan = meta::build_plan("123456", b);
  auto file = [&](std::string_view name) { return *std::ranges::find(plan.files, name, &meta::File::name); };
  CHECK(file("required.dat").asset_type == "default");
  CHECK(file("required.dat").language_tag.empty());
  // Asgard's Wrath 2 names its packs ko.lang; Meta lists no tag for them.
  CHECK(file("ko.lang").asset_type == "language_pack");
  CHECK(file("ko.lang").language_tag == "ko");
  CHECK(file("voices_all.pak").asset_type == "language_pack");
  CHECK(file("voices_all.pak").language_tag.empty());
  auto saved = meta::parse_plan(plan.json());
  CHECK(std::ranges::find(saved.files, "ko.lang", &meta::File::name)->language_tag == "ko");
}
TEST_CASE("the newest published Meta VR OS SDK is read from Maven and cached, never lower") {
  // Maven Central's listing of com.meta.metavr:metavr-os-jsdk, a later release added.
  CHECK(library::metavr_os_sdk_from_maven(R"(<metadata><versioning><latest>207</latest><release>207</release>
    <versions><version>207</version><version>v208</version><version>209.1</version><version>x</version></versions>
    </versioning></metadata>)") == 209);
  CHECK(library::metavr_os_sdk_from_maven("<html>not found</html>") == 0);
  Directory d;
  CHECK(library::cached_metavr_os_sdk(d.root) == 0);
  library::cache_metavr_os_sdk(d.root, 209);
  library::cache_metavr_os_sdk(d.root, 207);
  CHECK(library::cached_metavr_os_sdk(d.root) == 209);
}
TEST_CASE("a crash inside a registered OpenXR layer names that layer") {
  // Venture's crash reporter on both platforms; the last one counts.
  const std::string tail =
      "  12.0 1 E [runtime] Host exception 0xc0000005 at venture-runtime.exe+0x3de439 (thread 7)\n"
      "  13.0 1 E [runtime] Host exception 0xc0000005 at XR_APILAYER_FREDEMMOTT_d3d11_metrics64.dll+0x31c54 "
      "(thread 4908)\n"
      "  13.0 1 E [host-stack]   #0 XR_APILAYER_FREDEMMOTT_d3d11_metrics64.dll+0x31c54\n";
  CHECK(openxr_layers::crashed_module(tail) == "XR_APILAYER_FREDEMMOTT_d3d11_metrics64.dll");
  CHECK(openxr_layers::crashed_module("Host exception 0xb at libfoo.so+0x1f (thread 3)") == "libfoo.so");
  CHECK(openxr_layers::crashed_module("Host abort: assertion (thread 3)").empty());
  CHECK(openxr_layers::crashed_module("no crash here").empty());

  openxr_layers::Manifest metrics, other, bare;
  metrics.name = "XR_APILAYER_FREDEMMOTT_d3d11_metrics";
  metrics.library = std::filesystem::path("tools") / "XRFrameTools" / "lib" / "XR_APILAYER_FREDEMMOTT_d3d11_metrics64.dll";
  other.name = "XR_APILAYER_OTHER";
  other.library = std::filesystem::path("tools") / "other.dll";
  const std::vector layers{bare, other, metrics};
  const auto found = openxr_layers::layer_with_library("XR_APILAYER_FREDEMMOTT_d3d11_metrics64.dll", layers);
  REQUIRE(found);
  CHECK(found->name == metrics.name);
#ifdef _WIN32
  // Windows file names ignore case.
  CHECK(openxr_layers::layer_with_library("xr_apilayer_fredemmott_d3d11_metrics64.DLL", layers));
#endif
  // Venture's own module, or no module, is no layer's.
  CHECK_FALSE(openxr_layers::layer_with_library("venture-runtime.exe", layers));
  CHECK_FALSE(openxr_layers::layer_with_library("", layers));
}
TEST_CASE("the chosen VR runtime reaches the game as XR_RUNTIME_JSON while it is installed") {
  Directory d;
  auto settings = library::Settings::defaults(d.root);
  auto runtime = [&] {
    for (const auto& [key, value] : library::launch_environment(settings, "1"))
      if (key == "XR_RUNTIME_JSON") return value;
    return std::string("(unset)");
  };
  // The system's active runtime: nothing set, so the loader's own choice applies.
  CHECK(runtime() == "(unset)");
  const auto manifest = d.root / "openxr" / "steamxr_win64.json";
  std::filesystem::create_directories(manifest.parent_path());
  paths::atomic_write(manifest, R"({"file_format_version":"1.0.0","runtime":{"name":"SteamVR","library_path":"vrclient.dll"}})");
  settings.xr_runtime = paths::utf8(manifest);
  CHECK(runtime() == paths::utf8(manifest));
  settings.save(d.root);
  CHECK(library::Settings::load(d.root).xr_runtime == paths::utf8(manifest));
  CHECK(openxr_layers::runtime_name(manifest) == "SteamVR");
  // Uninstalled since: the active runtime again.
  std::filesystem::remove(manifest);
  CHECK(runtime() == "(unset)");
}
