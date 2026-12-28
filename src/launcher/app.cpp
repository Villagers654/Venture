#define STB_IMAGE_RESIZE_IMPLEMENTATION
#define STB_IMAGE_RESIZE_STATIC
#include <stb_image_resize2.h>
#include "launcher/exit_report.h"
#include "launcher/app.h"
#include "launcher/document_picker.h"
#include "launcher/folder_dialog.h"
#include "launcher/i18n/i18n.h"
#include "common/library/import.h"
#include "common/download/asset_files.h"
#include "common/file_ops.h"
#include "common/saves_migration.h"
#include "hle/ovrplatform/broker.h"
#include "common/log.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csignal>
#include <fstream>
#include <utility>
#include "launcher/ui/logo.h"
#include "launcher/ui/style.h"
#include "launcher/window_style.h"
#include <imgui_impl_sdl3.h>
#include <imgui_internal.h>
#include <imgui_impl_sdlrenderer3.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBIW_WINDOWS_UTF8
#include <stb_image.h>
#include <stb_image_write.h>

namespace venture::launcher {
namespace {
volatile std::sig_atomic_t exit_signal = 0;
void request_signal_exit(int signal) { exit_signal = signal; }
// Developer aid for reviewing the UI without a visible desktop.
void save_screenshot(SDL_Renderer *renderer, const fs::path &file) {
  SDL_Surface *raw = SDL_RenderReadPixels(renderer, nullptr);
  SDL_Surface *rgba =
      raw ? SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32) : nullptr;
  SDL_DestroySurface(raw);
  if (!rgba)
    throw std::runtime_error("Could not read back the launcher frame.");
  bool ok = stbi_write_png(paths::utf8(file).c_str(), rgba->w, rgba->h, 4,
                           rgba->pixels, rgba->pitch) != 0;
  SDL_DestroySurface(rgba);
  if (!ok)
    throw std::runtime_error("Could not write the screenshot.");
}
} // namespace
// The UI is laid out and drawn in framebuffer pixels on every platform, at the
// display's scale (Windows' DPI scale, Wayland's buffer scale such as 1.25 or
// 1.5), so text, logos and edges are rasterized for the pixels they land on.
static float ui_scale(SDL_Window *window) {
#ifdef __ANDROID__
  // A headset panel has a fixed size the user does not drag: the display's
  // scale, but never so large that the narrowest layout (900 x 620) overflows.
  int width = 0, height = 0;
  SDL_GetWindowSizeInPixels(window, &width, &height);
  const float fit = width > 0 && height > 0 ? std::min(width / 900.f, height / 620.f) : 1.f;
  return std::max(1.f, std::min(SDL_GetWindowDisplayScale(window), fit));
#else
  return std::max(1.f, SDL_GetWindowDisplayScale(window));
#endif
}
// Pixels per window coordinate: 1 on Windows, the buffer scale on Wayland.
static float pixel_density(SDL_Window *window) {
  const auto density = SDL_GetWindowPixelDensity(window);
  return density > 0 ? density : 1.f;
}
// Current display's native refresh rate for the monitor hosting `window`.
static float window_refresh_hz(SDL_Window *window) {
  SDL_DisplayID display = window ? SDL_GetDisplayForWindow(window) : 0;
  if (!display) display = SDL_GetPrimaryDisplay();
  const SDL_DisplayMode *mode = display ? SDL_GetCurrentDisplayMode(display) : nullptr;
  if (mode && mode->refresh_rate >= 24.f && mode->refresh_rate <= 1000.f)
    return mode->refresh_rate;
  return 60.f;
}
namespace {
SDL_Renderer *g_ime_renderer = nullptr;
void (*g_backend_ime)(ImGuiContext *, ImGuiViewport *, ImGuiPlatformImeData *) = nullptr;
// The backend hands SDL the text cursor in ImGui's coordinates, which are
// pixels; SDL_SetTextInputArea takes window coordinates.
void set_ime_data(ImGuiContext *context, ImGuiViewport *viewport, ImGuiPlatformImeData *data) {
  ImGuiPlatformImeData window = *data;
  float x = 0, y = 0, bottom = 0;
  SDL_RenderCoordinatesToWindow(g_ime_renderer, data->InputPos.x - viewport->Pos.x,
                                data->InputPos.y - viewport->Pos.y, &x, &y);
  SDL_RenderCoordinatesToWindow(g_ime_renderer, 0, data->InputLineHeight, nullptr, &bottom);
  window.InputPos = {viewport->Pos.x + x, viewport->Pos.y + y};
  window.InputLineHeight = bottom;
  g_backend_ime(context, viewport, &window);
}
} // namespace
void App::fit_window() {
  scale_ = ui_scale(window_) * float(settings_.interface_size) / 100;
  // The window's size is in window coordinates.
  const float window_scale = scale_ / pixel_density(window_);
  int width = int(1380 * window_scale), height = int(880 * window_scale);
  int min_width = int(900 * window_scale), min_height = int(620 * window_scale);
  if (options_.launch_requested) {
    width = min_width = int(520 * window_scale);
    height = min_height = int(420 * window_scale);
  }
  // Never larger than the screen: a compositor squeezes an oversized window, which puts the UI
  // and the mouse out of step.
  SDL_Rect usable{};
  if (SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window_), &usable) && usable.w > 0 && usable.h > 0) {
    width = std::min(width, usable.w * 9 / 10);
    height = std::min(height, usable.h * 9 / 10);
    min_width = std::min(min_width, width);
    min_height = std::min(min_height, height);
  }
  if (options_.smoke_view.ends_with("-narrow")) width = min_width;  // screenshots of the narrow layout
  if (options_.smoke_width > 0 && options_.smoke_height > 0) {  // screenshots of a larger display than this one
    width = options_.smoke_width;
    height = options_.smoke_height;
  }
  SDL_SetWindowMinimumSize(window_, min_width, min_height);
  SDL_SetWindowSize(window_, width, height);
}
App::App(Options options) : Core(std::move(options)) {
  settings_games_ = paths::utf8(settings_.games);
  settings_cache_ = paths::utf8(settings_.cache);
  settings_adb_ = paths::utf8(settings_.adb);
  settings_key_hex_ = settings_.key_color;
  prefer_native_video_driver();
#if defined(__linux__) && !defined(__ANDROID__)
  // A gamepad moves through the launcher like the keyboard (SteamOS's game
  // mode and the Steam Frame give apps a gamepad); touch and controller rays
  // arrive as mouse input.
  constexpr SDL_InitFlags kSubsystems = SDL_INIT_VIDEO | SDL_INIT_GAMEPAD;
#else
  constexpr SDL_InitFlags kSubsystems = SDL_INIT_VIDEO;
#endif
  if (!SDL_Init(kSubsystems))
    throw std::runtime_error(std::string(video_unavailable_message()) + " (" + SDL_GetError() + ")");
  // Linux: wayland, or x11 on gamescope's Xwayland (window_style.h).
  log::info("launcher", "Video driver: {}", SDL_GetCurrentVideoDriver());
  window_ = SDL_CreateWindow(
      "Venture", 1380, 880,
      SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN |
          (!options_.launch_requested && client_side_decorations() ? SDL_WINDOW_BORDERLESS : 0));
  if (!window_)
    throw std::runtime_error("Could not create the launcher window.");
  fit_window();
  if (!options_.launch_requested && client_side_decorations())
    SDL_SetWindowHitTest(
        window_,
        [](SDL_Window *, const SDL_Point *point, void *data) {
          // The frame is in pixels (ImGui's coordinates), the point in window coordinates.
          auto *app = static_cast<App *>(data);
          float x = float(point->x), y = float(point->y);
          if (app->renderer_)
            SDL_RenderCoordinatesFromWindow(app->renderer_, x, y, &x, &y);
          const auto result = chrome::hit_test(app->chrome_, {int(x), int(y)});
          if (result == SDL_HITTEST_DRAGGABLE) {
            const auto &lc = app->titlebar_controls_;
            if (x >= lc.x && x < lc.x + lc.w && y >= lc.y && y < lc.y + lc.h)
              return SDL_HITTEST_NORMAL;
          }
          return result;
        },
        this);
  SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED,
                        SDL_WINDOWPOS_CENTERED);
  renderer_ = SDL_CreateRenderer(window_, nullptr);
  if (!renderer_)
    throw std::runtime_error("Could not create an SDL renderer.");
  SDL_SetRenderVSync(renderer_, 1);
  style_native_window(window_, 26, 27, 30);
  if (SDL_Surface *icon = ui::icon_surface(256)) {
    SDL_SetWindowIcon(window_, icon);
    SDL_DestroySurface(icon);
  }
  wake_event_ = SDL_RegisterEvents(1);
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  auto &io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  if (kSubsystems & SDL_INIT_GAMEPAD) io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
  io.IniFilename = nullptr;
  ui::load_fonts();
  theme();
  ImGui_ImplSDL3_InitForSDLRenderer(window_, renderer_);
  ImGui_ImplSDLRenderer3_Init(renderer_);
  g_ime_renderer = renderer_;
  auto &platform = ImGui::GetPlatformIO();
  g_backend_ime = platform.Platform_SetImeDataFn;
  if (g_backend_ime)
    platform.Platform_SetImeDataFn = set_ime_data;
  textures_ =
      std::make_unique<TextureCache>(renderer_, [this] { wake(); });
