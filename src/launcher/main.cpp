#include "launcher/app.h"
#include "launcher/sign_in_diag.h"
#include "launcher/sign_in_link.h"
#ifdef _WIN32
#include "common/layoutlib_component.h"
#include <windows.h>

#include <shellapi.h>
#include <cstdlib>
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  int argc = 0;
  auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  std::vector<std::string> args;
  for (int i = 0; i < argc; ++i)
    args.push_back(venture::paths::utf8(venture::fs::path(argv[i])));
  LocalFree(argv);
  // Apply only explicit opt-outs. Preserve all other settings on reinstall.
  if (args.size() > 1 && args[1] == "--setup-privacy") {
    if (args.size() != 4 || (args[2] != "0" && args[2] != "1") || (args[3] != "0" && args[3] != "1"))
      return 1;
    if (args[2] == "0" && args[3] == "0") return 0;
    try {
      const auto file = venture::paths::data_dir() / "settings.json";
      auto settings = venture::fs::exists(file) ? venture::paths::read_json(file) : venture::Json::object();
      if (!settings.is_object()) return 1;
      if (args[2] == "1") settings["checkForUpdates"] = false;
      if (args[3] == "1") settings["lookupImportsOnline"] = false;
      venture::paths::atomic_write(file, settings.dump(2));
      return 0;
    } catch (const std::exception &) {
      return 1;
    }
  }
  // Windows setup can prefetch the same verified component the launcher uses.
  if (args.size() == 3 && args[1] == "--install-layoutlib") {
    try {
      const auto bin = venture::paths::executable().parent_path();
      const auto archive = venture::paths::from_utf8(args[2]);
      const auto jar = venture::layoutlib_component::ensure(bin, venture::paths::data_dir(), {}, {}, archive);
      return jar.empty() ? 1 : 0;
    } catch (const std::exception &) {
      return 1;
    }
  }
  // A browser handing back Meta's sign-in address (sign_in_link.h).
  if (args.size() == 4 && args[1] == "--sign-in-callback")
    return venture::launcher::sign_in_link::deliver(venture::paths::from_utf8(args[2]), args[3]);
  // The sign-in diagnostics' self-tests on their own (sign_in_diag.h).
  if (args.size() == 2 && args[1] == "--sign-in-selftest")
    return venture::launcher::sign_in_diag::run_standalone(venture::paths::data_dir());
  // Package checks call the installed binary headlessly. A GUI-subsystem
  // program has no console: write to redirected stdout, else the parent's.
  if (args.size() == 2 && args[1] == "--version") {
    auto out = GetStdHandle(STD_OUTPUT_HANDLE);
    if ((!out || out == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS))
      out = GetStdHandle(STD_OUTPUT_HANDLE);
    const std::string text = std::string("Venture ") + VENTURE_VERSION + "\n";
    DWORD written = 0;
    if (out && out != INVALID_HANDLE_VALUE) WriteFile(out, text.data(), DWORD(text.size()), &written, nullptr);
    return 0;
  }
  // Started by an update (updater.h): waits for the launcher that updated to quit.
  if (args.size() == 3 && args[1] == "--after-update") {
    const auto pid = DWORD(std::strtoul(args[2].c_str(), nullptr, 10));
    if (HANDLE previous = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr) {
      WaitForSingleObject(previous, 30000);
      CloseHandle(previous);
    }
    args.resize(1);
  }
  return venture::launcher::run(venture::launcher::parse_options(args));
}
#elif defined(__ANDROID__)
// SDL's Java activity (src/android_app) calls SDL_main on its own thread once
// the window exists; SDL_main.h renames main for that.
#include <SDL3/SDL_main.h>
int main(int argc, char **argv) {
  return venture::launcher::run(venture::launcher::parse_options({argv, argv + argc}));
}
#else
#include "common/environment.h"
#include "common/steam_library.h"
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>
int main(int argc, char **argv) {
  // Package managers and smoke tests check the installed binary headlessly.
  if (argc == 2 && std::strcmp(argv[1], "--version") == 0) {
    std::printf("Venture %s\n", VENTURE_VERSION);
    return 0;
  }
  // A browser handing back Meta's sign-in address (sign_in_link.h).
  if (argc == 4 && std::strcmp(argv[1], "--sign-in-callback") == 0)
    return venture::launcher::sign_in_link::deliver(argv[2], argv[3]);
  // The Flatpak's packaged handler names no folder: the sandbox's own data folder.
  if (argc == 3 && std::strcmp(argv[1], "--sign-in-callback") == 0) try {
      return venture::launcher::sign_in_link::deliver(venture::paths::data_dir(), argv[2]);
    } catch (...) {
      return 1;
    }
  // The sign-in diagnostics' self-tests on their own (sign_in_diag.h).
  if (argc == 2 && std::strcmp(argv[1], "--sign-in-selftest") == 0)
    return venture::launcher::sign_in_diag::run_standalone(venture::paths::data_dir());
  // A sync after a Steam restart that outlives Steam (steam_library.h).
  if (argc == 3 && std::strcmp(argv[1], "--steam-sync-after-exit") == 0)
    return venture::steam_library::run_handoff(argv[2]);
  // gamescope (SteamOS's game mode) names its Wayland display only in
  // GAMESCOPE_WAYLAND_DISPLAY: the launcher, file dialogs
  // and the games it starts open their windows there. Before any thread.
  venture::environment::use_gamescope_wayland();
  std::vector<std::string> args(argv, argv + argc);
  // Started by an update (updater.h): waits up to 30 s for the launcher that updated to quit.
  if (args.size() == 3 && args[1] == "--after-update") {
    if (const auto pid = pid_t(std::strtol(args[2].c_str(), nullptr, 10)); pid > 0)
      for (int i = 0; i < 300 && (kill(pid, 0) == 0 || errno == EPERM); ++i) usleep(100'000);
    args.resize(1);
  }
  return venture::launcher::run(venture::launcher::parse_options(args));
}
#endif
