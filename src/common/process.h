#pragma once
#include "common/paths.h"
#include "common/ipc.h"
#include <memory>
#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
#include <vector>
namespace venture {
std::uint32_t current_process_id();
// Implements CommandLineToArgvW-compatible escaping; also tested off Windows.
std::wstring quote_windows_arg(std::wstring_view argument);
// Variables set (or replaced) in a child's environment on top of the
// launcher's own.
using Environment = std::vector<std::pair<std::string, std::string>>;
class Process {
public:
  Process();
  ~Process();
  Process(Process &&) noexcept;
  Process &operator=(Process &&) noexcept;
  void spawn(const fs::path &executable, const std::vector<std::string> &args,
             const fs::path &log, bool console);
  // `log` receives the child's stdout and stderr. The child inherits the
  // launcher's environment with `environment` applied and without the
  // variables named in `removed`.
  void spawn(const fs::path &executable, const std::vector<std::string> &args,
             const fs::path &log, bool console, PipeChannel::Handler broker,
             const Environment &environment = {}, const std::vector<std::string> &removed = {});
  bool active() const;
  std::optional<int> poll();
  // Asks a running venture-runtime to quit normally (the Android Activity
  // lifecycle): its stop event on Windows, SIGTERM on POSIX. False when the
  // request could not be delivered.
  bool request_stop();
  // Waits up to `milliseconds` for the process to exit; its exit code, or none
  // if it is still running.
  std::optional<int> wait(unsigned milliseconds);
  // Ends the process at once (a stop request it did not answer).
  void terminate();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
// Runs a command-line tool (adb, for one) without a console window: stdin
// empty, stdout handed to `output` as it arrives, stderr kept (up to 64 KiB)
// in `error`. A stop request terminates the tool. Returns its exit code;
// throws when it cannot be started.
int run_tool(const fs::path &executable, const std::vector<std::string> &args,
             const std::function<void(std::string_view)> &output,
             std::string *error = nullptr, std::stop_token stop = {});
void open_folder(const fs::path &directory);
// Shows a file selected in the file manager (just its folder where the file
// manager cannot select one).
void reveal_file(const fs::path &file);
// Opens a web link with the desktop's handler; throws if none accepted it.
// Logs (tag "open") the route it took and, where it can tell, the outcome.
void open_url(const std::string &url);
// A link as the log may show it: scheme, host and path, and the query's
// names without their values (sign-in links carry one-time tokens).
std::string url_for_log(std::string_view url);
// Starts a program that outlives this process (an update's installer or new
// AppImage); throws if it could not be started.
void start_detached(const fs::path &executable, const std::vector<std::string> &args);
std::string tail_log(const fs::path &file, size_t limit = 16 * 1024);
std::string runtime_failure_tail(const fs::path &log, const fs::path &console);
// The cause HotSpot records in its fatal error report (-XX:ErrorFile), in the
// words Venture's own crash reporter uses: "Host exception 0xc0000005 at
// vulkan-1.dll+0x486d0 (Java thread UnityMain)" for a native crash on a Java
// thread, "Java runtime fatal error: <reason>" otherwise; empty when `report`
// is not one.
std::string hotspot_fatal_summary(std::string_view report);
} // namespace venture
