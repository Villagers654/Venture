#include "launcher/sign_in_diag.h"
#include "launcher/sign_in_link.h"
#include "common/environment.h"
#include "common/log.h"
#include "common/process.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <tlhelp32.h>
#else
#include "common/platform/posix/dbus.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <ranges>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace venture::launcher::sign_in_diag {
namespace {
constexpr std::string_view kSelfTest = "oculus://venture-selftest/";
constexpr char kTag[] = "sign-in-diag";
constexpr char kPrefix[] = "sign-in-selftest-";
using Clock = std::chrono::steady_clock;

fs::path self_test_file(const fs::path &data, std::string_view route) {
  return data / (kPrefix + std::string(route));
}
long long ms_since(Clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}
std::string one_line(std::string text, std::size_t limit = 600) {
  for (auto &c : text)
    if (c == '\n' || c == '\r' || c == '\t' || c == '\0') c = ' ';
  while (!text.empty() && text.back() == ' ') text.pop_back();
  if (text.size() > limit) text = text.substr(0, limit) + "...";
  return text;
}
// Every link in a text keeps its scheme, host and path only; lines stay lines.
[[maybe_unused]] std::string redact(const std::string &text) {
  std::string out;
  std::size_t at = 0;
  while (at < text.size()) {
    const auto end = text.find_first_of(" \t\r\n'\"", at);
    const auto word = text.substr(at, end == text.npos ? text.npos : end - at);
    out += word.find("://") != word.npos ? url_for_log(word) : word;
    if (end == text.npos) break;
    out += text[end];
    at = end + 1;
  }
  return out;
}
// The start of a file (kernel files, which report no size, included).
[[maybe_unused]] std::string read_head(const fs::path &file, std::size_t bytes = 4096) {
  std::ifstream in(file, std::ios::binary);
  std::string text(bytes, '\0');
  in.read(text.data(), std::streamsize(bytes));
  text.resize(in ? bytes : std::size_t(std::max<std::streamsize>(in.gcount(), 0)));
  return text;
}
// Logs a text line by line under one heading.
[[maybe_unused]] void log_lines(const std::string &heading, const std::string &text, int limit = 200) {
  std::istringstream in(text);
  std::string line;
  int n = 0;
  while (std::getline(in, line) && n++ < limit) log::info(kTag, "{}: {}", heading, one_line(line, 400));
}

// One sign-in's monitor: hand-backs that arrived, process starts, focus.
struct State {
  fs::path data;
  Clock::time_point start = Clock::now();
  std::atomic<bool> stop{false};
  std::mutex mutex;
  std::condition_variable arrived_cv;
  std::set<std::string> arrived;
};
std::mutex g_mutex;
std::condition_variable g_done;
std::shared_ptr<State> g_state;
bool g_self_testing = false;
bool g_forced = false;  // run_standalone()
int g_failures = 0;

std::shared_ptr<State> current() {
  std::lock_guard lock(g_mutex);
  return g_state;
}
// Waits until the hand-back for `route` arrived; false after `limit`.
bool wait_arrival(const std::shared_ptr<State> &state, const std::string &route, std::chrono::milliseconds limit) {
  std::unique_lock lock(state->mutex);
  return state->arrived_cv.wait_for(lock, limit, [&] { return state->arrived.count(route) > 0 || state->stop; }) &&
         state->arrived.count(route) > 0;
}
void check_arrivals(const std::shared_ptr<State> &state) {
  std::error_code ec;
  for (auto it = fs::directory_iterator(state->data, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
    const auto name = it->path().filename().string();
    if (!name.starts_with(kPrefix) || name.ends_with(".tmp")) continue;
    const auto route = name.substr(sizeof(kPrefix) - 1);
    std::error_code remove;
    fs::remove(it->path(), remove);
    log::info(kTag, "HAND-BACK ARRIVED: {} ({} ms after sign-in started)", route, ms_since(state->start));
    {
      std::lock_guard lock(state->mutex);
      state->arrived.insert(route);
    }
    state->arrived_cv.notify_all();
  }
}

// Processes by id: name and, where the system shows it, the command line.
struct ProcessInfo {
  std::string name, command;
  unsigned long parent = 0;
};
std::map<unsigned long, ProcessInfo> processes(bool with_commands);

// A tiny web server on 127.0.0.1 for a test page: whether the browser opens
// at all, which browser it is (its User-Agent), and whether a page's link,
// script and button can hand an oculus:// address back, as Meta's Continue does.
#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
void close_socket(Socket s) { closesocket(s); }
int poll_socket(Socket s, int ms) {
  WSAPOLLFD p{s, POLLRDNORM, 0};
  return WSAPoll(&p, 1, ms);
}
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
void close_socket(Socket s) { close(s); }
int poll_socket(Socket s, int ms) {
  pollfd p{s, POLLIN, 0};
  return poll(&p, 1, ms);
}
#endif

constexpr char kPage[] = R"(<!doctype html>
<html><head><meta charset="utf-8"><title>Venture sign-in test</title>
<style>body{font-family:sans-serif;max-width:40em;margin:2em auto;padding:0 1em;line-height:1.5}
a,button{display:inline-block;font-size:1.2em;margin:.4em 0;padding:.5em 1em}</style></head>
<body><h1>Venture sign-in test</h1>
<p>This page is part of Venture's sign-in diagnostic build. It checks whether this browser can hand a link
back to Venture, the way Meta's Continue button does.</p>
<p>Press both buttons below. If the browser asks whether to open Venture (or a link), allow it.
Then you can close this tab and continue on Meta's page.</p>
<p><a id="l" href="oculus://venture-selftest/browser-link">1. Test with a link</a></p>
<p><button id="b">2. Test with a button</button></p>
<p id="s"></p>
<script>
function ev(e){try{fetch('/event?e='+encodeURIComponent(e),{cache:'no-store'}).catch(function(){});}catch(x){}}
ev('loaded ua='+navigator.userAgent+' lang='+navigator.language+' w='+screen.width+'x'+screen.height);
document.addEventListener('visibilitychange',function(){ev('visibility '+document.visibilityState);});
window.addEventListener('blur',function(){ev('blur');});
window.addEventListener('focus',function(){ev('focus');});
window.addEventListener('pagehide',function(){ev('pagehide');});
window.addEventListener('error',function(e){ev('error '+e.message);});
document.getElementById('l').addEventListener('click',function(){ev('link clicked');});
document.getElementById('b').onclick=function(){ev('button clicked');
 document.getElementById('s').textContent='Sent. If nothing asked to open Venture, tell us in your report.';
 location.href='oculus://venture-selftest/browser-button';};
setTimeout(function(){ev('automatic hand-back');location.href='oculus://venture-selftest/browser-auto';},2500);
setTimeout(function(){ev('still here after 10 s');},10000);
</script></body></html>
)";

std::string percent_decode(std::string_view s) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; };
      const int hi = hex(s[i + 1]), lo = hex(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out += char(hi * 16 + lo);
        i += 2;
        continue;
      }
    }
    out += s[i] == '+' ? ' ' : s[i];
  }
  return out;
}
void send_all(Socket s, const std::string &text) {
  std::size_t sent = 0;
  while (sent < text.size()) {
#ifdef MSG_NOSIGNAL
    const auto n = send(s, text.data() + sent, text.size() - sent, MSG_NOSIGNAL);
#else
    const auto n = send(s, text.data() + sent, int(text.size() - sent), 0);
#endif
    if (n <= 0) return;
    sent += std::size_t(n);
  }
}
void serve_one(Socket client, Clock::time_point start) {
  std::string request;
  char buffer[2048];
  while (request.find("\r\n\r\n") == request.npos && request.size() < 16 * 1024) {
    if (poll_socket(client, 3000) <= 0) break;
    const auto n = recv(client, buffer, int(sizeof buffer), 0);
    if (n <= 0) break;
    request.append(buffer, std::size_t(n));
  }
  const auto line = request.substr(0, request.find("\r\n"));
  std::string agent;
  if (auto at = request.find("\r\nUser-Agent: "); at != request.npos) {
    at += 14;
    agent = request.substr(at, request.find("\r\n", at) - at);
  }
  std::string path = line.size() > 4 ? line.substr(line.find(' ') + 1) : std::string();
  path = path.substr(0, path.find(' '));
  if (path.starts_with("/event?e=")) {
    log::info(kTag, "TEST PAGE EVENT ({} ms): {}", ms_since(start), one_line(percent_decode(path.substr(9)), 800));
    send_all(client, "HTTP/1.1 204 No Content\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
  } else if (path == "/") {
    log::info(kTag, "TEST PAGE LOADED by the browser ({} ms), User-Agent: {}", ms_since(start), one_line(agent, 800));
    const std::string body = kPage;
    send_all(client, "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
                     "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
  } else {
    log::info(kTag, "Test page request ({} ms): {} [{}]", ms_since(start), one_line(line, 200), one_line(agent, 300));
    send_all(client, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
  }
  close_socket(client);
}
// The test page's address, or "" when no server could start. Serves until
// the sign-in's monitor stops (or 30 minutes).
std::string start_test_server(const std::shared_ptr<State> &state) {
#ifdef _WIN32
  static const bool started = [] {
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
  }();
  if (!started) return {};
#endif
  const Socket server = socket(AF_INET, SOCK_STREAM, 0);
  if (server == kNoSocket) return {};
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  socklen_t size = sizeof address;
  if (bind(server, reinterpret_cast<sockaddr *>(&address), sizeof address) != 0 || listen(server, 16) != 0 ||
      getsockname(server, reinterpret_cast<sockaddr *>(&address), &size) != 0) {
    close_socket(server);
    return {};
  }
  const auto port = ntohs(address.sin_port);
  std::thread([server, state] {
    const auto deadline = Clock::now() + std::chrono::minutes(30);
    while (!state->stop && Clock::now() < deadline) {
      if (poll_socket(server, 500) <= 0) continue;
      const Socket client = accept(server, nullptr, nullptr);
      if (client == kNoSocket) continue;
      serve_one(client, state->start);
    }
    close_socket(server);
  }).detach();
  return "http://127.0.0.1:" + std::to_string(port) + "/";
}

#ifdef _WIN32
std::string reg_string(HKEY root, const std::wstring &key, const wchar_t *name) {
  DWORD size = 0;
  if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr, nullptr,
                   &size) != ERROR_SUCCESS)
    return "(none)";
  std::wstring value(size / sizeof(wchar_t) + 1, L'\0');
  if (RegGetValueW(root, key.c_str(), name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr,
                   value.data(), &size) != ERROR_SUCCESS)
    return "(unreadable)";
  value.resize(wcsnlen(value.c_str(), value.size()));
  return paths::utf8(fs::path(value));
}
std::map<unsigned long, ProcessInfo> processes(bool) {
  std::map<unsigned long, ProcessInfo> out;
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return out;
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof entry;
  for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry))
    out[entry.th32ProcessID] = {paths::utf8(fs::path(entry.szExeFile)), {}, entry.th32ParentProcessID};
  CloseHandle(snapshot);
  return out;
}
void survey_now(const fs::path &data, const std::string &why) {
  log::info(kTag, "Survey ({}), Windows, pid {}, program {}, data {}", why, GetCurrentProcessId(),
            paths::utf8(paths::launch_program()), paths::utf8(data));
  const std::wstring assoc = L"Software\\Microsoft\\Windows\\Shell\\Associations\\UrlAssociations\\";
  for (const wchar_t *scheme : {L"oculus", L"oculus-client", L"https", L"http"}) {
    const auto name = paths::utf8(fs::path(scheme));
    const auto choice = reg_string(HKEY_CURRENT_USER, assoc + scheme + L"\\UserChoice", L"ProgId");
    log::info(kTag, "{}: user choice {}", name, choice);
    if (choice != "(none)" && choice != "(unreadable)")
      log::info(kTag, "{}: user choice's command {}", name,
                reg_string(HKEY_CLASSES_ROOT, paths::from_utf8(choice).wstring() + L"\\shell\\open\\command", nullptr));
    log::info(kTag, "{}: per-user command {}", name,
              reg_string(HKEY_CURRENT_USER, std::wstring(L"Software\\Classes\\") + scheme + L"\\shell\\open\\command",
                         nullptr));
    log::info(kTag, "{}: machine command {}", name,
              reg_string(HKEY_LOCAL_MACHINE, std::wstring(L"Software\\Classes\\") + scheme + L"\\shell\\open\\command",
                         nullptr));
    log::info(kTag, "{}: merged command {}", name,
              reg_string(HKEY_CLASSES_ROOT, std::wstring(scheme) + L"\\shell\\open\\command", nullptr));
  }
  // Browsers that ask before opening an app remember the answer per scheme.
  for (const wchar_t *key : {L"Software\\Policies\\Microsoft\\Edge\\AutoLaunchProtocolsFromOrigins",
                             L"Software\\Policies\\Google\\Chrome\\AutoLaunchProtocolsFromOrigins",
                             L"Software\\Policies\\Microsoft\\Edge\\ExternalProtocolDialogShowAlwaysOpenCheckbox"})
    log::info(kTag, "policy {}: {}", paths::utf8(fs::path(key)), reg_string(HKEY_CURRENT_USER, key, nullptr));
  const auto list = processes(false);
  std::set<std::string> names;
  for (auto &[pid, p] : list) names.insert(p.name);
  std::string all;
  for (auto &n : names) all += (all.empty() ? "" : ", ") + n;
  log::info(kTag, "running programs ({}): {}", list.size(), all);
  const auto self = list.find(GetCurrentProcessId());
  for (unsigned long pid = self == list.end() ? 0 : self->second.parent, depth = 0; pid && depth < 10; ++depth) {
    const auto it = list.find(pid);
    if (it == list.end()) break;
    log::info(kTag, "parent {}: {}", pid, it->second.name);
    pid = it->second.parent;
  }
}
std::vector<std::string> routes() { return {"direct", "shell", "explorer", "test-page"}; }
void focus_check(std::string &) {}
#else
fs::path which(std::string_view name) {
  const char *path = environment::getenv("PATH");
  for (auto dir : std::views::split(std::string_view(path && *path ? path : "/usr/bin:/bin"), ':')) {
    fs::path candidate = fs::path(std::string(dir.begin(), dir.end())) / name;
    if (access(candidate.c_str(), X_OK) == 0) return candidate;
  }
  return {};
}
std::map<unsigned long, ProcessInfo> processes(bool with_commands) {
  std::map<unsigned long, ProcessInfo> out;
  std::error_code ec;
  for (auto it = fs::directory_iterator("/proc", ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
    const auto name = it->path().filename().string();
    if (name.empty() || !std::ranges::all_of(name, [](char c) { return c >= '0' && c <= '9'; })) continue;
    ProcessInfo info;
    info.name = one_line(read_head(it->path() / "comm", 64));
    const auto stat = read_head(it->path() / "stat", 1024);
    if (const auto close = stat.rfind(')'); close != stat.npos && close + 2 < stat.size()) {
      std::istringstream rest(stat.substr(close + 2));
      std::string state;
      rest >> state >> info.parent;
    }
    if (with_commands) info.command = redact(one_line(read_head(it->path() / "cmdline", 600), 600));
    out[std::stoul(name)] = std::move(info);
  }
  return out;
}
// A tool's exit code and output, stopped after `limit`.
std::string tool(std::string_view name, const std::vector<std::string> &args,
                 std::chrono::milliseconds limit = std::chrono::seconds(8), std::size_t keep = 4096) {
  const auto exe = name.find('/') != name.npos ? fs::path(name) : which(name);
  if (exe.empty()) return "(no " + std::string(name) + ")";
  std::stop_source stop;
  std::mutex m;
  std::condition_variable cv;
  bool done = false;
  std::thread timer([&] {
    std::unique_lock lock(m);
    if (!cv.wait_for(lock, limit, [&] { return done; })) stop.request_stop();
  });
  std::string out, err;
  int code = -1;
  try {
    code = run_tool(exe, args, [&](std::string_view s) { if (out.size() < keep) out += s; }, &err, stop.get_token());
  } catch (const std::exception &e) {
    err = e.what();
  }
  {
    std::lock_guard lock(m);
    done = true;
  }
  cv.notify_all();
  timer.join();
  std::string result = "exit " + std::to_string(code) + (stop.stop_requested() ? " (timed out)" : "");
  if (!out.empty()) result += "\nout: " + redact(out);
  if (!err.empty()) result += "\nerr: " + redact(err.substr(0, keep));
  return result;
}
// A tool whose output may run to many lines, each logged.
void tool_lines(const std::string &heading, std::string_view name, const std::vector<std::string> &args,
                std::chrono::milliseconds limit = std::chrono::seconds(8)) {
  const auto result = tool(name, args, limit, 16 * 1024);
  if (result.find('\n') == result.npos) {
    log::info(kTag, "{}: {}", heading, result);
    return;
  }
  log::info(kTag, "{}: {}", heading, result.substr(0, result.find('\n')));
  std::istringstream in(result.substr(result.find('\n') + 1));
  std::string line;
  int n = 0;
  while (std::getline(in, line) && n++ < 300) log::info(kTag, "{} | {}", heading, one_line(line, 400));
}
std::vector<fs::path> dirs(const char *variable, const char *fallback) {
  std::vector<fs::path> out;
  const char *value = environment::getenv(variable);
  for (auto dir : std::views::split(std::string_view(value && *value ? value : fallback), ':'))
    if (!std::ranges::empty(dir)) out.emplace_back(std::string(dir.begin(), dir.end()));
  return out;
}
fs::path home_dir(const char *variable, const char *below_home) {
  if (auto p = environment::getenv(variable); p && fs::path(p).is_absolute()) return p;
  auto home = environment::getenv("HOME");
  return home && *home ? fs::path(home) / below_home : fs::path();
}
// Lines of a list or desktop file about web links or oculus://.
void relevant_lines(const fs::path &file, std::string_view what) {
  std::istringstream in(read_head(file, 512 * 1024));
  std::string line, section;
  int shown = 0;
  while (std::getline(in, line) && shown < 60) {
    if (line.starts_with('[')) section = line;
    if (line.find("oculus") != line.npos || line.find("x-scheme-handler/http") != line.npos ||
        line.find("text/html") != line.npos || line.find("venture") != line.npos ||
        line.find("Venture") != line.npos) {
      log::info(kTag, "{} {} {}: {}", what, paths::utf8(file), section, one_line(line));
      ++shown;
    }
  }
}
// The desktop id (org.mozilla.firefox.desktop) that opens https:// links, if any.
std::string browser_id() {
  const auto result = tool("xdg-settings", {"get", "default-web-browser"});
  const auto at = result.find("\nout: ");
  if (at == result.npos) return {};
  auto id = one_line(result.substr(at + 6));
  return id.ends_with(".desktop") ? id : std::string();
}
std::string flatpak_app(const std::string &desktop_id) {
  if (desktop_id.empty() || which("flatpak").empty()) return {};
  const auto app = desktop_id.substr(0, desktop_id.size() - 8);
  const auto info = tool("flatpak", {"info", app});
  return info.starts_with("exit 0") ? app : std::string();
}
void survey_now(const fs::path &data, const std::string &why) {
  log::info(kTag, "Survey ({}), pid {}, uid {}", why, getpid(), getuid());
  log::info(kTag, "os-release: {}", one_line(read_head("/etc/os-release", 2048), 1500));
  log::info(kTag, "kernel: {}", one_line(read_head("/proc/version", 512)));
  for (const char *name :
       {"XDG_CURRENT_DESKTOP", "XDG_SESSION_DESKTOP", "XDG_SESSION_TYPE", "XDG_SESSION_CLASS", "DESKTOP_SESSION",
        "KDE_FULL_SESSION", "KDE_SESSION_VERSION", "GNOME_DESKTOP_SESSION_ID", "WAYLAND_DISPLAY", "DISPLAY",
        "GAMESCOPE_WAYLAND_DISPLAY", "XDG_VTNR", "SteamOS", "SteamDeck", "SteamGamepadUI", "SteamAppId", "SteamGameId",
        "SteamClientLaunch", "SteamEnv", "STEAM_RUNTIME", "STEAM_COMPAT_CLIENT_INSTALL_PATH", "PRESSURE_VESSEL_RUNTIME",
        "SRT_LAUNCHER_SERVICE_ALONGSIDE_STEAM", "container", "FLATPAK_ID", "APPIMAGE", "APPDIR", "ARGV0", "OWD",
        "BROWSER", "PATH", "HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_DATA_DIRS", "XDG_CONFIG_DIRS",
        "XDG_RUNTIME_DIR", "LD_LIBRARY_PATH", "LD_PRELOAD", "GIO_LAUNCHED_DESKTOP_FILE", "GTK_USE_PORTAL", "GDK_BACKEND",
        "QT_QPA_PLATFORM", "XDG_UTILS_DEBUG_LEVEL", "SDL_VIDEODRIVER", "ENABLE_GAMESCOPE_WSI", "STEAM_GAMESCOPE_VRR_SUPPORTED",
        "VENTURE_DATA_DIR"}) {
    const char *value = environment::getenv(name);
    log::info(kTag, "env {}={}", name, value ? one_line(value, 600) : "(unset)");
  }
  log::info(kTag, "env DBUS_SESSION_BUS_ADDRESS {}", environment::getenv("DBUS_SESSION_BUS_ADDRESS") ? "set" : "unset");
  log::info(kTag, "inside gamescope {}, gamescope xwayland {}, launch program {}, executable {}, data {}",
            environment::inside_gamescope() ? "yes" : "no", environment::gamescope_xwayland() ? "yes" : "no",
            paths::utf8(paths::launch_program()), paths::utf8(paths::executable()), paths::utf8(data));
  // The processes above Venture: a browser started from inside them shows in gamescope.
  const auto list = processes(true);
  for (unsigned long pid = (unsigned long)getppid(), depth = 0; pid > 1 && depth < 16; ++depth) {
    const auto it = list.find(pid);
    if (it == list.end()) break;
    log::info(kTag, "parent {}: {} [{}]", pid, it->second.name, it->second.command);
    pid = it->second.parent;
  }
  std::set<std::string> names;
  for (auto &[pid, p] : list) names.insert(p.name);
  std::string all;
  for (auto &n : names) all += (all.empty() ? "" : ", ") + n;
  log::info(kTag, "running programs ({}): {}", list.size(), all);
  for (auto &[pid, p] : list)
    for (const char *watch : {"firefox", "chrom", "brave", "vivaldi", "opera", "epiphany", "falkon", "konqueror",
                              "steamwebhelper", "steam", "xdg-desktop-por", "portal", "gamescope", "kwin", "plasmashell",
                              "gnome-shell", "flatpak", "bwrap", "venture", "dbus"})
      if (p.name.find(watch) != std::string::npos) {
        log::info(kTag, "process {} {} (parent {}): {}", pid, p.name, p.parent, p.command);
        break;
      }
  for (const char *name : {"xdg-open", "xdg-mime", "xdg-settings", "gio", "gio-launch-desktop", "kde-open", "kde-open5",
                           "kioclient", "kioclient5", "kioclient6", "ktraderclient5", "ktraderclient6", "exo-open",
                           "gnome-open", "flatpak", "flatpak-spawn", "update-desktop-database", "desktop-file-validate",
                           "xprop", "busctl", "gdbus", "dbus-send", "firefox", "chromium", "google-chrome", "steam",
                           "zenity", "kdialog", "sh", "bash"}) {
    const auto path = which(name);
    std::error_code ec;
    const auto real = path.empty() ? fs::path() : fs::canonical(path, ec);
    log::info(kTag, "which {}: {}{}", name, path.empty() ? "(none)" : paths::utf8(path),
              real.empty() || real == path ? "" : " -> " + paths::utf8(real));
  }
  if (auto open = which("xdg-open"); !open.empty()) {
    auto head = read_head(open, 64 * 1024);
    if (head.starts_with("#!")) log::info(kTag, "xdg-open starts: {}", one_line(head.substr(0, head.find('\n'))));
    if (auto at = head.find("xdg-utils"); at != head.npos) log::info(kTag, "xdg-open mentions xdg-utils: {}", one_line(head.substr(at, 120)));
    if (auto at = head.find("steam"); at != head.npos) log_lines("xdg-open steam part", head.substr(at > 400 ? at - 400 : 0, 1200), 40);
    if (!head.starts_with("#!") || head.find("xdg-utils") == head.npos) log_lines("xdg-open (not xdg-utils)", head.substr(0, 3000), 80);
  }
  for (const char *type : {"x-scheme-handler/oculus", "x-scheme-handler/oculus-client", "x-scheme-handler/https",
                           "x-scheme-handler/http", "text/html"}) {
    log::info(kTag, "xdg-mime query default {}: {}", type, one_line(tool("xdg-mime", {"query", "default", type})));
    tool_lines(std::string("xdg-mime debug ") + type, "env", {"XDG_UTILS_DEBUG_LEVEL=10", "xdg-mime", "query", "default", type});
  }
  log::info(kTag, "xdg-settings get default-web-browser: {}", one_line(tool("xdg-settings", {"get", "default-web-browser"})));
  log::info(kTag, "xdg-settings check default-url-scheme-handler oculus: {}",
            one_line(tool("xdg-settings", {"get", "default-url-scheme-handler", "oculus"})));
  tool_lines("gio mime x-scheme-handler/oculus", "gio", {"mime", "x-scheme-handler/oculus"});
  tool_lines("gio mime x-scheme-handler/https", "gio", {"mime", "x-scheme-handler/https"});
  for (const char *trader : {"ktraderclient6", "ktraderclient5"})
    if (!which(trader).empty()) tool_lines(trader, trader, {"--mimetype", "x-scheme-handler/oculus"});
  // The desktop portal: is it there, which version, which implementations it picks.
  const auto version = dbus::u32_property(dbus::Bus::session, "org.freedesktop.portal.Desktop",
                                          "/org/freedesktop/portal/desktop", "org.freedesktop.portal.OpenURI", "version");
  log::info(kTag, "portal OpenURI version {}", version ? std::to_string(*version) : "(no portal)");
  if (!which("busctl").empty())
    tool_lines("portal services", "busctl", {"--user", "--no-pager", "list"});
  std::error_code ec;
  for (const fs::path dir : {fs::path("/usr/share/xdg-desktop-portal"), fs::path("/usr/share/xdg-desktop-portal/portals"),
                             fs::path("/etc/xdg-desktop-portal"), home_dir("XDG_CONFIG_HOME", ".config") / "xdg-desktop-portal",
                             fs::path("/usr/local/share/xdg-desktop-portal")}) {
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
      const auto file = it->path();
      if (file.extension() == ".conf") log_lines("portal config " + paths::utf8(file), read_head(file, 8192), 60);
      else if (file.extension() == ".portal") {
        std::istringstream in(read_head(file, 8192));
        std::string line, keep;
        while (std::getline(in, line))
          if (line.starts_with("UseIn") || line.starts_with("Interfaces")) keep += line + "; ";
        log::info(kTag, "portal {}: {}", file.filename().string(), one_line(keep, 800));
      }
    }
    ec.clear();
  }
  // Flatpak: installed apps, the portal's remembered app choices, the browser's own sandbox.
  if (!which("flatpak").empty()) {
    log::info(kTag, "flatpak --version: {}", one_line(tool("flatpak", {"--version"})));
    tool_lines("flatpak apps", "flatpak", {"list", "--app", "--columns=application,version,branch,origin,installation"});
    tool_lines("flatpak permissions desktop-used-apps", "flatpak", {"permissions", "desktop-used-apps"});
    if (auto app = flatpak_app(browser_id()); !app.empty()) {
      log::info(kTag, "the default browser is the Flatpak {}", app);
      tool_lines("browser sandbox", "flatpak", {"info", "--show-permissions", app});
      tool_lines("browser overrides", "flatpak", {"override", "--user", "--show", app});
    }
  }
  if (const char *id = environment::getenv("FLATPAK_ID"); id && *id) {
    log::info(kTag, "Venture runs in its Flatpak; asking the host too");
    for (const char *type : {"x-scheme-handler/oculus", "x-scheme-handler/https"})
      log::info(kTag, "host xdg-mime query default {}: {}", type,
                one_line(tool("flatpak-spawn", {"--host", "xdg-mime", "query", "default", type})));
    log::info(kTag, "/.flatpak-info: {}", one_line(read_head("/.flatpak-info", 4096), 2000));
  }
  // The association lists, most to least important, and the handlers for oculus://.
  std::vector<fs::path> configs{home_dir("XDG_CONFIG_HOME", ".config")};
  for (auto &d : dirs("XDG_CONFIG_DIRS", "/etc/xdg")) configs.push_back(d);
  std::vector<fs::path> datas{home_dir("XDG_DATA_HOME", ".local/share")};
  for (auto &d : dirs("XDG_DATA_DIRS", "/usr/local/share:/usr/share")) datas.push_back(d);
  for (auto &extra : {fs::path("/var/lib/flatpak/exports/share"), home_dir("XDG_DATA_HOME", ".local/share") / "flatpak/exports/share"})
    if (std::ranges::find(datas, extra) == datas.end()) datas.push_back(extra);
  for (auto &dir : configs) {
    if (dir.empty()) continue;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
      if (it->path().filename().string().ends_with("mimeapps.list")) relevant_lines(it->path(), "list");
    ec.clear();
  }
  int scanned = 0;
  for (auto &dir : datas) {
    if (dir.empty()) continue;
    const auto apps = dir / "applications";
    log::info(kTag, "applications dir {} {}", paths::utf8(apps), fs::is_directory(apps, ec) ? "exists" : "missing");
    for (auto it = fs::directory_iterator(apps, ec); !ec && it != fs::directory_iterator() && scanned < 8000;
         it.increment(ec), ++scanned) {
      const auto file = it->path();
      const auto name = file.filename().string();
      if (name.ends_with("mimeapps.list") || name == "defaults.list" || name == "mimeinfo.cache") {
        relevant_lines(file, "list");
        continue;
      }
      if (file.extension() != ".desktop") continue;
      const auto text = read_head(file, 32 * 1024);
      const bool oculus = text.find("x-scheme-handler/oculus") != text.npos;
      const bool ours = name.find("venture") != name.npos || name.find("Venture") != name.npos;
      if (!oculus && !ours) continue;
      log::info(kTag, "{} {}", oculus ? "oculus handler" : "Venture entry", paths::utf8(file));
      log_lines("  " + name, text, 40);
    }
    ec.clear();
  }
  if (!which("xprop").empty() && environment::getenv("DISPLAY"))
    tool_lines("xprop -root", "xprop", {"-root"});
}
std::vector<std::string> routes() {
  std::vector<std::string> out{"direct", "xdg-open", "xdg-open-traced", "gio", "portal"};
  for (const char *kde : {"kde-open", "kde-open5", "kioclient"})
    if (!which(kde).empty()) out.push_back(kde);
  if (!flatpak_app(browser_id()).empty()) out.push_back("flatpak-browser");
  if (const char *id = environment::getenv("FLATPAK_ID"); id && *id) out.push_back("flatpak-host");
  out.push_back("test-page");
  return out;
}
// Under gamescope: which app and window it shows, logged when it changes.
void focus_check(std::string &last) {
  if (!environment::getenv("DISPLAY") || which("xprop").empty()) return;
  auto now = tool("xprop", {"-root", "GAMESCOPE_FOCUSED_APP", "GAMESCOPE_FOCUSED_WINDOW", "GAMESCOPE_FOCUSABLE_APPS",
                            "GAMESCOPE_FOCUSABLE_WINDOWS", "GAMESCOPE_FOCUSED_APP_GFX", "_NET_ACTIVE_WINDOW"},
                  std::chrono::seconds(3));
  if (now == last) return;
  last = now;
  log_lines("focus", now, 20);
}
#endif

