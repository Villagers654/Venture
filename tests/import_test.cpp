// Game import: APK manifests, adb output, source discovery, the import plan
// against Meta's catalog, and a whole import through the download queue.
#include "common/android/adb.h"
#include "common/android/apk_salvage.h"
#include "common/android/archive.h"
#include "common/android/manifest.h"
#include "common/digest.h"
#include "common/file_ops.h"
#include "common/layoutlib_component.h"
#include "common/download/manager.h"
#include "common/download/unity_bundle.h"
#include "common/library/import.h"
#include "common/library/library.h"
#include "common/library/mods.h"
#include "common/process.h"
#include "common/library/save_import.h"
#include "common/saves_migration.h"

#include <doctest/doctest.h>
#include <miniz.h>

#include <atomic>
#include <fstream>

#include "async_wait.h"

using namespace venture;
namespace {
struct Directory {
  fs::path root = fs::temp_directory_path() /
                  ("venture-import-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  Directory() { fs::create_directories(root); }
  ~Directory() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

// A compiled AndroidManifest.xml: <manifest package versionCode versionName>
// <application label/></manifest>. With `named` false the attribute names
// are empty and only the resource map identifies them, as in shrunk APKs.
// features: <uses-feature> names with android:required as 1 (true), 0 (false) or -1 (absent).
std::vector<std::uint8_t> axml(std::string package, std::uint32_t code, std::string version, std::string label,
                               bool named = true, std::vector<std::pair<std::string, int>> features = {}) {
  std::vector<std::string> strings{named ? "label" : "", named ? "versionCode" : "", named ? "versionName" : "",
                                   "package", "manifest", "application", package, version, label,
                                   "uses-feature", "name", "required"};
  for (auto &[feature, required] : features) strings.push_back(feature);
  const std::vector<std::uint32_t> ids{0x01010001, 0x0101021b, 0x0101021c};
  std::vector<std::uint8_t> out;
  auto u16 = [](std::vector<std::uint8_t> &v, std::uint32_t x) {
    v.push_back(std::uint8_t(x));
    v.push_back(std::uint8_t(x >> 8));
  };
  auto u32 = [&](std::vector<std::uint8_t> &v, std::uint32_t x) {
    u16(v, x & 0xffff);
    u16(v, x >> 16);
  };
  // String pool, UTF-16.
  std::vector<std::uint8_t> data;
  std::vector<std::uint32_t> offsets;
  for (auto &s : strings) {
    offsets.push_back(std::uint32_t(data.size()));
    u16(data, std::uint32_t(s.size()));
    for (char c : s) u16(data, std::uint8_t(c));
    u16(data, 0);
  }
  while (data.size() % 4) data.push_back(0);
  std::vector<std::uint8_t> pool;
  const std::uint32_t pool_header = 28, start = pool_header + std::uint32_t(offsets.size()) * 4;
  u16(pool, 1);
  u16(pool, pool_header);
  u32(pool, start + std::uint32_t(data.size()));
  u32(pool, std::uint32_t(strings.size()));
  u32(pool, 0);
  u32(pool, 0);  // UTF-16
  u32(pool, start);
  u32(pool, 0);
  for (auto o : offsets) u32(pool, o);
  pool.insert(pool.end(), data.begin(), data.end());
  std::vector<std::uint8_t> map;
  u16(map, 0x180);
  u16(map, 8);
  u32(map, 8 + std::uint32_t(ids.size()) * 4);
  for (auto id : ids) u32(map, id);
  struct Attr {
    std::uint32_t name, raw;
    std::uint8_t type;
    std::uint32_t data;
  };
  auto element = [&](std::uint32_t name, std::vector<Attr> attrs) {
    std::vector<std::uint8_t> e;
    u16(e, 0x102);
    u16(e, 16);
    u32(e, 16 + 20 + std::uint32_t(attrs.size()) * 20);
    u32(e, 1);
    u32(e, 0xffffffff);
    u32(e, 0xffffffff);
    u32(e, name);
    u16(e, 20);
    u16(e, 20);
    u16(e, std::uint32_t(attrs.size()));
    u16(e, 0);
    u16(e, 0);
    u16(e, 0);
    for (auto &a : attrs) {
      u32(e, 0xffffffff);
      u32(e, a.name);
      u32(e, a.raw);
      u16(e, 8);
      e.push_back(0);
      e.push_back(a.type);
      u32(e, a.data);
    }
    return e;
  };
  auto end = [&](std::uint32_t name) {
    std::vector<std::uint8_t> e;
    u16(e, 0x103);
    u16(e, 16);
    u32(e, 24);
    u32(e, 1);
    u32(e, 0xffffffff);
    u32(e, 0xffffffff);
    u32(e, name);
    return e;
  };
  auto manifest = element(4, {{3, 6, 3, 6}, {1, 0xffffffff, 0x10, code}, {2, 7, 3, 7}});
  auto application = element(5, {{0, 8, 3, 8}});
  std::vector<std::uint8_t> body;
  for (auto *part : {&pool, &map, &manifest, &application}) body.insert(body.end(), part->begin(), part->end());
  auto close_app = end(5), close_manifest = end(4);
  body.insert(body.end(), close_app.begin(), close_app.end());
  for (std::uint32_t i = 0; i < features.size(); ++i) {
    std::vector<Attr> attrs{{10, 12 + i, 3, 12 + i}};
    if (features[i].second >= 0) attrs.push_back({11, 0xffffffff, 0x12, features[i].second ? 0xffffffffu : 0u});
    auto open = element(9, attrs), close = end(9);
    body.insert(body.end(), open.begin(), open.end());
    body.insert(body.end(), close.begin(), close.end());
  }
  body.insert(body.end(), close_manifest.begin(), close_manifest.end());
  u16(out, 3);
  u16(out, 8);
  u32(out, 8 + std::uint32_t(body.size()));
  out.insert(out.end(), body.begin(), body.end());
  return out;
}
// A ZIP with the given members.
void zip(const fs::path &file, const std::vector<std::pair<std::string, std::string>> &members,
         mz_uint level = MZ_DEFAULT_COMPRESSION, mz_uint flags = 0) {
  fs::create_directories(file.parent_path());
  mz_zip_archive z{};
  REQUIRE(mz_zip_writer_init_file_v2(&z, paths::utf8(file).c_str(), 0, flags));
  for (auto &[name, content] : members)
    REQUIRE(mz_zip_writer_add_mem(&z, name.c_str(), content.data(), content.size(), level));
  REQUIRE(mz_zip_writer_finalize_archive(&z));
  REQUIRE(mz_zip_writer_end(&z));
}
std::string as_string(const std::vector<std::uint8_t> &v) { return {v.begin(), v.end()}; }
// An APK of `package`, padded so its size is distinctive.
void apk(const fs::path &file, const std::string &package, std::uint32_t code, std::size_t padding = 0) {
  zip(file, {{"AndroidManifest.xml", as_string(axml(package, code, "1.0", "Game"))},
             {"classes.dex", std::string(padding, 'd')}});
}
void write(const fs::path &file, const std::string &content) {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << content;
}
}  // namespace

TEST_CASE("APK manifests give package, version and label by name or by resource ID") {
  for (bool named : {true, false}) {
    auto m = android::parse_manifest(axml("com.example.game", 4321, "2.1.0", "Example Game", named));
    CHECK(m.package == "com.example.game");
    CHECK(m.version_code == 4321);
    CHECK(m.version_name == "2.1.0");
    CHECK(m.label == "Example Game");
  }
  auto truncated = axml("com.example.game", 1, "1", "x");
  truncated.resize(truncated.size() / 2);
  CHECK_THROWS(android::parse_manifest(truncated));
  CHECK_THROWS(android::parse_manifest(axml("../escape", 1, "1", "x")));
  std::vector<std::uint8_t> garbage(64, 0x41);
  CHECK_THROWS(android::parse_manifest(garbage));
}

TEST_CASE("APK manifests list the features they require") {
  auto m = android::parse_manifest(axml("com.example.game", 1, "1", "x", true,
      {{"oculus.software.handtracking", 1}, {"android.hardware.vr.headtracking", -1},
       {"com.oculus.feature.PASSTHROUGH", 0}}));
  // android:required defaults to true; required="false" features are optional.
  CHECK(m.required_features ==
        std::vector<std::string>{"oculus.software.handtracking", "android.hardware.vr.headtracking"});
  CHECK(android::parse_manifest(axml("com.example.game", 1, "1", "x")).required_features.empty());
}

TEST_CASE("resource tables resolve labels for an en-US device and the densest launcher image") {
  std::vector<std::uint8_t> out;
  auto u16 = [](std::vector<std::uint8_t> &v, std::uint32_t x) {
    v.push_back(std::uint8_t(x));
    v.push_back(std::uint8_t(x >> 8));
  };
  auto u32 = [&](std::vector<std::uint8_t> &v, std::uint32_t x) {
    u16(v, x & 0xffff);
    u16(v, x >> 16);
  };
  // Global value pool, UTF-8.
  const std::vector<std::string> strings{"Default", "English", "French", "res/a.png", "res/b.png", "res/c.xml"};
  std::vector<std::uint8_t> data, pool;
  std::vector<std::uint32_t> offsets;
  for (auto &s : strings) {
    offsets.push_back(std::uint32_t(data.size()));
    data.push_back(std::uint8_t(s.size()));
    data.push_back(std::uint8_t(s.size()));
    data.insert(data.end(), s.begin(), s.end());
    data.push_back(0);
  }
  while (data.size() % 4) data.push_back(0);
  const std::uint32_t start = 28 + std::uint32_t(offsets.size()) * 4;
  u16(pool, 1);
  u16(pool, 28);
  u32(pool, start + std::uint32_t(data.size()));
  u32(pool, std::uint32_t(strings.size()));
  u32(pool, 0);
  u32(pool, 0x100);  // UTF-8
  u32(pool, start);
  u32(pool, 0);
  for (auto o : offsets) u32(pool, o);
  pool.insert(pool.end(), data.begin(), data.end());
  // A ResTable_type chunk: entry index -> (value type, data), for one configuration.
  auto type = [&](std::uint8_t id, const char *language, std::uint16_t density,
                  std::vector<std::pair<std::uint8_t, std::uint32_t>> values) {
    std::vector<std::uint8_t> t;
    const std::uint32_t header = 20 + 64, entries = header + std::uint32_t(values.size()) * 4;
    u16(t, 0x201);
    u16(t, header);
    u32(t, entries + std::uint32_t(values.size()) * 16);
    t.push_back(id);
    t.push_back(0);
    u16(t, 0);
    u32(t, std::uint32_t(values.size()));
    u32(t, entries);
    std::vector<std::uint8_t> config(64, 0);
    config[0] = 64;
    if (language) config[8] = std::uint8_t(language[0]), config[9] = std::uint8_t(language[1]);
    config[14] = std::uint8_t(density), config[15] = std::uint8_t(density >> 8);
    t.insert(t.end(), config.begin(), config.end());
    for (std::size_t i = 0; i < values.size(); ++i) u32(t, std::uint32_t(i * 16));
    for (auto [kind, value] : values) {
      u16(t, 8);
      u16(t, 0);
      u32(t, 0);
      u16(t, 8);
      t.push_back(0);
      t.push_back(kind);
      u32(t, value);
    }
    return t;
  };
  constexpr std::uint8_t ref = 0x01, str = 0x03;
  std::vector<std::uint8_t> package;
  for (auto &chunk : {type(1, nullptr, 0, {{str, 0}, {ref, 0x7f010000}}), type(1, "fr", 0, {{str, 2}}),
                      type(1, "en", 0, {{str, 1}}), type(2, nullptr, 160, {{str, 3}}),
                      type(2, nullptr, 0xfffe, {{str, 5}}), type(2, nullptr, 640, {{str, 4}})})
    package.insert(package.end(), chunk.begin(), chunk.end());
  std::vector<std::uint8_t> head;
  u16(head, 0x200);
  u16(head, 288);
  u32(head, 288 + std::uint32_t(package.size()));
  u32(head, 0x7f);
  head.resize(288, 0);
  u16(out, 2);
  u16(out, 12);
  u32(out, 12 + std::uint32_t(pool.size() + head.size() + package.size()));
  u32(out, 1);
  out.insert(out.end(), pool.begin(), pool.end());
  out.insert(out.end(), head.begin(), head.end());
  out.insert(out.end(), package.begin(), package.end());

  CHECK(android::resource_string(out, 0x7f010000) == "English");
  CHECK(android::resource_string(out, 0x7f010001) == "English");  // through a reference
  CHECK(android::resource_file(out, 0x7f020000) == "res/b.png");   // xxxhdpi over mdpi; never the anydpi XML
  CHECK(android::resource_string(out, 0x7f010005).empty());
  CHECK(android::resource_string(out, 0x01010001).empty());
  CHECK(android::resource_file(out, 0x7f010000).empty());  // a string, not an image
  auto truncated = out;
  truncated.resize(out.size() - 20);
  CHECK_THROWS(android::resource_string(truncated, 0x7f010000));
}

TEST_CASE("an APK the file server stops sending is rebuilt only when what arrived runs") {
  // CubeyTube 2 on Meta's storage: every request past 20 MB fails, inside the x86 Unity library,
  // so the ARM game, its data and the signer of another build make a complete APK.
  const auto root = fs::temp_directory_path() / "venture-apk-salvage";
  fs::remove_all(root);
  fs::create_directories(root);
  struct Cleanup { fs::path p; ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); } } cleanup{root};
  std::string noise(300000, '\0');
  std::uint32_t seed = 12345;
  for (auto &c : noise) c = char((seed = seed * 1103515245u + 12345u) >> 24);
  const auto full = root / "game.apk";
  // Written by hand like a 2016 build tool: sizes in each local header, no data descriptors.
  const auto stored_zip = [](const fs::path &file, const std::vector<std::pair<std::string, std::string>> &members) {
    std::string out, directory;
    const auto put16 = [](std::string &o, std::uint32_t v) { o += char(v & 0xff); o += char(v >> 8 & 0xff); };
    const auto put32 = [&](std::string &o, std::uint32_t v) { put16(o, v & 0xffff); put16(o, v >> 16); };
    for (const auto &[name, data] : members) {
      const auto crc = std::uint32_t(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char *>(data.data()), data.size()));
      const auto offset = std::uint32_t(out.size());
      put32(out, 0x04034b50); put16(out, 10); put16(out, 0); put16(out, 0); put16(out, 0); put16(out, 0x21);
      put32(out, crc); put32(out, std::uint32_t(data.size())); put32(out, std::uint32_t(data.size()));
      put16(out, std::uint32_t(name.size())); put16(out, 0); out += name; out += data;
      put32(directory, 0x02014b50); put16(directory, 10); put16(directory, 10); put16(directory, 0); put16(directory, 0);
      put16(directory, 0); put16(directory, 0x21); put32(directory, crc); put32(directory, std::uint32_t(data.size()));
      put32(directory, std::uint32_t(data.size())); put16(directory, std::uint32_t(name.size())); put16(directory, 0);
      put16(directory, 0); put16(directory, 0); put16(directory, 0); put32(directory, 0); put32(directory, offset);
      directory += name;
    }
    const auto at = std::uint32_t(out.size());
    out += directory;
    put32(out, 0x06054b50); put16(out, 0); put16(out, 0); put16(out, std::uint32_t(members.size()));
    put16(out, std::uint32_t(members.size())); put32(out, std::uint32_t(directory.size())); put32(out, at); put16(out, 0);
    std::ofstream(file, std::ios::binary) << out;
  };
  stored_zip(full, {{"AndroidManifest.xml", as_string(axml("com.example.cut", 2, "2", "Cut"))},
             {"classes.dex", std::string(5000, 'd')},
             {"assets/bin/Data/level0", noise.substr(0, 100000)},
             {"lib/armeabi-v7a/libgame.so", std::string(20000, 'a')},
             {"lib/x86/libgame.so", noise},
             {"META-INF/CERT.RSA", "signer"}});
  std::string bytes;
  {
    std::ifstream in(full, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), {});
  }
  const auto x86 = bytes.find("lib/x86/libgame.so");
  REQUIRE(x86 != bytes.npos);
  const auto cut = [&](std::size_t at) {
    write(root / "game.apk.part", bytes.substr(0, at));
    return root / "game.apk.part";
  };
  const std::vector<android::Member> signer{{"META-INF/CERT.RSA", {'o', 't', 'h', 'e', 'r'}}};
  const auto salvage = android::salvage_truncated_apk(cut(x86 + 100000), bytes.size(), root / "rebuilt.apk", signer);
  INFO(salvage.reason);
  REQUIRE(salvage.ok);
  CHECK(salvage.lost == "lib/x86/libgame.so");
  CHECK(salvage.members == 5);
  CHECK(salvage.size == fs::file_size(root / "rebuilt.apk"));
  android::Archive rebuilt(root / "rebuilt.apk");
  CHECK(rebuilt.find("lib/x86/libgame.so") == nullptr);
  REQUIRE(rebuilt.find("assets/bin/Data/level0"));
  CHECK(as_string(rebuilt.read(*rebuilt.find("assets/bin/Data/level0"))) == noise.substr(0, 100000));
  CHECK(as_string(rebuilt.read(*rebuilt.find("classes.dex"))) == std::string(5000, 'd'));
  CHECK(as_string(rebuilt.read(*rebuilt.find("META-INF/CERT.RSA"))) == "other");
  CHECK(android::signing_members(root / "rebuilt.apk").size() == 1);
  // Stopped inside the game's own data: refused.
  const auto data = bytes.find("assets/bin/Data/level0");
  const auto refused = android::salvage_truncated_apk(cut(data + 50000), bytes.size(), root / "no.apk", signer);
  CHECK_FALSE(refused.ok);
  CHECK(refused.reason.find("assets/bin/Data/level0") != std::string::npos);
  // A whole file is not partial.
  CHECK_FALSE(android::salvage_truncated_apk(full, bytes.size(), root / "no.apk").ok);
  // Another build's signer, read by ranges from its end record and central directory.
  int fetches = 0;
  const auto remote = android::signing_members(bytes.size(), [&](std::uint64_t offset, std::uint64_t length) {
    ++fetches;
    REQUIRE(offset + length <= bytes.size());
    return bytes.substr(std::size_t(offset), std::size_t(length));
  });
  REQUIRE(remote.size() == 1);
  CHECK(remote[0].name == "META-INF/CERT.RSA");
  CHECK(as_string(remote[0].data) == "signer");
  CHECK(fetches == 4);
}
TEST_CASE("APKs and archives are read through miniz from files and memory") {
  Directory d;
  apk(d.root / "game.apk", "com.example.game", 7, 100);
  auto m = android::read_apk(d.root / "game.apk");
  CHECK(m.package == "com.example.game");
  CHECK(m.version_code == 7);
  CHECK(android::is_archive(d.root / "game.apk"));
  write(d.root / "not.zip", "plain text");
  CHECK_FALSE(android::is_archive(d.root / "not.zip"));
  CHECK_THROWS(android::read_apk(d.root / "not.zip"));
  android::Archive archive(d.root / "game.apk");
  const auto *dex = archive.find("classes.dex");
  REQUIRE(dex);
  std::string streamed;
  archive.extract(*dex, [&](auto chunk) { streamed.append(chunk.begin(), chunk.end()); });
  CHECK(streamed == std::string(100, 'd'));
  std::stop_source stop;
  stop.request_stop();
  CHECK_THROWS(archive.extract(*dex, [](auto) {}, stop.get_token()));
}

