// The mirror window process's channel on POSIX (xr/mirror_process.h): a
// SOCK_SEQPACKET socket pair, one packet per message, file descriptors as
// SCM_RIGHTS. The window process gets its end as descriptor 3.
#include "xr/mirror_process.h"

#include <utility>
#include <cerrno>
#include <charconv>
#include <climits>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <format>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

extern char** environ;

namespace venture::xr {
namespace {
struct Header {
  std::uint32_t type = 0, size = 0, handles = 0;
};
constexpr std::uint32_t max_message = 64 * 1024;
constexpr std::uint32_t max_handles = 8;

class SocketMirrorChannel final : public MirrorChannel {
 public:
  SocketMirrorChannel(int socket, pid_t child) : socket_(socket), child_(child) {}
  ~SocketMirrorChannel() override {
    if (socket_ >= 0) ::close(socket_);
    if (child_ > 0) waitpid(child_, nullptr, WNOHANG);
  }
  bool send(MirrorMessageType type, std::span<const std::uint8_t> data, std::span<const std::intptr_t> handles) override {
    if (socket_ < 0 || data.size() > max_message || handles.size() > max_handles) return false;
    const Header header{std::uint32_t(type), std::uint32_t(data.size()), std::uint32_t(handles.size())};
    iovec parts[2]{{const_cast<Header*>(&header), sizeof header},
                   {const_cast<std::uint8_t*>(data.data()), data.size()}};
    msghdr message{};
    message.msg_iov = parts;
    message.msg_iovlen = data.empty() ? 1 : 2;
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * max_handles)]{};
    if (!handles.empty()) {
      message.msg_control = control;
      message.msg_controllen = CMSG_SPACE(sizeof(int) * handles.size());
      auto* c = CMSG_FIRSTHDR(&message);
      c->cmsg_level = SOL_SOCKET;
      c->cmsg_type = SCM_RIGHTS;
      c->cmsg_len = CMSG_LEN(sizeof(int) * handles.size());
      for (std::size_t i = 0; i < handles.size(); ++i) {
        const int fd = int(handles[i]);
        std::memcpy(CMSG_DATA(c) + i * sizeof fd, &fd, sizeof fd);
      }
    }
    for (;;) {
      if (sendmsg(socket_, &message, MSG_NOSIGNAL) >= 0) return true;
      if (errno != EINTR) return false;
    }
  }
  int receive(MirrorMessage& out) override { return receive(out, MSG_DONTWAIT); }
  int receive_blocking(MirrorMessage& out) override { return receive(out, 0); }
  int receive(MirrorMessage& out, int flags) {
    if (socket_ < 0) return -1;
    std::vector<std::uint8_t> bytes(sizeof(Header) + max_message);
    iovec part{bytes.data(), bytes.size()};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * max_handles)]{};
    msghdr message{};
    message.msg_iov = &part;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof control;
    ssize_t got;
    do got = recvmsg(socket_, &message, flags | MSG_CMSG_CLOEXEC);
    while (got < 0 && errno == EINTR);
    if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
    out.handles.clear();
    for (auto* c = CMSG_FIRSTHDR(&message); c; c = CMSG_NXTHDR(&message, c))
      if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
        for (std::size_t i = 0; i < (c->cmsg_len - CMSG_LEN(0)) / sizeof(int); ++i) {
          int fd;
          std::memcpy(&fd, CMSG_DATA(c) + i * sizeof fd, sizeof fd);
          out.handles.push_back(fd);
        }
    Header header;
    if (got < ssize_t(sizeof header)) {
      for (auto fd : out.handles) ::close(int(fd));
      ::close(std::exchange(socket_, -1));
      return -1;
    }
    std::memcpy(&header, bytes.data(), sizeof header);
    out.type = MirrorMessageType(header.type);
    const auto size = std::min<std::size_t>(header.size, std::size_t(got) - sizeof header);
    out.data.assign(bytes.data() + sizeof header, bytes.data() + sizeof header + size);
    return 1;
  }
  void shutdown() override {
    if (socket_ >= 0) ::shutdown(socket_, SHUT_RDWR);  // ends a pending read here and the window process's
    if (child_ <= 0) return;
    for (int i = 0; i < 50 && !exit_code(); ++i) usleep(10'000);
    if (child_ > 0) {
      kill(child_, SIGKILL);
      exit_code();
    }
  }
  std::optional<int> exit_code() override {
    if (child_ <= 0) return exit_;
    int status = 0;
    if (waitpid(child_, &status, WNOHANG) != child_) return std::nullopt;
    child_ = 0;
    exit_ = WIFEXITED(status) ? WEXITSTATUS(status) : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1;
    return exit_;
  }

 private:
  int socket_;
  pid_t child_;
  std::optional<int> exit_;
};
}  // namespace

std::unique_ptr<MirrorChannel> MirrorChannel::start(std::string& error) {
  std::error_code ec;
  const auto executable = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (ec) {
    error = std::format("cannot find the runtime executable: {}", ec.message());
    return nullptr;
  }
  int sockets[2];
  if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets) != 0) {
    error = std::format("socketpair failed: {}", std::strerror(errno));
    return nullptr;
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, sockets[1], 3);  // dup2 clears close-on-exec
  const std::string path = executable.string();
  char option[] = "--desktop-mirror", name[] = "3";
  char* argv[] = {const_cast<char*>(path.c_str()), option, name, nullptr};
  pid_t pid = 0;
  const int failed = posix_spawn(&pid, path.c_str(), &actions, nullptr, argv, environ);
  posix_spawn_file_actions_destroy(&actions);
  ::close(sockets[1]);
  if (failed) {
    ::close(sockets[0]);
    error = std::format("posix_spawn failed: {}", std::strerror(failed));
    return nullptr;
  }
  return std::make_unique<SocketMirrorChannel>(sockets[0], pid);
}

std::unique_ptr<MirrorChannel> MirrorChannel::attach(std::string_view name) {
  int fd = -1;
  if (std::from_chars(name.data(), name.data() + name.size(), fd).ec != std::errc{} || fd < 0) return nullptr;
#ifdef __linux__
  // Ends with the game's process even if the channel's close never arrives.
  prctl(PR_SET_PDEATHSIG, SIGTERM);
  if (getppid() == 1) return nullptr;
#endif
  return std::make_unique<SocketMirrorChannel>(fd, 0);
}

void close_mirror_handle(std::intptr_t handle) {
  if (handle >= 0) ::close(int(handle));
}
}  // namespace venture::xr