void open_route(const std::string &route, const std::string &url, const std::shared_ptr<State> &state) {
  if (route == "direct") {
    // What a working handler runs, without the desktop's lookup.
#ifdef _WIN32
    try {
      const int code = run_tool(paths::launch_program(), {"--sign-in-callback", paths::utf8(state->data), url},
                                [](std::string_view) {});
      log::info(kTag, "Self-test direct: exit {}", code);
    } catch (const std::exception &e) {
      log::info(kTag, "Self-test direct: {}", e.what());
    }
#else
    log::info(kTag, "Self-test direct: {}",
              one_line(tool(paths::utf8(paths::launch_program()), {"--sign-in-callback", paths::utf8(state->data), url},
                            std::chrono::seconds(30))));
#endif
    return;
  }
  if (route == "test-page") {
    const auto page = start_test_server(state);
    if (page.empty()) {
      log::warn(kTag, "Self-test test-page: no local server could start");
      return;
    }
    log::info(kTag, "Self-test test-page: opening {} in the default browser", page);
    try {
      open_url(page);
    } catch (const std::exception &e) {
      log::warn(kTag, "Self-test test-page: {}", e.what());
    }
    return;
  }
#ifdef _WIN32
  if (route == "shell") {
    try {
      open_url(url);
    } catch (const std::exception &e) {
      log::info(kTag, "Self-test shell: {}", e.what());
    }
  } else if (route == "explorer") {
    wchar_t windows[MAX_PATH];
    GetWindowsDirectoryW(windows, MAX_PATH);
    try {
      log::info(kTag, "Self-test explorer: exit {}",
                run_tool(fs::path(windows) / "explorer.exe", {url}, [](std::string_view) {}));
    } catch (const std::exception &e) {
      log::info(kTag, "Self-test explorer: {}", e.what());
    }
  }
#else
  std::chrono::seconds limit(20);
  if (route == "xdg-open") tool_lines("Self-test xdg-open", "xdg-open", {url}, limit);
  else if (route == "xdg-open-traced") {
    const auto open = which("xdg-open");
    if (open.empty()) log::info(kTag, "Self-test xdg-open-traced: no xdg-open");
    else tool_lines("Self-test xdg-open-traced", "env", {"XDG_UTILS_DEBUG_LEVEL=10", "sh", "-x", paths::utf8(open), url}, limit);
  } else if (route == "gio") tool_lines("Self-test gio", "gio", {"open", url}, limit);
  else if (route == "kde-open" || route == "kde-open5") tool_lines("Self-test " + route, route, {url}, limit);
  else if (route == "kioclient") tool_lines("Self-test kioclient", "kioclient", {"exec", url}, limit);
  else if (route == "portal")
    dbus::portal_open_uri_traced(url, [](const std::string &event) { log::info(kTag, "Self-test portal: {}", event); });
  else if (route == "flatpak-browser") {
    // The browser's own sandbox: its xdg-open asks the portal, as its Continue does.
    const auto app = flatpak_app(browser_id());
    tool_lines("Self-test flatpak-browser (" + app + ")", "flatpak", {"run", "--command=xdg-open", app, url},
               std::chrono::seconds(40));
  } else if (route == "flatpak-host")
    tool_lines("Self-test flatpak-host", "flatpak-spawn", {"--host", "xdg-open", url}, limit);
#endif
}