TEST_CASE("a folder import ignores APKs inside the game's cache") {
  Directory d;
  apk(d.root / "game.apk", "com.example.game", 7);
  fs::create_directories(d.root / ".venture-cache");
  apk(d.root / ".venture-cache/previous.apk", "com.example.older", 1);
  const auto found = import::open_local(d.root);
  REQUIRE(found.size() == 1);
  CHECK(found.front()->manifest.package == "com.example.game");
}

TEST_CASE("loose import streams small and resumed expansion files and detects a changed size") {
  Directory d;
  const auto game = d.root / "game.apk";
  const auto expansion = d.root / "main.7.com.example.game.obb";
  apk(game, "com.example.game", 7);
  for (const std::size_t size : {0u, 13u, (1u << 20) - 1, 1u << 20, (1u << 20) + 27}) {
    CAPTURE(size);
    std::string contents(size, 'a');
    if (size) contents.back() = 'b';
    write(expansion, contents);
    auto found = import::open_local(game);
    REQUIRE(found.size() == 1);
    const auto &source = *found.front();
    REQUIRE(source.data.size() == 1);
    const auto &file = source.data.front();
    const auto read = [&](std::uint64_t offset) {
      std::string out;
      source.read(file, [&](auto bytes) { out.append(bytes.begin(), bytes.end()); }, {}, offset);
      return out;
    };
    CHECK(read(0) == contents);
    if (size >= android::adb::kPullBlock)
      CHECK(read(android::adb::kPullBlock) == contents.substr(android::adb::kPullBlock));
    std::stop_source stop;
    stop.request_stop();
    CHECK_THROWS(source.read(file, [](auto) {}, stop.get_token()));
    if (size > (1u << 20)) {
      std::stop_source pause;
      std::size_t received = 0;
      CHECK_THROWS(source.read(file, [&](auto chunk) {
        received += chunk.size();
        pause.request_stop();
      }, pause.get_token()));
      CHECK(received == (1u << 20));
    }
    write(expansion, contents + "extra");
    CHECK_THROWS(read(0));
    if (size) {
      contents.pop_back();
      write(expansion, contents);
      CHECK_THROWS(read(0));
    }
  }
}

