#pragma once
#include "common/meta/auth.h"
#include <map>
#include <set>
namespace venture::meta {
struct Game {
  std::string id, name, description, publisher, image, platform,
      ownership_account;
  std::string package;  // Android package of the live build; empty when unknown
  std::string icon;     // the listing's square app icon; not cached in library.json
  // The listing's latest build (binary id, version code), which the library
  // compares with the installed build to show an update without asking for
  // every game's details. The details' Quest 3 build wins once fetched.
  std::string live_id, live_version_code;
  bool owned = false;
  bool system = false; // a Quest OS component or home environment
  uint64_t recent = 0;
  // A timed free trial (Meta's TRIAL_OFFER grant, "Try before you buy"): this
  // many seconds of play, 0 for a game the account owns outright. A Quest
  // counts the time itself and ends the game when it runs out (library/trial.h).
  uint32_t trial_seconds = 0;
  // The trial entitlement's end as Meta sets it (Unix seconds; 0: none).
  uint64_t trial_expires = 0;
};
struct Snapshot {
  std::vector<Game> games;
  std::string account_id, alias, display_name, warning;
  bool complete = false;
  // The games' trial fields came from Meta; false keeps the ones known before.
  bool trials_known = false;
};
// A trial grant of the account's library (Game::trial_seconds, trial_expires).
struct Trial {
  uint32_t seconds = 0;
  uint64_t expires = 0;
};
struct File {
  std::string id, name, uri, kind;
  uint64_t size = 0;
  bool required = true;
  std::string sku, iap_id, offer_id;
  std::string asset_type, metadata, language_tag, language_english_name,
      language_native_name;
  std::string sha256;  // lowercase hex, recorded for imported files
  bool base() const { return required && sku.empty() && iap_id.empty(); }
};
struct Plan {
  std::string app_id, binary_id, package, version, version_code;
  std::vector<File> files;
  std::vector<std::string> installed_addons;
  // False when Meta's full binary query failed: files hold the APK and OBB and
  // at most each asset's id, name and size (no IAP, language or required
  // flags), or no assets at all.
  bool assets_complete = true;
  // False for a manifest another installer wrote (the legacy CLI or an
  // import): it lacks the launcher's installedAddons record and may lack catalog
  // metadata. The launcher upgrades such plans from Meta before a launch.
  bool launcher_format = true;
  // Installed from an import that matched no Meta build ("source": "import",
  // empty binaryId): the source's own files. appId is Meta's id for the app
  // when known; otherwise plan.json leaves it empty and app_id holds the
  // package as the launcher's key.
  bool local = false;
  // A local import's link to the Meta store listing it is (plan.json
  // "storeAppId"), found by package or set by the user, when app_id is the
  // package. The install stays keyed by app_id; the link only names the
  // listing its name, description, publisher and art come from. Set by the
  // user's "Remove store link", store_link_removed stops looking it up again
  // ("storeLinkRemoved").
  std::string store_app_id;
  bool store_link_removed = false;
  // A version installed beside the game's other versions (pinned): it keeps
  // its build, never updates, and has its own folder, saves and caches.
  bool pinned = false;
  // The installation's folder under <library>/<package>: the version code,
  // or "<version code>-<binary id>" for a pinned version, so a pinned build
  // never shares a folder with the game's own (updating) install.
  std::string folder() const;
  uint64_t size() const; // Required, ungated base-game bytes; files includes
                         // the full catalog.
  Json json() const;     // Intentionally excludes URIs and credentials.
};
// The library id of a pinned version ("<app id>@<binary id>"); the app id of
// a library id (the id itself for anything else); the binary id of a pinned
// version's library id (empty for anything else).
std::string version_id(std::string_view app_id, std::string_view binary_id);
std::string_view base_app(std::string_view id);
std::string_view version_binary(std::string_view id);
// A build in an app's version history.
struct Build {
  std::string binary_id, version, version_code;
  // The release channels it was published to (LIVE, BETA, ...).
  std::vector<std::string> channels;
  // The build Meta installs on a Quest 3 today (latest_supported_binary).
  bool live = false;
  // "1.19.14291 (119014291)"
  std::string label() const;
};
// The published Quest builds of an app-history response, newest first.
// Builds on no release channel are internal uploads the CDN refuses. The live
// build is marked, and added when the history lacks it.
std::vector<Build> release_builds(const Json &history, const Json &live = {});
// Android's [main|patch].<version>.<package>.obb expansion file name.
bool expansion_name(std::string_view name, std::string_view package);
struct Addon {
  std::string sku, name, description, price_text, image_url;
  uint64_t size = 0;
  bool ownership_known = false;
  bool owned = false, installed = false, downloading = false;
  uint64_t done = 0, total = 0;
  std::string error;
};
struct Details {
  Game game;
  std::string live_id, version, version_code;
  uint64_t size = 0;
  Plan plan;
};
// A public Meta Store developer post (changelog / update announcement).
struct DeveloperPost {
  std::string id;
  std::string title;
  std::string body_markdown;
  std::string image_url;
  std::string author;
  uint64_t publish_time = 0;  // Unix seconds
  std::string url() const {
    return "https://www.meta.com/experiences/app/developer-post/" + id + "/";
  }
};
// Extracts the developer post stubs embedded in a public Meta Store app page.
std::vector<DeveloperPost> parse_developer_posts_from_page(std::string_view html);
// Parses a single post reply from Meta's public ocapi/graphql post query.
DeveloperPost parse_developer_post_response(const Json &response);
inline constexpr const char *catalog_unavailable =
    "Meta's asset catalog is temporarily unavailable. Try again later.";
// Throws catalog_unavailable for a plan without its asset catalog.
void require_asset_catalog(const Plan &plan);
std::vector<Addon> group_addons(const Plan &plan);
// Whether `catalog` may replace the installed `previous` plan: never a reduced
// catalog over a full one, nor one that lists fewer asset files.
bool catalog_replaces(const Plan &catalog, const Plan &previous);
bool valid_sku(std::string_view sku);
std::set<std::string> parse_owned_skus(const Json& rows);
Json nodes(const Json &j);
bool quest_app(const Json &j);
Game card(const Json &item);
Snapshot parse_library(const Json &response);
// The 16:9 landscape cover named by a public store page: its schema.org
// primaryImageOfPage, else its og:image. Empty when the page names neither.
std::string cover_from_page(std::string_view html);
Plan build_plan(std::string_view app_id, const Json &binary);
Plan parse_plan(const Json &json);
// The headset Venture tells the Meta store it is, by Meta's hmdType name:
// Meta offers the build made for that headset. Quest 3 unless set.
struct StoreHeadset {
  std::string_view hmd, label;
};
inline constexpr StoreHeadset kStoreHeadsets[] = {{"MONTEREY", "Meta Quest"},
                                                  {"HOLLYWOOD", "Meta Quest 2"},
                                                  {"SEACLIFF", "Meta Quest Pro"},
                                                  {"EUREKA", "Meta Quest 3"},
                                                  {"PANTHER", "Meta Quest 3S"}};
inline constexpr std::string_view kDefaultStoreHeadset = "EUREKA";
bool store_headset_known(std::string_view hmd);
// Process-wide, for every Store; an unknown or empty name is Quest 3.
void set_store_headset(std::string_view hmd);
std::string store_headset();
class Store {
public:
  using Transport = std::function<Json(std::string_view, const http::Fields &)>;
  using ReadTransport =
      std::function<http::Response(std::string_view, const http::Fields &)>;
  using ListingTransport = std::function<Json(std::string_view)>;
  // The file name a delivery URL serves (http::delivery_file_name).
  using NameTransport = std::function<std::string(std::string_view)>;
  explicit Store(std::string token, std::stop_token stop = {},
                 Transport transport = {}, ReadTransport read = {},
                 ListingTransport listing = {}, NameTransport names = {})
      : token_(std::move(token)), stop_(stop), transport_(std::move(transport)),
        read_(std::move(read)), listing_(std::move(listing)), names_(std::move(names)) {}
  Json query(std::string_view doc, const Json &vars = Json::object()) const;
  // The signed-in account alone (id, alias, display name), without the
  // library: sign-in does not depend on listing every entitlement.
  Snapshot identity() const;
  Snapshot library() const;
  Details details(std::string_view id) const;
  Game artwork(std::string_view id) const;
  // The landscape cover from the public store page. Graph only offers the
  // wide hero banner and the square icon.
  std::string cover(std::string_view id) const;
  // Public Meta Store developer posts (changelogs / patch notes) for an app.
  // Fetched anonymously from www.meta.com; no account token is sent.
  std::vector<DeveloperPost> developer_posts(std::string_view id) const;
  Json builds(std::string_view id) const;
  // Every published build of an owned app (release_builds), newest first.
  std::vector<Build> all_builds(std::string_view id) const;
  // One app's listing as this account sees it: the app alone, owned, when
  // Meta says the account owns it (the whole-library query fails for some
  // accounts); no games when it does not.
  Snapshot owned_listing(std::string_view id) const;
  // Whether this account owns the app: its listing's answer, else the library.
  bool owns(std::string_view id) const;
  Plan owned_plan(std::string_view id) const;
  // Installed builds use their own binary's catalog, never a newer build's
  // files.
  Plan owned_plan(std::string_view id, std::string_view binary_id) const;
  std::vector<Addon> addons(const Plan &plan) const;
  std::set<std::string> owned_skus(std::string_view app_id) const;
  std::string download_url(const File &file) const;

private:
  // The library query a Quest runs; `trials` gets its trial grants, which
  // only this query lists.
  Snapshot headset_library(std::map<std::string, Trial> *trials = nullptr) const;
  // The account's trial grants by app id; throws when the list is incomplete.
  std::map<std::string, Trial> trials() const;
  Json binary_details(std::string_view id) const;
  Json fallback_assets(std::string_view id) const;
  std::string token_;
  mutable std::string delivery_;
  std::stop_token stop_;
  Transport transport_;
  ReadTransport read_;
  ListingTransport listing_;
  NameTransport names_;
  Json public_item(std::string_view id) const;
  std::string app_token(std::string_view app_id) const;
  Json commerce(std::string_view edge, const http::Fields &fields,
                const std::string &app_token) const;
  Json request(std::string_view url, const http::Fields &fields) const;
};
} // namespace venture::meta