#ifdef VENTURE_TEST_FIXED_POSE
  // Reuse the account library for selection during repeated headset checks.
  // A pinned download still lists the official builds, checks current ownership
  // through Store::owned_plan and validates the build's parent application.
  const bool cached_play = options_.smoke_play && !options_.smoke_headset.empty() &&
                           !options_.smoke_select.empty() && !game_owners(options_.smoke_select).empty();
  const bool cached_build = !options_.smoke_install.empty() &&
                            !meta::version_binary(options_.smoke_install).empty() &&
                            !game_owners(std::string(meta::base_app(options_.smoke_install))).empty();
  start(!cached_play && !cached_build);
#else
  start();
#endif
  if (options_.launch_requested && !options_.automation) check_update();
  if (options_.smoke_install.empty() && !options_.launch_requested)
    SDL_ShowWindow(window_);
  if (options_.smoke_view == "downloads")
    page_ = 1;
  if (options_.smoke_view == "library-collapsed" || options_.smoke_view == "library-collapsed-tip")
    settings_.sidebar_collapsed = true;
  // The library searched for the text after ':' (library-search:, library-hover:,
  // library-menu:), for screenshots of particular cards.
  if (const auto colon = options_.smoke_view.find(':');
      options_.smoke_view.starts_with("library-") && colon != std::string::npos)
    search_ = options_.smoke_view.substr(colon + 1);
  // Settings > Updates (with --smoke-version 0.3.0-alpha.2 for a pre-release's
  // look): settings-updates as it is, -stable with Stable chosen, -switch on
  // Stable with the dialog choosing Experimental shows. Nothing is saved.
  if (options_.smoke_view.starts_with("settings-updates")) page_ = 2;
  if (options_.smoke_view == "settings-updates-stable" || options_.smoke_view == "settings-updates-switch")
    settings_.experimental_updates = false;
  if (options_.smoke_view == "settings-updates-switch") experimental_switch_ = true;
  // The update dialog for screenshots: update-dialog (Windows, installs and restarts),
  // -downloading (40% in), -installing (downloaded, files being replaced), -page (a copy that
  // updates from the release page). Nothing downloads.
  if (options_.smoke_view.starts_with("update-dialog")) {
    if (options_.launch_requested && options_.smoke_view == "update-dialog" && settings_.shortcut_updates) {
      const auto now = SDL_GetTicks();
      shortcut_update_.check(now);
      shortcut_update_.checked(now, true);
    }
    update_checked_ = true;
    const std::string preview = options_.launch_requested ? "0.3.3" : "0.3.0-alpha.19";
    update_ = Update{preview, "https://github.com/Villagers654/Venture/releases/tag/v" + preview};
    update_->method = options_.smoke_view == "update-dialog-page" ? update::Method::page : update::Method::folder;
    update_->file = update::Asset{"Venture-windows64.zip", "", 100};
    update_->sums = update::Asset{"SHA256SUMS", "", 1};
    if (options_.smoke_view == "update-dialog-downloading" || options_.smoke_view == "update-dialog-installing") {
      update_->downloading = true;
      update_->done->store(options_.smoke_view == "update-dialog-installing" ? 96'000'000 : 38'400'000);
      update_->total->store(96'000'000);
    }
  }
  if (options_.smoke_view == "settings" || options_.smoke_view.starts_with("settings-end") ||
      options_.smoke_view == "settings-runtime" || options_.smoke_view == "settings-runtime-xr")
    page_ = 2;
  // The texture compression warning from Settings > Runtime (nothing is changed).
  if (options_.smoke_view == "settings-runtime-texture-warning") {
    page_ = 2;
    texture_warning_ = [] {};
  }
  // Display override examples for screenshots: display (defaults), display-menu,
  // display-rates, display-mirror, display-mirror-eye, display-pc-audio and display-overlay (open lists),
  // display-scale and display-custom (their extra rows); game-settings-override
  // shows a game's own choices, game-settings-override-end down to its Runtime card.
  if (options_.smoke_view.starts_with("display") || options_.smoke_view.starts_with("settings-device")) page_ = 2;
  // In memory only: smoke views never save settings.
  if (options_.smoke_view == "display-scale") {
    settings_.display.resolution = "percent";
    settings_.display.percent = 80;
    settings_.display.rate = "90";
  }
  if (options_.smoke_view == "display-custom") {
    settings_.display = {.resolution = "custom", .width = 2064, .height = 2208, .rate = "custom", .custom_rate = 100};
  }
  if (options_.smoke_view.starts_with("game-settings-override") && !options_.smoke_select.empty())
    settings_.game_display[options_.smoke_select] = {.resolution = "quest3", .rate = "144", .mirror = "full", .mirror_eye = "right",
                                                     .pc_audio = "on", .overlay = "on", .texture_compression = "auto", .texture_compression_threshold = 75};
  // game-settings-advanced opens a game's Advanced card; -changed has one switch turned off.
  if (options_.smoke_view == "game-settings-advanced-changed" && !options_.smoke_select.empty())
    settings_.game_display.try_emplace(options_.smoke_select, library::game_display_defaults())
        .first->second.advanced["gpu-bounds-checks"] = "off";
  if (options_.smoke_view == "account")
    page_ = 3;
  if (options_.smoke_view.starts_with("controls"))
    page_ = 5;
  // The manual sign-in steps, with an example link (nothing is sent to Meta).
  // manual-sign-in-paste: where Venture cannot open oculus:// links.
  if (options_.smoke_view == "manual-sign-in" || options_.smoke_view == "manual-sign-in-paste") {
    page_ = 3;
    signing_in_ = auth_manual_ = true;
    link_handler_ = options_.smoke_view == "manual-sign-in" ? 1 : -1;
    auth_url_ = "https://auth.meta.com/native_sso/confirm?native_app_id=512466987071624&native_sso_etoken=EXAMPLE";
    auth_status_ = i18n::tr("Meta's sign-in opened in your browser. Sign in there; the steps are below.");
  }
  if (options_.smoke_view == "import" || options_.smoke_view == "import-end" || options_.smoke_view == "import-link")
    page_ = 4;
  // The dialog Report issue / Upload debug report shows; nothing is saved or uploaded.
  // report: the uploaded link; report-uploading and report-failed: the other two states.
  if (options_.smoke_view == "report")
    report_ = SharedReport{{}, "https://dpaste.com/EXAMPLE00", {}};
  if (options_.smoke_view == "report-uploading") report_ = SharedReport{"venture-report.txt", {}, {}};
  if (options_.smoke_view == "report-failed")
    report_ = SharedReport{"venture-report.txt", {}, "The upload service didn't answer."};
  // The update dialog an installed copy shows (nothing downloads until Update now).
  // update-experimental: the experimental channel's offer of a pre-release;
  // update-stable-older: Stable's offer of an older release to a pre-release build.
  if (options_.smoke_view == "update" || options_.smoke_view == "update-experimental" ||
      options_.smoke_view == "update-stable-older") {
    const std::string release = "https://github.com/Villagers654/Venture/releases/";
    const std::string version = options_.smoke_view == "update"                ? "0.2.6"
                                : options_.smoke_view == "update-stable-older" ? "0.2.5.1"
                                                                               : "0.3.0-alpha.3";
    update_checked_ = true;
    update_ = Update{version, release + "tag/v" + version};
    update_->method = update::Method::installer;
    update_->file = update::Asset{"Venture-windows64-setup.exe", release + "download/v" + version + "/Venture-windows64-setup.exe"};
    update_->sums = update::Asset{"SHA256SUMS", release + "download/v" + version + "/SHA256SUMS"};
  }
  // Screenshots of the Controls page read a controls file there (draw_controls).
  if (!options_.smoke_import.empty() &&
      !(options_.smoke_view.starts_with("controls") && options_.smoke_import.extension() == ".json"))
    scan_local(options_.smoke_import);
}
App::~App() {
  update_worker_.reset();
  shutdown();
  textures_.reset();
  for (auto &[pixels, texture] : logos_)
    SDL_DestroyTexture(texture);
  for (auto &[pixels, texture] : steam_logos_)
    SDL_DestroyTexture(texture);
  for (auto &[pixels, texture] : discord_logos_)
    SDL_DestroyTexture(texture);
  for (auto &[pixels, texture] : hearts_)
    SDL_DestroyTexture(texture);
  if (ImGui::GetCurrentContext()) {
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
  }
  if (renderer_)
    SDL_DestroyRenderer(renderer_);
  if (window_)
    SDL_DestroyWindow(window_);
  SDL_Quit();
  log::info("launcher", "Launcher closed.");
  log::set_file({});
}
void App::wake() {
  SDL_Event e{};
  e.type = wake_event_;
  SDL_PushEvent(&e);
}
void App::on_refresh() { textures_->retry(); }
void App::on_art_changed(std::string_view id) { textures_->forget(id); }
void App::on_needs_android_2d(std::string_view id) { android_2d_after_exit_.emplace_back(id); }
void App::on_install_queued() {
  // A smoke that opens a game page keeps it so the page's progress is visible.
  if (options_.smoke_select.empty())
    page_ = 1;
}
void App::on_import_scan() {
  page_ = 4;
  import_choices_.clear();  // free space changes between scans
}
void App::smoke_install() {
  if (options_.smoke_install.empty() || smoke_exit_ || refreshing_ || scanning_)
    return;
  const auto app = options_.smoke_install;
  const std::string base(meta::base_app(app));
  const auto binary = meta::version_binary(app);
  if (!smoke_install_home_)
    smoke_install_home_ = account_key_;
  auto finish = [&](std::string error) {
    smoke_install_error_ = std::move(error);
    smoke_exit_ = smoke_install_error_.empty() ? 0 : 1;
    if (auto job = download::base_job(downloads_->snapshot(), app))
      smoke_install_state_ = download::label(job->state);
    if (smoke_install_error_.empty())
      log::info("launcher", "Smoke install of {} completed.", app);
    else
      log::warn("launcher", "Smoke install of {} failed: {}", app,
                smoke_install_error_);
    // Finding the owner switches accounts as a user would; a smoke leaves the
    // saved active account as it found it.
    if (!smoke_install_home_->empty() && account_key_ != *smoke_install_home_) {
      try {
        switch_account(*smoke_install_home_);
      } catch (...) {
        log::warn("launcher", "Could not restore the active account: {}",
                  exception_text());
      }
    }
  };
  if (!smoke_install_queued_) {
    if (!session_ || options_.offline)
      return finish("Sign in to Meta before installing.");
    // A failed refresh says nothing about ownership.
    if (!refresh_error_.empty())
      return finish("Could not read the Meta library: " + refresh_error_);
    if (game_owners(base).empty()) {
      // An account's library is read while it is active, as when the user
      // switches accounts to find a game.
      smoke_install_tried_.insert(account_key_);
      std::string next;
      for (const auto &a : accounts_)
        if (a.signed_in && !a.needs_reauth &&
            !smoke_install_tried_.contains(a.key)) {
          next = a.key;
          break;
        }
      if (next.empty())
        return finish("No signed-in account owns this game.");
      try {
        switch_account(next);
      } catch (...) {
        smoke_install_tried_.insert(next);
      }
      return;
    }
    auto g = game(base);
    if (!g)
      return finish("Unknown game.");
    try {
      if (binary.empty()) {
        install_for_owner(*g);
      } else {
        if (builds_error_.contains(base)) return finish("Could not list store versions.");
        if (!builds_.contains(base)) {
          request_builds(base);
          return;
        }
        const auto& builds = builds_.at(base);
        const auto it = std::ranges::find(builds, binary, &meta::Build::binary_id);
        if (it == builds.end()) return finish("Version unavailable for this account.");
        if (const auto* current = installed_build(base, binary); current && current->complete) return finish({});
        if (!install_versions(*g, {*it}, {})) return finish("Could not queue this version.");
      }
    } catch (...) {
      return finish(exception_text());
    }
    smoke_install_queued_ = true;
    return;
  }
  auto job = download::base_job(downloads_->snapshot(), app);
  if (!job)
    return finish("The install job was removed.");
  if (job->state == download::State::failed ||
      job->state == download::State::paused)
    return finish(job->error.empty() ? "The install did not finish."
                                     : job->error);
  if (job->state != download::State::complete)
    return;
  // Judge the files from a scan that started after the job completed.
  if (smoke_install_scan_ == 0) {
    smoke_install_scan_ = 1;
    rescan();
    return;
  }
  auto install = installed(app, false);
  if (!install || !install->complete)
    return finish("The installed files did not pass the size check.");
  finish({});
}
// --smoke-import-start: imports what the --smoke-import scan found, as the
// Import button does, and exits once every queued import has finished.
void App::smoke_import() {
  if (!options_.smoke_import_start || smoke_exit_ || import_local_.busy) return;
  auto finish = [&](std::string error) {
    smoke_import_error_ = std::move(error);
    smoke_exit_ = smoke_import_error_.empty() ? 0 : 1;
    if (smoke_import_error_.empty()) log::info("launcher", "Smoke import completed.");
    else log::warn("launcher", "Smoke import failed: {}", smoke_import_error_);
  };
  if (!smoke_import_started_) {
    // Matching reads the library and the installed games.
    if (refreshing_ || scanning_) return;
    smoke_import_started_ = true;
    if (!import_local_.error.empty()) return finish(import_local_.error);
    for (const auto &item : import_local_.items)
      if (item.selected)
        if (auto match = import_match(item); match.importable)
          smoke_import_jobs_.push_back(match.game ? match.game->id : item.package);
    try {
      start_import(false);
    } catch (...) {
      finish(exception_text());
    }
    return;
  }
  const auto jobs = downloads_->snapshot();
  for (const auto &id : smoke_import_jobs_) {
    auto job = download::base_job(jobs, id);
    if (!job) return finish("The import job for " + id + " was removed.");
    if (job->state == download::State::failed || job->state == download::State::paused)
      return finish(job->error.empty() ? "The import of " + id + " did not finish." : job->error);
    if (job->state != download::State::complete) return;
  }
  finish({});
}
void App::save_settings(bool announce) {
  auto next = settings_;
  next.games = paths::from_utf8(settings_games_).lexically_normal();
  next.adb = settings_adb_.empty()
                 ? fs::path{}
                 : paths::from_utf8(settings_adb_).lexically_normal();
  apply_settings(std::move(next), announce);
}
SDL_Texture *App::logo(int pixels) {
  auto [it, inserted] = logos_.try_emplace(pixels, nullptr);
  if (inserted)
    if (SDL_Surface *surface = ui::logo_surface(pixels)) {
      it->second = SDL_CreateTextureFromSurface(renderer_, surface);
      SDL_DestroySurface(surface);
    }
  return it->second;
}
SDL_Texture *App::controller_texture(const art::Image *image, int width, int height) {
  if (!image || image->rgba.empty() || width <= 0 || height <= 0) return nullptr;
  // Never larger than drawn: a bigger window shows the picture itself.
  if (width >= image->width || height >= image->height) width = image->width, height = image->height;
  auto &slot = controller_textures_[image];
  if (slot.texture && slot.width == width && slot.height == height) return slot.texture;
  if (slot.texture) SDL_DestroyTexture(slot.texture);
  slot = {nullptr, width, height};
  std::vector<unsigned char> scaled;
  const unsigned char *pixels = image->rgba.data();
  if (width != image->width || height != image->height) {
    scaled.resize(size_t(width) * height * 4);
    // Straight alpha in, straight alpha out; stb weights by alpha, so edges keep no dark fringe.
    if (!stbir_resize_uint8_srgb(image->rgba.data(), image->width, image->height, image->width * 4, scaled.data(),
                                 width, height, width * 4, STBIR_RGBA))
      return nullptr;
    pixels = scaled.data();
  }
  if (SDL_Surface *surface = SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_ABGR8888,
                                                   const_cast<unsigned char *>(pixels), width * 4)) {
    slot.texture = SDL_CreateTextureFromSurface(renderer_, surface);
    if (slot.texture) SDL_SetTextureScaleMode(slot.texture, SDL_SCALEMODE_LINEAR);
    SDL_DestroySurface(surface);
  }
  return slot.texture;
}
SDL_Texture *App::turned_texture(const art::Image *image, const std::shared_ptr<const art::Shot> &shot) {
  if (!image || !shot || shot->rgba.empty()) return nullptr;
  auto &slot = turned_textures_[image];
  if (slot.shot != shot) {
    if (slot.texture) SDL_DestroyTexture(slot.texture);
    slot.texture = nullptr;
    slot.shot = shot;
    if (SDL_Surface *surface = SDL_CreateSurfaceFrom(shot->width, shot->height, SDL_PIXELFORMAT_ABGR8888,
                                                     const_cast<unsigned char *>(shot->rgba.data()), shot->width * 4)) {
      slot.texture = SDL_CreateTextureFromSurface(renderer_, surface);
      if (slot.texture) SDL_SetTextureScaleMode(slot.texture, SDL_SCALEMODE_LINEAR);
      SDL_DestroySurface(surface);
    }
  }
  return slot.texture;
}
SDL_Texture *App::steam_logo(int pixels) {
  auto [it, inserted] = steam_logos_.try_emplace(pixels, nullptr);
  if (inserted)
    if (SDL_Surface *surface = ui::steam_logo_surface(pixels)) {
      it->second = SDL_CreateTextureFromSurface(renderer_, surface);
      SDL_DestroySurface(surface);
    }
  return it->second;
}
SDL_Texture *App::discord_logo(int pixels) {
  auto [it, inserted] = discord_logos_.try_emplace(pixels, nullptr);
  if (inserted)
    if (SDL_Surface *surface = ui::discord_logo_surface(pixels)) {
      it->second = SDL_CreateTextureFromSurface(renderer_, surface);
      SDL_DestroySurface(surface);
    }
  return it->second;
}
SDL_Texture *App::heart(int pixels, bool outline) {
  auto [it, inserted] = hearts_.try_emplace(outline ? -pixels : pixels, nullptr);
  if (inserted)
    if (SDL_Surface *surface = ui::heart_surface(pixels, outline)) {
      it->second = SDL_CreateTextureFromSurface(renderer_, surface);
      SDL_DestroySurface(surface);
    }
  return it->second;
}
void App::tick() {
  Core::tick();
  for (const auto ids = std::exchange(android_2d_after_exit_, {}); const auto &id : ids) {
    const auto *g = game(id);
    if (!g || (running_.contains(id) && !running_.at(id).exit)) continue;
    if (const auto size = android_2d_download(id))
      android_2d_ask_ = Android2dAsk{id, play_key(id), g->name, *size};
    else
      action([&] { play_as(id, play_key(id)); });
  }
  take_import_picks();
  take_controls_files();
  textures_->drain();
}
#ifndef __ANDROID__
// SDL's dialogs give paths here (launcher/document_picker.h).
bool pick_documents(bool, std::function<void(std::vector<std::string>)>, bool) { return false; }
#endif