namespace {
// Documents as a system picker hands them out (Android's SAF): addresses
// ("doc://<name>"), each read through a path the host gives for it. Here the
// addresses name files in a folder; a picked "doc://tree/<dir>" lists a folder.
class FakeDocuments final : public import::Documents {
public:
  explicit FakeDocuments(fs::path root) : root_(std::move(root)) {}
  mutable int opened = 0;
  bool handles(std::string_view picked) const override { return picked.starts_with("doc://"); }
  Listing list(const std::vector<std::string> &picks, std::stop_token) const override {
    Listing out;
    for (const auto &pick : picks) {
      const auto name = pick.substr(6);
      if (name.starts_with("tree/")) {
        const auto dir = root_ / paths::from_utf8(name.substr(5));
        out.root = paths::utf8(dir.filename());
        for (auto &e : fs::recursive_directory_iterator(dir))
          if (e.is_regular_file()) {
            auto relative = paths::utf8(e.path().lexically_relative(dir));
            auto address = "doc://" + paths::utf8(e.path().lexically_relative(root_));
            std::ranges::replace(relative, '\\', '/');
            std::ranges::replace(address, '\\', '/');
            out.files.push_back({relative, e.file_size(), address});
          }
      } else {
        out.files.push_back({name, fs::file_size(root_ / name), pick});
      }
    }
    return out;
  }
  std::shared_ptr<const fs::path> open(std::string_view uri) const override {
    ++opened;
    return std::make_shared<const fs::path>(root_ / paths::from_utf8(std::string(uri.substr(6))));
  }

private:
  fs::path root_;
};
}  // namespace

TEST_CASE("picked documents import like files: an APK with its expansion file, a folder, a ZIP") {
  Directory d;
  apk(d.root / "game.apk", "com.example.game", 12, 10);
  write(d.root / "main.12.com.example.game.obb", "obbdata");
  write(d.root / "notes.txt", "unrelated");
  const auto docs = std::make_shared<FakeDocuments>(d.root);
  import::set_documents(docs);
  struct Reset {
    ~Reset() { import::set_documents(nullptr); }
  } reset;

  // The APK and its expansion file picked together are one pick.
  auto found = import::open_local(paths::from_utf8("doc://game.apk\ndoc://main.12.com.example.game.obb"));
  REQUIRE(found.size() == 1);
  auto &source = *found.front();
  CHECK(source.manifest.package == "com.example.game");
  CHECK(source.apk.location == "doc://game.apk");
  REQUIRE(source.data.size() == 1);
  CHECK(source.data.front().name == "main.12.com.example.game.obb");
  CHECK(source.data.front().location == "doc://main.12.com.example.game.obb");
  CHECK(source.describe() == "game.apk");
  std::string obb;
  source.read(source.data.front(), [&](auto chunk) { obb.append(chunk.begin(), chunk.end()); }, {});
  CHECK(obb == "obbdata");
  // An interrupted import reopens the same pick.
  auto again = import::reopen(source.spec(), "com.example.game", {});
  CHECK(again->data.size() == 1);

  // A picked folder named after the package: its loose expansion files.
  fs::create_directories(d.root / "com.example.game");
  apk(d.root / "com.example.game" / "base.apk", "com.example.game", 12, 10);
  write(d.root / "com.example.game" / "patch.12.com.example.game.obb", "patch");
  found = import::open_local(paths::from_utf8("doc://tree/com.example.game"));
  REQUIRE(found.size() == 1);
  CHECK(found.front()->describe() == "com.example.game");
  REQUIRE(found.front()->data.size() == 1);
  CHECK(found.front()->data.front().location == "doc://com.example.game/patch.12.com.example.game.obb");

  // A ZIP picked alone: the apps in it.
  zip(d.root / "bundle.zip", {{"game.apk", paths::read(d.root / "game.apk")},
                              {"com.example.game/main.12.com.example.game.obb", "zipped"}});
  found = import::open_local(paths::from_utf8("doc://bundle.zip"));
  REQUIRE(found.size() == 1);
  CHECK(found.front()->describe() == "bundle.zip");
  REQUIRE(found.front()->data.size() == 1);
  std::string zipped;
  found.front()->read(found.front()->data.front(), [&](auto chunk) { zipped.append(chunk.begin(), chunk.end()); }, {});
  CHECK(zipped == "zipped");

  // Nothing importable picked.
  CHECK_THROWS_WITH(import::open_local(paths::from_utf8("doc://notes.txt\ndoc://main.12.com.example.game.obb")),
                    doctest::Contains("No Android app"));
}

namespace {
Json catalog_binary(std::uint64_t apk_size) {
  return Json{{"id", "456789"},
              {"binary_application", {{"id", "123456"}}},
              {"package_name", "com.example.game"},
              {"version", "1.2"},
              {"version_code", 12},
              {"size", apk_size},
              {"obb_binary", {{"id", "111110"}, {"file_name", "main.12.com.example.game.obb"}, {"size", 7}}},
              {"asset_files",
               {{"nodes",
                 Json::array({Json{{"id", "111111"}, {"file_name", "required.dat"}, {"size", 2}, {"is_required", true}},
                              Json{{"id", "222222"}, {"file_name", "voice_fr.pak"}, {"size", 3}, {"is_required", false}},
                              Json{{"id", "333333"}, {"file_name", "optional.dat"}, {"size", 4}, {"is_required", false}}})},
                {"count", 3}}}};
}
// A source as a headset presents it: saves, and a checksum computed on its
// side (here, optionally wrong).
class Headset final : public import::Source {
public:
  Headset(std::unique_ptr<import::Source> inner, std::vector<import::SourceFile> with_saves, bool damaged)
      : inner_(std::move(inner)), damaged_(damaged) {
    manifest = inner_->manifest;
    apk = inner_->apk;
    data = inner_->data;
    saves = std::move(with_saves);
  }
  std::string spec() const override { return inner_->spec(); }
  std::string describe() const override { return "headset"; }
  std::optional<std::string> sha256(const import::SourceFile &file, std::stop_token) const override {
    if (damaged_) return std::string(64, '0');
    return digest::sha256(std::span(reinterpret_cast<const std::uint8_t *>(paths::read(file.location).data()),
                                    file.size));
  }

protected:
  void read_from(const import::SourceFile &file, std::uint64_t offset,
                 const std::function<void(std::span<const std::uint8_t>)> &sink,
                 std::stop_token stop) const override {
    inner_->read(file, sink, stop, offset);
  }

private:
  std::unique_ptr<import::Source> inner_;
  bool damaged_;
};
}  // namespace