void monitor(std::shared_ptr<State> state) {
  const auto deadline = state->start + std::chrono::minutes(30);
  auto before = processes(true);
  std::string focus;
  auto next_process = Clock::now(), next_focus = Clock::now(), next_beat = Clock::now() + std::chrono::seconds(30);
  while (!state->stop && Clock::now() < deadline) {
    check_arrivals(state);
    const auto now = Clock::now();
    if (now >= next_process) {
      next_process = now + std::chrono::seconds(1);
      auto after = processes(true);
      for (auto &[pid, p] : after) {
        const auto old = before.find(pid);
        if (old != before.end() && old->second.name == p.name) continue;
        const auto parent = after.find(p.parent);
        log::info(kTag, "process started ({} ms): {} {} (parent {} {}) {}", ms_since(state->start), pid, p.name,
                  p.parent, parent == after.end() ? "?" : parent->second.name, p.command);
      }
      for (auto &[pid, p] : before)
        if (!after.count(pid) && (p.name.find("xdg") != p.name.npos || p.name.find("venture") != p.name.npos ||
                                   p.name.find("Venture") != p.name.npos || p.name.find("gio") != p.name.npos ||
                                   p.name.find("portal") != p.name.npos || p.name.find("kde-open") != p.name.npos))
          log::info(kTag, "process ended ({} ms): {} {}", ms_since(state->start), pid, p.name);
      before = std::move(after);
    }
    if (now >= next_focus) {
      next_focus = now + std::chrono::seconds(2);
      if (environment::inside_gamescope()) focus_check(focus);
    }
    if (now >= next_beat) {
      next_beat = now + std::chrono::seconds(30);
      std::lock_guard lock(state->mutex);
      std::string got;
      for (auto &r : state->arrived) got += (got.empty() ? "" : ", ") + r;
      log::info(kTag, "still waiting ({} s); hand-backs so far: {}", ms_since(state->start) / 1000, got.empty() ? "none" : got);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  }
  check_arrivals(state);
  log::info(kTag, "Monitor stopped after {} s", ms_since(state->start) / 1000);
}
} // namespace

