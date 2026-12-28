#include "launcher/updater.h"

#include "common/android/archive.h"
#include "common/digest.h"
#include "common/environment.h"
#include "common/game_cache.h"
#include "common/paths.h"
#include "common/json.h"
#include "common/log.h"
#include "common/process.h"
#ifdef __ANDROID__
#include "launcher/headset_play.h"
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#include "launcher/i18n/i18n.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <system_error>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace venture::launcher::update {
Method method() {
#if defined(__ANDROID__)
  return Method::apk;
#elif defined(_WIN32)
  // The installer leaves its uninstaller beside venture.exe; a zip copy has none.
  std::error_code ec;
  const auto folder = paths::executable().parent_path();
  if (fs::exists(folder / "uninstall.exe", ec)) return Method::installer;
  // Venture-windows64.zip extracted: a release layout, which carries its file list.
  if (fs::is_regular_file(folder / "release-files.json", ec)) return Method::folder;
#else
  if (const auto *image = environment::getenv("APPIMAGE"); image && *image && !environment::getenv("FLATPAK_ID"))
    return Method::appimage;
  // An extracted tarball the user can write: a release layout, as on Windows. A deb or rpm
  // installs the same layout under /opt, owned by root; the package manager updates those.
  std::error_code ec;
  const auto folder = paths::executable().parent_path();
  if (!environment::getenv("FLATPAK_ID") && fs::is_regular_file(folder / "release-files.json", ec) &&
      access(folder.c_str(), W_OK) == 0)
    return Method::folder;
#endif
  return Method::page;
}
namespace {
std::optional<Asset> find(const Json &release, auto &&matches) {
  const auto it = release.find("assets");
  if (it == release.end() || !it->is_array()) return {};
  for (const auto &a : *it) {
    if (!a.is_object()) continue;
    const auto name = a.value("name", std::string{});
    const auto url = a.value("browser_download_url", std::string{});
    if (!name.empty() && matches(name) && http::allowed_release(url))
      return Asset{name, url, a.value("size", uint64_t{0})};
  }
  return {};
}
std::string lower(std::string text) {
  std::ranges::transform(text, text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return text;
}
}  // namespace
std::optional<Asset> pick(const Json &release, Method method, std::string_view arch) {
  switch (method) {
    case Method::installer:
      return find(release, [](std::string_view n) { return n == "Venture-windows64-setup.exe"; });
    case Method::folder: {
#ifdef _WIN32
      return find(release, [](std::string_view n) { return n == "Venture-windows64.zip"; });
#else
      const std::string tail = "-linux-" + std::string(arch) + ".tar.gz";
      return find(release, [&](std::string_view n) { return n.starts_with("Venture-") && n.ends_with(tail); });
#endif
    }
    case Method::appimage: {
      // Packages carry the plain numbers; a pre-release's name may carry its suffix too.
      const std::string tail = "-linux-" + std::string(arch) + ".AppImage";
      return find(release, [&](std::string_view n) { return n.starts_with("Venture-") && n.ends_with(tail); });
    }
    case Method::apk:
      return find(release, [](std::string_view n) {
        const auto name = lower(std::string(n));
        return name.starts_with("venture-") && name.ends_with("-android-arm64.apk");
      });
    case Method::page:
      break;
  }
  return {};
}
std::optional<Asset> pick(const Json &release, Method method) {
#if defined(__aarch64__) || defined(_M_ARM64)
  return pick(release, method, "aarch64");
#else
  return pick(release, method, "x86_64");
#endif
}
std::optional<Asset> sums(const Json &release) {
  return find(release, [](std::string_view n) { return n == "SHA256SUMS"; });
}
namespace {
struct Version {
  std::vector<int> parts;
  std::vector<std::string_view> suffix;  // dot-separated; empty for a release
};
bool all_digits(std::string_view text) {
  return !text.empty() && std::ranges::all_of(text, [](char c) { return c >= '0' && c <= '9'; });
}
std::optional<Version> parse_version(std::string_view text) {
  Version out;
  if (text.starts_with('v')) text.remove_prefix(1);
  std::string_view suffix;
  if (const auto dash = text.find('-'); dash != text.npos) {
    suffix = text.substr(dash + 1);
    text = text.substr(0, dash);
    if (suffix.empty()) return {};
  }
  for (std::size_t at = 0; at <= text.size();) {
    const auto end = std::min(text.find('.', at), text.size());
    const auto digits = text.substr(at, end - at);
    if (!all_digits(digits) || digits.size() > 9) return {};
    int value = 0;
    for (char c : digits) value = value * 10 + (c - '0');
    out.parts.push_back(value);
    at = end + 1;
  }
  for (std::size_t at = 0; !suffix.empty() && at <= suffix.size();) {
    const auto end = std::min(suffix.find('.', at), suffix.size());
    const auto part = suffix.substr(at, end - at);
    if (part.empty()) return {};
    out.suffix.push_back(part);
    at = end + 1;
  }
  return out;
}
int compare_part(std::string_view a, std::string_view b) {
  const bool an = all_digits(a), bn = all_digits(b);
  if (an != bn) return an ? -1 : 1;  // numbers sort before words
  if (an) {
    while (a.size() > 1 && a.front() == '0') a.remove_prefix(1);
    while (b.size() > 1 && b.front() == '0') b.remove_prefix(1);
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
  }
  const int c = a.compare(b);
  return c < 0 ? -1 : c > 0 ? 1 : 0;
}
}  // namespace
std::optional<int> compare_versions(std::string_view a_text, std::string_view b_text) {
  auto a = parse_version(a_text), b = parse_version(b_text);
  if (!a || !b) return {};
  a->parts.resize(std::max(a->parts.size(), b->parts.size()));
  b->parts.resize(a->parts.size());
  if (a->parts != b->parts) return a->parts < b->parts ? -1 : 1;
  if (a->suffix.empty() || b->suffix.empty())
    return a->suffix.empty() == b->suffix.empty() ? 0 : a->suffix.empty() ? 1 : -1;
  for (std::size_t i = 0; i < std::min(a->suffix.size(), b->suffix.size()); ++i)
    if (const int c = compare_part(a->suffix[i], b->suffix[i])) return c;
  return a->suffix.size() == b->suffix.size() ? 0 : a->suffix.size() < b->suffix.size() ? -1 : 1;
}
bool newer_version(std::string_view tag, std::string_view current) {
  const auto order = compare_versions(tag, current);
  return order && *order > 0;
}
bool prerelease(std::string_view version) {
  const auto parsed = parse_version(version);
  return parsed && !parsed->suffix.empty();
}
Channel channel_of(std::string_view version) {
  return prerelease(version) ? Channel::experimental : Channel::stable;
}
std::optional<Channel> channel_for_run(std::string_view last_run, std::string_view running) {
  if (last_run == running) return {};
  return channel_of(running);
}
bool adopt_build_channel(library::Settings &settings, std::string_view running) {
  const auto channel = channel_for_run(settings.last_run_version, running);
  if (!channel) return false;
  settings.experimental_updates = *channel == Channel::experimental;
  settings.last_run_version = std::string(running);
  return true;
}
const Json *newest_release(const Json &releases, Channel channel) {
  if (!releases.is_array()) return nullptr;
  const Json *best = nullptr;
  std::string best_tag;
  for (const auto &release : releases) {
    if (!release.is_object() || release.value("draft", false)) continue;
    const auto tag = release.value("tag_name", std::string{});
    if (!parse_version(tag)) continue;
    // GitHub's flag and the tag's suffix both mark a pre-release.
    if (channel == Channel::stable && (release.value("prerelease", false) || prerelease(tag))) continue;
    if (!best || newer_version(tag, best_tag)) {
      best = &release;
      best_tag = tag;
    }
  }
  return best;
}
bool offered(std::string_view tag, std::string_view current, Channel channel) {
  if (channel == Channel::experimental) return newer_version(tag, current);
  const auto order = compare_versions(tag, current);
  if (!order || prerelease(tag)) return false;
  return *order > 0 || (*order != 0 && prerelease(current));
}
bool android_refuses(std::string_view tag, std::string_view current) {
  auto code = [](std::string_view version) -> std::optional<int64_t> {
    const auto parsed = parse_version(version);
    if (!parsed) return {};
    auto parts = parsed->parts;
    parts.resize(std::max<std::size_t>(parts.size(), 3));
    return int64_t(parts[0]) * 1'000'000 + int64_t(parts[1]) * 1'000 + parts[2];
  };
  const auto a = code(tag), b = code(current);
  return a && b && *a < *b;
}

std::string expected_sum(std::string_view text, std::string_view name) {
  // "<64 hex>  <name>" (or " *<name>" for binary mode), one file per line.
  while (!text.empty()) {
    auto end = text.find('\n');
    auto line = text.substr(0, end);
    text = end == text.npos ? std::string_view{} : text.substr(end + 1);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
    if (line.size() < 66 || line[64] != ' ') continue;
    auto file = line.substr(65);
    if (file.starts_with(' ') || file.starts_with('*')) file.remove_prefix(1);
    const auto hex = line.substr(0, 64);
    if (file == name && std::ranges::all_of(hex, [](unsigned char c) { return std::isxdigit(c); }))
      return lower(std::string(hex));
  }
  return {};
}
fs::path fetch(const Asset &file, const Asset &sums, const fs::path &folder, std::stop_token stop,
               const http::Progress &progress) {
  const auto expected = expected_sum(http::get_release_text(sums.url, stop), file.name);
  // i18n: {0} is the update's file name.
  if (expected.empty()) throw std::runtime_error(i18n::trf("The release does not list a checksum for {0}.", file.name));
  fs::create_directories(folder);
  const auto path = folder / paths::from_utf8(file.name);
  http::download_release(file.url, path, file.size, stop, progress);
  std::ifstream in(path, std::ios::binary);
  if (lower(digest::sha256(in)) != expected) {
    in.close();
    std::error_code ec;
    fs::remove(path, ec);
    throw std::runtime_error(i18n::tr("The downloaded update did not match its checksum. Try again."));
  }
  return path;
}
namespace {
constexpr std::string_view kAside = ".old-update";
// The release layout's files, '/'-separated, from its release-files.json.
std::vector<std::string> release_files(const fs::path &layout) {
  const auto text = paths::read(layout / "release-files.json", 16 << 20);
  const auto manifest = Json::parse(text, nullptr, false);
  std::vector<std::string> files;
  const auto &entries = field(manifest, "files");
  if (entries.is_object()) {
    // Earlier packages mapped each relative path directly to its size and SHA-256.
    for (auto it = entries.begin(); it != entries.end(); ++it) files.push_back(it.key());
  } else if (entries.is_array()) {
    for (const auto &f : entries) {
      if (!f.is_string()) throw std::runtime_error(i18n::tr("The update is not a Venture release."));
      files.push_back(f.get<std::string>());
    }
  }
  for (const auto &f : files) {
    const auto relative = paths::from_utf8(f);
    if (f.empty() || relative.has_root_path() || !paths::within(layout, layout / relative))
      throw std::runtime_error(i18n::tr("The update names a file outside Venture's folder."));
  }
  return files;
}
fs::path aside(const fs::path &file) { return fs::path(file).concat(std::string(kAside)); }
#ifdef _WIN32
constexpr std::string_view kLauncher = "venture.exe";
#else
constexpr std::string_view kLauncher = "venture";
#endif
// The release archive's layout extracted into `staged`: its one top folder dropped.
void extract_release(const fs::path &archive_file, const fs::path &staged) {
  std::error_code ec;
  fs::remove_all(staged, ec);
  fs::create_directories(staged);
#ifdef _WIN32
  android::Archive archive(archive_file);
  for (const auto &entry : archive.entries()) {
    if (entry.name.empty() || entry.name.back() == '/') continue;
    const auto slash = entry.name.find('/');
    if (slash == std::string::npos) continue;
    const auto path = staged / paths::from_utf8(entry.name.substr(slash + 1));
    if (!paths::within(staged, path))
      throw std::runtime_error(i18n::tr("The update names a file outside Venture's folder."));
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error(i18n::trf("Could not write {0}.", paths::utf8(path)));
    archive.extract(entry, [&](std::span<const std::uint8_t> bytes) {
      out.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
    });
    if (!out) throw std::runtime_error(i18n::trf("Could not write {0}. Is the disk full?", paths::utf8(path)));
  }
#else
  // The tarball keeps the programs' modes; tar skips members naming a parent folder.
  std::string error;
  if (run_tool("/usr/bin/env", {"tar", "-xzf", paths::utf8(archive_file), "-C", paths::utf8(staged), "--strip-components=1"},
               [](std::string_view) {}, &error) != 0) {
    log::warn("launcher", "tar could not unpack the update: {}", error);
    throw std::runtime_error(i18n::tr("The update is not a Venture release."));
  }
#endif
  if (!fs::is_regular_file(staged / "release-files.json", ec) || !fs::is_regular_file(staged / kLauncher, ec))
    throw std::runtime_error(i18n::tr("The update is not a Venture release."));
}
std::string process_id() {
#ifdef _WIN32
  return std::to_string(GetCurrentProcessId());
#else
  return std::to_string(getpid());
#endif
}
}  // namespace

void swap_folder(const fs::path &staged, const fs::path &root, std::string_view launcher) {
  const auto incoming = release_files(staged);
  // An executable in the archive is insufficient: only listed files are moved.
  if (std::ranges::find(incoming, launcher) == incoming.end())
    throw std::runtime_error(i18n::tr("The update is not a Venture release."));
  std::vector<std::string> outgoing;
  try {
    outgoing = release_files(root);
  } catch (...) {
  }
  // Every rename done, undone in reverse on failure: (from, to).
  std::vector<std::pair<fs::path, fs::path>> done;
  auto move = [&](const fs::path &from, const fs::path &to) {
    fs::rename(from, to);
    done.emplace_back(from, to);
  };
  try {
    const std::set<std::string> kept(incoming.begin(), incoming.end());
    for (const auto &name : outgoing) {
      const auto path = root / paths::from_utf8(name);
      std::error_code ec;
      if (!kept.contains(name) && fs::is_regular_file(path, ec)) {
        fs::remove(aside(path), ec);
        move(path, aside(path));
      }
    }
    std::vector<std::string> names = incoming;
    names.push_back("release-files.json");
    for (const auto &name : names) {
      const auto from = staged / paths::from_utf8(name), to = root / paths::from_utf8(name);
      if (!paths::within(root, to))
        throw std::runtime_error(i18n::tr("The update names a file outside Venture's folder."));
      std::error_code ec;
      fs::create_directories(to.parent_path());
      if (fs::exists(to, ec)) {
        fs::remove(aside(to), ec);
        move(to, aside(to));
      }
      move(from, to);
    }
  } catch (...) {
    for (auto it = done.rbegin(); it != done.rend(); ++it) {
      std::error_code ec;
      fs::rename(it->second, it->first, ec);
    }
    throw;
  }
}

void finish_folder_update(const fs::path &root) {
  std::error_code ec;
  if (!fs::is_regular_file(root / "release-files.json", ec)) return;
  std::vector<fs::path> old;
  // Only regular files named by the swap; links and junctions are never followed.
  for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
       !ec && it != end; it.increment(ec)) {
    // A link or junction (MSVC reports a junction as its own type) is not entered.
    if (it->path().filename() == game_cache::name || it->is_symlink(ec) ||
        it->symlink_status(ec).type() != it->status(ec).type()) {
      it.disable_recursion_pending();
      continue;
    }
    if (it->is_regular_file(ec) && paths::utf8(it->path().filename()).ends_with(kAside)) old.push_back(it->path());
  }
  std::size_t removed = 0;
  for (const auto &file : old) removed += fs::remove(file, ec) ? 1 : 0;
  if (removed) log::info("launcher", "Removed {} file(s) the last update replaced", removed);
  fs::remove_all(root / ".update", ec);
}