TEST_CASE("an import job installs the source's files, completes them from an owned build, and resumes") {
  Directory d;
  const auto games = d.root / "games", from = d.root / "from";
  apk(from / "game.apk", "com.example.game", 12, 50);
  const auto apk_size = fs::file_size(from / "game.apk");
  write(from / "com.example.game" / "main.12.com.example.game.obb", "obbdata");
  write(from / "com.example.game" / "save_cache.bin", "local");
  std::atomic<int> downloads{0};
  bool owned = true, headset = false, damaged = false;
  std::int64_t version = 12;
  write(from / "Android" / "files" / "save.dat", "save");
  auto queries = [&](std::string_view url, const http::Fields &fields) -> Json {
    std::map<std::string, std::string> f(fields.begin(), fields.end());
    if (http::parse_url(url).path == "/authenticate_application") return Json{{"access_token", "fixture-app-token"}};
    if (f["doc_id"] == "4850747515044496")
      return Json{{"data",
                   {{"viewer",
                     {{"user",
                       {{"id", "777777"},
                        {"active_entitlements",
                         {{"nodes", owned ? Json::array({Json{{"item", {{"id", "123456"}, {"platform", "ANDROID_6DOF"}}}}})
                                          : Json::array()},
                          {"page_info", {{"has_next_page", false}}}}}}}}}}}};
    if (f["doc_id"] == "6549406941839522")
      return Json{{"data",
                   {{"item",
                     {{"id", "123456"}, {"platform", "ANDROID_6DOF"}, {"latest_supported_binary", {{"id", "456789"}}}}}}}};
    if (f["doc_id"] == "2885322071572384")
      return Json{{"data",
                   {{"node",
                     {{"primary_binaries",
                       {{"nodes", Json::array({Json{{"id", "456789"}, {"version_code", version}, {"platform", "ANDROID_6DOF"}}})}}}}}}}};
    auto binary = catalog_binary(apk_size);
    binary["version_code"] = version;  // the build Meta lists now
    return Json{{"data", {{"node", binary}}}};
  };
  download::Manager::Services services{
      queries,
      {},
      [&](std::string, const fs::path &path, uint64_t size, std::stop_token, const http::Progress &progress) {
        ++downloads;
        paths::atomic_write(path, std::string(size, 'M'));
        progress(size, size);
      },
      [&](std::string_view spec, std::string_view package, std::stop_token stop) -> std::unique_ptr<import::Source> {
        auto source = import::reopen(spec, package, {}, stop);
        if (!headset) return source;
        const auto save = from / "Android" / "files" / "save.dat";
        return std::make_unique<Headset>(
            std::move(source),
            std::vector<import::SourceFile>{{"files/save.dat", fs::file_size(save), paths::utf8(save)},
                                            // A cache the headset dropped while it was listed.
                                            {"files/cache.store", 4, paths::utf8(save) + ".gone"}},
            damaged);
      }};
  download::Manager manager(d.root / "state", [] {}, services);
  manager.set_account("0123456789ab");
  auto spec = import::open_local(from / "game.apk").front()->spec();
  manager.enqueue_import("123456", "Game", games, "fixture", "0123456789ab", spec, "com.example.game");
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  auto job = manager.snapshot().front();
  INFO("error: ", job.error);
  REQUIRE(job.state == download::State::complete);
  CHECK(downloads == 1);  // only required.dat, which the source lacks
  auto installs = library::scan(games);
  REQUIRE(installs.size() == 1);
  CHECK(installs[0].complete);
  CHECK(installs[0].plan.launcher_format);
  const auto dir = installs[0].directory;
  CHECK(fs::file_size(dir / "com.example.game.apk") == apk_size);
  CHECK(paths::read(dir / "main.12.com.example.game.obb") == "obbdata");
  CHECK(paths::read(dir / "save_cache.bin") == "local");
  for (auto &f : installs[0].plan.files) {
    if (f.name == "main.12.com.example.game.obb")
      CHECK(f.sha256 == digest::sha256(std::span(reinterpret_cast<const std::uint8_t *>("obbdata"), 7)));
    if (f.name == "required.dat") CHECK(f.sha256.empty());
  }
  CHECK(std::ranges::any_of(installs[0].plan.files, [](auto &f) { return f.name == "save_cache.bin" && f.id.empty(); }));
  // A version Meta does not list installs the source's files alone.
  version = 13;
  downloads = 0;
  manager.enqueue_import("123456", "Game", d.root / "games2", "fixture", "0123456789ab", spec, "com.example.game");
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  job = manager.snapshot().front();
  INFO("error: ", job.error);
  CHECK(job.state == download::State::complete);
  CHECK(downloads == 0);
  auto other = library::scan(d.root / "games2");
  REQUIRE(other.size() == 1);
  CHECK(other[0].complete);
  CHECK(other[0].plan.local);
  CHECK(other[0].plan.app_id == "123456");
  CHECK(other[0].plan.binary_id.empty());
  CHECK(paths::read(other[0].directory / "main.12.com.example.game.obb") == "obbdata");
  CHECK(fs::file_size(other[0].directory / "com.example.game.apk") == apk_size);
  CHECK(std::ranges::all_of(other[0].plan.files, [](auto &f) { return f.sha256.size() == 64; }));
  // An interrupted copy continues from its last whole block: the kept block
  // (here deliberately unlike the source) stays, the rest is read from there.
  version = 12;
  const auto block = android::adb::kPullBlock;
  write(from / "com.example.game" / "save_cache.bin", std::string(block + 5, 'b'));
  const auto resumed = paths::game_dir(d.root / "games4", "com.example.game", "12");
  write(resumed / "save_cache.bin.part", std::string(block, 'a') + "XYZ");
  manager.enqueue_import("123456", "Game", d.root / "games4", "fixture", "0123456789ab", spec, "com.example.game");
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  CHECK(manager.snapshot().front().state == download::State::complete);
  CHECK(paths::read(resumed / "save_cache.bin") == std::string(block, 'a') + "bbbbb");
  // From a headset: copies are checked against its checksums, and saves land
  // in the owning account's storage for the game unless it already has some.
  headset = true;
  const auto saves = account_data_dir(d.root / "state", "0123456789ab", "com.example.game") / "external-data";
  manager.enqueue_import("123456", "Game", d.root / "games5", "fixture", "0123456789ab", spec, "com.example.game");
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  job = manager.snapshot().front();
  INFO("error: ", job.error);
  CHECK(job.state == download::State::complete);
  CHECK(paths::read(saves / "files" / "save.dat") == "save");
  CHECK_FALSE(fs::exists(saves / "files" / "cache.store"));
  CHECK_FALSE(job.saves_kept);
  CHECK_FALSE(fs::exists(paths::utf8(saves) + ".import"));
  write(from / "Android" / "files" / "save.dat", "newer");
  manager.enqueue_import("123456", "Game", d.root / "games6", "fixture", "0123456789ab", spec, "com.example.game");
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  CHECK(manager.snapshot().front().state == download::State::complete);
  CHECK(manager.snapshot().front().saves_kept);
  CHECK(paths::read(saves / "files" / "save.dat") == "save");
  damaged = true;
  manager.enqueue_import("123456", "Game", d.root / "games7", "fixture", "0123456789ab", spec, "com.example.game");
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  job = manager.snapshot().front();
  CHECK(job.state == download::State::failed);
  CHECK(job.error.find("arrived damaged") != std::string::npos);
  CHECK_FALSE(fs::exists(paths::game_dir(d.root / "games7", "com.example.game", "12") / "com.example.game.apk"));
  headset = damaged = false;
  // Without ownership the source's files install as they are.
  version = 12;
  owned = false;
  downloads = 0;
  manager.enqueue_import("123456", "Game", d.root / "games3", "fixture", "0123456789ab", spec, "com.example.game");
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  job = manager.snapshot().front();
  INFO("error: ", job.error);
  CHECK(job.state == download::State::complete);
  CHECK(downloads == 0);
  REQUIRE(library::scan(d.root / "games3").size() == 1);
  CHECK(library::scan(d.root / "games3")[0].plan.local);
  // Nor is an account needed: a local import is keyed by its package, shows
  // whichever account is active, and keeps headset saves in local storage.
  headset = true;
  manager.set_account("");
  manager.enqueue_import("com.example.game", "com.example.game", d.root / "games8", "", "local", spec,
                         "com.example.game");
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  const auto jobs = manager.snapshot();
  auto local = std::ranges::find(jobs, std::string("local"), &download::Job::account);
  REQUIRE(local != jobs.end());
  INFO("error: ", local->error);
  CHECK(local->state == download::State::complete);
  auto installed = library::scan(d.root / "games8");
  REQUIRE(installed.size() == 1);
  CHECK(installed[0].complete);
  CHECK(installed[0].plan.app_id == "com.example.game");
  CHECK(paths::read(account_data_dir(d.root / "state", "local", "com.example.game") / "external-data" / "files" /
                    "save.dat") == "newer");
  // Store downloads still need an account and a sign-in.
  CHECK_THROWS(manager.enqueue("123456", "Game", d.root / "games9", "", "local"));
  CHECK_THROWS(manager.enqueue("123456", "Game", d.root / "games9", "", "0123456789ab"));
  CHECK_THROWS(manager.enqueue_import("com.other", "Game", d.root / "games9", "", "local", spec, "com.example.game"));
  // A Unity bundle shorter than its header says fails the import by name; a
  // whole one imports.
  headset = false;
  auto bundle = [](std::uint64_t whole, std::size_t length) {
    std::string bytes("UnityFS\0\0\0\0\x08" "5.x.x\0" "2022.3.45f1\0", 30);
    for (int shift = 56; shift >= 0; shift -= 8) bytes += char(whole >> shift & 0xff);
    bytes.resize(length, 'B');
    return bytes;
  };
  write(from / "com.example.game" / "scenes.bundle", bundle(4096, 1000));
  CHECK(download::unity_bundle_size(from / "com.example.game" / "scenes.bundle") == 4096);
  CHECK_FALSE(download::unity_bundle_size(from / "com.example.game" / "save_cache.bin"));
  manager.enqueue_import("com.example.game", "com.example.game", d.root / "games10", "", "local", spec,
                         "com.example.game");
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  job = manager.snapshot().front();
  CHECK(job.state == download::State::failed);
  CHECK(job.error.find("scenes.bundle is damaged") != std::string::npos);
  write(from / "com.example.game" / "scenes.bundle", bundle(4096, 4096));
  manager.enqueue_import("com.example.game", "com.example.game", d.root / "games11", "", "local", spec,
                         "com.example.game");
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  job = manager.snapshot().front();
  INFO("error: ", job.error);
  CHECK(job.state == download::State::complete);
}