void App::choose_import(bool folder) {
  // A system document picker (Android's): the files or folder picked are one
  // pick, their addresses one per line, so an APK and its expansion files
  // picked together import together.
  if (pick_documents(folder, [this](std::vector<std::string> uris) {
        if (uris.empty()) return;  // cancelled
        std::string picks;
        for (const auto &uri : uris) picks += (picks.empty() ? "" : "\n") + uri;
        {
          std::lock_guard lock(import_mutex_);
          import_picks_.push_back(paths::from_utf8(picks));
        }
        wake();
      }))
    return;
  // Portal (or zenity) dialogs answer on another thread; picks queue up for
  // the UI thread.
  auto picked = [](void *self, const char *const *files, int) {
    auto *app = static_cast<App *>(self);
    if (!files) {
      log::warn("import", "The file dialog failed: {}", SDL_GetError());
      return;
    }
    {
      std::lock_guard lock(app->import_mutex_);
      for (auto f = files; *f; ++f) app->import_picks_.push_back(paths::from_utf8(*f));
    }
    app->wake();
  };
  if (folder) {
    show_folder_dialog(picked, this, window_, nullptr);
  } else {
    // The names stay valid until the dialog's callback: translations are static text.
    static SDL_DialogFileFilter filters[] = {{nullptr, "apk;zip"}};
    // i18n: File type filter in the system's file picker for Import (.apk and .zip files).
    filters[0].name = i18n::tr("Android apps and archives");
    SDL_ShowOpenFileDialog(picked, this, window_, filters, 1, nullptr, false);
  }
}

