#pragma once
// Sign-in diagnostics: what decides where Venture's links and Meta's oculus://
// address go, logged under the tag "sign-in-diag" for a debug report. On in
// the diagnostic build (VENTURE_DIAG_BUILD) and with VENTURE_SIGN_IN_DIAG=1.
#include "common/paths.h"
#include <string_view>

namespace venture::launcher::sign_in_diag {
bool enabled();
// The desktop's handlers for web links and oculus://, the tools that open
// them, the environment they see and the processes Venture runs under.
// Runs in a background thread; `why` names the moment in the log.
void survey(const fs::path &data, std::string_view why);
// A sign-in's monitor, from its start to end(): logs each hand-back as it
// arrives, every process started meanwhile (links redacted), what gamescope
// shows, and a heartbeat. Stops by itself after 30 minutes.
void begin(const fs::path &data);
void end(std::string_view why);
// While Venture is the oculus:// handler: opens oculus://venture-selftest/<route>
// through each route a browser could hand the address over by (Venture's own
// handler command, xdg-open, gio, the portal, KDE, a Flatpak browser's sandbox;
// ShellExecute and Explorer on Windows) and logs whether, and how fast, each
// came back. Last it opens a local test page in the default browser, which logs
// whether it loaded, the browser's User-Agent, and its link and button hand-backs.
void self_test(const fs::path &data);
// `venture --sign-in-selftest`: all of the above without a Meta sign-in.
// Venture is the oculus:// handler meanwhile; logs to the data folder's
// logs/sign-in-selftest.log and the terminal. Waits a minute for the test
// page's buttons. Exit code 0 when every self-test came back.
int run_standalone(const fs::path &data);
// The browser's launch (sign_in_link::deliver): true for a self-test's
// address, which it records for self_test() instead of the sign-in.
bool deliver_self_test(const fs::path &data, std::string_view address);
} // namespace venture::launcher::sign_in_diag