TEST_CASE("a partly downloaded install names the files that make it so") {
  Directory d;
  meta::Plan plan;
  plan.files = {{{}, "game.apk", {}, "apk", 3}, {{}, "main.obb", {}, "obb", 4}, {{}, "data.bin", {}, "asset", 5},
                {{}, "gone.bin", {}, "asset", 6}, {{}, "extra.bin", {}, "asset", 7}};
  plan.files[4].required = false;  // not a base file: never reported
  auto write = [&](const char *name, std::size_t n) { std::ofstream(d.root / name, std::ios::binary) << std::string(n, 'x'); };
  write("game.apk", 2);  // changed after install
  write("main.obb", 2);  // replaced by the player: named apart, never a problem
  write("data.bin.part", 1);
  CHECK(library::install_problems(d.root, plan) ==
        std::vector<std::string>{"game.apk has 2 bytes, the manifest says 3",
                                 "data.bin is still downloading (1 of 5 bytes)", "gone.bin is missing"});
  CHECK(library::replaced_files(d.root, plan) ==
        std::vector<std::string>{"main.obb was replaced (2 bytes; the store's file has 4)"});
  write("game.apk", 3);
  write("main.obb", 4);
  write("data.bin", 5);
  write("gone.bin", 6);
  CHECK(library::install_problems(d.root, plan).empty());
}
TEST_CASE("RE4-style loose PAKs appear inside the main expansion and leave the source intact") {
  Directory d;
  const auto install = d.root / "install", folder = d.root / "mods", view = d.root / "view";
  const std::string main = "main.203.com.Armature.VR4.obb", patch = "patch.203.com.Armature.VR4.obb";
  const std::array<std::string, 3> names{main, patch, "voices.pak"};
  const std::string root = "VR4/Content/Paks/";
  const std::string mods = root + "~mods/";
  zip(install / main, {{root + "VR4-Android_ASTC.pak", "original"}, {"Engine/Content/Paks/engine.pak", "engine"},
                       {"VR4/other.bin", "other"}}, MZ_NO_COMPRESSION);
  zip(install / patch, {{root + "patch.pak", "patch"}});
  write(install / "voices.pak", "old");
  const auto original = paths::read(install / main);
  sync_obb_view(install, view, names);
  write(folder / "UI_P.pak", "first");
  write(folder / "~mods" / "gun.PAK", "second");
  write(folder / "voices.pak", "language");
  write(folder / "optional" / "disabled.pak", "disabled");
  write(folder / "empty.pak", "");
  write(folder / "notes.txt", "not a mod");
  sync_obb_view(install, view, names, folder);

  const auto launch = view / main;
  CHECK_FALSE(fs::equivalent(install / main, launch));
  CHECK(paths::read(install / main) == original);
  CHECK(paths::read(view / patch) == paths::read(install / patch));
  CHECK(paths::read(view / "voices.pak") == "language");
  CHECK_FALSE(fs::exists(view / "UI_P.pak"));
  const auto check = [&](std::string_view member, std::string_view value) {
    android::Archive archive(launch);
    const auto *entry = archive.find(member);
    REQUIRE(entry);
    CHECK(as_string(archive.read(*entry)) == value);
  };
  check(root + "VR4-Android_ASTC.pak", "original");
  check("VR4/other.bin", "other");
  check(mods + "UI_P.pak", "first");
  check(mods + "gun.pak", "second");
  CHECK(android::Archive(launch).entries().size() == 5);
  // A streaming game reads the PAK at its offset inside the OBB.
  mz_zip_archive reader{};
  REQUIRE(mz_zip_reader_init_file(&reader, paths::utf8(launch).c_str(), 0));
  mz_zip_archive_file_stat info{};
  CHECK(mz_zip_reader_file_stat(&reader, mz_zip_reader_locate_file(&reader, (mods + "UI_P.pak").c_str(), nullptr, 0), &info));
  CHECK(info.m_method == 0);
  CHECK((info.m_bit_flag & 8) == 0);
  CHECK(mz_zip_reader_end(&reader));

  // Reuse on the next run, and invalidate on edits, additions, removal and disabling mods.
  const auto cached = file_identity(launch);
  REQUIRE(cached);
  sync_obb_view(install, view, names, folder);
  CHECK(file_identity(launch) == cached);
  write(folder / "UI_P.pak", "changed");
  fs::remove(folder / "~mods" / "gun.PAK");
  sync_obb_view(install, view, names, folder);
  check(mods + "UI_P.pak", "changed");
  CHECK_FALSE(android::Archive(launch).find(mods + "gun.pak"));
  fs::remove(folder / "UI_P.pak");
  sync_obb_view(install, view, names, folder);
  CHECK(paths::read(launch) == original);
  write(folder / "new.pak", "new");
  sync_obb_view(install, view, names, folder);
  check(mods + "new.pak", "new");
  sync_obb_view(install, view, names);
  CHECK(paths::read(launch) == original);
  CHECK(paths::read(install / main) == original);
  CHECK(paths::read(folder / "new.pak") == "new");
  // A write after reverting belongs to the current unmodded installation.
  detach_obb_file(view, main);
  write(launch, "game data");
  sync_obb_view(install, view, names);
  CHECK(paths::read(launch) == "game data");
  CHECK(paths::read(install / main) == original);
}

TEST_CASE("an updated base OBB invalidates the modded copy and a failed update leaves it usable") {
  Directory d;
  const auto install = d.root / "install", folder = d.root / "mods", view = d.root / "view";
  const std::array<std::string, 1> names{"main.1.com.example.game.obb"};
  const auto &main = names.front();
  const std::string base = "Game/Content/Paks/base.pak";
  zip(install / main, {{base, "old"}});
  write(folder / "Extra.pak", "addon");
  sync_obb_view(install, view, names, folder);
  zip(install / main, {{base, "new release"}});
  sync_obb_view(install, view, names, folder);
  {
    android::Archive archive(view / main);
    REQUIRE(archive.find(base));
    CHECK(as_string(archive.read(*archive.find(base))) == "new release");
    CHECK(archive.find("Game/Content/Paks/~mods/Extra.pak"));
  }
  const auto before = paths::read(view / main);
  write(folder / "~mods" / "extra.PAK", "conflict");
  CHECK_THROWS_AS(sync_obb_view(install, view, names, folder), std::runtime_error);
  CHECK(paths::read(view / main) == before);
}

TEST_CASE("loose PAKs layer on a replacement OBB without duplicate members") {
  Directory d;
  const auto install = d.root / "install", folder = d.root / "mods", view = d.root / "view";
  const std::array<std::string, 1> names{"main.1.com.example.game.obb"};
  const auto &main = names.front();
  const std::string root = "Example/Content/Paks/", mods = root + "~mods/";
  write(install / main, "installed");
  zip(folder / main, {{root + "game.pak", "patch"}, {mods + "Mod.pak", "old"},
                      {mods + "keep.pak", "keep"}}, MZ_NO_COMPRESSION, MZ_ZIP_FLAG_WRITE_ZIP64);
  const auto original = paths::read(folder / main);
  write(folder / "mod.pak", "override");
  sync_obb_view(install, view, names, folder);
  {
    android::Archive archive(view / main);
    CHECK(archive.entries().size() == 3);
    REQUIRE(archive.find(mods + "mod.pak"));
    CHECK(as_string(archive.read(*archive.find(mods + "mod.pak"))) == "override");
    REQUIRE(archive.find(mods + "keep.pak"));
    CHECK(as_string(archive.read(*archive.find(mods + "keep.pak"))) == "keep");
  }
  CHECK(paths::read(install / main) == "installed");
  CHECK(paths::read(folder / main) == original);
  fs::remove(folder / "mod.pak");
  sync_obb_view(install, view, names, folder);
  CHECK(paths::read(view / main) == original);
}

TEST_CASE("loose PAKs load from long Unicode paths and keep their original names") {
  Directory d;
  const auto install = d.root / "install", view = d.root / "view";
  const auto folder = d.root / paths::from_utf8("コレクション") / std::string(105, 'a');
  const auto mod = std::string(135, 'b') + "-été.pak";
  const std::array<std::string, 1> names{"main.203.com.Armature.VR4.obb"};
  zip(install / names.front(), {{"VR4/Content/Paks/Base.pak", "base"}});
  const auto file = folder / "~mods" / paths::from_utf8(mod);
  REQUIRE(file.native().size() > 260);
  write(paths::io_path(file), "mod");
  sync_obb_view(install, view, names, folder);
  android::Archive archive(view / names.front());
  const auto *entry = archive.find("VR4/Content/Paks/~mods/" + mod);
  REQUIRE(entry);
  CHECK(as_string(archive.read(*entry)) == "mod");
  fs::remove(paths::io_path(file));
}

TEST_CASE("a repacked Unreal expansion can identify its Paks folder without a base PAK") {
  Directory d;
  const auto install = d.root / "install", folder = d.root / "mods", view = d.root / "view";
  const std::array<std::string, 1> names{"main.203.com.Armature.VR4.obb"};
  const auto &main = names.front();
  const std::string root = "VR4/Content/Paks/";
  SUBCASE("explicit directory entry") { zip(install / main, {{root, ""}}); }
  SUBCASE("only a nested mod") { zip(install / main, {{root + "~mods/first.pak", "first"}}); }
  write(folder / "extra.pak", "extra");
  sync_obb_view(install, view, names, folder);
  android::Archive archive(view / main);
  const auto *entry = archive.find(root + "~mods/extra.pak");
  REQUIRE(entry);
  CHECK(as_string(archive.read(*entry)) == "extra");
}

TEST_CASE("loose PAKs never rewrite unrelated or ambiguous expansion formats") {
  Directory d;
  const auto install = d.root / "install", folder = d.root / "mods", view = d.root / "view";
  const std::array<std::string, 1> names{"main.1.com.example.game.obb"};
  const auto &main = names.front();
  write(folder / "add.pak", "new");
  SUBCASE("not a ZIP") { write(install / main, "raw expansion"); }
  SUBCASE("Engine only") { zip(install / main, {{"Engine/Content/Paks/shared.pak", "engine"}}); }
  SUBCASE("other game directories") { zip(install / main, {{"VR4/Content/Movies/", ""}}); }
  SUBCASE("unsafe project name") { zip(install / main, {{"../Content/Paks/", ""}}); }
  SUBCASE("multiple projects") {
    zip(install / main, {{"A/Content/Paks/a.pak", "one"}, {"B/Content/Paks/b.pak", "two"}});
  }
  const auto original = paths::read(install / main);
  sync_obb_view(install, view, names, folder);
  CHECK(paths::read(view / main) == original);
  CHECK(paths::read(install / main) == original);
}