bool enabled() {
  if (g_forced) return true;
#if defined(VENTURE_DIAG_BUILD) || defined(VENTURE_SIGN_IN_DIAG_BUILD)
  return true;
#else
  const char *value = environment::getenv("VENTURE_SIGN_IN_DIAG");
  return value && std::string_view(value) == "1";
#endif
}

void survey(const fs::path &data, std::string_view why) {
  if (!enabled()) return;
  std::thread([data, why = std::string(why)] {
    try {
      survey_now(data, why);
      log::info(kTag, "Survey ({}) done", why);
    } catch (const std::exception &e) {
      log::info(kTag, "Survey stopped: {}", e.what());
    }
  }).detach();
}

void begin(const fs::path &data) {
  if (!enabled()) return;
  auto state = std::make_shared<State>();
  state->data = data;
  {
    std::lock_guard lock(g_mutex);
    if (g_state) g_state->stop = true;
    g_state = state;
  }
  log::info(kTag, "Sign-in monitor started");
  std::thread([state] {
    try {
      monitor(state);
    } catch (const std::exception &e) {
      log::info(kTag, "Monitor stopped: {}", e.what());
    }
  }).detach();
}

void end(std::string_view why) {
  if (!enabled()) return;
  std::shared_ptr<State> state;
  {
    std::lock_guard lock(g_mutex);
    state = std::exchange(g_state, nullptr);
  }
  if (!state) return;
  log::info(kTag, "Sign-in ended ({}) after {} s", why, ms_since(state->start) / 1000);
  state->stop = true;
  state->arrived_cv.notify_all();
}

