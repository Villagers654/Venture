#include "common/layoutlib_component.h"
#include "common/android/archive.h"
#include "common/digest.h"
#include "common/http/client.h"
#include "common/json.h"
#include "common/log.h"
#include <algorithm>
#include <cctype>
#include <fstream>

namespace venture::layoutlib_component {
namespace {
bool hex64(std::string_view text) {
  return text.size() == 64 && std::ranges::all_of(text, [](unsigned char c) { return std::isxdigit(c); });
}
std::string lower(std::string text) {
  std::ranges::transform(text, text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return text;
}
}  // namespace

std::optional<Manifest> manifest(const fs::path &bin) {
  std::error_code ec;
  const auto file = bin / "layoutlib.json";
  if (!fs::is_regular_file(file, ec)) return std::nullopt;
  try {
    const auto j = paths::read_json(file);
    Manifest m{str(j, "url"), lower(str(j, "sha256")), 0};
    if (const auto &size = field(j, "size"); size.is_number_unsigned()) m.size = size.get<std::uint64_t>();
    if (!hex64(m.sha256) || !m.size || !http::allowed_release(m.url)) return std::nullopt;
    return m;
  } catch (...) {
    return std::nullopt;
  }
}

fs::path folder(const fs::path &data, const Manifest &m) {
  return data / "components" / ("layoutlib-" + m.sha256.substr(0, 16));
}

fs::path find(const fs::path &bin, const fs::path &data) {
  std::error_code ec;
  if (const auto staged = bin / "layoutlib" / "layoutlib.jar"; fs::is_regular_file(staged, ec)) return staged;
  if (const auto m = manifest(bin))
    if (const auto jar = folder(data, *m) / "layoutlib" / "layoutlib.jar"; fs::is_regular_file(jar, ec)) return jar;
  return {};
}

void unpack(const fs::path &archive, const fs::path &target, std::stop_token stop) {
  const auto temporary = fs::path(target).concat(".unpacking");
  std::error_code ec;
  fs::remove_all(temporary, ec);
  fs::create_directories(temporary);
  {
    android::Archive zip(archive);
    for (const auto &entry : zip.entries()) {
      if (entry.name.empty() || entry.name.back() == '/') continue;
      const auto path = temporary / paths::from_utf8(entry.name);
      if (!paths::within(temporary, path))
        throw std::runtime_error("The 2D component archive names a file outside its folder.");
      fs::create_directories(path.parent_path());
      std::ofstream out(path, std::ios::binary | std::ios::trunc);
      if (!out) throw std::runtime_error("Could not write " + paths::utf8(path) + ".");
      zip.extract(entry, [&](std::span<const std::uint8_t> bytes) {
        out.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
      }, stop);
      if (!out) throw std::runtime_error("Could not write " + paths::utf8(path) + ". Is the disk full?");
    }
  }
  if (!fs::is_regular_file(temporary / "layoutlib" / "layoutlib.jar", ec))
    throw std::runtime_error("The 2D component archive has no layoutlib/layoutlib.jar.");
  fs::remove_all(target, ec);
  fs::rename(temporary, target);
}

fs::path ensure(const fs::path &bin, const fs::path &data, std::stop_token stop, const Progress &progress,
                const fs::path &local_archive) {
  if (auto jar = find(bin, data); !jar.empty()) return jar;
  const auto m = manifest(bin);
  if (!m) return {};
  const auto target = folder(data, *m);
  const auto download = data / "components" / ("layoutlib-" + m->sha256.substr(0, 16) + ".zip");
  // Setup may have the release archive beside it. Check a private copy
  // through the same digest and extraction path as an online download.
  if (!local_archive.empty() && fs::is_regular_file(local_archive) && fs::file_size(local_archive) == m->size) {
    fs::create_directories(download.parent_path());
    fs::copy_file(local_archive, download, fs::copy_options::overwrite_existing);
  } else {
    log::info("layoutlib", "Downloading the Android 2D component ({} MB) from {}", m->size >> 20, m->url);
    http::download_release(m->url, download, m->size, stop, [&](std::uint64_t done, std::uint64_t total) {
      if (progress) progress(done, total);
    });
  }
  {
    std::ifstream in(download, std::ios::binary);
    if (lower(digest::sha256(in)) != m->sha256) {
      in.close();
      std::error_code ec;
      fs::remove(download, ec);
      throw std::runtime_error("The downloaded Android 2D component did not match its checksum. Try again.");
    }
  }
  unpack(download, target, stop);
  std::error_code ec;
  fs::remove(download, ec);
  log::info("layoutlib", "The Android 2D component is installed in {}", paths::utf8(target));
  return target / "layoutlib" / "layoutlib.jar";
}

namespace {
bool package_name(std::string_view package) {
  return !package.empty() && package.size() < 256 && package.front() != '.' &&
         package.find("..") == std::string_view::npos &&
         std::ranges::all_of(package, [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '.'; });
}
fs::path needs_2d_file(const fs::path &data, std::string_view package) {
  return data / "components" / "android-2d-apps" / std::string(package);
}
// A type as HotSpot's messages write it ("int", "java.lang.String[]") as a descriptor.
std::string descriptor(std::string_view type) {
  std::string arrays;
  while (type.ends_with("[]")) {
    arrays += '[';
    type.remove_suffix(2);
  }
  static constexpr std::pair<std::string_view, char> base[] = {
      {"void", 'V'}, {"boolean", 'Z'}, {"byte", 'B'}, {"char", 'C'}, {"short", 'S'},
      {"int", 'I'},  {"long", 'J'},    {"float", 'F'}, {"double", 'D'}};
  for (const auto &[name, code] : base)
    if (type == name) return arrays + code;
  if (type.empty()) return {};
  std::string object(type);
  std::ranges::replace(object, '.', '/');
  return arrays + "L" + object + ";";
}
std::string_view trim(std::string_view s) {
  while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
  while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
  return s;
}
bool binary_name(std::string_view name) {
  return !name.empty() && std::ranges::all_of(name, [](unsigned char c) {
    return std::isalnum(c) || c == '_' || c == '$' || c == '.' || c == '/';
  });
}
std::string internal(std::string_view name) {
  std::string out(name);
  std::ranges::replace(out, '.', '/');
  return out;
}
// The class that declares the member, the class itself or a superclass on the
// 2D side; empty when the index does not list it.
std::string listed_member(const Index &index, std::string cls, const std::string &member) {
  const bool constructor = member.starts_with("<init>");
  for (int depth = 0; depth < 64 && !cls.empty(); ++depth) {
    if (index.entries.contains(cls + "." + member)) return cls + "." + member;
    if (constructor) return {};  // constructors are not inherited
    const auto parent = index.parents.find(cls);
    if (parent == index.parents.end()) return {};
    cls = parent->second;
  }
  return {};
}
}  // namespace

bool needs_2d(const fs::path &data, std::string_view package) {
  std::error_code ec;
  return package_name(package) && fs::is_regular_file(needs_2d_file(data, package), ec);
}

void mark_needs_2d(const fs::path &data, std::string_view package) {
  if (!package_name(package)) return;
  const auto file = needs_2d_file(data, package);
  std::error_code ec;
  fs::create_directories(file.parent_path(), ec);
  std::ofstream(file, std::ios::binary) << "Android 2D support\n";
}

std::optional<Index> read_index(const fs::path &file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return std::nullopt;
  Index index;
  for (std::string line; std::getline(in, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    // A member line has a dot ("C.<init>(...)V" has a '>' too); a superclass line has none.
    if (const auto at = line.find('>'); at != std::string::npos && line.find('.') == std::string::npos)
      index.parents.emplace(line.substr(0, at), line.substr(at + 1));
    else
      index.entries.insert(std::move(line));
  }
  return index;
}

std::string missing_2d_api(const Index &index, std::string_view kind, std::string_view message) {
  message = trim(message);
  if (kind == "java.lang.NoClassDefFoundError" || kind == "java.lang.ClassNotFoundException") {
    // The bare class name; "Could not initialize class X" and the like name a class that exists.
    if (!binary_name(message)) return {};
    auto cls = internal(message);
    return cls.starts_with("android/") && index.entries.contains(cls) ? cls : std::string{};
  }
  if (kind == "java.lang.NoSuchMethodError") {
    // 'void android.view.View.setFoo(int, java.lang.String)'. JNI's GetMethodID
    // names only the method, which does not say whose it is.
    if (message.size() < 2 || message.front() != '\'' || message.back() != '\'') return {};
    message = message.substr(1, message.size() - 2);
    const auto space = message.find(' '), open = message.find('(');
    if (space == std::string_view::npos || open == std::string_view::npos || open < space ||
        !message.ends_with(")"))
      return {};
    const auto qualified = message.substr(space + 1, open - space - 1);
    const auto dot = qualified.rfind('.');
    if (dot == std::string_view::npos || !binary_name(qualified.substr(0, dot))) return {};
    if (const auto name = qualified.substr(dot + 1); name != "<init>" && !binary_name(name)) return {};
    const auto cls = internal(qualified.substr(0, dot));
    std::string member = std::string(qualified.substr(dot + 1)) + "(";
    for (auto params = message.substr(open + 1, message.size() - open - 2); !trim(params).empty();) {
      const auto comma = params.find(',');
      const auto type = descriptor(trim(params.substr(0, comma)));
      if (type.empty()) return {};
      member += type;
      if (comma == std::string_view::npos) break;
      params.remove_prefix(comma + 1);
    }
    const auto result = descriptor(trim(message.substr(0, space)));
    if (result.empty()) return {};
    member += ")" + result;
    return cls.starts_with("android/") ? listed_member(index, cls, member) : std::string{};
  }
  if (kind == "java.lang.NoSuchFieldError") {
    // "Class android.x.Y does not have member field 'boolean name'"; a bare
    // field name does not say whose it is.
    constexpr std::string_view head = "Class ", middle = " does not have member field '";
    if (!message.starts_with(head) || !message.ends_with("'")) return {};
    const auto at = message.find(middle);
    if (at == std::string_view::npos) return {};
    const auto qualified = message.substr(head.size(), at - head.size());
    const auto field = message.substr(at + middle.size(), message.size() - at - middle.size() - 1);
    const auto space = field.rfind(' ');
    if (!binary_name(qualified) || space == std::string_view::npos) return {};
    const auto type = descriptor(trim(field.substr(0, space)));
    if (type.empty()) return {};
    const auto cls = internal(qualified);
    const auto member = std::string(field.substr(space + 1)) + ":" + type;
    return cls.starts_with("android/") ? listed_member(index, cls, member) : std::string{};
  }
  return {};
}
}  // namespace venture::layoutlib_component