void App::set_cache_location(const fs::path &path) {
  auto next = settings_;
  next.cache = path.lexically_normal();
  apply_settings(std::move(next), true);
  settings_cache_ = paths::utf8(settings_.cache);
}

void App::set_mod_location(const std::string &app_id, const fs::path &path) {
  const auto *install = installed(app_id);
  if (!install) throw std::runtime_error(i18n::tr("Install this game first."));
  if (mods_busy_.contains(install->plan.package) || (running_.contains(app_id) && running_.at(app_id).process.active()))
    throw std::runtime_error(i18n::tr("Close the game and finish installing mods before changing the mod folder."));
  std::error_code ec;
  if (!path.empty() && fs::equivalent(path, install->directory, ec))
    throw std::runtime_error(i18n::tr("Choose a folder separate from the game installation."));
  mods::set_override_folder(mods_folder(*install), path);
  if (override_game_ == app_id) override_path_ = paths::utf8(path);
  ++mods_generation_;
}

void App::choose_location(const std::string &app_id, LocationUse use, const std::string &initial) {
  struct Pick {
    App *app;
    std::string id;
    LocationUse use;
    std::string initial;
  };
  auto picked = [](void *data, const char *const *files, int) {
    std::unique_ptr<Pick> pick(static_cast<Pick *>(data));
    if (!files) {
      log::warn("launcher", "The location dialog failed: {}", SDL_GetError());
      return;
    }
    if (!*files) return;  // cancelled
    {
      std::lock_guard lock(pick->app->import_mutex_);
      pick->app->location_picks_.push_back({pick->id, paths::from_utf8(*files), pick->use});
    }
    pick->app->wake();
  };
  auto *pick = new Pick{this, app_id, use, initial};
  const auto *start = pick->initial.empty() ? nullptr : pick->initial.c_str();
  if (use == LocationUse::adb)
    SDL_ShowOpenFileDialog(picked, pick, window_, nullptr, 0, start, false);
  else
    show_folder_dialog(picked, pick, window_, start);
}

void App::choose_controls_file(bool save, const std::string &game) {
  if (pick_documents(false, [this, save, game](std::vector<std::string> uris) {
        if (uris.size() != 1) return;
        {
          std::lock_guard lock(import_mutex_);
          controls_file_picks_.push_back({save, game, paths::from_utf8(uris.front())});
        }
        wake();
      }, save))
    return;
  auto picked = [](void *data, const char *const *files, int) {
    std::unique_ptr<std::pair<App *, ControlsFilePick>> pick(static_cast<std::pair<App *, ControlsFilePick> *>(data));
    if (!files) {
      log::warn("controls", "The file dialog failed: {}", SDL_GetError());
      return;
    }
    if (!*files) return;  // cancelled
    pick->second.file = paths::from_utf8(*files);
    {
      std::lock_guard lock(pick->first->import_mutex_);
      pick->first->controls_file_picks_.push_back(std::move(pick->second));
    }
    pick->first->wake();
  };
  static SDL_DialogFileFilter filters[] = {{nullptr, "json"}};
  // i18n: File type filter in the system's file picker for controls files (.json).
  filters[0].name = i18n::tr("Controls (Venture or SteamVR)");
  auto *pick = new std::pair<App *, ControlsFilePick>{this, {save, game, {}}};
  if (save)
    SDL_ShowSaveFileDialog(picked, pick, window_, filters, 1, nullptr);
  else
    SDL_ShowOpenFileDialog(picked, pick, window_, filters, 1, nullptr, false);
}

