#pragma once
// Launcher command line. Header-only and free of UI dependencies so the
// accepted options are covered by the common test suite.
#include "common/json.h"
#include "common/paths.h"
#include <cstdlib>
#include <string>
#include <vector>
namespace venture::launcher {
struct Options {
  int smoke_seconds = 0;
  int smoke_width = 0, smoke_height = 0;  // --smoke-size WxH: the window's size for screenshots, past the screen's
  bool smoke_play = false, smoke_auth = false, smoke_details = false;
  bool offline = false;
  std::string language; // --language CODE: the interface language for this run (not saved)
  std::string launch_package;  // --launch: a package, or <package>@<folder> for a pinned version
  bool launch_requested = false, invalid_launch = false;
  bool after_update = false;  // resume once without another update check
  bool automation = false;
  bool cli = false; // venture-cli: no window, its own log
  std::string smoke_view,
      smoke_select,                  // smoke_select: app id whose page to open
      smoke_install,                 // app id to install through the Install action
      smoke_version;                 // a version shown as this build's (a pre-release's look); not saved
  fs::path smoke_report, screenshot; // screenshot: PNG of the last smoke frame
  fs::path smoke_import;             // a path scanned as if dropped on the window
  fs::path smoke_debug_report;       // a copy of the debug report (for --smoke-select's game) goes here; "log": into the log
  fs::path smoke_headset;            // Android: the OpenXR runtime an emulator lacks (headset_play.h)
  bool smoke_import_start = false;   // then imports what it found and exits when done
  bool smoke_device_apps = false;    // --smoke-device-apps: the interface of a host whose games are its own apps (host_features.h)
  std::vector<fs::path> smoke_drops; // --smoke-drop: files dropped on the selected game's page, in order
  bool interactive() const {
    return !automation && !cli && !launch_requested && smoke_seconds == 0 &&
           !smoke_play && !smoke_auth && !smoke_details && smoke_view.empty() &&
           smoke_select.empty() && smoke_install.empty() && smoke_report.empty() &&
           screenshot.empty() && smoke_import.empty() && smoke_drops.empty();
  }
};
inline Options parse_options(const std::vector<std::string> &args) {
  Options out;
  out.after_update = args.size() >= 3 && args[1] == "--after-update";
  for (size_t i = out.after_update ? 3 : 1; i < args.size(); ++i) {
    if (args[i].starts_with("--smoke-") || args[i] == "--screenshot" ||
        args[i] == "--headless") out.automation = true;
    if (args[i] == "--launch") {
      if (out.launch_requested) out.invalid_launch = true;
      out.launch_requested = true;
      if (i + 1 < args.size() && paths::safe_launch_target(args[i + 1])) out.launch_package = args[++i];
      else out.invalid_launch = true;
    }
    else if (args[i] == "--smoke-seconds" && i + 1 < args.size())
      out.smoke_seconds = int(number(Json(args[++i])));
    else if (args[i] == "--smoke-report" && i + 1 < args.size())
      out.smoke_report = paths::from_utf8(args[++i]);
    else if (args[i] == "--smoke-play")
      out.smoke_play = true;
    else if (args[i] == "--smoke-auth")
      out.smoke_auth = true;
    else if (args[i] == "--smoke-details")
      out.smoke_details = true;
    else if (args[i] == "--offline")
      out.offline = true;
    else if (args[i] == "--language" && i + 1 < args.size())
      out.language = args[++i];
    else if (args[i] == "--smoke-view" && i + 1 < args.size())
      out.smoke_view = args[++i];
    else if (args[i] == "--smoke-size" && i + 1 < args.size()) {
      const std::string size = args[++i];
      if (const auto x = size.find('x'); x != std::string::npos) {
        out.smoke_width = std::atoi(size.substr(0, x).c_str());
        out.smoke_height = std::atoi(size.substr(x + 1).c_str());
      }
    }
    else if (args[i] == "--smoke-select" && i + 1 < args.size())
      out.smoke_select = args[++i];
    else if (args[i] == "--smoke-version" && i + 1 < args.size())
      out.smoke_version = args[++i];
    else if (args[i] == "--smoke-install" && i + 1 < args.size())
      out.smoke_install = args[++i];
    else if (args[i] == "--smoke-import" && i + 1 < args.size())
      out.smoke_import = paths::from_utf8(args[++i]);
    else if (args[i] == "--smoke-debug-report" && i + 1 < args.size())
      out.smoke_debug_report = paths::from_utf8(args[++i]);
    else if (args[i] == "--smoke-headset" && i + 1 < args.size())
      out.smoke_headset = paths::from_utf8(args[++i]);
    else if (args[i] == "--smoke-drop" && i + 1 < args.size())
      out.smoke_drops.push_back(paths::from_utf8(args[++i]));
    else if (args[i] == "--smoke-device-apps")
      out.smoke_device_apps = true;
    else if (args[i] == "--smoke-import-start")
      out.smoke_import_start = true;
    else if (args[i] == "--screenshot" && i + 1 < args.size())
      out.screenshot = paths::from_utf8(args[++i]);
  }
  return out;
}
} // namespace venture::launcher
