#pragma once
#include "common/controls.h"
#include "common/meta/store.h"
#include "common/meta/accounts.h"
#include "common/library/display.h"
#include <set>
namespace venture::library {
struct Install {
  meta::Plan plan;
  fs::path directory;
  bool complete = false;
  uint64_t bytes = 0;
  std::string label;  // an imported app's own name (its APK label), when Meta has no listing
  // Data files (OBB or asset files) whose size differs from the store's: the player
  // replaced them (a mod, such as H3VR2's edited .hdog files), so they never make the
  // install incomplete and are never downloaded over.
  std::vector<std::string> replaced;
  // Its library id: the app id, or for a version pinned beside the game's own
  // install meta::version_id. Launches, Steam and settings use it.
  std::string id() const {
    return plan.pinned ? meta::version_id(plan.app_id, plan.binary_id) : plan.app_id;
  }
};
// When requested, authoritative is false for a root on a drive that is not
// connected, unreadable entries or manifests that exist but cannot be read.
// Such a scan must never drive removal of shortcuts. A root that is gone from
// a present parent and a version folder without plan.json hold no games.
std::vector<Install> scan(const fs::path &root, bool* authoritative = nullptr);
// Why an install is not complete: each required file that is missing, still
// downloading, empty or not the size its manifest records. Empty when complete.
std::vector<std::string> install_problems(const fs::path &directory, const meta::Plan &plan);
// A base data file (any but the APK) present with a size other than the store's is
// the player's replacement, never damage: a download only gives a file its final
// name once it arrived whole, so a size that differs later is the player's change.
// Launches use it and only a warning names it. An empty file is still damage.
bool replaced_file(const meta::File &file, uint64_t size);
// "<name> was replaced (<n> bytes; the store's file has <m>)" for each one.
std::vector<std::string> replaced_files(const fs::path &directory, const meta::Plan &plan);
// Only the current account may reconcile its own previously confirmed titles.
void merge(std::vector<meta::Game> &games, const meta::Snapshot &snapshot,
           std::string_view account);
std::vector<meta::Game> load(const fs::path &file);
void save(const fs::path &file, const std::vector<meta::Game> &games);
void uninstall(const fs::path &root, const Install &install);
// What uninstalling `install` removes, newest first: a pinned version is only
// itself; the game's own install comes with every older version of it an
// update left in a library folder (unpinned installs with the same id).
std::vector<Install> uninstall_set(const std::vector<Install> &installs, const Install &install);
// The older versions updates left behind: unpinned installs of a game below
// its newest unpinned install's version code, once that one is complete. An
// update installs beside the version it replaces; on a Quest it replaces it.
std::vector<Install> superseded(const std::vector<Install> &installs);
bool addon_installed(const Install &install, std::string_view sku);
// Upgrade old manifests from a fresh, same-build Meta catalog. Presence comes
// from size-checked files on disk; this never asserts account ownership.
void refresh_catalog(const fs::path &root, const meta::Plan &catalog);
// A same-build Meta plan names the store's APK, but an import may have
// installed another APK of that build (a modified one). While the APK in
// `directory` still has the size the installed manifest records, `plan` keeps
// that size and hash, so a catalog refresh or a resumed download neither marks
// the install incomplete nor replaces the APK.
void keep_installed_apk(meta::Plan &plan, const meta::Plan &installed,
                        const fs::path &directory);
void uninstall_addon(const fs::path &root, const Install &install,
                     std::string_view sku);
std::vector<meta::Game> visible_games(const std::vector<meta::Game> &games,
                                      const meta::AccountIndex &accounts,
                                      const std::vector<Install> &installs);
// The live build from Details wins over the newest catalog version across accounts.
bool newer_build(const Install &install, const meta::Details *details, uint64_t catalog_version);
std::vector<std::string> owning_accounts(const std::vector<meta::Game> &games,
                                         const meta::AccountIndex &accounts,
                                         std::string_view app_id);
enum class LaunchStatus { ready, reconnect };
struct LaunchChoice {
  LaunchStatus status = LaunchStatus::ready;
  std::string account_key;  // empty: no account; platform calls are unauthenticated
};
// The account a game launches with. Ownership is never required: Venture runs
// any installed game, and the game's own platform calls get what Meta's
// servers answer for this account. An explicitly requested account must be
// signed in; otherwise a signed-in owning account, else the active account,
// else none.
LaunchChoice launch_choice(const meta::AccountIndex &accounts,
                           const std::vector<std::string> &owners,
                           std::string_view requested = {});
// What the launcher shows for a runtime that exited with `exit_code`: the
// "[runtime]" error line main() writes for a failed launch, found in the tail
// of the runtime log; that the game stopped responding and was closed when a
// frame-stall snapshot with no frame after it ends the log and no fatal signal
// follows and Venture did not end the app itself (a GPU device loss, whose
// error line is then the context, after the capture or overlay programs the
// runtime found injected into the game); else the exit code with the last
// error line as context.
std::string runtime_failure(std::string_view log_tail, int exit_code);
// Whether a run's log shows the game asking Meta for its signed-in user or
// entitlement and getting "not signed in" (no account, or an expired one).
// Games such as Beat Saber then quit on their own, often with exit code 0.
// A failed platform initialization counts when the game then quit before
// rendering more than a few frames, or crashed right after a later platform
// request failed.
bool needed_meta_sign_in(const fs::path &log);
// Whether Meta answered the game's entitlement check with "not entitled"
// (-20002: the signed-in account does not own it) and the game closed within a
// minute of that answer.
bool refused_entitlement(const fs::path &log);
// The expansion files (.obb) an install's plan requires that are absent from
// its directory. Files only probed for (an optional patch OBB) are not listed.
std::vector<std::string> missing_expansions(const Install &install);
// The expansion file (.obb) a run looked for and its install lacks, when the
// game then never rendered past its first frames; empty otherwise.
std::string missing_expansion(const fs::path &log);
// A run whose game's Android main thread died on Android API only Android 2D
// support has (java/app_launcher.cpp); its next launch has it.
bool needed_android_2d(const fs::path &log);
// A run whose game asked for Meta device attestation (an integrity token only
// a real headset can produce), was refused, and closed within a minute.
bool needed_device_attestation(const fs::path &log);
// The text ("<title>: <message>") of a dialog the game showed, which Venture
// cannot present and answers itself, when the game then closed within a minute
// without rendering more than a few frames after it (Unity's "Your device does
// not match the hardware requirements" warning); empty otherwise.
std::string game_dialog(const fs::path &log);
// Before a launch: moves the previous run's log to <stem>.prev.log (replacing
// an older one), so the runtime, which appends, starts a log of this run only.
void rotate_log(const fs::path &log);
struct Settings {
  // `runtime` is the bundled runtime beside the launcher, or VENTURE_RUNTIME
  // for development; it is never saved.
  fs::path games, runtime;
  fs::path adb;  // Android platform-tools adb for imports; empty finds it
  int log_level = 2;
  bool console = false;
  // The launcher asks GitHub for a newer release at start; "Not now" skips that version.
  bool check_updates = true;
  bool shortcut_updates = true;
  std::string dismissed_update;
  // The update channel (Settings > Updates): experimental also offers
  // pre-releases. Each new version that runs sets it from its own version
  // (a "-suffix" pre-release is experimental), so installing either kind of
  // build over the other switches it; a choice in Settings holds until then.
  // `last_run_version` is the version that ran last.
  bool experimental_updates = false;
  std::string last_run_version;
  bool add_games_to_steam = true;
  // A newly installed game goes to Steam unless the user opts out: the
  // default, and whether installing asks (a checkbox in the GUI). Games left
  // out are listed by app id.
  bool steam_add_new = true;
  std::set<std::string> steam_skip;
  // Library entries the player hid (by library id): a view filter only. A
  // hidden game stays installed, launchable and in Steam; the library lists it
  // again while show_hidden is on (the library's "Show hidden" toggle).
  std::set<std::string> hidden;
  // Installed games whose current build is pinned against updates (by app id),
  // useful when mods depend on a specific game version.
  std::set<std::string> pinned_updates;
  // Account/package -> minimum days between backups on exit. Absent means manual.
  std::map<std::string, int> save_backup_days;
  bool show_hidden = false;
  // The library shows installed games only (its "Installed" filter); remembered.
  bool installed_only = false;
  // The launcher's left navigation sidebar collapsed to an icon rail; remembered.
  bool sidebar_collapsed = false;
  // Whether the library lists `id`: not hidden, or hidden ones are shown.
  bool listed(std::string_view id) const { return show_hidden || !hidden.contains(std::string(id)); }
  // Starting a new game's install asks where it goes and whether it goes to
  // Steam (a dialog in the GUI); off installs to `games` with the defaults.
  bool install_ask = true;
  // Imported games no signed-in account owns are linked to their store listing
  // by package name; this also asks OculusDB (Settings > Library, on by
  // default; only the package name is sent).
  bool lookup_imports_online = true;
  // Android headset providers approved in Settings, keyed by package and install time.
  std::set<std::string> approved_openxr_layers;
  // Other folders that hold games: earlier games folders and ones picked when
  // installing. All are scanned; new downloads go to `games` unless one is picked.
  std::vector<fs::path> libraries;
  fs::path cache;  // optional parent for game caches, empty keeps each with its install
  // Last, as defaults() initializes positionally. Launcher interface size in percent of the display's scale (Settings > Appearance).
  int interface_size = 100;
  // Decoded textures stored as BC7 (Settings > Runtime): 0 always, 1 once
  // texture_compression_threshold percent of GPU memory is in use, 2 off.
  int texture_compression = 0;
  int texture_compression_threshold = 50;
  // Translated game code and pipelines kept between launches (Settings > Runtime).
  bool keep_translated_code = true;
  // The OpenXR runtime games run on: a runtime manifest (XR_RUNTIME_JSON), or
  // empty for the system's active runtime (Settings > VR runtime).
  std::string xr_runtime;
  // Games that download at once (Settings > Library); one by default.
  int parallel_downloads = 1;
  // The language games see as the system language, a BCP-47 tag such as
  // "en-US" (Settings > Runtime); empty follows the host's language.
  std::string game_language;
  // The launcher's own language (Settings > Appearance): a translation's code
  // such as "fr" or "pt_BR", "en", or empty to follow the system.
  std::string interface_language;
  // Mixed reality (passthrough) where the host runtime or headset can show the
  // real world; on by default, an opt-out. Applies from the next launch.
  bool passthrough = true;
  // Implicit Vulkan layers (overlays, capture, post-processing) kept in game
  // processes, by layer name or loader glob ("VK_LAYER_reshade*"); the runtime
  // leaves the other third-party hooks out of its Vulkan instance (driver and
  // system layers stay, xr/vulkan_layers.h).
  std::vector<std::string> vulkan_layers;
  // Controls (the Controls page): the player's choices per controller, and the
  // games (by app id) that have their own. Settings > Runtime's former "Menu from
  // both stick clicks" (menuButton) is migrated into them once.
  controls::Config controls;
  std::map<std::string, controls::Config> game_controls;
  // The choices a game launches with: its own, else the player's.
  const controls::Config& controls_for(std::string_view app_id) const;
  // Gear VR controls, for Gear VR and Go apps of VrApi before 1.16
  // (controls::gear_vr): the player's, by controller, where they are not their
  // Quest controls as the Gear VR controller; and the games that have their own.
  // A controller without an entry takes its Quest controls as that controller.
  controls::Config gear_controls;
  std::map<std::string, controls::Config> game_gear_controls;
  const controls::Config& gear_controls_for(std::string_view app_id) const;
  // The headset and controllers games are told they run on (the Controls page,
  // and a game's own over it): a DeviceIdentity name ("quest2") and a Touch
  // controller ("touch", "touch_pro", "touch_plus"); empty is automatic. Where
  // games run as the device's own apps, `identity` is whether their Android
  // (android.os.Build) reports that headset too: "headset", "device" (the
  // device's own), or empty, automatic (native_host::presents_headset).
  struct Emulated {
    std::string headset, controller, identity;
    bool operator==(const Emulated &) const = default;
  };
  Emulated emulated;
  std::map<std::string, Emulated> game_emulated;
  Emulated emulated_for(std::string_view app_id) const;
  // The headset Venture tells the Meta store it is (meta::kStoreHeadsets);
  // empty is Quest 3. Loading settings applies it (meta::set_store_headset).
  std::string store_headset;
  // Ask every time the effective choice changes from Always to Automatic or Off.
  static bool texture_compression_warns(std::string_view before, std::string_view after);
  // Passthrough by color key (Settings > Runtime, opt-in): the game's
  // see-through regions are drawn in key_color (RRGGBB, sRGB) for a tool that
  // keys that color (Virtual Desktop, ALVR...). Never chosen automatically.
  bool color_key = false;
  std::string key_color = "FF00FF";
  // Resolution and frame rate for every game (Settings > Display) and a game's
  // own, by app id (its Settings tab); a game's empty choices follow the global ones.
  DisplaySettings display;
  std::map<std::string, DisplaySettings> game_display;
  std::pair<std::string, int> texture_compression_for(const std::string &id) const {
    auto own = game_display.find(id);
    return texture_compression_environment(texture_compression, texture_compression_threshold,
                                           own == game_display.end() ? nullptr : &own->second);
  }
  // One PC directory per library entry, mounted as removable storage at launch.
  std::map<std::string, std::string> shared_folders;
  bool runtime_override() const;
  // `games` first, then the other library folders.
  std::vector<fs::path> roots() const;
  static Settings defaults(const fs::path &data);
  static Settings load(const fs::path &data);
  void save(const fs::path &data) const;
};
// The Meta VR OS SDK version games are told the headset runs (VENTURE_METAVR_OS_SDK):
// games that check it refuse an older OS. The newest <version> in Maven's listing of
// Meta's VR OS Java SDK (0 when none parses); the newest seen, cached in the data
// directory (0 before the first check); caching keeps the higher of the two.
int metavr_os_sdk_from_maven(std::string_view metadata);
int cached_metavr_os_sdk(const fs::path &data);
void cache_metavr_os_sdk(const fs::path &data, int version);
// The environment a launch of `app_id` takes from the settings, the game's own
// choices over the global ones: VENTURE_LOG_LEVEL, passthrough, controls,
// locale, kept Vulkan layers, texture compression, translated code and display.
// The launcher passes it to the runtime and the debug report lists it, so the
// report shows what the launch used. `automation` (smoke runs) opens no mirror.
std::vector<std::pair<std::string, std::string>> launch_environment(const Settings &s, std::string_view app_id,
                                                                    bool automation = false);
} // namespace venture::library