void App::take_controls_files() {
  std::vector<ControlsFilePick> picks;
  {
    std::lock_guard lock(import_mutex_);
    picks.swap(controls_file_picks_);
  }
  for (auto &p : picks) {
    if (p.save) export_controls(p.file, p.game);
    else import_controls(p.file, p.game);
  }
}

void App::take_import_picks() {
  std::vector<fs::path> picks;
  std::vector<LocationPick> location_picks;
  {
    std::lock_guard lock(import_mutex_);
    picks.swap(import_picks_);
    location_picks.swap(location_picks_);
  }
  for (auto &p : picks) scan_local(p);
  for (auto &[id, selected, use] : location_picks)
    action([&] {
      if (use == LocationUse::games || use == LocationUse::adb) {
        auto next = settings_;
        (use == LocationUse::games ? next.games : next.adb) = selected.lexically_normal();
        apply_settings(std::move(next), true);
        if (use == LocationUse::games) settings_games_ = paths::utf8(settings_.games);
        else settings_adb_ = paths::utf8(settings_.adb);
        return;
      }
      if (use == LocationUse::cache) return set_cache_location(selected);
      if (use == LocationUse::mods) return set_mod_location(id, selected);
      if (use == LocationUse::saves) {
        import_saves_later(id, selected);
        return;
      }
      const auto path = fs::canonical(selected);
      if (!fs::is_directory(path) || path == path.root_path())
        throw std::runtime_error(i18n::tr("Choose a folder inside the drive."));
      auto next = settings_;
      next.shared_folders[id] = paths::utf8(path);
      apply_settings(std::move(next), false);
      notice_ = i18n::tr("The folder will appear as removable storage on the next launch.");
    });
  std::vector<ModPick> mod_picks;
  {
    std::lock_guard lock(import_mutex_);
    mod_picks.swap(mod_picks_);
  }
  for (auto &[id, obb, file] : mod_picks)
    action([&] {
      if (!obb.empty() || !shows(Feature::runtime_mod_loader)) return replace_game_file(id, obb, file);
      if (!add_mod_file(file, id))
        throw std::runtime_error(i18n::trf("No mod of this game takes {0}.", paths::utf8(file.filename())));
    });
}

void App::take_dropped(const fs::path &file) {
  const std::string shown = page_ == 0 ? selected_ : std::string();
  bool taken = false, failed = false;
  try {
    std::error_code ec;
    taken = fs::is_regular_file(file, ec) && add_mod_file(file, shown);
  } catch (...) {
    error(exception_text());
    failed = true;
  }
  if (!taken && !failed) scan_local(file);
}

void App::choose_mod_file(const std::string &app_id, const std::string &obb) {
  if ((!obb.empty() || !shows(Feature::runtime_mod_loader)) && pick_documents(false, [this, app_id, obb](std::vector<std::string> uris) {
        if (uris.size() != 1) return;
        {
          std::lock_guard lock(import_mutex_);
          mod_picks_.push_back({app_id, obb, paths::from_utf8(uris.front())});
        }
        wake();
      }))
    return;
  struct Pick {
    App *app;
    std::string id, obb;
  };
  auto picked = [](void *data, const char *const *files, int) {
    std::unique_ptr<Pick> pick(static_cast<Pick *>(data));
    if (!files) {
      log::warn("mods", "The file dialog failed: {}", SDL_GetError());
      return;
    }
    {
      std::lock_guard lock(pick->app->import_mutex_);
      for (auto f = files; *f; ++f) pick->app->mod_picks_.push_back({pick->id, pick->obb, paths::from_utf8(*f)});
    }
    pick->app->wake();
  };
  static SDL_DialogFileFilter filters[] = {{nullptr, "qmod;apk;obb;zip;dll;so"}, {nullptr, "*"}};
  static SDL_DialogFileFilter obb_filters[] = {{nullptr, "obb"}, {nullptr, "*"}};
  // i18n: File type filters in the system's file picker for a game's mods (.qmod, .apk, .zip, .dll, .so) and expansion files (.obb).
  filters[0].name = i18n::tr("Mods");
  obb_filters[0].name = i18n::tr("Expansion files");
  filters[1].name = obb_filters[1].name = i18n::tr("All files");
  SDL_ShowOpenFileDialog(picked, new Pick{this, app_id, obb}, window_, obb.empty() ? filters : obb_filters, 2, nullptr,
                         obb.empty());
}