void self_test(const fs::path &data) {
  if (!enabled()) return;
  {
    std::lock_guard lock(g_mutex);
    if (g_self_testing) return;
    g_self_testing = true;
  }
  std::thread([data] {
    auto state = current();
    if (!state) {
      begin(data);
      state = current();
    }
    try {
      const auto list = routes();
      std::string names;
      for (auto &r : list) names += (names.empty() ? "" : ", ") + r;
      log::info(kTag, "Self-tests: {}", names);
      for (const auto &route : list) {
        if (state->stop) break;
        const auto start = Clock::now();
        log::info(kTag, "Self-test {}: starting", route);
        open_route(route, std::string(kSelfTest) + route, state);
        if (route == "test-page") continue;  // its hand-backs come whenever the user presses
        const bool back = wait_arrival(state, route, std::chrono::seconds(20));
        if (back) log::info(kTag, "Self-test {}: PASSED, the address came back after {} ms", route, ms_since(start));
        else {
          log::warn(kTag, "Self-test {}: FAILED, the address did not come back within {} ms", route, ms_since(start));
          std::lock_guard lock(g_mutex);
          ++g_failures;
        }
      }
    } catch (const std::exception &e) {
      log::info(kTag, "Self-tests stopped: {}", e.what());
    }
    {
      std::lock_guard lock(g_mutex);
      g_self_testing = false;
    }
    g_done.notify_all();
  }).detach();
}

