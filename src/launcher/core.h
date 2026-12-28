#pragma once
// The launcher without its window: accounts, the Meta library, installs,
// add-ons, imports and game launches. The GUI (launcher/app.h) and the
// command line (launcher/cli.cpp) both drive this one implementation.
//
// Single-threaded like a UI: every method runs on the owner's thread. Network
// and disk work runs on workers whose completions apply in tick(); wake() tells
// the owner that completions are ready.
#include "common/download/manager.h"
#include "common/file_ops.h"
#include "common/launch_details.h"
#include "common/library/library.h"
#include "common/library/save_import.h"
#include "common/library/trial.h"
#include "common/meta/accounts.h"
#include "common/process.h"
#include "common/steam_library.h"
#include "common/android/adb.h"
#include "launcher/host_features.h"
#include "launcher/options.h"
#include "launcher/worker.h"
// Defines VENTURE_HEADSET_CHECK, which gates the headset check below.
#include "launcher/headset_check.h"
#if VENTURE_HEADSET_CHECK
#include "launcher/headset_play.h"
#endif
#include <chrono>
#include <atomic>
#include <deque>
#include <future>
#include <map>
#include <set>
namespace venture::import {
class Source;
}
namespace venture::launcher {
// The message shown for the exception being handled.
std::string exception_text();
// A game's lock, held while its saves are imported or sent or its APK is
// replaced; throws when another task or a running game holds it.
std::shared_ptr<FileLock> save_lock(const fs::path &data, const std::string &package);
struct AccountView {
  std::string key, alias, display_name;
  bool active = false, primary = false, signed_in = false, needs_reauth = false;
};
class Core {
public:
  explicit Core(Options options);
  virtual ~Core();
  Core(const Core &) = delete;
  Core &operator=(const Core &) = delete;

  // Starts the workers, the first scan and (unless offline, a direct launch
  // or `refresh_library` is false) the library refresh. Call once the derived
  // object is fully constructed: completions call wake().
  void start(bool refresh_library = true);
  // Stops launches, downloads and workers; idempotent.
  void shutdown();
  // Applies finished background work and polls games and downloads.
  virtual void tick();

  std::vector<meta::Addon> addons(std::string_view app) const;
  void refresh_addons(std::string app);
  void install_addon(std::string_view app, std::string_view sku);
  void uninstall_addon(std::string_view app, std::string_view sku);
  void install_all_owned_addons(std::string_view app);
  const std::vector<AccountView> &accounts() const { return accounts_; }
  std::vector<std::string> game_owners(std::string_view app_id) const;
  // The library entry of `app_id` (a pinned version: its game) owned by the
  // account `key`, null when that account holds no grant for it.
  const meta::Game *account_game(std::string_view app_id, std::string_view key) const;
  // The free trial Play would launch `app_id` with (library/trial.h): none
  // when the account that plays it bought it or holds no grant.
  library::TrialStatus trial(std::string_view app_id) const;
  library::LaunchChoice launch_choice(std::string_view app_id,
                                      std::string_view account = {}) const;
  void add_account();
  void remove_account(std::string_view key, bool delete_saves = false);
  void sign_out_account(std::string_view key);
  void switch_account(std::string_view key);
  void mark_primary(std::string_view key);
  void play_as(std::string_view app_id, std::string_view key);
  void play_as(std::string_view app_id, std::string_view key, const LaunchDetails&);
  // The owning account a Play/Install on this game uses: the user's pick, else
  // the active account if it owns the game, else the first usable owner.
  std::string owner_for(std::string_view app_id) const;
  // The account Play asks for: the one picked with Play as, else none, so
  // launch_choice takes a usable owner, the active account, or no account.
  std::string play_key(std::string_view app_id) const;
  const AccountView *account(std::string_view key) const;
  Json save_migration_status() const;
  // Writes a redacted debug report about this game's last launch (or the
  // most recent launch when empty) and returns the file.
  fs::path save_debug_report(std::string_view app_id, std::string_view version) const;
  // Uploads a saved report in the background; `done` runs on the UI thread
  // with its link, or with why the upload failed.
  void share_debug_report(fs::path file, std::function<void(std::string url, std::string error)> done);
#if VENTURE_HEADSET_CHECK
  // The headset check (headset_play.h): on Android for every installed game,
  // with the logs of `package`'s game when it is not empty; on Linux arm64
  // the host as Play's runtime sees it.
  headset::Check headset_check(std::string_view package = {}) const;
#endif

protected:
  // Completions are ready for tick(); called from worker threads.
  virtual void wake() {}
  // A library refresh started (the GUI retries failed artwork).
  virtual void on_refresh() {}
  // An install or import was queued (the GUI shows Downloads).
  virtual void on_install_queued() {}
  // A local import scan started (the GUI shows Import).
  virtual void on_import_scan() {}
  // A game's cached art changed on disk (a store link was set or removed).
  virtual void on_art_changed(std::string_view /*id*/) {}
  // A game closed because it needs Android 2D support it ran without
  // (library::needed_android_2d); it gets it from its next launch on.
  virtual void on_needs_android_2d(std::string_view /*id*/) {}