void App::report_smoke() {
  if (options_.smoke_report.empty() || smoke_reported_)
    return;
  smoke_reported_ = true;
#ifdef __ANDROID__
  if (options_.smoke_report == "log") {
    // Only aggregate counters belong in logcat. Don't capture the user's screen.
    if (options_.smoke_view == "standalone-tour")
      log::info("launcher", "UI tour landscapeTitle={} settings={} controls={} mods={} gameControls={} gameSettings={}",
                smoke_pages_.title, smoke_pages_.settings, smoke_pages_.controls, smoke_pages_.mods,
                smoke_pages_.game_controls, smoke_pages_.game_settings);
    log::info("launcher", "Launcher features controls={} display={} gameSettings={} mods={} language={} mirror={}",
              shows(Feature::controls), shows(Feature::display), shows(Feature::game_settings),
              shows(Feature::game_mods), shows(Feature::game_language), shows(Feature::desktop_mirror));
    log::info("launcher", "Library check signedIn={} installed={} visible={} artworkTextures={}",
              session_.has_value(), installs_.size(), visible_games().size(), textures_->uploaded());
    return;
  }
#endif
  Json report{{"signedIn", session_.has_value()},
              {"accounts", accounts_.size()},
              {"offline", options_.offline},
              {"games", visible_games().size()},
              {"installed", std::ranges::count_if(
                                installs_, [](auto &i) { return i.complete; })},
              {"artworkTextures", textures_->uploaded()},
              {"artworkPrepared", textures_->size()},
              {"drawVertices", ImGui::GetDrawData() ? ImGui::GetDrawData()->TotalVtxCount : 0},
              {"liveDetails", details_.size()},
              {"playAttempted", smoke_played_},
              {"playRequestedUnixMs", smoke_play_requested_unix_ms_},
              {"renderer", SDL_GetRendererName(renderer_)},
              {"dpiScale", scale_}};
  Json exits = Json::array();
  for (auto &[id, r] : running_)
    if (r.exit)
      exits.push_back({{"appId", id},
                       {"exitCode", *r.exit},
                       {"logBytes", r.tail.size()},
                       {"error", r.failure}});
  report["processes"] = exits;
  std::vector<std::optional<int>> codes;
  for (auto &[id, r] : running_) codes.push_back(r.exit);
  report["exit"] = exit_report(exit_reason_, smoke_exit_.value_or(0), int(exit_signal), codes);
  if (!options_.smoke_install.empty()) {
    const auto &app = options_.smoke_install;
    Json install{{"appId", app},
                 {"ok", smoke_exit_ == 0},
                 {"error", smoke_install_error_}};
    if (!smoke_install_state_.empty())
      install["state"] = smoke_install_state_;
    else if (auto job = download::base_job(downloads_->snapshot(), app))
      install["state"] = download::label(job->state);
    if (auto i = installed(app, false)) {
      size_t base = 0, assets = 0;
      for (auto &f : i->plan.files) {
        base += f.base();
        assets += f.kind == "asset";
      }
      install.update({{"directory", paths::utf8(i->directory)},
                      {"versionCode", i->plan.version_code},
                      {"complete", i->complete},
                      {"bytes", i->bytes},
                      {"launcherPlan", i->plan.launcher_format},
                      {"assetCatalog", i->plan.assets_complete},
                      {"catalogFiles", i->plan.files.size()},
                      {"baseFiles", base},
                      {"assetFiles", assets}});
    }
    report["install"] = install;
  }
  paths::atomic_write(options_.smoke_report, report.dump(2));
  auto screenshot = options_.smoke_report;
  screenshot.replace_extension("bmp");
  auto surface = SDL_RenderReadPixels(renderer_, nullptr);
  if (surface) {
    SDL_SaveBMP(surface, paths::utf8(screenshot).c_str());
    SDL_DestroySurface(surface);
  }
}
void App::toggle_sidebar() {
  settings_.sidebar_collapsed = !settings_.sidebar_collapsed;
  if (options_.smoke_view.empty())
    action([&] { settings_.save(data_); });
}
void App::render_frame(bool clamp_dt, float refresh_hz) {
  struct Guard {
    bool &flag;
    ~Guard() { flag = false; }
  };
  in_frame_ = true;
  Guard guard{in_frame_};
  ui::load_script_fonts(i18n::language());  // a language chosen in Settings applies at once
  ui::begin_motion_frame();
  ImGui_ImplSDLRenderer3_NewFrame();
  ImGui_ImplSDL3_NewFrame();
  {
    // ImGui works in framebuffer pixels (see ui_scale), not window coordinates.
    auto &io = ImGui::GetIO();
    int w = 0, h = 0;
    if (io.DisplaySize.x > 0 && io.DisplaySize.y > 0 && SDL_GetCurrentRenderOutputSize(renderer_, &w, &h)) {
      io.DisplaySize = {float(w), float(h)};
      io.DisplayFramebufferScale = {1, 1};
    }
    const uint64_t now_ns = SDL_GetTicksNS();
    // Measure frame-to-frame elapsed time at the same point every frame (never
    // from post-Present, which excluded the vblank wait and made animations run
    // in slow motion). On the first frame waking from idle sleep, clamp to one
    // host frame so animations glide cleanly instead of jumping.
    if (clamp_dt || last_frame_ns_ == 0) {
      io.DeltaTime = 1.f / std::max(refresh_hz, 30.f);
    } else {
      const float real_dt = float(double(now_ns - last_frame_ns_) / 1'000'000'000.0);
      io.DeltaTime = std::clamp(real_dt, 1.f / 1000.f, 1.f / 20.f);
    }
    last_frame_ns_ = now_ns;
  }
  ImGui::NewFrame();
  ui::touch_scroll();
  // Anti-aliased edges a little wider than ImGui's one pixel: curves (pills,
  // rings, toggles) step less. Set after NewFrame, which resets it.
  ImGui::GetDrawListSharedData()->InitialFringeScale = 1.5f;
  draw();
  ui::draw_tooltip();
  ImGui::Render();
  SDL_SetRenderDrawColor(renderer_, 26, 27, 30, 255);
  SDL_RenderClear(renderer_);
  ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
  textures_->end_frame();
}
int App::run() {
  exit_signal = 0;
  const auto previous_int = std::signal(SIGINT, request_signal_exit);
  const auto previous_term = std::signal(SIGTERM, request_signal_exit);
  auto started = SDL_GetTicks();
  last_input_ = started;
  // Live-redraw on Windows during modal border resize drags so the layout
  // reflows smoothly at host refresh instead of freezing until release.
  auto live_resize = [](void *userdata, SDL_Event *e) -> bool {
    auto *app = static_cast<App *>(userdata);
    if (!e || !app->window_ || e->window.windowID != SDL_GetWindowID(app->window_))
      return true;
    if (e->type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED) {
      app->scale_ = ui_scale(app->window_) * float(app->settings_.interface_size) / 100;
      if (ImGui::GetCurrentContext()) app->theme();
      return true;
    }
    if (e->type != SDL_EVENT_WINDOW_EXPOSED)
      return true;
    if (app->in_frame_ || app->quit_ || !app->renderer_ || !ImGui::GetCurrentContext() ||
        app->background_play_ || app->options_.launch_requested || !app->options_.screenshot.empty())
      return true;
    // Skip redundant back-to-back expose notifications if the size didn't change
    // and we just presented within the last millisecond.
    int rw = 0, rh = 0;
    SDL_GetCurrentRenderOutputSize(app->renderer_, &rw, &rh);
    const auto &io = ImGui::GetIO();
    const bool size_changed = int(io.DisplaySize.x) != rw || int(io.DisplaySize.y) != rh;
    const uint64_t now_ns = SDL_GetTicksNS();
    if (!size_changed && app->last_present_ns_ && (now_ns - app->last_present_ns_) < 1'500'000ULL)
      return true;
    ui::begin_input_frame();
    app->render_frame(false, window_refresh_hz(app->window_));
    SDL_RenderPresent(app->renderer_);
    app->last_present_ns_ = SDL_GetTicksNS();
    app->last_input_ = SDL_GetTicks();
    return true;
  };
  SDL_AddEventWatch(live_resize, this);
  int fast_frames = 0;
  int settle_frames = 4;  // render initial startup frames cleanly before idling
  bool slept_last_frame = false;
  uint64_t last_render_ms = 0;
  while (!quit_) {
    if (exit_signal) {
      exit_reason_ = "signal";
      smoke_exit_ = 128 + int(exit_signal);
      break;
    }
    const float refresh_hz = window_refresh_hz(window_);
    ui::begin_input_frame();
    SDL_Event event{};
    bool got_event = false;
    auto process = [&](SDL_Event &e) {
      // Pointer positions from window coordinates to pixels, ImGui's coordinates.
      SDL_ConvertEventToRenderCoordinates(renderer_, &e);
      // A finger on the screen drags what scrolls under it (ui::touch_scroll); while
      // it does, the mouse SDL makes from it stays away from ImGui. A trackpad's
      // fingers (indirect) scroll as its wheel does.
      if (e.type >= SDL_EVENT_FINGER_DOWN && e.type <= SDL_EVENT_FINGER_CANCELED &&
          SDL_GetTouchDeviceType(e.tfinger.touchID) == SDL_TOUCH_DEVICE_DIRECT) {
        const auto phase = e.type == SDL_EVENT_FINGER_DOWN   ? ui::TouchPhase::down
                           : e.type == SDL_EVENT_FINGER_UP     ? ui::TouchPhase::up
                           : e.type == SDL_EVENT_FINGER_MOTION ? ui::TouchPhase::move
                                                               : ui::TouchPhase::cancel;
        ui::feed_touch(phase, e.tfinger.fingerID, e.tfinger.x, e.tfinger.y, e.common.timestamp);
      }
      const bool from_finger =
          ((e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID) ||
           ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
            e.button.which == SDL_TOUCH_MOUSEID));
      if (!(from_finger && ui::touch_scrolling())) ImGui_ImplSDL3_ProcessEvent(&e);
      if (e.type == SDL_EVENT_QUIT ||
          (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
           e.window.windowID == SDL_GetWindowID(window_))) {
        if (exit_reason_.empty())
          exit_reason_ = e.type == SDL_EVENT_QUIT ? "quit_event" : "window_close";
        quit_ = true;
      }
      if (e.type == SDL_EVENT_MOUSE_WHEEL) {
        const float wy = e.wheel.y;
        const float wx = e.wheel.x;
        const float frac = std::abs(wy - std::round(wy));
        const bool precision = (std::abs(wy) > 0.f && std::abs(wy) < 0.95f) || frac > 0.01f;
        ui::feed_wheel(wy, wx, precision);
      }
      if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_B && (e.key.mod & SDL_KMOD_CTRL) &&
          !e.key.repeat && ImGui::GetCurrentContext() && !ImGui::GetIO().WantTextInput) {
        toggle_sidebar();
      }
      // Ignore sub-deadzone gamepad stick jitter so a plugged-in controller or
      // VR joystick never keeps the launcher rendering at full refresh while idle.
      const bool gamepad_axis =
          e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && std::abs(int(e.gaxis.value)) >= 8000;
      const bool is_ui_event =
          (e.type >= SDL_EVENT_KEY_DOWN && e.type <= SDL_EVENT_MOUSE_WHEEL) ||
          (e.type >= SDL_EVENT_FINGER_DOWN && e.type <= SDL_EVENT_FINGER_CANCELED) ||
          gamepad_axis ||
          (e.type >= SDL_EVENT_GAMEPAD_BUTTON_DOWN && e.type <= SDL_EVENT_GAMEPAD_TOUCHPAD_UP) ||
          (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST) ||
          e.type == SDL_EVENT_DROP_FILE ||
          e.type == wake_event_;
      if (is_ui_event) {
        got_event = true;
        last_input_ = SDL_GetTicks();
        settle_frames = std::max(settle_frames, 3);
      }
      // A dropped APK, folder or archive opens the import page with it.
      // A .json dropped on a Controls page is a controls file. Mods (a .qmod,
      // a patched APK of an installed version, a file a game's mod takes on its
      // page) go to their game.
      if (e.type == SDL_EVENT_DROP_FILE && e.drop.data) {
        const auto file = paths::from_utf8(e.drop.data);
        auto ext = file.extension().string();
        std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (ext == ".json" && ImGui::GetFrameCount() - controls_drawn_frame_ <= 2)
          import_controls(file, controls_drawn_game_);
        else
          take_dropped(file);
      }
#ifdef __ANDROID__
      const bool rescale = e.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED ||
                           e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED;
#else
      const bool rescale = e.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED;
#endif
      if (rescale) {
        scale_ = ui_scale(window_) * float(settings_.interface_size) / 100;
        theme();
      }
    };
    // Full host refresh rate only while animating, dragging, or settling right
    // after input. When completely still, block in SDL_WaitEventTimeout and skip
    // redundant GPU frames altogether (~0% CPU, 0% GPU at idle).
    const bool playing = std::ranges::any_of(running_, [](const auto& r) { return r.second.process.active(); });
    const SDL_WindowFlags win_flags = SDL_GetWindowFlags(window_);
    const bool minimized = (win_flags & SDL_WINDOW_MINIMIZED) != 0;
    const bool focused = (win_flags & SDL_WINDOW_INPUT_FOCUS) != 0;
    const bool active_motion = ui::is_animating() && (!playing || focused);
    const bool pointer_drag =
        ImGui::IsAnyItemActive() &&
        (ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
         ImGui::IsMouseDown(ImGuiMouseButton_Middle));
    const bool text_caret = focused && ImGui::GetIO().WantTextInput;
    const bool busy_dl = downloads_->busy();
    const bool has_toast = !toast_.empty() || !notice_.empty();
    const bool smoke_active = options_.smoke_seconds > 0 || !options_.smoke_install.empty() ||
                              options_.smoke_import_start || options_.launch_requested;
    background_play_ = playing && !focused && !smoke_active;
    int wait = 0;
    if (minimized && !smoke_active) {
      wait = 1000;
    } else if (active_motion || pointer_drag || settle_frames > 0) {
      wait = 0;
    } else if (smoke_active) {
      wait = 50;
    } else if (playing && !focused) {
      wait = 1000;
    } else if (busy_dl) {
      wait = 100;
    } else if (text_caret || signing_in_) {
      wait = 250;
    } else if (has_toast || !running_.empty() || !launch_pending_.empty()) {
      wait = 400;
    } else if (steam_pending_ || steam_restart_) {
      wait = 1000;
    } else {
      wait = 2000;
    }
    slept_last_frame = wait > 0;
    if (wait && SDL_WaitEventTimeout(&event, wait))
      process(event);
    while (SDL_PollEvent(&event))
      process(event);
    const std::string notice_before = notice_;
    const bool steam_before = steam_pending_;
    const std::string selected_before = selected_;
    tick();
    if (notice_ != notice_before || steam_pending_ != steam_before) {
      got_event = true;
      settle_frames = std::max(settle_frames, 3);
    }
    if (options_.launch_requested) {
      if (!quit_ && update_worker_) update_worker_->drain();
      if (quit_) break;  // the updater is restarting Venture
      if (direct_app_.empty() && !scanning_) {
        auto found = std::ranges::find_if(installs_, [&](const auto& i) {
          return i.complete && (i.plan.pinned ? i.plan.package + "@" + i.plan.folder() : i.plan.package) ==
                                   options_.launch_package;
        });
        if (found == installs_.end()) {
          error(i18n::tr("The requested package is not installed."));
          smoke_exit_ = 1;
        } else {
          direct_app_ = found->id();
          // Android 2D support must be installed from the full launcher.
          if (const auto size = android_2d_download(direct_app_)) {
            // i18n: {0} is the download's size in megabytes.
            error(i18n::trf("This game needs Venture's Android 2D support, a one-time {0} MB download. Play it "
                            "once from Venture to download it.", (*size + (1 << 20) - 1) >> 20));
            smoke_exit_ = 1;
          }
        }
      }
      if (!direct_started_ && !scanning_ && !smoke_exit_) {
        const auto state = shortcut_update_.poll(SDL_GetTicks());
        if (state == ShortcutUpdate::State::checking) {
          SDL_Delay(20);
          continue;
        }
        if (state != ShortcutUpdate::State::play) {
          if (SDL_GetWindowFlags(window_) & SDL_WINDOW_HIDDEN) {
#ifdef _WIN32
            if (SDL_InitSubSystem(SDL_INIT_GAMEPAD)) ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
#endif
            SDL_ShowWindow(window_);
          }
          if (settle_frames > 0 && !got_event) --settle_frames;
          render_frame(slept_last_frame, refresh_hz);
          if (!options_.screenshot.empty() && ImGui::GetFrameCount() == 5)
            action([&] { save_screenshot(renderer_, options_.screenshot); });
          SDL_RenderPresent(renderer_);
          continue;
        }
        SDL_HideWindow(window_);
        direct_started_ = true;
        try { launch_game(direct_app_, play_key(direct_app_), {}); }
        catch (...) { error(exception_text()); smoke_exit_ = 1; }
      }
      if (direct_started_ && !scanning_ && !launch_pending_.contains(direct_app_)) {
        auto r = running_.find(direct_app_);
        if (r == running_.end()) smoke_exit_ = 1;
        else if (r->second.exit) smoke_exit_ = *r->second.exit;
      }
      if (smoke_exit_) { exit_reason_ = "direct_launch_exit"; break; }
      SDL_Delay(20);
      continue;
    }
    if (options_.smoke_details && !smoke_detail_started_ && !refreshing_ &&
        !scanning_) {
      auto visible = visible_games();
      if (!visible.empty()) {
        smoke_detail_started_ = true;
        select(visible.front().id);
      }
    }
    if (!options_.smoke_select.empty() && !smoke_detail_started_ &&
        !scanning_ && (game(options_.smoke_select) || installed(options_.smoke_select, false))) {
      smoke_detail_started_ = true;
      select(options_.smoke_select);
      // The install dialog of a game that is not installed (nothing downloads offline).
      const auto& v = options_.smoke_view;
      // A pinned version's page has no game entry of its own.
      const auto* g = game(options_.smoke_select);
      // An installed game installs (updates) at once, so it gets no dialog here.
      if (v == "install" && g && !installed(g->id, false))
        action([&] { request_install(*g); });
      if (v == "save-backups" || v == "save-backups-menu" || v == "save-restore") save_backup_target_ = options_.smoke_select;
      if (options_.smoke_view == "saves") save_import_target_ = options_.smoke_select;
      if (v == "share-folder") share_target_ = options_.smoke_select;
      if (v == "headset-check-preview")
        headset_check_ = "Headset: Quest 3\n\nSummit Trails\nInstalled";
      if (v == "install-preview" && g) install_ask_ = {g->id, g->name};
      if (v == "import-preview" && g) {
        ImportItem item;
        item.package = g->package;
        item.label = g->name;
        item.version_code = 2;
        item.bytes = 124u << 20;
        item.selected = true;
        import_local_.items = {item};
        import_ask_ = false;
      }
      if (v == "save-export") save_export_target_ = options_.smoke_select;
      if (v == "store-link-preview") store_link_target_ = options_.smoke_select;
      if (v == "remove-account") remove_account_ = "preview";
      if (v == "cancel-download") cancel_target_.emplace().name = g ? g->name : options_.smoke_select;
      // Preview completion notices without writing to the selected game's saves.
      if (v == "save-backup-complete")
        notice_ = i18n::trn("Backed up {0} save file.", "Backed up {0} save files.", 3);
      if (v == "save-import-complete")
        notice_ = i18n::trn("Imported {0} save file.", "Imported {0} save files.", 3) + " " +
                  i18n::tr("The save data it replaced is kept in a backup.");
      // The other confirmations and notices, opened for screenshots (nothing is acted on).
      if (v == "uninstall" && installed(options_.smoke_select, false))
        uninstall_target_ = *installed(options_.smoke_select, false);
      // The version picker with example builds (nothing is fetched or downloaded).
      if (v == "versions" && g) {
        meta::Build latest{"9000000000000003", "1.3.0", "130", {"LIVE"}, true};
        builds_[g->id] = {{"9000000000000004", "1.4.0-beta", "140", {"BETA"}}, latest,
                          {"9000000000000002", "1.2.1", "121", {"LIVE"}}, {"9000000000000001", "1.0.0", "100", {"LIVE"}}};
        request_versions(*g);
        builds_pending_.erase(g->id);
      }
      if (v == "cancel-download" && g)
        cancel_target_ = download::Job{.app_id = g->id, .name = g->name, .done = 1ull << 30, .total = 3ull << 30};
      if (v == "remove-account" && !accounts_.empty()) remove_account_ = accounts_.front().key;
      // The texture compression warning from a game's Settings tab (nothing is changed).
      if (v == "game-settings-texture-warning") texture_warning_ = [] {};
      if (v == "report") report_ = SharedReport{.file = "venture-debug-report.txt", .url = "https://dpaste.com/EXAMPLE"};
      if (v == "report-uploading") report_ = SharedReport{.file = "venture-debug-report.txt"};
      if (v == "report-failed")
        report_ = SharedReport{.file = "venture-debug-report.txt", .error = "The paste service did not answer."};
    }
    // Ownership comes from the library refresh; without a cached library a
    // play before it finishes is refused as not owned.
    if (options_.smoke_play && !smoke_played_ && !scanning_ && !refreshing_) {
      for (auto &g : visible_games())
        if (installed(g.id) &&
            (options_.smoke_select.empty() || options_.smoke_select == g.id)) {
          smoke_played_ = true;
          smoke_play_requested_unix_ms_ = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::system_clock::now().time_since_epoch()).count());
          action([&] {
            play(g);
            save_settings();
          });
          break;
        }
    }
    smoke_install();
    // --smoke-debug-report: the one-button debug report, once the library is read.
    if (!options_.smoke_debug_report.empty() && !smoke_debug_reported_ && !refreshing_ && !scanning_) {
      smoke_debug_reported_ = true;
      try {
        const auto report = save_debug_report(options_.smoke_select, version_);
        if (options_.smoke_debug_report == "log") {
          // Each line into the log (on Android, logcat, where adb reads it).
          std::ifstream in(report, std::ios::binary);
          for (std::string line; std::getline(in, line);) log::info("report", "| {}", line);
        } else {
          fs::copy_file(report, options_.smoke_debug_report, fs::copy_options::overwrite_existing);
        }
        log::info("launcher", "Smoke debug report written.");
        smoke_exit_ = 0;
      } catch (...) {
        log::warn("launcher", "Smoke debug report failed: {}", exception_text());
        smoke_exit_ = 1;
      }
    }
    smoke_import();
    if (!options_.smoke_drops.empty() && !smoke_dropped_ && !installs_.empty() &&
        (options_.smoke_select.empty() || selected_ == options_.smoke_select)) {
      smoke_dropped_ = true;
      for (const auto &file : options_.smoke_drops) take_dropped(file);
    }
    if (options_.smoke_auth && !smoke_auth_opened_ && !refreshing_) {
      smoke_auth_opened_ = true;
      sign_in();
    }
    if (selected_ != selected_before) {
      got_event = true;
      settle_frames = std::max(settle_frames, 3);
    }
    const uint64_t now_ms = SDL_GetTicks();
    const bool timed_out =
        options_.smoke_seconds &&
        now_ms - started >= uint64_t(options_.smoke_seconds) * 1000;
    const bool need_caret_frame = text_caret && (now_ms - last_render_ms >= 350);
    const bool need_toast_frame = has_toast && (now_ms - last_render_ms >= 500);
    const bool need_dl_frame = busy_dl && (now_ms - last_render_ms >= 100);
    const bool need_running_frame = !running_.empty() && (now_ms - last_render_ms >= 1000);
    const bool should_render =
        (!minimized && !background_play_ && (got_event || active_motion || pointer_drag || settle_frames > 0 ||
                        need_caret_frame || need_toast_frame || need_dl_frame || need_running_frame)) ||
        timed_out || smoke_exit_.has_value() || (smoke_active && last_render_ms == 0);
    if (!should_render) {
      fast_frames = 0;
      continue;
    }
    const uint64_t frame_start_ns = SDL_GetTicksNS();
    if (settle_frames > 0 && !got_event) --settle_frames;
    render_frame(slept_last_frame, refresh_hz);
    if (timed_out && !options_.smoke_install.empty() && !smoke_exit_) {
      smoke_install_error_ = "Timed out before the install finished.";
      smoke_exit_ = 1;
    }
    if (timed_out && options_.smoke_import_start && !smoke_exit_) {
      smoke_import_error_ = "Timed out before the import finished.";
      smoke_exit_ = 1;
    }
    if (timed_out || smoke_exit_) {
      if (exit_reason_.empty())
        exit_reason_ = timed_out ? "timeout"
                       : options_.smoke_import_start ? (*smoke_exit_ == 0 ? "import_complete" : "import_failed")
                       : (*smoke_exit_ == 0 ? "install_complete" : "install_failed");
      if (!options_.screenshot.empty())
        action([&] { save_screenshot(renderer_, options_.screenshot); });
      quit_ = true;
    }
    SDL_RenderPresent(renderer_);
    last_render_ms = SDL_GetTicks();
    last_present_ns_ = SDL_GetTicksNS();
    // Present paces directly to the host display's vblank when VSync is active.
    // Only pace manually (via pure OS sleep SDL_DelayNS, never busy-spinning
    // SDL_DelayPrecise) if VSync is unavailable or not blocking.
    const uint64_t frame_ns = last_present_ns_ - frame_start_ns;
    const uint64_t target_ns = uint64_t(1'000'000'000.0 / double(refresh_hz));
    int vsync = 0;
    SDL_GetRenderVSync(renderer_, &vsync);
    if (!slept_last_frame && vsync == 1 && frame_ns < (target_ns * 4) / 10)
      ++fast_frames;
    else
      fast_frames = 0;
    if ((vsync <= 0 || fast_frames >= 4) && frame_ns < target_ns)
      SDL_DelayNS(target_ns - frame_ns);
  }
  SDL_RemoveEventWatch(live_resize, this);
  if (exit_reason_.empty()) exit_reason_ = "launcher_quit";
  std::vector<std::optional<int>> codes;
  for (auto &[id, r] : running_) {
    r.exit = r.process.poll();
    codes.push_back(r.exit);
  }
  log::info("launcher", "Exit {}", exit_report(exit_reason_, smoke_exit_.value_or(0),
                                              int(exit_signal), codes).dump());
  action([&] { report_smoke(); });
  std::signal(SIGINT, previous_int);
  std::signal(SIGTERM, previous_term);
  return smoke_exit_.value_or(0);
}
int run(Options options) {
  if (options.invalid_launch) {
    log::error("launcher", "Usage: venture --launch <installed.package>");
    return 2;
  }
  const auto report_path = options.smoke_report;
  const bool direct = options.launch_requested;
  try {
    update::Restart restart;
    int result;
    {
      App app(std::move(options));
      result = app.run();
      restart = std::move(app.restart_after_update);
    }
    if (restart) restart();
    return result;
  } catch (const std::exception &e) {
    const auto status = exit_report("launcher_exception", 1, 0, {});
    log::error("launcher", "Startup failed: {}", e.what());
    log::error("launcher", "Exit {}", status.dump());
    if (!report_path.empty()) {
      try { paths::atomic_write(report_path, Json{{"exit", status}}.dump(2)); }
      catch (...) {} // Preserve the original failure when the report directory is inaccessible.
    }
    log::error("launcher", "Launcher initialization failed. See system "
                           "graphics configuration and folder permissions.");
    if (!direct) SDL_ShowSimpleMessageBox(
        SDL_MESSAGEBOX_ERROR, "Venture",
        i18n::tr("Venture could not start. Check graphics drivers and access to the "
                 "application data folder."),
        nullptr);
    return 1;
  }
}
} // namespace venture::launcher