TEST_CASE("the mod folder overrides matching APK and OBB files without replacing the installation") {
  Directory d;
  const auto install = d.root / "install", folder = d.root / "custom", mods_root = d.root / "mods";
  const auto view = d.root / "view";
  apk(install / "game.apk", "com.example.game", 7);
  write(install / "data.obb", "store");
  meta::Plan plan{"1234567", "99", "com.example.game", "1.0", "7", {}};
  plan.files = {{{}, "game.apk", {}, "apk", fs::file_size(install / "game.apk")},
                {{}, "data.obb", {}, "asset", 5}, {{}, "extra.bin", {}, "asset", 4}};
  paths::atomic_write(install / "plan.json", plan.json().dump(2));
  const auto names = mods::obb_names(install);
  REQUIRE(names == std::vector<std::string>{"data.obb"});
  CHECK_THROWS(mods::set_override_folder(mods_root, "relative"));
  fs::create_directories(folder);
  write(d.root / "modded.obb", "custom");
  CHECK_THROWS(mods::replace_obb(install, "data.obb", d.root / "modded.obb", install));
  CHECK_THROWS(mods::replace_obb(install, "../other.obb", d.root / "modded.obb", folder));
  mods::replace_obb(install, "data.obb", d.root / "modded.obb", folder);
  mods::set_override_folder(mods_root, folder);
  REQUIRE(mods::override_folder(mods_root) == folder);
  const auto select = [&] { return mods::override_apk(folder, install / "game.apk", plan.package, 7); };
  CHECK(select() == install / "game.apk");
  apk(folder / "game.apk", "com.example.other", 7);
  CHECK_THROWS(select());
  apk(folder / "game.apk", plan.package, 8);
  CHECK_THROWS(select());
  CHECK_THROWS(mods::replace_apk(install, folder / "game.apk", folder));
  apk(d.root / "patched.apk", plan.package, 7, 100);
  const auto original = paths::read(install / "game.apk");
  CHECK(mods::replace_apk(install, d.root / "patched.apk", folder));
  CHECK_FALSE(mods::replace_apk(install, folder / "game.apk", folder));
  CHECK(paths::read(install / "game.apk") == original);
  CHECK(paths::read(folder / "game.apk") == paths::read(d.root / "patched.apk"));
  CHECK(select() == folder / "game.apk");
  sync_obb_view(install, view, names, mods::override_folder(mods_root));
  CHECK(paths::read(view / "data.obb") == "custom");
  write(install / "map.pak", "original");
  write(folder / "map.pak", "replacement");
  const std::array<std::string, 2> assets{"data.obb", "map.pak"};
  sync_obb_view(install, view, assets, folder);
  CHECK(paths::read(view / "map.pak") == "replacement");
  sync_obb_view(install, view, assets, {});
  CHECK(paths::read(view / "map.pak") == "original");
  CHECK(paths::read(folder / "map.pak") == "replacement");
  const auto lib = folder / "lib/arm64-v8a/libgame.so";
  fs::create_directories(lib.parent_path());
  write(lib, "fixture");
  CHECK(mods::override_library(folder, "arm64-v8a", "libgame.so") == lib);
  CHECK(mods::override_library(folder, "armeabi-v7a", "libgame.so").empty());
  CHECK(mods::override_library(folder, "arm64-v8a", "../libgame.so").empty());
  CHECK(mods::override_library({}, "arm64-v8a", "libgame.so").empty());
  write(install / "other.OBB", "original");
  write(folder / "other.OBB", "");
  CHECK(obb_source(install / "other.OBB", folder) == install / "other.OBB");
  write(folder / "other.OBB", "replacement");
  CHECK(obb_source(install / "other.OBB", folder) == folder / "other.OBB");
  write(folder / "missing.obb", "replacement");
  CHECK(obb_source(install / "missing.obb", folder) == install / "missing.obb");
  CHECK(paths::read(install / "data.obb") == "store");
  mods::set_override_folder(mods_root, {});
  sync_obb_view(install, view, names, mods::override_folder(mods_root));
  CHECK(paths::read(view / "data.obb") == "store");
  CHECK(paths::read(folder / "data.obb") == "custom");
  mods::replace_obb(install, "data.obb", folder / "data.obb");
  CHECK(paths::read(install / "data.obb") == "custom");
}
TEST_CASE("a patched APK replaces an installed game's APK in place, and the original comes back") {
  Directory d;
  const auto dir = d.root / "com.example.game" / "7";
  apk(dir / "game.apk", "com.example.game", 7, 10);
  write(dir / "main.7.com.example.game.obb", "obb");
  meta::Plan plan{"1234567", "99", "com.example.game", "1.0", "7", {}};
  plan.files = {{{}, "game.apk", {}, "apk", fs::file_size(dir / "game.apk")}, {{}, "main.7.com.example.game.obb", {}, "obb", 3}};
  paths::atomic_write(dir / "plan.json", plan.json().dump(2));
  const auto store_bytes = as_string(std::vector<std::uint8_t>(std::istreambuf_iterator<char>(std::ifstream(dir / "game.apk", std::ios::binary).rdbuf()), {}));
  CHECK(mods::original_apk(dir).empty());
  apk(d.root / "patched.apk", "com.example.game", 7, 500);
  CHECK(mods::replace_apk(dir, d.root / "patched.apk"));
  auto installed = meta::parse_plan(paths::read_json(dir / "plan.json"));
  CHECK(installed.binary_id == "99");
  CHECK(installed.files[0].size == fs::file_size(d.root / "patched.apk"));
  CHECK(installed.files[0].sha256.size() == 64);
  CHECK(fs::file_size(dir / "game.apk") == fs::file_size(d.root / "patched.apk"));
  CHECK(fs::exists(dir / "main.7.com.example.game.obb"));
  CHECK(library::install_problems(dir, installed).empty());
  CHECK(mods::original_apk(dir) == dir / "game.apk.original");
  // The same APK again changes nothing; another patch keeps the store's original.
  CHECK_FALSE(mods::replace_apk(dir, d.root / "patched.apk"));
  apk(d.root / "patched2.apk", "com.example.game", 7, 900);
  CHECK(mods::replace_apk(dir, d.root / "patched2.apk"));
  // Another game or version is refused.
  apk(d.root / "other.apk", "com.example.other", 7);
  apk(d.root / "newer.apk", "com.example.game", 8);
  CHECK_THROWS(mods::replace_apk(dir, d.root / "other.apk"));
  CHECK_THROWS(mods::replace_apk(dir, d.root / "newer.apk"));
  mods::restore_apk(dir);
  installed = meta::parse_plan(paths::read_json(dir / "plan.json"));
  CHECK(installed.files[0].size == store_bytes.size());
  CHECK(fs::file_size(dir / "game.apk") == store_bytes.size());
  CHECK(mods::original_apk(dir).empty());
  CHECK_THROWS(mods::restore_apk(dir));
  // A replacement expansion file is written over the installed one; the install stays complete.
  CHECK(mods::obb_names(dir) == std::vector<std::string>{"main.7.com.example.game.obb"});
  write(d.root / "modded.obb", "a modded expansion file");
  mods::replace_obb(dir, "main.7.com.example.game.obb", d.root / "modded.obb");
  std::ifstream obb(dir / "main.7.com.example.game.obb", std::ios::binary);
  CHECK(std::string(std::istreambuf_iterator<char>(obb), {}) == "a modded expansion file");
  installed = meta::parse_plan(paths::read_json(dir / "plan.json"));
  CHECK(library::install_problems(dir, installed).empty());
  CHECK(library::replaced_files(dir, installed).size() == 1);
  CHECK_THROWS(mods::replace_obb(dir, "patch.7.com.example.game.obb", d.root / "modded.obb"));
  CHECK_THROWS(mods::replace_obb(dir, "../plan.json", d.root / "modded.obb"));
}
TEST_CASE("queued jobs start in list order, move, and cancel; a running job stops before it leaves") {
  Directory d;
  const auto games = d.root / "games";
  std::map<std::string, std::string> specs;
  for (std::string name : {"a", "b", "c"}) {
    const auto package = "com.example." + name;
    apk(d.root / name / "game.apk", package, 1);
    specs[name] = import::open_local(d.root / name / "game.apk").front()->spec();
  }
  std::atomic<bool> hold{true}, started{false};
  download::Manager::Services services{
      {}, {}, {},
      [&](std::string_view spec, std::string_view package, std::stop_token stop) -> std::unique_ptr<import::Source> {
        if (package == "com.example.a") {
          started = true;
          while (hold && !stop.stop_requested()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
          if (stop.stop_requested()) throw std::runtime_error("Transfer paused.");
        }
        return import::reopen(spec, package, {}, stop);
      }};
  download::Manager manager(d.root / "state", [] {}, services);
  auto add = [&](std::string name) {
    manager.enqueue_import("com.example." + name, name, games, "", "local", specs[name], "com.example." + name);
  };
  auto order = [&] {
    std::string out;
    for (auto &j : manager.snapshot()) out += j.name;
    return out;
  };
  auto job = [&](std::string name) {
    for (auto &j : manager.snapshot())
      if (j.name == name) return j;
    FAIL("no job " << name);
    return download::Job{};
  };
  add("a");
  REQUIRE(test::wait_until([&] { return started.load(); }));
  add("b");
  add("c");
  CHECK(order() == "abc");
  manager.move(job("c"), -1);
  CHECK(order() == "acb");
  manager.move(job("a"), -1);  // already first
  manager.move(job("b"), 1);   // already last
  CHECK(order() == "acb");
  manager.remove(job("b"), true);  // queued: leaves at once
  CHECK(order() == "ac");
  manager.remove(job("a"), true);  // running: hidden now, released once stopped
  CHECK(order() == "c");
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  CHECK(job("c").state == download::State::complete);
  // The stopped job leaves the queue before its partial files are discarded.
  CHECK(test::wait_until([&] { return manager.discarded() == 2; }));
  // Cancelling a finished job clears it and keeps the installed game.
  manager.remove(job("c"), true);
  CHECK(order().empty());
  auto installs = library::scan(games);
  REQUIRE(installs.size() == 1);
  CHECK(installs[0].complete);
  // The saved queue drops removed jobs; a stopped job can be queued again.
  hold = false;
  add("a");
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  CHECK(job("a").state == download::State::complete);
}

TEST_CASE("parallel jobs run different games side by side and one game's jobs in turn") {
  Directory d;
  const auto games = d.root / "games";
  std::map<std::string, std::string> specs;
  for (std::string name : {"a", "b"}) {
    apk(d.root / name / "game.apk", "com.example." + name, 1);
    specs[name] = import::open_local(d.root / name / "game.apk").front()->spec();
  }
  std::atomic<bool> hold{true};
  std::atomic<int> running{0}, peak{0};
  download::Manager::Services services{
      {}, {}, {},
      [&](std::string_view spec, std::string_view package, std::stop_token stop) -> std::unique_ptr<import::Source> {
        const int now = ++running;
        for (int seen = peak; now > seen && !peak.compare_exchange_weak(seen, now);) {}
        while (hold && !stop.stop_requested()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        --running;
        return import::reopen(spec, package, {}, stop);
      }};
  download::Manager manager(d.root / "state", [] {}, services);
  manager.set_parallel(3);  // room for all three; the second "a" still waits
  auto add = [&](std::string name, std::string app) {
    manager.enqueue_import(app, name, games, "", "local", specs[name], "com.example." + name);
  };
  add("a", "com.example.a");
  add("a", "com.example.a");  // the same game waits for its first job
  add("b", "com.example.b");
  REQUIRE(test::wait_until([&] { return running == 2; }));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(running == 2);
  hold = false;
  REQUIRE(test::wait_until([&] { return !manager.busy(); }));
  CHECK(peak == 2);
}

#ifndef _WIN32
TEST_CASE("an adb client lists a headset's apps and pulls files through exec-out") {
  Directory d;
  // A stand-in adb answering the commands the client sends.
  const auto adb = d.root / "adb";
  write(adb,
        "#!/bin/sh\n"
        "[ \"$1\" = -s ] && shift 2\n"
        "case \"$1\" in\n"
        "devices) printf 'List of devices attached\\nSERIAL1 device product:eureka model:Quest_3\\n' ;;\n"
        "shell) case \"$2\" in\n"
        "  pm\\ list*) printf 'package:com.example.game versionCode:12\\n' ;;\n"
        "  *) printf '@com.example.game\\n9 /data/app/x/base.apk\\n4 "
        "/sdcard/Android/obb/com.example.game/main.12.com.example.game.obb\\n' ;;\n"
        "  esac ;;\n"
        "exec-out) case \"$2\" in sha256sum*) printf '%064d  x\\n' 7 ;; dd*skip=1\\ *) printf 'end' ;;\n"
        "  *base.apk*) printf 'apk-bytes' ;; *) printf 'obb!' ;; esac ;;\n"
        "esac\n");
  fs::permissions(adb, fs::perms::owner_all);
  CHECK(android::adb::locate(adb) == adb);
  CHECK(android::adb::locate(d.root) == adb);
  CHECK_FALSE(android::adb::locate(d.root / "missing"));
  android::adb::Client client(adb, "SERIAL1");
  auto devices = client.devices();
  REQUIRE(devices.size() == 1);
  CHECK(devices[0].model == "Quest 3");
  auto apps = client.apps();
  REQUIRE(apps.size() == 1);
  auto source = import::open_device(client, apps[0]);
  CHECK(source->spec() == "adb:SERIAL1");
  CHECK(source->apk.name == "base.apk");
  REQUIRE(source->data.size() == 1);
  std::string pulled;
  source->read(source->apk, [&](auto chunk) { pulled.append(chunk.begin(), chunk.end()); }, {});
  CHECK(pulled == "apk-bytes");
  // A short transfer is an error, never a silently truncated file.
  CHECK_THROWS(client.pull({"/data/app/x/base.apk", 100}, [](auto) {}));
  // Resumed pulls read from a whole block; the device hashes its own copy.
  std::string rest;
  client.pull({"/data/app/x/base.apk", android::adb::kPullBlock + 3}, [&](auto chunk) { rest.append(chunk.begin(), chunk.end()); },
              {}, android::adb::kPullBlock);
  CHECK(rest == "end");
  CHECK_THROWS(client.pull({"/data/app/x/base.apk", 9}, [](auto) {}, {}, 5));
  CHECK(client.sha256({"/data/app/x/base.apk", 9}) == std::string(63, '0') + "7");
}
TEST_CASE("a headset save import skips a file the headset will not send") {
  Directory d;
  // Asgard's Wrath 2 keeps Facebook's MQTT cache beside its saves; adb may not read it.
  const auto adb = d.root / "adb";
  write(adb,
        "#!/bin/sh\n"
        "[ \"$1\" = -s ] && shift 2\n"
        "case \"$1\" in\n"
        "shell) case \"$2\" in\n"
        "  pm\\ list*) printf 'package:com.example.game versionCode:12\\n' ;;\n"
        "  stat\\ -c\\ %s*) echo 'cat: MqttFizzCache.store: Permission denied' >&2; exit 1 ;;\n"
        "  *) printf '@com.example.game\\n9 /data/app/x/base.apk\\n'\n"
        "     printf '4 /sdcard/Android/data/com.example.game/files/save.dat\\n'\n"
        "     printf '6 /sdcard/Android/data/com.example.game/files/.fbns/MqttFizzCache.store\\n' ;;\n"
        "  esac ;;\n"
        "exec-out) case \"$2\" in *save.dat*) printf 'save' ;; *) exit 1 ;; esac ;;\n"
        "esac\n");
  fs::permissions(adb, fs::perms::owner_all);
  const auto n = saves::import_headset(d.root / "data", "local", "com.example.game",
                                       android::adb::Client(adb, "SERIAL1"));
  CHECK(n.files == 1);
  CHECK(n.skipped == 1);
}
TEST_CASE("a save export backs up the headset's saves and replaces the folders it sends") {
  Directory d;
  const std::string package = "com.example.game";
  const auto device = d.root / "device", headset = device / "sdcard/Android/data" / package;
  auto text = [](const fs::path &file) {
    std::ifstream in(file, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), {});
  };
  write(headset / "files/save.dat", "quest");
  write(headset / "files/old.dat", "stale");
  write(headset / "files/.fbns/Mqtt.store", "sdk");
  write(headset / "other/keep.dat", "kept");
  // The headset's own runtime state in files/ is neither sent nor removed.
  write(headset / "files/il2cpp/Metadata/global-metadata.dat", "quest-meta");
  write(headset / "files/cloud/data/blob", "quest-cloud");
  write(headset / ("files/main.1." + package + ".obb"), "quest-obb");
  const auto game = d.root / "data/data/users/local" / package / "external-data";
  write(game / "files/save.dat", "venture");
  write(game / "files/slot2.dat", "slot");
  write(game / "files/.fbns/Mqtt.store", "pc");
  // Runtime state that is not the game's saves.
  write(game / "files/il2cpp/Metadata/global-metadata.dat", "meta");
  write(game / "files/cloud/data/blob", "cloud");
  write(game / ("files/main.1." + package + ".obb"), "obb");
  write(game / "cache/x", "cache");
  // A stand-in adb whose /sdcard and /data/local/tmp are folders here; the
  // headset will not send the SDK cache, as in the import test above.
  const auto adb = d.root / "adb";
  write(adb,
        "#!/bin/sh\n"
        "D='" + paths::utf8(device) + "'\n"
        "map() { printf %s \"$1\" | sed \"s#/sdcard#$D/sdcard#g; s#/data/local/tmp#$D/tmp#g\"; }\n"
        "[ \"$1\" = -s ] && shift 2\n"
        "case \"$1\" in\n"
        "shell) case \"$2\" in\n"
        "  pm\\ list*) printf 'package:" + package + " versionCode:12\\n' ;;\n"
        "  echo\\ @*) printf '@" + package + "\\n9 /data/app/x/base.apk\\n'\n"
        "     find \"$D/sdcard/Android/data/" + package + "\" -type f -exec stat -c '%s %n' {} + | sed \"s#$D##\" ;;\n"
        "  stat\\ -c\\ %s*) echo 'Permission denied' >&2; exit 1 ;;\n"
        "  *) sh -c \"am() { :; }; $(map \"$2\")\" ;;\n"
        "  esac ;;\n"
        "exec-out) case \"$2\" in *Mqtt*) exit 1 ;; *) sh -c \"$(map \"$2\")\" ;; esac ;;\n"
        "push) to=$(map \"$3\"); cp -r \"$2\" \"$to\" || exit 1\n"
        "  case \"$3\" in *.remove) sed -i \"s#/sdcard#$D/sdcard#g\" \"$to\" ;; esac ;;\n"
        "esac\n");
  fs::permissions(adb, fs::perms::owner_all);
  const auto n = saves::export_headset(d.root / "data", "local", package, android::adb::Client(adb, "SERIAL1"));
  CHECK(n.files == 2);
  CHECK(n.kept == 1);
  CHECK(n.removed == 1);  // old.dat is the only backed-up file Venture lacks that exported() accepts
  CHECK_FALSE(n.has_private);
  CHECK(text(headset / "files/save.dat") == "venture");
  CHECK(text(headset / "files/slot2.dat") == "slot");
  CHECK_FALSE(fs::exists(headset / "files/old.dat"));  // files/ was replaced whole...
  CHECK(text(headset / "files/.fbns/Mqtt.store") == "sdk");  // ...but for what had no backup
  CHECK(text(headset / "other/keep.dat") == "kept");
  CHECK(text(headset / "files/il2cpp/Metadata/global-metadata.dat") == "quest-meta");
  CHECK(text(headset / "files/cloud/data/blob") == "quest-cloud");
  CHECK(text(headset / ("files/main.1." + package + ".obb")) == "quest-obb");
  CHECK_FALSE(fs::exists(headset / "cache"));
  CHECK(fs::is_empty(device / "tmp/venture-saves"));
  REQUIRE(!n.backup.empty());
  CHECK(n.backup.parent_path() == saves::backups_dir(d.root / "data", "local", package));
  CHECK(text(n.backup / "headset-Android-data/files/save.dat") == "quest");
  CHECK(text(n.backup / "headset-Android-data/files/old.dat") == "stale");
  CHECK(text(game / "files/save.dat") == "venture");  // Venture's copy is untouched
  CHECK(fs::exists(game / "files/il2cpp/Metadata/global-metadata.dat"));
  // Private storage cannot be sent, and the result says so.
  const auto private_prefs = game.parent_path() / "shared_prefs/prefs.xml";
  write(private_prefs, "prefs");
  CHECK(saves::export_headset(d.root / "data", "local", package, android::adb::Client(adb, "SERIAL1")).has_private);
  // Nothing to send fails before the headset changes, naming private storage
  // when that is where the saves are.
  fs::remove_all(game);
  CHECK_THROWS_WITH(saves::export_headset(d.root / "data", "local", package, android::adb::Client(adb, "SERIAL1")),
                    doctest::Contains("private storage"));
  fs::remove_all(private_prefs.parent_path());
  CHECK_THROWS_WITH(saves::export_headset(d.root / "data", "local", package, android::adb::Client(adb, "SERIAL1")),
                    doctest::Contains("Play it here first"));
  CHECK(text(headset / "files/save.dat") == "venture");
}
#endif

TEST_CASE("the Android 2D component is found where a build or a release put it, and unpacks only inside its folder") {
  const auto root = fs::temp_directory_path() / ("venture-layoutlib-" + std::to_string(current_process_id()));
  std::error_code ec;
  fs::remove_all(root, ec);
  const auto bin = root / "bin", data = root / "data";
  fs::create_directories(bin);
  namespace lc = layoutlib_component;
  // No layoutlib.json and nothing staged: this copy has no 2D framework (arm64).
  CHECK(lc::find(bin, data).empty());
  CHECK_FALSE(lc::manifest(bin));
  CHECK(lc::ensure(bin, data).empty());
  // A release's manifest names a GitHub release file; anything else is ignored.
  const std::string sum(64, 'a');
  paths::atomic_write(bin / "layoutlib.json", std::string(R"({"url": "https://example.com/x.zip", "sha256": ")") + sum + R"(", "size": 10})");
  CHECK_FALSE(lc::manifest(bin));
  paths::atomic_write(bin / "layoutlib.json", std::string(R"({"url": "https://github.com/Villagers654/Venture/releases/download/v1/Venture-layoutlib-windows64.zip", "sha256": ")") + sum + R"(", "size": 10})");
  const auto m = lc::manifest(bin);
  REQUIRE(m);
  CHECK(lc::folder(data, *m) == data / "components" / "layoutlib-aaaaaaaaaaaaaaaa");
  CHECK(lc::find(bin, data).empty());
  // Unpacked: found there.
  const auto archive = root / "component.zip";
  zip(archive, {{"layoutlib/layoutlib.jar", "jar"}, {"layoutlib/data/fonts/a.ttf", "font"}});
  // Setup can use the adjacent archive only if it matches the release.
  auto spec = paths::read_json(bin / "layoutlib.json");
  spec["size"] = fs::file_size(archive);
  paths::atomic_write(bin / "layoutlib.json", spec.dump());
  CHECK_THROWS(lc::ensure(bin, data, {}, {}, archive));
  CHECK(fs::exists(archive));
  {
    std::ifstream input(archive, std::ios::binary);
    spec["sha256"] = digest::sha256(input);
  }
  paths::atomic_write(bin / "layoutlib.json", spec.dump());
  const auto local = lc::manifest(bin);
  REQUIRE(local);
  CHECK(lc::ensure(bin, data, {}, {}, archive) == lc::folder(data, *local) / "layoutlib" / "layoutlib.jar");
  CHECK(fs::exists(archive));
  CHECK(lc::find(bin, data) == lc::folder(data, *local) / "layoutlib" / "layoutlib.jar");
  CHECK(paths::read(lc::folder(data, *local) / "layoutlib/data/fonts/a.ttf", 64) == "font");
  // An archive member outside the folder, or one without layoutlib.jar, is refused.
  zip(archive, {{"../escape.txt", "x"}, {"layoutlib/layoutlib.jar", "jar"}});
  CHECK_THROWS(lc::unpack(archive, root / "other"));
  CHECK_FALSE(fs::exists(root / "escape.txt"));
  zip(archive, {{"layoutlib/readme.txt", "x"}});
  CHECK_THROWS_WITH(lc::unpack(archive, root / "other"), doctest::Contains("no layoutlib/layoutlib.jar"));
  // A build tree's own copy comes first.
  paths::atomic_write(bin / "layoutlib/layoutlib.jar", "staged");
  CHECK(lc::find(bin, data) == bin / "layoutlib" / "layoutlib.jar");
  fs::remove_all(root, ec);
}

TEST_CASE("a game that died on Android API only the 2D class path has needs Android 2D support") {
  namespace lc = layoutlib_component;
  Directory d;
  paths::atomic_write(d.root / "index.txt",
                      "android/app/Activity>android/view/ContextThemeWrapper\n"
                      "android/view/View.animate()Landroid/view/ViewPropertyAnimator;\n"
                      "android/widget/CompoundButton>android/widget/Button\n"
                      "android/widget/Button>android/widget/TextView\n"
                      "android/widget/TextView>android/view/View\n"
                      "android/widget/Switch>android/widget/CompoundButton\n"
                      "android/widget/Switch\n"
                      "android/widget/TextView.<init>(Landroid/content/Context;)V\n"
                      "android/widget/TextView.setText(Ljava/lang/CharSequence;[I)V\n"
                      "android/graphics/BitmapFactory$Options.inPremultiplied:Z\n");
  REQUIRE_FALSE(lc::read_index(d.root / "missing.txt"));
  const auto index = lc::read_index(d.root / "index.txt");
  REQUIRE(index);
  CHECK(lc::missing_2d_api(*index, "java.lang.NoClassDefFoundError", "android/widget/Switch") == "android/widget/Switch");
  CHECK(lc::missing_2d_api(*index, "java.lang.ClassNotFoundException", "android.widget.Switch") == "android/widget/Switch");
  // Methods resolve through the 2D side's superclasses, as the JVM resolves them; constructors do not.
  CHECK(lc::missing_2d_api(*index, "java.lang.NoSuchMethodError",
                           "'android.view.ViewPropertyAnimator android.widget.Switch.animate()'") ==
        "android/view/View.animate()Landroid/view/ViewPropertyAnimator;");
  CHECK(lc::missing_2d_api(*index, "java.lang.NoSuchMethodError",
                           "'void android.widget.TextView.setText(java.lang.CharSequence, int[])'") ==
        "android/widget/TextView.setText(Ljava/lang/CharSequence;[I)V");
  CHECK(lc::missing_2d_api(*index, "java.lang.NoSuchMethodError",
                           "'void android.widget.TextView.<init>(android.content.Context)'") ==
        "android/widget/TextView.<init>(Landroid/content/Context;)V");
  CHECK(lc::missing_2d_api(*index, "java.lang.NoSuchMethodError",
                           "'void android.widget.Button.<init>(android.content.Context)'").empty());
  CHECK(lc::missing_2d_api(*index, "java.lang.NoSuchFieldError",
                           "Class android.graphics.BitmapFactory$Options does not have member field 'boolean inPremultiplied'") ==
        "android/graphics/BitmapFactory$Options.inPremultiplied:Z");
  // Nothing else: API the index does not list, messages that do not say whose
  // member it is, a class that exists but failed to initialize, other errors.
  CHECK(lc::missing_2d_api(*index, "java.lang.NoClassDefFoundError", "android/widget/Button").empty());
  CHECK(lc::missing_2d_api(*index, "java.lang.NoClassDefFoundError", "Could not initialize class android.widget.Switch").empty());
  CHECK(lc::missing_2d_api(*index, "java.lang.NoClassDefFoundError", "com/example/Switch").empty());
  CHECK(lc::missing_2d_api(*index, "java.lang.NoSuchMethodError", "animate").empty());
  CHECK(lc::missing_2d_api(*index, "java.lang.NoSuchMethodError",
                           "'android.view.ViewPropertyAnimator android.widget.Switch.animate(int)'").empty());
  CHECK(lc::missing_2d_api(*index, "java.lang.NoSuchFieldError", "inPremultiplied").empty());
  CHECK(lc::missing_2d_api(*index, "java.lang.UnsatisfiedLinkError", "android/widget/Switch").empty());
  CHECK(lc::missing_2d_api(*index, "java.lang.RuntimeException", "android.widget.Switch").empty());
  // The mark lasts, per package, and only for package names.
  CHECK_FALSE(lc::needs_2d(d.root, "com.example.game"));
  lc::mark_needs_2d(d.root, "com.example.game");
  CHECK(lc::needs_2d(d.root, "com.example.game"));
  CHECK_FALSE(lc::needs_2d(d.root, "com.example.other"));
  lc::mark_needs_2d(d.root, "../escape");
  CHECK_FALSE(lc::needs_2d(d.root, "../escape"));
  CHECK_FALSE(fs::exists(d.root / "components" / "escape"));
}
