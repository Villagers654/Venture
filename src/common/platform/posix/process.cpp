#include "common/process.h"
#include "common/platform/posix/dbus.h"
#include "common/environment.h"
#include "common/log.h"
#ifdef __ANDROID__
#include "common/platform/android/jni.h"
#endif
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <optional>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <thread>
extern char **environ;
namespace venture {
std::uint32_t current_process_id() {
  return static_cast<std::uint32_t>(getpid());
}
struct Process::Impl {
  pid_t pid = -1;
  std::optional<int> exit;
  std::shared_ptr<PipeChannel> channel;
  std::jthread broker;
  ~Impl() {
    if (broker.joinable()) {
      broker.request_stop();
      if (channel)
        channel->close();
      broker.join();
    }
  }
};
Process::Process() : impl_(std::make_unique<Impl>()) {}
Process::~Process() = default;
Process::Process(Process &&) noexcept = default;
Process &Process::operator=(Process &&) noexcept = default;
void Process::spawn(const fs::path &exe, const std::vector<std::string> &args,
                    const fs::path &log, bool) {
  spawn(exe, args, log, false, {});
}
void Process::spawn(const fs::path &exe, const std::vector<std::string> &args,
                    const fs::path &log, bool, PipeChannel::Handler broker,
                    const Environment &environment, const std::vector<std::string> &removed) {
  if (active())
    throw std::runtime_error("This game is already running.");
  fs::create_directories(log.parent_path());
  std::vector<std::string> storage{exe.string()};
  storage.insert(storage.end(), args.begin(), args.end());
  std::array<std::shared_ptr<PipeChannel>, 2> channels{};
  if (broker) {
    channels = PipeChannel::pair();
    storage.insert(storage.end(),
                   {"--credential-read", "64", "--credential-write", "65"});
  }
  std::vector<char *> argv;
  for (auto &a : storage)
    argv.push_back(a.data());
  argv.push_back(nullptr);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_addopen(&actions, 1, log.c_str(),
                                   O_CREAT | O_WRONLY | O_TRUNC, 0600);
  posix_spawn_file_actions_adddup2(&actions, 1, 2);
  if (broker) {
    auto h = channels[1]->handles();
    posix_spawn_file_actions_adddup2(&actions, static_cast<int>(h[0]), 64);
    posix_spawn_file_actions_adddup2(&actions, static_cast<int>(h[1]), 65);
  }
  // The current environment with `environment` applied, without `removed`.
  std::vector<std::string> variables;
  for (auto &[key, value] : environment)
    variables.push_back(key + "=" + value);
  for (char **e = environ; e && *e; ++e) {
    std::string_view entry(*e);
    auto name = entry.substr(0, entry.find('='));
    if (std::none_of(environment.begin(), environment.end(),
                     [&](auto &o) { return o.first == name; }) &&
        std::find(removed.begin(), removed.end(), name) == removed.end())
      variables.emplace_back(entry);
  }
  std::vector<char *> envp;
  for (auto &v : variables)
    envp.push_back(v.data());
  envp.push_back(nullptr);
  pid_t pid = -1;
  auto error = posix_spawn(&pid, exe.c_str(), &actions, nullptr, argv.data(),
                           envp.data());
  posix_spawn_file_actions_destroy(&actions);
  if (error)
    throw std::runtime_error(
        "Could not start runtime. Check its executable path and permissions.");
  impl_ = std::make_unique<Impl>();
  impl_->pid = pid;
  if (broker) {
    channels[1]->close();
    impl_->channel = channels[0];
    impl_->broker = std::jthread(
        [channel = channels[0], handler = std::move(broker)](
            std::stop_token stop) { channel->serve(handler, stop); });
  }
}
bool Process::active() const { return impl_->pid > 0 && !impl_->exit; }
bool Process::request_stop() {
  return active() && kill(impl_->pid, SIGTERM) == 0;
}
std::optional<int> Process::wait(unsigned milliseconds) {
  for (unsigned waited = 0; active() && !poll() && waited < milliseconds; waited += 10)
    usleep(10'000);
  return poll();
}
void Process::terminate() {
  if (active())
    kill(impl_->pid, SIGKILL);
}
std::optional<int> Process::poll() {
  int status = 0;
  if (active() && waitpid(impl_->pid, &status, WNOHANG) > 0)
    impl_->exit =
        WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  return impl_->exit;
}
int run_tool(const fs::path &exe, const std::vector<std::string> &args,
             const std::function<void(std::string_view)> &output,
             std::string *error, std::stop_token stop) {
  int out[2], err[2];
  if (pipe2(out, O_CLOEXEC))
    throw std::runtime_error("Could not start " + exe.filename().string() + ".");
  if (pipe2(err, O_CLOEXEC)) {
    close(out[0]);
    close(out[1]);
    throw std::runtime_error("Could not start " + exe.filename().string() + ".");
  }
  std::vector<std::string> storage{exe.string()};
  storage.insert(storage.end(), args.begin(), args.end());
  std::vector<char *> argv;
  for (auto &a : storage)
    argv.push_back(a.data());
  argv.push_back(nullptr);
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_adddup2(&actions, out[1], 1);
  posix_spawn_file_actions_adddup2(&actions, err[1], 2);
  pid_t pid = -1;
  const int failed = posix_spawn(&pid, exe.c_str(), &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  close(out[1]);
  close(err[1]);
  if (failed) {
    close(out[0]);
    close(err[0]);
    throw std::runtime_error("Could not start " + exe.filename().string() + ".");
  }
  bool stopped = false;
  std::optional<int> status;
  pollfd fds[2]{{out[0], POLLIN, 0}, {err[0], POLLIN, 0}};
  char buffer[64 * 1024];
  auto finish = [&] {
    for (auto &f : fds)
      if (f.fd >= 0) close(f.fd), f.fd = -1;
    int raw = 0;
    if (!status) {
      while (waitpid(pid, &raw, 0) < 0 && errno == EINTR) {
      }
      status = raw;
    }
  };
  while (fds[0].fd >= 0 || fds[1].fd >= 0) {
    if (!stopped && stop.stop_requested()) {
      kill(pid, SIGTERM);
      stopped = true;
    }
    const int ready = poll(fds, 2, 100);
    if (ready < 0 && errno != EINTR)
      break;
    if (!status) {
      int raw = 0;
      if (waitpid(pid, &raw, WNOHANG) == pid) status = raw;
    }
    // A daemon the tool started (adb's server) may hold the pipes open; once
    // the tool exited and they are drained, reading ends.
    if (ready == 0 && status)
      break;
    for (auto &fd : fds) {
      if (fd.fd < 0 || !(fd.revents & (POLLIN | POLLHUP | POLLERR)))
        continue;
      const auto n = read(fd.fd, buffer, sizeof buffer);
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0) {
        close(fd.fd);
        fd.fd = -1;
      } else if (&fd == &fds[0]) {
        // A throwing consumer (a full disk) still ends the tool.
        try {
          if (!stopped) output({buffer, std::size_t(n)});
        } catch (...) {
          if (!status) kill(pid, SIGTERM);
          finish();
          throw;
        }
      } else if (error && error->size() < 64 * 1024) {
        error->append(buffer, std::size_t(n));
      }
    }
  }
  finish();
  const int raw = *status;
  return WIFEXITED(raw) ? WEXITSTATUS(raw) : 128 + WTERMSIG(raw);
}
namespace {
// xdg-open, for desktops without the OpenURI portal. Its exit code and what
// it printed (its own errors, or the handler's while it waits on one) are
// logged once it ends, under `what`.
bool xdg_open(const char *target, std::string what) {
  const char *argv[] = {"xdg-open", target, nullptr};
  int out[2] = {-1, -1};
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  const bool piped = pipe2(out, O_CLOEXEC) == 0;
  if (piped) {
    posix_spawn_file_actions_adddup2(&actions, out[1], 1);
    posix_spawn_file_actions_adddup2(&actions, out[1], 2);
  }
  pid_t pid = -1;
  const int error = posix_spawnp(&pid, "xdg-open", &actions, nullptr, const_cast<char **>(argv), environ);
  posix_spawn_file_actions_destroy(&actions);
  if (piped) close(out[1]);
  if (error != 0) {
    if (piped) close(out[0]);
    log::info("open", "xdg-open for {} could not start: {}", what, std::strerror(error));
    return false;
  }
  // Reap it in the background; xdg-open returns once the handler started. A
  // handler it started (the browser) inherits the pipe, so the pipe is drained
  // until that ends too, and never closed under it.
  std::thread([pid, fd = piped ? out[0] : -1, what = std::move(what)] {
    const auto start = std::chrono::steady_clock::now();
    std::string text;
    std::optional<int> status;
    std::optional<std::chrono::steady_clock::time_point> exited;
    char buffer[1024];
    for (bool open = fd >= 0;;) {
      if (!status) {
        int raw = 0;
        if (waitpid(pid, &raw, open ? WNOHANG : 0) == pid) {
          status = raw;
          exited = std::chrono::steady_clock::now();
        }
      }
      // What came within half a second of its exit is xdg-open's.
      if (exited && (!open || std::chrono::steady_clock::now() - *exited > std::chrono::milliseconds(500))) break;
      pollfd p{fd, POLLIN, 0};
      if (open && poll(&p, 1, 100) > 0) {
        const ssize_t n = read(fd, buffer, sizeof buffer);
        if (n > 0 && text.size() < 4096) text.append(buffer, std::size_t(n));
        if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) open = false;
      }
    }
    const int raw = status.value_or(0);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(*exited - start);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    log::info("open", "xdg-open for {} {} {} after {} ms{}{}", what, WIFEXITED(raw) ? "exited with" : "died of signal",
              WIFEXITED(raw) ? WEXITSTATUS(raw) : WTERMSIG(raw), ms.count(), text.empty() ? "" : ": ", text);
    if (fd < 0) return;
    while (true) {
      const ssize_t n = read(fd, buffer, sizeof buffer);
      if (n == 0 || (n < 0 && errno != EINTR)) break;
    }
    close(fd);
  }).detach();
  return true;
}
// The desktop portal opens files and folders in the user's apps, also from
// inside a sandbox; the descriptor names the target without a path the portal
// must parse. It is read-only: the portal refuses a sandboxed app's O_PATH
// descriptor to anything the app may write (its own data, the logs) unless
// writable access was requested.
bool portal_open(const fs::path &p, int flags, bool (*open_fd)(int)) {
  const int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC | flags);
  if (fd < 0) return false;
  const bool opened = open_fd(fd);
  close(fd);
  return opened;
}
} // namespace
#ifdef __ANDROID__
// Android: games and logs live in the app's private storage, which no file
// manager shows; links open in the device's browser.
void open_folder(const fs::path &) {
  throw std::runtime_error("This headset has no file manager that can show Venture's folders.");
}
void reveal_file(const fs::path &file) { open_folder(file.parent_path()); }
void open_url(const std::string &url) {
  if (!android::open_url(url))
    throw std::runtime_error("Could not open the link.");
}
#else
void open_folder(const fs::path &p) {
  if (portal_open(p, O_DIRECTORY, dbus::portal_open_file)) return;
  if (!fs::is_directory(p) || !xdg_open(p.c_str(), "a folder"))
    throw std::runtime_error("Could not open the game folder.");
}
// OpenDirectory shows the file selected in its folder.
void reveal_file(const fs::path &file) {
  if (!portal_open(file, 0, dbus::portal_open_directory)) open_folder(file.parent_path());
}
void open_url(const std::string &url) {
  // gamescope (SteamOS's game mode) shows only the windows of the Steam game
  // in front, and counts a window as that game's when its process descends
  // from it: a browser the portal starts is the portal's and stays hidden.
  // Started here it shows. A sandbox can only ask the portal.
  const char *sandbox = std::getenv("FLATPAK_ID");
  const auto what = url_for_log(url);
  const bool gamescope = environment::inside_gamescope();
  log::info("open", "Opening {} (gamescope {}, Flatpak {})", what, gamescope ? "yes" : "no",
            sandbox && *sandbox ? sandbox : "no");
  if (gamescope && !(sandbox && *sandbox) && xdg_open(url.c_str(), what)) return;
  if (dbus::portal_open_uri_traced(url, [what](const std::string &event) { log::info("open", "Portal, {}: {}", what, event); }))
    return;
  if (!xdg_open(url.c_str(), what)) {
    log::warn("open", "Nothing opened {}", what);
    throw std::runtime_error("Could not open the link.");
  }
}
#endif
void start_detached(const fs::path &executable, const std::vector<std::string> &args) {
  std::vector<char *> argv{const_cast<char *>(executable.c_str())};
  for (const auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
  argv.push_back(nullptr);
  posix_spawnattr_t attr;
  posix_spawnattr_init(&attr);
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
  pid_t pid = -1;
  const int error = posix_spawn(&pid, executable.c_str(), nullptr, &attr, argv.data(), environ);
  posix_spawnattr_destroy(&attr);
  if (error != 0) throw std::runtime_error("Could not start " + executable.filename().string() + ".");
  std::thread([pid] { waitpid(pid, nullptr, 0); }).detach();
}
} // namespace venture