  Options options_;
  // What this machine can do (host_features.h): the interface shows only what applies.
  HostFeatures host_ = options_.smoke_device_apps ? device_app_features() : host_features();
  bool shows(Feature feature) const { return shown(feature, host_); }
  // This build's version (VENTURE_VERSION); --smoke-version stands in another
  // for screenshots, such as a pre-release's.
  std::string version_;
  fs::path data_;
  // What the runtime saw of a game when it last ran (VENTURE_APP_FACTS).
  fs::path app_facts_file(std::string_view id) const;
  fs::path runtime_cache(const library::Install &install) const;
  SecretStore secrets_;
  meta::AccountVault vault_;
  meta::AccountIndex account_index_;
  std::vector<AccountView> accounts_;
  std::string account_key_;
  void reload_accounts();
  // Reads each signed-in account's alias and display name once (Meta's
  // library document often carries neither).
  void backfill_identity();
  std::set<std::string> identity_pending_, identity_tried_;
  // Refreshes the libraries of the signed-in accounts other than the active
  // one, so every owned game has its store metadata and owner.
  void refresh_accounts();
  std::set<std::string> library_pending_;
  // Public store listings for visible games still missing their name,
  // description or publisher (anonymous; no account token is sent).
  void fill_metadata();
  std::set<std::string> metadata_tried_;
  bool metadata_busy_ = false;
  // Meta has answered a library refresh. Until then the command line leaves
  // backfill_identity and fill_metadata out: a command that needs nothing from
  // Meta would wait behind their requests.
  bool library_answered_ = false;
  // Store links (launcher/store_link.h): the Meta listing of a local import
  // keyed by its package. store_id_of gives the listing a library id names:
  // the app id itself, an import's link, or empty without a listing.
  std::string store_id_of(std::string_view id) const;
  static std::string store_id_of(const library::Install &install) {
    return digits(install.plan.app_id, 5) ? install.plan.app_id : install.plan.store_app_id;
  }
  // Links each local import without one, once (in the background, after a
  // scan): signed-in libraries, the shipped pairs, then the online lookup when
  // the setting allows, each candidate checked against the public listing.
  // Packages that found none are not tried again until the next version
  // (cache/store-links.json).
  void resolve_store_links();
  std::set<std::string> store_link_tried_;
  bool store_link_busy_ = false;
  // Writes (or with an empty id removes) the store link of every local import
  // of `package`; `removed` stops resolve_store_links for it. Rescans after.
  void write_store_link(const std::string &package, const std::string &store_id, bool removed);
  // The manual link (a game page's "Link to store page..."): the pasted link or
  // id is checked against its public listing; a listing for another package
  // waits for link_store_anyway().
  struct StoreLinkCheck {
    std::string target;   // library id of the import
    std::string id;       // the store app id checked
    std::string name, listing_package, error;
    bool busy = false, mismatch = false, done = false;
  };
  StoreLinkCheck store_link_check_;
  void check_store_link(std::string target, std::string_view text);
  void link_store_anyway();
  void remove_store_link(std::string_view target);
  library::Settings settings_;
  std::unique_ptr<Worker> worker_;
  std::unique_ptr<download::Manager> downloads_;
  std::shared_ptr<meta::Auth> auth_;
  std::optional<Session> session_;
  std::string account_scope_;
  uint64_t epoch_ = 0;
  // The UI keeps a sorted snapshot across frames. Advance on changes to the
  // catalog, accounts, installations and update or visibility metadata.
  uint64_t library_revision_ = 1;
  std::vector<meta::Game> games_;
  std::vector<library::Install> installs_;
  std::map<std::string, fs::path, std::less<>> game_art_;
  fs::path artwork_directory(std::string_view id) const;
  std::map<std::string, meta::Details> details_;
  std::map<std::string, std::string> detail_errors_;
  std::set<std::string> details_pending_;
  std::map<std::string, std::vector<meta::Addon>> addons_;
  std::map<std::string, std::string> addon_errors_;
  std::set<std::string> addons_pending_;
  std::map<std::string, std::vector<meta::DeveloperPost>> dev_posts_;
  std::map<std::string, std::string> dev_posts_error_;
  std::set<std::string> dev_posts_pending_;
  void request_developer_posts(std::string_view app_id, bool force = false);
  std::map<std::string, std::string> owner_pick_; // app id -> account key
  struct Running {
    Process process;
    fs::path log,     // the runtime's own log (--log)
        console;      // its stdout and stderr
    std::string tail;
    std::optional<int> exit;
    std::string failure; // shown for a non-zero exit, or why a game closed itself
    std::string save_key, save_package;
    // Only an effective change from the launch values needs a restart.
    std::pair<std::string, int> texture_compression;
    bool quitting = false; // Quit game was pressed; the game is saving and closing
    // Quit game takes the Play button's place; it ignores clicks for a moment
    // after the start so a double click on Play does not quit the game.
    std::chrono::steady_clock::time_point started{};
  };
  std::map<std::string, Running> running_;
  std::set<std::string> launch_pending_;
  // First-launch preparation (venture-runtime --prepare, see common/first_launch.h):
  // one new install at a time, at idle priority, while no game runs or starts.
  struct Preparation {
    std::string app_id, package;
    Process process;
    bool stopped = false;  // asked to stop (a game starts or the game goes)
  };
  std::shared_ptr<Preparation> preparing_;
  std::map<std::string, int> prepare_failures_;
  uint64_t prepare_poll_ = 0;
  bool needs_preparation(const library::Install &install, uint64_t &priority);
  void prepare_tick();
  // Asks the running preparation to stop (only one of `package` when given) and
  // hands it over for the caller to wait on with finish_preparation.
  std::shared_ptr<Preparation> stop_preparation(std::string_view package = {});
  static void finish_preparation(Preparation &preparation);
  // Cross-process game lock also covers a Steam launch beside an open UI.
  std::map<std::string, std::unique_ptr<FileLock>> game_locks_;
  bool steam_pending_ = false, steam_busy_ = false, steam_restart_ = false;
  bool steam_sync_allowed_ = false, steam_scan_reliable_ = false, steam_unreliable_reported_ = false;
  size_t steam_games_ = 0;
  size_t steam_pending_games_ = 0;
  std::string steam_pending_reason_;
  // The games the last sync wanted in Steam, for a helper's sync after a
  // restart (steam_library::Handoff); set when the helper took the restart
  // over, so Venture does not start Steam itself as well.
  std::vector<steam_library::Game> steam_titles_;
  std::optional<steam_library::LiveAdd> steam_live_;
  bool steam_live_checked_ = false;
  bool steam_handed_off_ = false;
  uint64_t steam_poll_ = 0;
  std::atomic<uint64_t> steam_generation_{0};
  void sync_steam();
  void restart_steam();
  void start_steam_again();
  // A new game the GUI asks about before it installs: where it goes and
  // whether it goes to Steam (app id, name).
  std::optional<std::pair<std::string, std::string>> install_ask_;
  // Adds a game to Steam or leaves it out (saved), then syncs.
  void set_in_steam(std::string_view app_id, bool in);
  bool in_steam(std::string_view app_id) const { return !settings_.steam_skip.contains(std::string(app_id)); }
  // Hides a library entry or brings it back (saved). Only the library view
  // changes: installs, launches and Steam shortcuts stay as they are.
  void set_hidden(std::string_view app_id, bool hidden);
  bool hidden(std::string_view app_id) const { return settings_.hidden.contains(std::string(app_id)); }
  void set_update_pinned(std::string_view app_id, bool pinned);
  bool update_pinned(std::string_view app_id) const {
    return !meta::version_binary(app_id).empty() || settings_.pinned_updates.contains(std::string(app_id));
  }
  bool newer_build_available(std::string_view id) const;
  void set_show_hidden(bool show);
  void set_installed_only(bool installed_only);
  struct LaunchRequest {
    std::string target, account;
    LaunchDetails details;
    std::promise<bool> result;
    std::mutex mutex;
    bool started = false, done = false;
    bool begin();
    void finish(bool);
    void cancel();
  };
  struct LaunchQueue {
    std::mutex mutex;
    bool closed = false;
    std::deque<std::shared_ptr<LaunchRequest>> pending;
    std::vector<std::weak_ptr<LaunchRequest>> outstanding;
  };
  std::shared_ptr<LaunchQueue> launch_queue_ = std::make_shared<LaunchQueue>();
  static Json request_launch(const std::shared_ptr<LaunchQueue>&, const std::string&, const Json&);
  void launch_game(std::string_view, std::string_view, const LaunchDetails&,
                   std::shared_ptr<LaunchRequest> = {});
  // The download size of the Android 2D component when the installed game `id` is a
  // 2D app and this copy gets that component on demand but has not yet
  // (common/layoutlib_component.h); nullopt when it can start now.
  std::optional<std::uint64_t> android_2d_download(std::string_view id) const;
  std::string selected_, notice_, warning_, auth_status_;
  bool library_partial_ = false;  // Meta did not confirm the whole library
  bool rescan_again_ = false;  // rescan() was asked for while a scan ran
  std::set<fs::path> superseded_tried_;  // replaced versions remove_superseded tried
  bool refreshing_ = false, scanning_ = false, signing_in_ = false,
       verifying_ = false;
  // Manual sign-in: Meta's sign-in link to open in any browser, and whether that
  // section is open.
  std::string auth_url_, auth_paste_, auth_paste_error_;
  bool auth_manual_ = false;
  // Venture as the oculus:// handler while a manual sign-in waits (sign_in_link.h):
  // 1 while it is, -1 when it could not be, so the address is pasted instead.
  int link_handler_ = 0;
  bool auth_paste_open_ = false;  // the paste field, shown anyway
  void cancel_sign_in();
  // Finishes the waiting sign-in with Meta's oculus:// address.
  void complete_sign_in(std::string callback);
  // The same with an address pasted by the user (or a console message holding one).
  void paste_sign_in(std::string_view text);
  std::string refresh_error_;     // last library refresh
  std::set<std::string> saves_kept_notified_;  // imports told their saves were kept
  std::string owned_link_;        // store link of a game to add when Meta cannot list the library
  bool adding_ = false;
  size_t last_completed_ = 0;
  std::uint64_t last_discarded_ = 0;
  uint64_t last_poll_ = 0;
  // Import (launcher/import.cpp): apps found on a headset or at a picked
  // path, each matched to the Meta game it is when known.
  struct ImportItem {
    std::string spec, package, version_name, location, label;
    std::int64_t version_code = 0;
    uint64_t bytes = 0, save_bytes = 0;
    size_t files = 0, saves = 0, skipped = 0;
    bool selected = false;
  };
  struct ImportScan {
    bool busy = false;
    std::string error;
    std::vector<ImportItem> items;
    std::string search;  // filters a long list by name or package
  };
  struct ImportMatch {
    const meta::Game *game = nullptr;
    std::string status;
    bool importable = false;
  };
  ImportScan import_device_, import_local_;
  std::vector<android::adb::Device> import_devices_;
  std::string import_serial_;          // the headset shown
  std::string import_address_;         // typed for Wi-Fi debugging
  std::optional<fs::path> import_adb_; // adb found for the last scan
  std::unique_ptr<Worker> import_worker_;
  std::unique_ptr<Worker> backup_worker_;
  // Adapting and installing games on a headset (headset_play.h), off the UI thread.
  std::unique_ptr<Worker> headset_worker_;
  std::mutex headset_status_mutex_;
  std::string headset_status_;  // the install's latest step, shown as the notice
  mutable std::mutex adb_mutex_;       // read by the download thread
  // trial(): records read from disk at most every few seconds, by app id.
  struct TrialSeen {
    library::TrialStatus status;
    std::chrono::steady_clock::time_point read;
  };
  mutable std::map<std::string, TrialSeen, std::less<>> trials_seen_;
  fs::path adb_setting_;
  static ImportItem import_item(const import::Source &source);
  void scan_headset();
  void connect_headset();
  void scan_local(fs::path picked);
  // New games go to `root` (default: the games folder); one already installed
  // stays in its library folder.
  // steam: whether new games go to Steam; unset takes the default for new games.
  void start_import(bool device, const fs::path &root = {}, std::optional<bool> steam = {});
  ImportMatch import_match(const ImportItem &item) const;
  fs::path adb_path() const;
  void refresh();
  // Adds the game at owned_link_ once Meta confirms this account owns it.
  void add_owned();
  void rescan();
  void select(std::string id);
  void sign_in();
  void sign_out();
  void play(const meta::Game &game);
  // Installs or updates a game. An installed game updates where it is; a new
  // one goes to `root` (a library folder, added if new), else the games folder.
  void install(const meta::Game &game, const fs::path &root = {});
  // The Install button: downloads belong to the active account, so a game
  // that only another signed-in account owns switches to that account first.
  void install_for_owner(const meta::Game &game, const fs::path &root = {});
  // Every published build of a game (meta::Store::all_builds), fetched on
  // request with its owner's account.
  std::map<std::string, std::vector<meta::Build>> builds_;
  std::map<std::string, std::string> builds_error_;
  std::set<std::string> builds_pending_;
  void request_builds(const std::string &id);
  // Installs the chosen builds of a game, each pinned beside its other
  // versions (in `root`, else the games folder) as the owning account, as
  // install_for_owner does. Builds already installed are left alone; returns
  // how many were queued.
  size_t install_versions(const meta::Game &game, const std::vector<meta::Build> &chosen, const fs::path &root = {});
  // The installation of exactly this build of a game: its own or a pinned one.
  const library::Install *installed_build(std::string_view app_id, std::string_view binary_id) const;
  // The library folder an installed game is in.
  static fs::path root_of(const library::Install &install) {
    return install.directory.parent_path().parent_path();
  }
  // Removes an installed game's files (every version of its own install, or
  // one pinned version); saves stay.
  void uninstall(const library::Install &install);
  // Removes, in the background, the older versions updates left beside a
  // game's newest complete install (library::superseded), unless it runs.
  void remove_superseded(const std::vector<library::Install> &installs);
  // Imports an installed game's save data for the account it plays as: from
  // `folder` (saves::find_local), or with none from a headset over adb (the
  // first ready one unless `serial`). Checks now that the game is installed
  // and closed and holds its lock; the returned task copies (on any thread).
  void backup_saves_later(const std::string &key, const std::string &package, std::optional<int> days = {},
                          std::shared_ptr<FileLock> lock = {});
  using SaveImport = std::function<saves::Imported(std::stop_token)>;
  SaveImport import_saves(std::string_view app_id, const fs::path &folder, std::string serial = {});
  // The same on the import thread; a notice reports the result.
  void restore_saves_later(const std::string &key, const std::string &package, const fs::path &folder);
  void import_saves_later(std::string_view app_id, const fs::path &folder);
  // Sends an installed game's saves for the account it plays as back to a
  // headset over adb (saves::export_headset), with import_saves' checks.
  using SaveExport = std::function<saves::Exported(std::stop_token)>;
  SaveExport export_saves(std::string_view app_id, std::string serial = {});
  void export_saves_later(std::string_view app_id);
  // `serial`, or with none the first ready headset; throws saying why none is.
  static android::adb::Client headset(const fs::path &adb, std::string serial, std::stop_token stop);
  // Mods (launcher/mods.cpp, common/library/mods.h), from a file dropped on
  // the window or picked on a game's Mods tab (`shown_id`: the game page shown,
  // if any). A .qmod installs for the game it names (else the shown one) with
  // the dependencies its manifest gives downloads for; a patched APK of an
  // installed game's version replaces its APK; on a game's page, a file one of
  // its mods takes (copyExtensions) is added, and libsl2.so is its loader.
  // Copies and downloads run on the import worker. False for a file that is
  // none of these (the import page takes it); throws for one that cannot be added.
  bool add_mod_file(const fs::path &file, std::string_view shown_id = {});
  void set_mod_enabled(std::string_view app_id, const std::string &id, bool enabled);
  void remove_mod(std::string_view app_id, const std::string &id);
  void remove_mod_item(std::string_view app_id, const std::string &extension, const std::string &name);
  // A mod in the Mods folder the game made (mods::folder_mods_dir).
  void remove_folder_mod(std::string_view app_id, const std::string &name);
  void restore_original_apk(std::string_view app_id);
  // Writes `file` over the installed expansion file `name` (an OBB of its
  // plan), on the import worker. The store's file is not kept: restore_obb
  // removes the replacement and downloads the game's files again from the store.
  // An empty expansion name selects a matching replacement APK.
  void replace_game_file(std::string_view app_id, const std::string &name, const fs::path &file);
  void restore_obb(std::string_view app_id, const std::string &name);
  // The installs a mod or patched APK for `package` can go to, best first: the
  // shown page's, then those whose version the mod names (`version`, if any),
  // then the game's own over pinned versions. Only complete installs.
  std::vector<const library::Install *> mod_targets(std::string_view package, std::string_view shown_id,
                                                    std::string_view version) const;
  // An install's mods (mods_dir): a pinned version keeps its own.
  fs::path mods_folder(const library::Install &install) const;
  // The game's Android/data/<package> folder (external-data) and its shared
  // storage (/sdcard, external) for the account it plays as.
  fs::path game_storage(const library::Install &install, bool shared = false) const;
  std::set<std::string> mods_busy_;  // packages with a mod change running
  std::uint64_t mods_generation_ = 0;  // counts mod changes, so views read the mods again
  // Saves settings and rescans the library folders they name.
  void apply_settings(library::Settings next, bool announce = true);
  void save_library();
  void action(const std::function<void()> &fn);
  void error(std::string message);
  const library::Install *installed(std::string_view id,
                                    bool complete = true) const;
  // An installation of an Android package, whatever app id it has.
  const library::Install *installed_package(std::string_view package) const {
    for (const auto &i : installs_)
      if (i.plan.package == package) return &i;
    return nullptr;
  }
  meta::Game *game(std::string_view id);
  std::vector<meta::Game> visible_games() const;
  // Meta lists a newer build than the installed one (needs the game's details).
  bool update_available(std::string_view id) const;

  // Whether this process keeps the persistent download queue (see start()).
  bool owns_download_queue() const { return queue_lock_ != nullptr; }

private:
  bool started_ = false, stopped_ = false;
  std::unique_ptr<FileLock> queue_lock_;
};
} // namespace venture::launcher
