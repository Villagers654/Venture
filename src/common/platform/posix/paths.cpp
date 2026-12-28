#include "common/paths.h"
#include "common/platform/read_file.h"
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
namespace venture::paths {
fs::path io_path(const fs::path &file) { return file; }
std::string read(const fs::path &file, size_t limit) {
  struct Input {
    int fd;
    ~Input() { if (fd >= 0) ::close(fd); }
  } input{};
  do {
    input.fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
  } while (input.fd < 0 && errno == EINTR);
  if (input.fd < 0) throw std::runtime_error("Could not read local file.");
  const auto read_some = [&](char* out, size_t count) noexcept {
    ssize_t n;
    do {
      n = ::read(input.fd, out, std::min<size_t>(count, 1u << 30));
    } while (n < 0 && errno == EINTR);
    return n;
  };

  // The path may already name a replacement. Get the size and data from
  // the same open file so both belong to the same published generation.
  struct stat info{};
  if (::fstat(input.fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0) {
    if (static_cast<std::uintmax_t>(info.st_size) > limit)
      throw std::runtime_error("Local file is too large.");
    return detail::read_sized(static_cast<size_t>(info.st_size), [&](char* out, size_t remaining) noexcept {
      const auto n = read_some(out, remaining);
      return n > 0 ? static_cast<size_t>(n) : size_t{0};
    });
  }

  // Kernel files (/proc/<pid>/comm, cmdline, stat) report no size.
  std::string text;
  char buffer[16384];
  for (;;) {
    const auto n = read_some(buffer, sizeof buffer);
    if (n < 0) throw std::runtime_error("Could not read local file.");
    if (!n) return text;
    if (static_cast<size_t>(n) > limit - text.size())
      throw std::runtime_error("Local file is too large.");
    text.append(buffer, static_cast<size_t>(n));
  }
}
fs::path data_dir() {
  // VENTURE_DATA_DIR relocates all state (tests, portable installs).
  if (auto p = std::getenv("VENTURE_DATA_DIR"); p && *p)
    return fs::path(p);
  constexpr auto legacy_env = "QUESTPORT_DATA_DIR"; // rebrand: legacy override
  if (auto p = std::getenv(legacy_env); p && *p) return fs::path(p);
  static const fs::path directory = [] {
    constexpr auto legacy_name = "questport"; // rebrand: legacy default directory
    if (auto p = std::getenv("XDG_DATA_HOME"); p && fs::path(p).is_absolute())
      return migrate_data_dir(fs::path(p) / "venture", fs::path(p) / legacy_name);
    if (auto p = std::getenv("HOME"))
      return migrate_data_dir(fs::path(p) / ".local/share/venture", fs::path(p) / ".local/share" / legacy_name);
    throw std::runtime_error(
        "Set XDG_DATA_HOME or HOME to locate application data.");
  }();
  return directory;
}
fs::path executable() { return fs::read_symlink("/proc/self/exe"); }
fs::path launch_program() {
  // The AppImage runtime sets APPIMAGE to the image file's absolute path.
  const char *image = std::getenv("APPIMAGE");
  const char *flatpak = std::getenv("FLATPAK_ID");
  if (image && *image && fs::path(image).is_absolute() && !(flatpak && *flatpak)) return fs::path(image);
  return executable();
}
void atomic_write(const fs::path &file, std::string_view text) {
  fs::create_directories(file.parent_path());
  auto tmp = file;
  tmp += ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out.write(text.data(), text.size());
    out.flush();
    if (!out)
      throw std::runtime_error("Could not save local file. Check free space "
                               "and folder permissions.");
  }
  chmod(tmp.c_str(), 0600);
  replace_file(tmp, file);
}
void replace_file(const fs::path &source, const fs::path &destination) {
  fs::rename(source, destination);
}
} // namespace venture::paths