Restart apply(Method method, const fs::path &file, bool unattended, const std::string &launch) {
  if (!launch.empty() && !paths::safe_launch_target(launch))
    throw std::invalid_argument("Invalid shortcut update target.");
  auto restart = [&](const fs::path &program) -> Restart {
#if defined(__linux__) && !defined(__ANDROID__)
    // SteamOS (including Steam Frame) can terminate the shortcut's descendants
    // when its original process exits. Replace it in place after SDL shuts down.
    if (!launch.empty()) {
      return [program, launch] {
        execl(program.c_str(), program.c_str(), "--after-update", "0", "--launch", launch.c_str(),
              static_cast<char*>(nullptr));
        throw std::system_error(errno, std::generic_category(), "Could not restart Venture");
      };
    }
#endif
    std::vector<std::string> args{"--after-update", process_id()};
    if (!launch.empty()) args.insert(args.end(), {"--launch", launch});
    start_detached(program, args);
    return {};
  };
  if (method == Method::installer) {
    // /UPDATE: the installer waits for this launcher to quit, installs without its
    // pages and starts Venture again. An older release's installer shows its pages.
    std::vector<std::string> args;
    if (unattended) {
      args = {"/S", "/UPDATE"};
      if (!launch.empty()) args.push_back("/LAUNCH=" + launch);
    }
    start_detached(file, args);
    return {};
  }
  if (method == Method::folder) {
    const auto root = paths::executable().parent_path();
    const auto staged = root / ".update";
    extract_release(file, staged);
    swap_folder(staged, root, kLauncher);
    std::error_code ec;
    fs::remove_all(staged, ec);
    fs::remove(file, ec);
    // The new launcher waits for this one to quit before it starts.
    return restart(root / kLauncher);
  }
  if (method == Method::apk) {
#ifdef __ANDROID__
    launcher::headset::update_self(file);
    return {};
#endif
  }
  if (method != Method::appimage) throw std::runtime_error(i18n::tr("This copy of Venture updates from the release page."));
  const auto *image = environment::getenv("APPIMAGE");
  if (!image || !*image) throw std::runtime_error(i18n::tr("Could not find this AppImage."));
  const fs::path target = paths::from_utf8(image);
  // Same folder, then one rename: the running image stays mounted from the old file.
  auto staged = target.parent_path() / ("." + paths::utf8(target.filename()) + ".update");
  fs::copy_file(file, staged, fs::copy_options::overwrite_existing);
  fs::permissions(staged, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                              fs::perms::others_read | fs::perms::others_exec);
  fs::rename(staged, target);
  std::error_code ec;
  fs::remove(file, ec);
  return restart(target);
}
}  // namespace venture::launcher::update