int run_standalone(const fs::path &data) {
  g_forced = true;
  std::error_code ec;
  fs::create_directories(data / "logs", ec);
  const auto file = data / "logs" / "sign-in-selftest.log";
  log::set_file(paths::utf8(file));
  log::info(kTag, "Sign-in self-test on its own; log {}", paths::utf8(file));
  bool taken = false;
  try {
    taken = sign_in_link::take_over(data);
    log::info(kTag, "Venture is the oculus:// handler: {}", taken ? "yes" : "no");
  } catch (const std::exception &e) {
    log::warn(kTag, "Venture could not become the oculus:// handler: {}", e.what());
  }
  begin(data);
  survey_now(data, "self-test");
  self_test(data);
  {
    std::unique_lock lock(g_mutex);
    g_done.wait(lock, [] { return !g_self_testing; });
  }
  log::info(kTag, "Waiting a minute for the test page (press its buttons in the browser)");
  if (auto state = current()) {
    for (const char *route : {"browser-auto", "browser-link", "browser-button"})
      log::info(kTag, "Test page {}: {}", route,
                wait_arrival(state, route, std::chrono::seconds(20)) ? "came back" : "did not come back");
  }
  end("self-test done");
  if (taken)
    try {
      sign_in_link::restore(data);
    } catch (const std::exception &e) {
      log::warn(kTag, "The previous oculus:// handler could not be put back: {}", e.what());
    }
  log::info(kTag, "Self-tests failed: {}. Log: {}", g_failures, paths::utf8(file));
  log::flush();
  return g_failures == 0 ? 0 : 1;
}

bool deliver_self_test(const fs::path &data, std::string_view address) {
  if (!address.starts_with(kSelfTest)) return false;
  auto route = std::string(address.substr(kSelfTest.size()));
  route = route.substr(0, route.find_first_of("/?#"));
  if (route.empty() || !paths::safe_name(route)) return true;
  try {
    paths::atomic_write(self_test_file(data, route), std::string(address));
  } catch (...) {
  }
  return true;
}
} // namespace venture::launcher::sign_in_diag
