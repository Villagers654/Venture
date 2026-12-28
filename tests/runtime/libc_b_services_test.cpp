#include "libc_b/test.h"
#include "common/log.h"
#include "common/paths.h"
#include "common/saves_migration.h"
#include "core/signals.h"
#include "core/syscall.h"
#include "core/address_space.h"
#include "hle/libc/system_fonts.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
using namespace venture;
using namespace venture::hle::libc;
using namespace venture::test::libc_b;

// Opt-in, isolated CPU probe of the owned title's Rust SDK. Its real null
// backend exercises clip parsing and the background thread without an XR GPU.
TEST_CASE(
    "libc shared file views retain coherent backing across close, "
    "protection and sync") {
  Thread thread;
  auto path = process_config().guest_data_dir() + "/shared-mapping.bin";
  auto fd = call("open", {h2g(path.c_str()), 0x242, 0600});
  REQUIRE(fd >= 0);
  REQUIRE(call("ftruncate", {static_cast<std::uint64_t>(fd), 12288}) == 0);
  const std::uint32_t original = 0x12345678, changed = 0xabcdef01;
  REQUIRE(call("pwrite", {static_cast<std::uint64_t>(fd), h2g(&original), 4, 4096}) == 4);
  auto view = call("mmap", {0, 8192, 3, 1, static_cast<std::uint64_t>(fd), 4096});
  REQUIRE(view > 0);
  auto readonly = call("mmap", {0, 8192, 1, 1, static_cast<std::uint64_t>(fd), 4096});
  REQUIRE(readonly > 0);
  // Guest addresses even where the host OS places mappings higher (Linux arm64).
  CHECK(static_cast<std::uint64_t>(view) < (1ull << 47));
  CHECK(static_cast<std::uint64_t>(readonly) < (1ull << 47));
  CHECK(*g2h<std::uint32_t>(view) == original);
  *g2h<std::uint32_t>(view) = changed;
  CHECK(*g2h<std::uint32_t>(readonly) == changed);
  std::uint32_t from_file{};
  REQUIRE(call("pread", {static_cast<std::uint64_t>(fd), h2g(&from_file), 4, 4096}) == 4);
  CHECK(from_file == changed);
  REQUIRE(call("close", {static_cast<std::uint64_t>(fd)}) == 0);
  REQUIRE(call("mprotect", {static_cast<GuestAddr>(view), 4096, 1}) == 0);
  REQUIRE(call("mprotect", {static_cast<GuestAddr>(view), 4096, 3}) == 0);
  *g2h<std::uint32_t>(view + 4096) = original;
  CHECK(*g2h<std::uint32_t>(readonly + 4096) == original);
  REQUIRE(call("msync", {static_cast<GuestAddr>(view), 8192, 4}) == 0);
  CHECK(call("munmap", {static_cast<GuestAddr>(view), 4096}) == -1);
  CHECK(*thread.thread.errno_location() == err::enotsup);
  CHECK(call("munmap", {static_cast<GuestAddr>(view), 8192}) == 0);
  CHECK(call("munmap", {static_cast<GuestAddr>(readonly), 8192}) == 0);
  fd = call("open", {h2g(path.c_str()), 0, 0});
  REQUIRE(fd >= 0);
  REQUIRE(call("pread", {static_cast<std::uint64_t>(fd), h2g(&from_file), 4, 4096}) == 4);
  CHECK(from_file == changed);
  CHECK(call("close", {static_cast<std::uint64_t>(fd)}) == 0);
  CHECK(call("unlink", {h2g(path.c_str())}) == 0);
  fd = call("open", {h2g(path.c_str()), 0x242, 0600});
  REQUIRE(fd >= 0);
  REQUIRE(call("ftruncate", {static_cast<std::uint64_t>(fd), 5000}) == 0);
  readonly = call("mmap", {0, 8192, 1, 1, static_cast<std::uint64_t>(fd), 0});
  REQUIRE(readonly > 0);
  CHECK(*g2h<unsigned char>(readonly + 8191) == 0);
  CHECK(call("munmap", {static_cast<GuestAddr>(readonly), 8192}) == 0);
  CHECK(call("close", {static_cast<std::uint64_t>(fd)}) == 0);
  CHECK(call("unlink", {h2g(path.c_str())}) == 0);
}

// Mod loaders and allocators (Scotland2 for Beat Saber) query and set these
// options at startup; a Quest kernel accepts them, so EINVAL is a divergence.
TEST_CASE("libc B: prctl accepts the THP and anonymous VMA name options a Quest kernel supports") {
  Thread thread;
  constexpr std::uint64_t set_thp = 41, get_thp = 42, set_vma = 0x53564d41;
  CHECK(call("prctl", {get_thp, 0, 0, 0, 0}) == 0);
  CHECK(call("prctl", {set_thp, 1, 0, 0, 0}) == 0);
  CHECK(call("prctl", {get_thp, 0, 0, 0, 0}) == 1);
  CHECK(call("prctl", {set_thp, 0, 0, 0, 0}) == 0);
  CHECK(call("prctl", {get_thp, 0, 0, 0, 0}) == 0);
  CHECK(call("prctl", {set_thp, 1, 1, 0, 0}) == -1);
  CHECK(*thread.thread.errno_location() == err::einval);
  CHECK(call("prctl", {get_thp, 1, 0, 0, 0}) == -1);

  const char name[] = "scudo:primary";
  CHECK(call("prctl", {set_vma, 0, 0x7000, 8192, h2g(name)}) == 0);
  CHECK(call("prctl", {set_vma, 0, 0x7000, 8192, 0}) == 0); // clears
  CHECK(call("prctl", {set_vma, 0, 0x7001, 8192, h2g(name)}) == -1); // unaligned start
  CHECK(*thread.thread.errno_location() == err::einval);
  CHECK(call("prctl", {set_vma, 1, 0x7000, 8192, h2g(name)}) == -1); // unknown sub-option
  const char bracket[] = "[heap]";
  CHECK(call("prctl", {set_vma, 0, 0x7000, 8192, h2g(bracket)}) == -1);
  const std::string longest(79, 'a'), too_long(80, 'a');
  CHECK(call("prctl", {set_vma, 0, 0x7000, 8192, h2g(longest.c_str())}) == 0);
  CHECK(call("prctl", {set_vma, 0, 0x7000, 8192, h2g(too_long.c_str())}) == -1);
  CHECK(call("prctl", {12345, 0, 0, 0, 0}) == -1); // still unsupported
}

TEST_CASE("libc B: guest stat and dirent layouts") {
  CHECK(sizeof(Stat) == 128);
  CHECK(offsetof(Stat, mode) == 16);
  CHECK(offsetof(Stat, size) == 48);
  CHECK(offsetof(Stat, blocks) == 64);
  CHECK(offsetof(Stat, atim) == 72);
  CHECK(offsetof(Stat, ctim) == 104);
  CHECK(sizeof(Dirent) == 280);
  CHECK(offsetof(Dirent, name) == 19);
}
TEST_CASE("libc B: VFS roots and path traversal") {
  Thread thread;
  auto root = std::filesystem::path(VENTURE_LIBC_B_TEST_ROOT);
  std::filesystem::create_directories(root / "data" / "external");
  std::filesystem::create_directories(root / "obb");
  auto& c = process_config();
  c.package = "test.game";
  c.data_dir = root / "data";
  c.obb_dir = root / "obb";
  c.apk = root / "base.apk";
  c.native_lib_dir = root / "lib";
  c.cache_dir = root / ".venture-cache/runtime";
  const auto cache = root / ".venture-cache/users/local";
  c.guest_cache_dir = cache / "cache";
  c.expansion_files = {"main.obb"};
  MappedPath p;
  CHECK(resolve_path("/data/user/0/test.game/save.bin", at_cwd, &p) == 0);
  CHECK(p.host == root / "data" / "save.bin");
  CHECK_FALSE(p.readonly);
  CHECK(resolve_path("/sdcard/Android/obb/test.game/main.obb", at_cwd, &p) == 0);
  CHECK(p.host == root / "obb" / "main.obb");
  CHECK(p.readonly);
  // The app owns its OBB directory as on Android: files of its own beside the
  // published expansion files (CRIWARE's unpacked sound banks).
  CHECK(resolve_path("/sdcard/Android/obb/test.game/MAIN.OBB", at_cwd, &p) == 0);
  CHECK(p.readonly);
  CHECK(resolve_path("/sdcard/Android/obb/test.game/Freedom.acf0123", at_cwd, &p) == 0);
  CHECK(p.host == root / "obb" / "Freedom.acf0123");
  CHECK_FALSE(p.readonly);
  CHECK(resolve_path("/storage/emulated/0/Android/obb/test.game", at_cwd, &p) == 0);
  CHECK_FALSE(p.readonly);
  {
    const auto bank = fd_open("/sdcard/Android/obb/test.game/Freedom.acf0123", 1 | 0100 | 01000, 0600);
    REQUIRE(bank >= 0);
    CHECK(fd_write(static_cast<int>(bank), "acf", 3) == 3);
    CHECK(FdTable::get().close(static_cast<int>(bank)) == 0);
    CHECK(paths::read(root / "obb" / "Freedom.acf0123") == "acf");
    std::filesystem::remove(root / "obb" / "Freedom.acf0123");
  }
  {
    // The game may open its expansion files for writing, as on Android, while
    // Venture's entry is a hard link into the install: reading leaves the link,
    // the first write gives the game its own copy and the install stays intact.
    const auto install = root / "install";
    std::filesystem::create_directories(install);
    std::filesystem::remove(install / "main.obb");
    std::filesystem::remove(root / "obb" / "main.obb");
    std::filesystem::remove(root / "obb.copies.json");
    paths::atomic_write(install / "main.obb", "orig");
    sync_obb_view(install, root / "obb", std::vector<std::string>{"main.obb"});
    REQUIRE(std::filesystem::equivalent(install / "main.obb", root / "obb" / "main.obb"));
    const char* guest = "/sdcard/Android/obb/test.game/main.obb";
    CHECK(fd_open(guest, 2 | 0100 | 0200, 0600) == -err::eexist);
    auto fd = static_cast<int>(fd_open(guest, 2, 0));
    REQUIRE(fd >= 0);
    char buffer[8]{};
    CHECK(fd_read(fd, buffer, 2) == 2);
    CHECK(FdTable::get().close(fd) == 0);
    CHECK(std::filesystem::equivalent(install / "main.obb", root / "obb" / "main.obb"));
    fd = static_cast<int>(fd_open(guest, 2, 0));
    REQUIRE(fd >= 0);
    CHECK(fd_read(fd, buffer, 1) == 1);
    CHECK(fd_write(fd, "NE", 2) == 2);  // at the shared offset, after the read
    CHECK(fd_pread(fd, buffer, 4, 0) == 4);
    CHECK(std::string(buffer, 4) == "oNEg");
    CHECK(FdTable::get().close(fd) == 0);
    CHECK(paths::read(install / "main.obb") == "orig");
    CHECK(paths::read(root / "obb" / "main.obb") == "oNEg");
    // The next launch keeps the game's copy while the installed file is unchanged...
    sync_obb_view(install, root / "obb", std::vector<std::string>{"main.obb"});
    CHECK(paths::read(root / "obb" / "main.obb") == "oNEg");
    // ...and an updated install replaces it.
    std::filesystem::remove(install / "main.obb");
    paths::atomic_write(install / "main.obb", "update");
    sync_obb_view(install, root / "obb", std::vector<std::string>{"main.obb"});
    CHECK(std::filesystem::equivalent(install / "main.obb", root / "obb" / "main.obb"));
    // Truncating also writes only the game's copy.
    fd = static_cast<int>(fd_open(guest, 1 | 01000, 0));
    REQUIRE(fd >= 0);
    CHECK(FdTable::get().close(fd) == 0);
    CHECK(paths::read(install / "main.obb") == "update");
    CHECK(std::filesystem::file_size(root / "obb" / "main.obb") == 0);
    std::filesystem::remove(root / "obb" / "main.obb");
  }
  for (const char* tail : {"Android/obb/test.game/main.obb", "Android/data/test.game/files/a", "Download/a"}) {
    MappedPath alias, canonical;
    REQUIRE(resolve_path(std::string("/sdcard/") + tail, at_cwd, &alias) == 0);
    REQUIRE(resolve_path(std::string("/storage/emulated/0/") + tail, at_cwd, &canonical) == 0);
    CHECK(alias.host == canonical.host);
    CHECK(alias.root == canonical.root);
    CHECK(alias.readonly == canonical.readonly);
  }
  CHECK(resolve_path((c.data_dir / "volumes/system").string(), at_cwd, &p) == 0);
  CHECK(p.guest == "/system");
  CHECK(p.readonly);
  CHECK(resolve_path("/storage/self/primary/Android/data/test.game/files/a", at_cwd, &p) == 0);
  CHECK(p.host == root / "data" / "external-data" / "files" / "a");
  CHECK(resolve_path("/data/user/0/test.game/../../../../Windows/x", at_cwd, &p) == -err::enoent);
  CHECK(resolve_path("/data/user/0/test.game/.. /x", at_cwd, &p) == -err::einval);
  // A colon is an ordinary Linux byte: stored escaped, never an NTFS stream or drive.
  CHECK(resolve_path("/data/user/0/test.game/a:stream", at_cwd, &p) == 0);
  CHECK(p.host == root / "data" / paths::from_utf8(paths::host_name("a:stream")));
  CHECK(p.guest == "/data/user/0/test.game/a:stream");
  CHECK(resolve_path("/data/user/0/test.game/..\\outside", at_cwd, &p) == -err::einval);
  CHECK(fd_open(c.guest_apk_path().c_str(), 1) == -err::erofs);
  // Java File paths and Android paths must reach exactly the same file/rights.
  CHECK(resolve_path((c.guest_cache_dir / "shader.bin").string(), at_cwd, &p) == 0);
  CHECK(p.host == c.guest_cache_dir / "shader.bin");
  CHECK(p.guest == c.guest_data_dir() + "/cache/shader.bin");
  for (auto [guest, host] : {
      std::pair{"/data/user/0/test.game/cache", "cache"},
      std::pair{"/data/data/test.game/code_cache", "code_cache"},
      std::pair{"/data/cache", "volumes/data/cache"},
      std::pair{"/sdcard/Android/data/test.game/cache", "external-data/cache"},
      std::pair{"/storage/emulated/0/Android/data/test.game/files/il2cpp", "external-data/files/il2cpp"},
      std::pair{"/mnt/sdcard/Android/data/test.game/cache", "external-data/cache"},
      std::pair{"/storage/self/primary/Android/data/test.game/cache", "external-data/cache"}}) {
    INFO(guest);
    std::filesystem::create_directories(cache / host);
    const auto path = std::string(guest) + "/entry";
    REQUIRE(resolve_path(path, at_cwd, &p) == 0);
    CHECK_FALSE(p.readonly);
    CHECK(p.root == cache / host);
    CHECK(p.host == cache / host / "entry");
    const auto fd = fd_open(path.c_str(), 1 | 0100 | 01000, 0600);
    REQUIRE(fd >= 0);
    CHECK(fd_write(static_cast<int>(fd), "cached", 6) == 6);
    CHECK(FdTable::get().close(static_cast<int>(fd)) == 0);
    CHECK(paths::read(cache / host / "entry") == "cached");
    std::filesystem::remove(cache / host / "entry");
  }
  REQUIRE(resolve_path("/data/data/test.game/cache/../files/save", at_cwd, &p) == 0);
  CHECK(p.host == c.data_dir / "files/save");
  CHECK(resolve_path((c.cache_dir / "users/other/cache/secret").string(), at_cwd, &p) < 0);
  CHECK(resolve_path((c.cache_dir / "shader.bin").string(), at_cwd, &p) < 0);
  CHECK(resolve_path((c.data_dir / "external-data/files/save").string(), at_cwd, &p) == 0);
  CHECK(p.host == c.data_dir / "external-data/files/save");
  CHECK(p.guest == c.guest_external_files_dir() + "/save");
  CHECK(resolve_path((c.data_dir.parent_path() / "outside").string(), at_cwd, &p) < 0);
  CHECK(fd_open(c.apk.string().c_str(), 1) == -err::erofs);
  // An expansion file the install lacks is named once, for the launcher.
  const auto previous_log = log::file();
  const auto log_path = root / "missing-obb.log";
  std::filesystem::remove(log_path);
  log::set_file(paths::utf8(log_path));
  CHECK(resolve_path("/sdcard/Android/obb/test.game/patch.7.test.game.obb", at_cwd, &p) == 0);
  CHECK(resolve_path("/storage/emulated/0/Android/obb/test.game/patch.7.test.game.obb", at_cwd, &p) == 0);
  CHECK(resolve_path("/sdcard/Android/obb/test.game/main.8.test.game.obb", at_cwd, &p) == 0);
  log::flush();
  log::set_file(previous_log);
  std::ifstream in(log_path);
  const std::string text((std::istreambuf_iterator<char>(in)), {});
  const std::string_view marker = "Missing expansion file: the game looked for patch.7.test.game.obb,";
  const auto first = text.find(marker);
  CHECK(first != std::string::npos);
  CHECK(text.find(marker, first + 1) == std::string::npos);
  CHECK(text.find("looked for main.8.test.game.obb,") != std::string::npos);
}
TEST_CASE("libc B: descriptors share offsets but not close-on-exec flags") {
  Thread thread;
  auto& c = process_config();
  REQUIRE_FALSE(c.data_dir.empty());
  auto path = c.guest_data_dir() + "/fd-test.bin";
  auto fd = fd_open(path.c_str(), 2 | 0100 | 01000 | o_cloexec, 0600);
  REQUIRE(fd >= 0);
  REQUIRE(fd_write(fd, "abcdef", 6) == 6);
  REQUIRE(fd_seek(fd, 0, 0) == 0);
  auto dup = FdTable::get().duplicate(fd, 0, false);
  REQUIRE(dup >= 0);
  char data[8]{};
  CHECK(fd_read(fd, data, 2) == 2);
  CHECK(std::string(data, 2) == "ab");
  CHECK(fd_read(dup, data, 2) == 2);
  CHECK(std::string(data, 2) == "cd");
  CHECK(FdTable::get().get_fd_flags(fd) == 1);
  CHECK(FdTable::get().get_fd_flags(dup) == 0);
  CHECK(fd_pread(fd, data, 2, 0) == 2);
  CHECK(fd_seek(dup, 0, 1) == 4);
  CHECK(fd_fcntl(dup, 4, o_nonblock) == 0);
  CHECK((fd_fcntl(fd, 3, 0) & o_nonblock) != 0);
  Stat s;
  REQUIRE(fd_stat(fd, &s) == 0);
  CHECK(s.size == 6);
  CHECK((s.mode & 0170000) == 0100000);
  CHECK(FdTable::get().close(fd) == 0);
  CHECK(fd_read(fd, data, 1) == -err::ebadf);
  CHECK(fd_read(dup, data, 2) == 2);
  CHECK(std::string(data, 2) == "ef");
  CHECK(FdTable::get().close(dup) == 0);
}
TEST_CASE("libc B: names with characters Windows forbids are created, opened and listed as written") {
  Thread thread;
  auto& c = process_config();
  REQUIRE_FALSE(c.data_dir.empty());
  // Firebase's preferences file.
  const std::string name = "com.google.firebase.common.prefs:W0RFRkFVTFRd.xml";
  const auto dir = c.guest_data_dir() + "/forbidden-names";
  std::filesystem::create_directories(c.data_dir / "forbidden-names");
  const auto path = dir + "/" + name;
  auto fd = fd_open(path.c_str(), 2 | 0100 | 01000, 0600);
  REQUIRE(fd >= 0);
  REQUIRE(fd_write(fd, "prefs", 5) == 5);
  CHECK(FdTable::get().close(fd) == 0);
  fd = fd_open(path.c_str(), 0, 0);
  REQUIRE(fd >= 0);
  char data[8]{};
  CHECK(fd_read(fd, data, 5) == 5);
  CHECK(std::string(data, 5) == "prefs");
  CHECK(FdTable::get().close(fd) == 0);
  auto dfd = fd_open(dir.c_str(), 0200000, 0);
  REQUIRE(dfd >= 0);
  std::vector<Dirent> entries;
  REQUIRE(FdTable::get().file(dfd)->entries(entries) == 0);
  CHECK(std::any_of(entries.begin(), entries.end(), [&](const Dirent& e) { return name == e.name; }));
  CHECK(FdTable::get().close(dfd) == 0);
}
namespace {
std::vector<std::string> listing(const char* path) {
  std::vector<std::string> names;
  const auto dfd = static_cast<int>(fd_open(path, 0200000, 0));
  if (dfd < 0) return names;
  std::vector<Dirent> entries;
  if (FdTable::get().file(dfd)->entries(entries) == 0)
    for (const auto& e : entries) names.emplace_back(e.name);
  FdTable::get().close(dfd);
  return names;
}
std::string guest_text(const char* path) {
  const auto fd = static_cast<int>(fd_open(path, 0, 0));
  if (fd < 0) return "<" + std::to_string(fd) + ">";
  std::string text;
  char buffer[4096];
  for (std::int64_t n; (n = fd_read(fd, buffer, sizeof buffer)) > 0;) text.append(buffer, std::size_t(n));
  FdTable::get().close(fd);
  return text;
}
bool listed(const std::vector<std::string>& names, std::string_view name) {
  return std::ranges::find(names, name) != names.end();
}
}  // namespace
TEST_CASE("libc B: /system/fonts lists installed host fonts under a Quest's names, and fonts.xml their families") {
  namespace fonts = venture::hle::libc::system_fonts;
  Thread thread;
  const auto root = std::filesystem::path(VENTURE_LIBC_B_TEST_ROOT) / "host-fonts";
  std::filesystem::create_directories(root);
  // Separate host files per script, as on Windows: each CJK font keeps its own name.
  const auto host = [&](const std::string& file) {
    paths::atomic_write(root / file, "font:" + file);
    return std::filesystem::canonical(root / file);
  };
  const auto sans = host("sans.ttf"), sc = host("sc.ttc"), tc = host("tc.ttc"), jp = host("jp.ttc"), kr = host("kr.ttf");
  fonts::set_catalog(fonts::build([&](const venture::system_fonts::Query& q) -> std::optional<venture::system_fonts::Face> {
    namespace s = venture::system_fonts::scripts;
    if (q.sample == s::simplified_chinese.sample) return venture::system_fonts::Face{sc, 0};
    if (q.sample == s::traditional_chinese.sample) return venture::system_fonts::Face{tc, 1};
    if (q.sample == s::japanese.sample) return venture::system_fonts::Face{jp, 0};
    if (q.sample == s::korean.sample) return venture::system_fonts::Face{kr, 0};
    if (q.sample == U'A') return venture::system_fonts::Face{sans, 0};
    return std::nullopt;  // no other script on this "host"
  }));
  const auto names = listing("/system/fonts");
  for (auto name : {"Roboto-Regular.ttf", "Roboto-Bold.ttf", "NotoSerif-Regular.ttf", "DroidSansMono.ttf",
                    "DroidSans.ttf", "DroidSans-Bold.ttf", "NotoSansCJK-Regular.ttc", "NotoSansTC-Regular.otf",
                    "NotoSansJP-Regular.otf", "NotoSansKR-Regular.otf"})
    CHECK_MESSAGE(listed(names, name), name);
  CHECK_FALSE(listed(names, "NotoColorEmoji.ttf"));
  CHECK_FALSE(listed(names, "NotoNaskhArabic-Regular.ttf"));
  CHECK(listed(listing("/system/etc"), "fonts.xml"));
  CHECK(listed(listing("/"), "etc"));
  // Each name opens its host font in place, read-only.
  CHECK(guest_text("/system/fonts/NotoSansCJK-Regular.ttc") == "font:sc.ttc");
  CHECK(guest_text("/system/fonts/DroidSans.ttf") == "font:sans.ttf");
  CHECK(guest_text("/system/fonts/NotoSansKR-Regular.otf") == "font:kr.ttf");
  Stat st{};
  CHECK(path_stat("/system/fonts/NotoSansTC-Regular.otf", &st) == 0);
  CHECK((st.mode & 0170000) == 0100000);
  CHECK(st.size == std::int64_t(std::string("font:tc.ttc").size()));
  CHECK(path_stat("/system/fonts", &st) == 0);
  CHECK((st.mode & 0170000) == 0040000);
  CHECK(path_stat("/system/fonts/NotoColorEmoji.ttf", &st) == -err::enoent);
  CHECK(fd_open("/system/fonts/Roboto-Regular.ttf", 1) == -err::erofs);
  CHECK(fd_open("/system/fonts/../fonts/Missing.ttf", 0) == -err::enoent);
  // Android 12's fonts.xml, also through the /etc link Unity reads.
  const auto xml = guest_text("/etc/fonts.xml");
  CHECK(xml == guest_text("/system/etc/fonts.xml"));
  CHECK(xml.starts_with("<?xml version=\"1.0\" encoding=\"utf-8\"?>"));
  CHECK(xml.find("<familyset version=\"23\">") != std::string::npos);
  CHECK(xml.find("<family name=\"sans-serif\">\n"
                 "        <font weight=\"400\" style=\"normal\">Roboto-Regular.ttf</font>") != std::string::npos);
  CHECK(xml.find("<alias name=\"arial\" to=\"sans-serif\" />") != std::string::npos);
  CHECK(xml.find("<family lang=\"zh-Hans\">\n        <font weight=\"400\" style=\"normal\">NotoSansCJK-Regular.ttc"
                 "</font>") != std::string::npos);
  CHECK(xml.find("<family lang=\"zh-Hant,zh-Bopo\">\n        <font weight=\"400\" style=\"normal\" index=\"1\">"
                 "NotoSansTC-Regular.otf</font>") != std::string::npos);
  CHECK(xml.find("<family lang=\"ja\">") < xml.find("<family lang=\"ko\">"));
  CHECK(xml.find("und-Zsye") == std::string::npos);  // no emoji font on this host
  CHECK(xml.find("sans-serif") < xml.find("zh-Hans"));  // named families, then the fallback chain
  // One collection for every CJK face, as a Quest (and fontconfig's Noto CJK) has.
  const auto cjk = host("NotoSansCJK.ttc");
  fonts::set_catalog(fonts::build([&](const venture::system_fonts::Query& q) -> std::optional<venture::system_fonts::Face> {
    namespace s = venture::system_fonts::scripts;
    if (q.sample == s::simplified_chinese.sample) return venture::system_fonts::Face{cjk, 2};
    if (q.sample == s::traditional_chinese.sample) return venture::system_fonts::Face{cjk, 3};
    if (q.sample == s::japanese.sample) return venture::system_fonts::Face{cjk, 0};
    if (q.sample == s::korean.sample) return venture::system_fonts::Face{cjk, 1};
    return std::nullopt;
  }));
  const auto shared = listing("/system/fonts");
  CHECK(std::ranges::count_if(shared, [](const std::string& n) { return n.starts_with("NotoSans"); }) == 1);
  const auto quest = guest_text("/system/etc/fonts.xml");
  for (auto [lang, index] : {std::pair{"zh-Hans", 2}, {"zh-Hant,zh-Bopo", 3}, {"ja", 0}, {"ko", 1}}) {
    CAPTURE(lang);
    const auto font = std::string("<font weight=\"400\" style=\"normal\"") +
                      (index ? " index=\"" + std::to_string(index) + "\"" : "") + ">NotoSansCJK-Regular.ttc</font>";
    CHECK(quest.find(std::string("<family lang=\"") + lang + "\">\n        " + font) != std::string::npos);
  }
  CHECK(quest.find("Roboto") == std::string::npos);
  CHECK(path_stat("/system/fonts/Roboto-Regular.ttf", &st) == -err::enoent);
  // This computer's own fonts: every listed file is a font that exists, and a
  // CJK collection name maps Chinese.
  const auto real = fonts::host_catalog();
  for (const auto& file : real.files) {
    CAPTURE(file.name);
    CHECK(std::filesystem::is_regular_file(file.host.file));
  }
  if (const auto* han = real.find("NotoSansCJK-Regular.ttc"))
    CHECK(venture::system_fonts::covers(han->host, 0x4E2D));
  else
    MESSAGE("No CJK font on this host");
  fonts::set_catalog(real);
}
TEST_CASE("libc B: stdio and legacy FILE array") {
  Thread thread;
  auto& lib = library();
  auto sf = lib.find_symbol("__sF");
  REQUIRE(sf != 0);
  CHECK(*g2h<GuestAddr>(lib.find_symbol("stdout")) == sf + 152);
  char buffer[32]{};
  auto f = call("fmemopen", {h2g(buffer), sizeof(buffer), h2g("w+")});
  REQUIRE(f != 0);
  CHECK(call("fwrite", {h2g("hello\nworld"), 1, 11, static_cast<GuestAddr>(f)}) == 11);
  CHECK(call("fseek", {static_cast<GuestAddr>(f), 0, 0}) == 0);
  char line[32]{};
  CHECK(call("fgets", {h2g(line), sizeof(line), static_cast<GuestAddr>(f)}) ==
        static_cast<std::int64_t>(h2g(line)));
  CHECK(std::string(line) == "hello\n");
  // Bionic's unlocked variant (Unreal reads /proc/meminfo with it).
  CHECK(call("fgets_unlocked", {h2g(line), sizeof(line), static_cast<GuestAddr>(f)}) ==
        static_cast<std::int64_t>(h2g(line)));
  CHECK(std::string(line) == "world");
  CHECK(call("ferror_unlocked", {static_cast<GuestAddr>(f)}) == 0);
  CHECK(call("fseek", {static_cast<GuestAddr>(f), 6, 0}) == 0);
  CHECK(call("ftell", {static_cast<GuestAddr>(f)}) == 6);
  CHECK(call("ungetc", {'X', static_cast<GuestAddr>(f)}) == 'X');
  CHECK(call("fgetc", {static_cast<GuestAddr>(f)}) == 'X');
  CHECK(call("fclose", {static_cast<GuestAddr>(f)}) == 0);
  char* output = nullptr;
  std::uint64_t size = 0;
  f = call("open_memstream", {h2g(&output), h2g(&size)});
  REQUIRE(f != 0);
  CHECK(call("fwrite", {h2g("abc"), 1, 3, static_cast<GuestAddr>(f)}) == 3);
  CHECK(call("fflush", {static_cast<GuestAddr>(f)}) == 0);
  CHECK(size == 3);
  CHECK(std::string(output) == "abc");
  CHECK(call("fclose", {static_cast<GuestAddr>(f)}) == 0);
  call("free", {h2g(output)});
}
TEST_CASE("libc B: inotify watches guest paths and reports file events") {
  Thread thread;
  CHECK(static_cast<int>(call("inotify_init1", {1})) == -1);
  CHECK(*thread.thread.errno_location() == err::einval);
  CHECK(static_cast<int>(call("inotify_rm_watch", {99999, 1})) == -1);
  CHECK(*thread.thread.errno_location() == err::ebadf);
  const int fd = static_cast<int>(call("inotify_init1", {o_nonblock | o_cloexec}));
#ifdef _WIN32
  CHECK(fd == -1);
  CHECK(*thread.thread.errno_location() == err::enosys);
#else
  REQUIRE(fd >= 0);
  CHECK(FdTable::get().get_fd_flags(fd) == 1);
  const auto watch = static_cast<unsigned>(fd);
  constexpr unsigned close_write = 8;
  CHECK(static_cast<int>(call("inotify_add_watch", {watch, h2g("/dev/null"), close_write})) == -1);
  CHECK(*thread.thread.errno_location() == err::enotsup);
  const int wd = static_cast<int>(call("inotify_add_watch", {watch, h2g("/sdcard"), close_write}));
  REQUIRE(wd >= 0);
  struct {
    std::int32_t wd;
    std::uint32_t mask, cookie, len;
    char name[256];
  } event{};
  CHECK(fd_read(fd, &event, sizeof(event)) == -err::eagain);
  const int file = static_cast<int>(call("open", {h2g("/sdcard/watched.cfg"), 0x241, 0600}));
  REQUIRE(file >= 0);
  REQUIRE(call("close", {static_cast<unsigned>(file)}) == 0);
  PollFd p{fd, poll_in, 0};
  REQUIRE(fd_poll(&p, 1, 100) == 1);
  REQUIRE(fd_read(fd, &event, sizeof(event)) >= 16);
  CHECK(event.wd == wd);
  CHECK(event.mask == close_write);
  CHECK(std::string(event.name) == "watched.cfg");
  REQUIRE(call("inotify_rm_watch", {watch, static_cast<unsigned>(wd)}) == 0);
  REQUIRE(fd_read(fd, &event, sizeof(event)) == 16);
  CHECK(event.mask == 0x8000); // IN_IGNORED
  CHECK(call("close", {watch}) == 0);
  CHECK(call("unlink", {h2g("/sdcard/watched.cfg")}) == 0);
#endif
}

TEST_CASE("libc B: pipes eventfd epoll and timerfd") {
  Thread thread;
  int pipes[2];
  REQUIRE(call("pipe2", {h2g(pipes), o_nonblock}) == 0);
  char byte;
  CHECK(fd_read(pipes[0], &byte, 1) == -err::eagain);
  auto ep = call("epoll_create1", {o_cloexec});
  REQUIRE(ep >= 0);
  struct Event {
    std::uint32_t events, pad;
    std::uint64_t data;
  } e{1, 0, 0x1234}, out{};
  REQUIRE(call("epoll_ctl",
               {static_cast<unsigned>(ep), 1, static_cast<unsigned>(pipes[0]), h2g(&e)}) == 0);
  CHECK(call("epoll_wait", {static_cast<unsigned>(ep), h2g(&out), 1, 0}) == 0);
  CHECK(fd_write(pipes[1], "x", 1) == 1);
  CHECK(call("epoll_wait", {static_cast<unsigned>(ep), h2g(&out), 1, 10}) == 1);
  CHECK(out.data == 0x1234);
  CHECK((out.events & 1) != 0);
  CHECK(fd_read(pipes[0], &byte, 1) == 1);
  CHECK(byte == 'x');
  FdTable::get().close(pipes[1]);
  PollFd p{pipes[0], 1, 0};
  CHECK(fd_poll(&p, 1, 0) == 1);
  CHECK((p.revents & poll_hup) != 0);
  CHECK(fd_read(pipes[0], &byte, 1) == 0);
  auto event = call("eventfd", {3, o_nonblock | 1});
  std::uint64_t value;
  CHECK(fd_read(event, &value, 8) == 8);
  CHECK(value == 1);
  CHECK(fd_read(event, &value, 4) == -err::einval);
  auto timer = call("timerfd_create", {1, o_nonblock});
  REQUIRE(timer >= 0);
  Timespec spec[2] = {{0, 0}, {0, 3000000}};
  REQUIRE(call("timerfd_settime", {static_cast<unsigned>(timer), 0, h2g(spec), 0}) == 0);
  p = {static_cast<int>(timer), 1, 0};
  CHECK(fd_poll(&p, 1, 100) == 1);
  CHECK(fd_read(timer, &value, 8) == 8);
  CHECK(value == 1);
  CHECK(fd_read(timer, &value, 8) == -err::eagain);
  FdTable::get().close(pipes[0]);
  FdTable::get().close(ep);
  FdTable::get().close(event);
  FdTable::get().close(timer);
}
TEST_CASE("libc B: syscall numbers and Linux errno convention") {
  Thread thread;
  auto& cpu = thread.thread.cpu();
  cpu.set_x(8, 172);
  linux_syscall(thread.thread);
  CHECK(cpu.x(0) == 1000);
  cpu.set_x(8, 63);
  cpu.set_x(0, 9999);
  cpu.set_x(1, 0);
  cpu.set_x(2, 0);
  linux_syscall(thread.thread);
  CHECK(static_cast<std::int64_t>(cpu.x(0)) == -err::ebadf);
  CHECK(call("syscall", {172}) == 1000);
  CHECK(call("syscall", {99999}) == -1);
  CHECK(*thread.thread.errno_location() == err::enosys);
  Timespec t{};
  CHECK(call("syscall", {113, 1, h2g(&t)}) == 0);
  CHECK(t.sec > 0);
  CHECK(call("sysconf", {0x27}) == 4096);
  CHECK(call("sysconf", {0x60}) == cpu_count());
  // Constant functions are guest code (MOVZ, RET) and agree with the syscalls.
  CHECK(call("getpagesize") == call("sysconf", {0x27}));
  CHECK(call("getpid") == call("syscall", {172}));
  CHECK(call("getppid") == 1);
  for (const char* name : {"getuid", "geteuid", "getgid", "getegid"}) CHECK(call(name) == 10125);
  // getlogin_r (libsmb2 calls it): the app user, ERANGE when the buffer is short.
  char login[16]{};
  CHECK(call("getlogin_r", {h2g(login), sizeof(login)}) == 0);
  CHECK(std::string(login) == "u0_a125");
  CHECK(call("getlogin_r", {h2g(login), 4}) == err::erange);
}
TEST_CASE("fortified readlink truncates without a terminator and checks the destination") {
  Thread thread;
  char buffer[] = "xx";
  auto path = h2g("/proc/self/exe");
  CHECK(call("__readlink_chk", {path, h2g(buffer), 1, 1}) == 1);
  CHECK(std::string(buffer) == "/x");
  CHECK(call("__readlinkat_chk", {0, path, h2g(buffer), 2, 1}) == -1);
  CHECK(*thread.thread.errno_location() == err::eoverflow);
  CHECK(std::string(buffer) == "/x");
}
TEST_CASE("libc B: guest setjmp register layout and longjmp writeback") {
  Thread thread;
  auto& cpu = thread.thread.cpu();
  std::uint64_t buffer[32]{};
  for (int i = 18; i <= 30; ++i) cpu.set_x(i, 1000 + i);
  for (int i = 8; i <= 15; ++i) cpu.set_v(i, {2000u + static_cast<unsigned>(i), 55});
  cpu.set_sp(0x30000);
  thread.thread.blocked_signals = 0x40;
  auto p = library().find_symbol("sigsetjmp");
  cpu.set_x(0, h2g(buffer));
  cpu.set_x(1, 1);
  hle::dispatch(thread.thread, function_id(p));
  CHECK(cpu.x(0) == 0);
  CHECK(buffer[2] == 1030);
  CHECK(buffer[3] == 0x30000);
  CHECK(buffer[15] == 1019);
  CHECK(buffer[22] == 2008);
  CHECK(buffer[1] == 0x40);
  for (int i = 18; i <= 30; ++i) cpu.set_x(i, 0);
  thread.thread.blocked_signals = 0;
  cpu.set_sp(0x40000);
  cpu.set_x(0, h2g(buffer));
  cpu.set_x(1, 0);
  hle::dispatch(thread.thread, function_id(library().find_symbol("longjmp")));
  CHECK(cpu.x(0) == 1);
  CHECK(cpu.x(19) == 1019);
  CHECK(cpu.pc() == 1030);
  CHECK(cpu.sp() == 0x30000);
  CHECK(cpu.v(8).lo == 2008);
  CHECK(thread.thread.blocked_signals == 0x40);
}
TEST_CASE("libc B: Winsock sockaddr conversion and nonblocking UDP") {
  Thread thread;
  auto fd = call("socket", {2, 2 | o_nonblock, 0});
  REQUIRE(fd >= 0);
  struct Address {
    std::uint16_t family, port;
    std::uint32_t ip;
    std::uint8_t zero[8];
  } address{2, 0, 0x0100007f, {}};
  REQUIRE(call("bind", {static_cast<unsigned>(fd), h2g(&address), 16}) == 0);
  std::uint32_t size = 16;
  REQUIRE(call("getsockname", {static_cast<unsigned>(fd), h2g(&address), h2g(&size)}) == 0);
  CHECK(address.family == 2);
  CHECK(address.port != 0);
  CHECK(size == 16);
  CHECK(call("sendto", {static_cast<unsigned>(fd), h2g("data"), 4, 0, h2g(&address), 16}) == 4);
  PollFd pollfd{static_cast<int>(fd), 1, 0};
  REQUIRE(fd_poll(&pollfd, 1, 100) == 1);
  char data[8]{};
  CHECK(call("recv", {static_cast<unsigned>(fd), h2g(data), sizeof(data), 0}) == 4);
  CHECK(std::string(data) == "data");
  CHECK(call("recv", {static_cast<unsigned>(fd), h2g(data), sizeof(data), 0}) == -1);
  CHECK(*thread.thread.errno_location() == err::eagain);
  FdTable::get().close(fd);
  unsigned char ipv6[16]{};
  CHECK(call("inet_pton", {10, h2g("::1"), h2g(ipv6)}) == 1);
  CHECK(ipv6[15] == 1);
}
TEST_CASE("libc B: CMSG_NXTHDR returns a zeroed next header that fits, like bionic") {
  Thread thread;
  // msquic's datapath: a zeroed 48-byte control buffer, a 20-byte first
  // header, then the second header is filled after CMSG_NXTHDR returns it.
  alignas(8) unsigned char control[48]{};
  std::uint64_t first_len = 20;
  std::memcpy(control, &first_len, sizeof(first_len));
  struct {
    std::uint64_t name;
    std::uint32_t namelen, pad;
    std::uint64_t iov, iovlen, control, controllen;
    std::int32_t flags, pad2;
  } message{0, 0, 0, 0, 0, h2g(control), sizeof(control), 0, 0};
  CHECK(call("__cmsg_nxthdr", {h2g(&message), h2g(control)}) == h2g(control + 24));
  message.controllen = 39;  // the next header no longer fits
  CHECK(call("__cmsg_nxthdr", {h2g(&message), h2g(control)}) == 0);
}
TEST_CASE("libc B: socketpair messages scanf signal ABI and timers") {
  Thread thread;
  int pair[2];
  REQUIRE(call("socketpair", {1, 1 | o_nonblock, 0, h2g(pair)}) == 0);
  CHECK(fd_write(pair[0], "abc", 3) == 3);
  char bytes[4]{};
  CHECK(fd_read(pair[1], bytes, 3) == 3);
  CHECK(std::string(bytes) == "abc");
  FdTable::get().close(pair[0]);
  CHECK(fd_read(pair[1], bytes, 1) == 0);
  FdTable::get().close(pair[1]);
  char input[] = "123 abcd 0xff 2.5";
  auto stream = call("fmemopen", {h2g(input), sizeof(input) - 1, h2g("r")});
  int n = 0;
  char word[8]{};
  unsigned hex = 0;
  double d = 0;
  CHECK(call("fscanf", {static_cast<GuestAddr>(stream), h2g("%d %7s %x %lf"), h2g(&n), h2g(word),
                        h2g(&hex), h2g(&d)}) == 4);
  CHECK(n == 123);
  CHECK(std::string(word) == "abcd");
  CHECK(hex == 255);
  CHECK(d == 2.5);
  call("fclose", {static_cast<GuestAddr>(stream)});
  struct Action {
    std::uint32_t flags, pad;
    GuestAddr handler;
    std::uint64_t mask;
    GuestAddr restorer;
  } action{0x10000004, 0, 0x123456, 0x1000, 0}, old{};
  CHECK(call("sigaction", {10, h2g(&action), 0}) == 0);
  CHECK(call("sigaction", {10, 0, h2g(&old)}) == 0);
  CHECK(old.handler == action.handler);
  CHECK(old.flags == action.flags);
  CHECK(old.mask == action.mask);
  std::uint64_t mask = 1ull << 11;
  std::uint64_t previous_mask;
  signals::set_mask(thread.thread, 0, &mask, &previous_mask);
  signals::send_to_thread(thread.thread.tid(), {12});
  int signo = 0;
  CHECK(call("sigwait", {h2g(&mask), h2g(&signo)}) == 0);
  CHECK(signo == 12);
  CHECK(thread.thread.pending_signals == 0);
  signals::set_mask(thread.thread, 2, &previous_mask, nullptr);
  GuestAddr timer = 0;
  struct Event {
    std::uint64_t value;
    int signal, notify;
    char reserved[48];
  } ev{0, 0, 1, {}};
  REQUIRE(call("timer_create", {1, h2g(&ev), h2g(&timer)}) == 0);
  Timespec spec[2] = {{0, 0}, {1, 0}}, remaining[2]{};
  CHECK(call("timer_settime", {timer, 0, h2g(spec), 0}) == 0);
  CHECK(call("timer_gettime", {timer, h2g(remaining)}) == 0);
  CHECK(remaining[1].sec == 0);
  CHECK(remaining[1].nsec > 0);
  CHECK(call("timer_delete", {timer}) == 0);
}
TEST_CASE("libc B: bionic resolver data and error numbering") {
  Thread thread;
  struct Info {
    int flags, family, type, protocol;
    std::uint32_t size, pad;
    GuestAddr canonical, address, next;
  } hints{4 | 8, 10, 2, 17, 0, 0, 0, 0, 0};
  GuestAddr out = 0;
  REQUIRE(call("getaddrinfo", {h2g("::1"), h2g("2345"), h2g(&hints), h2g(&out)}) == 0);
  REQUIRE(out != 0);
  auto* info = g2h<Info>(out);
  CHECK(info->family == 10);
  CHECK(info->size == 28);
  REQUIRE(info->address != 0);
  CHECK(*g2h<std::uint16_t>(info->address) == 10);
  CHECK(g2h<unsigned char>(info->address)[23] == 1);
  call("freeaddrinfo", {out});
  hints.family = 999;
  CHECK(call("getaddrinfo", {h2g("localhost"), 0, h2g(&hints), h2g(&out)}) == 5);
  CHECK(out == 0);
  GuestAddr interfaces = 0;
  CHECK(call("getifaddrs", {h2g(&interfaces)}) == 0);
  REQUIRE(interfaces != 0);
  call("freeifaddrs", {interfaces});
}
TEST_CASE("libc B: memfd seals positional I/O and UTF-8 streams") {
  Thread thread;
  int fd = call("memfd_create", {h2g("test"), 3});
  REQUIRE(fd >= 0);
  CHECK(fd_write(fd, "abcd", 4) == 4);
  CHECK(fd_fcntl(fd, 1033, 4) == 0);
  CHECK(fd_write(fd, "e", 1) == -err::eperm);
  CHECK(fd_fcntl(fd, 1034, 0) == 4);
  CHECK(fd_fcntl(fd, 1033, 8) == 0);
  CHECK(fd_pwrite(fd, "x", 1, 0) == -err::eperm);
  char bytes[4];
  CHECK(fd_pread(fd, bytes, 4, 0) == 4);
  CHECK(std::string(bytes, 4) == "abcd");
  FdTable::get().close(fd);
  // A shared mapping (liblinkernsbypass patches a library copy through one):
  // the bytes move to a host file, and descriptor I/O, the mapping, size and
  // seals stay one object. The file is in the host cache and goes on close.
  fd = call("memfd_create", {h2g("shared"), 2});
  REQUIRE(fd >= 0);
  const auto u = static_cast<std::uint64_t>(fd);
  CHECK(fd_write(fd, "abcd", 4) == 4);
  REQUIRE(call("ftruncate", {u, 8192}) == 0);
  auto view = call("mmap", {0, 8192, 3, 1, u, 0});
  REQUIRE(view > 0);
  CHECK(std::string(g2h<char>(view), 4) == "abcd");
  std::memcpy(g2h<char>(view) + 4096, "efgh", 4);
  CHECK(fd_pread(fd, bytes, 4, 4096) == 4);
  CHECK(std::string(bytes, 4) == "efgh");
  CHECK(fd_pwrite(fd, "ijkl", 4, 0) == 4);
  CHECK(std::string(g2h<char>(view), 4) == "ijkl");
  CHECK(fd_seek(fd, 0, 2) == 8192);
  CHECK(fd_fcntl(fd, 1033, 2 | 4) == 0);
  CHECK(call("ftruncate", {u, 4096}) == -1);
  CHECK(fd_pwrite(fd, "m", 1, 8192) == -err::eperm);
  const auto memfd_dir = process_config().cache_dir / "memfd";
  CHECK(std::distance(std::filesystem::directory_iterator(memfd_dir), {}) == 1);
  CHECK(call("munmap", {static_cast<GuestAddr>(view), 8192}) == 0);
  FdTable::get().close(fd);
  CHECK(std::filesystem::is_empty(memfd_dir));
  char buffer[32]{};
  auto file = call("fmemopen", {h2g(buffer), 32, h2g("w+")});
  REQUIRE(file);
  CHECK(call("fputwc", {0x1f680, static_cast<GuestAddr>(file)}) == 0x1f680);
  CHECK(call("fseek", {static_cast<GuestAddr>(file), 0, 0}) == 0);
  CHECK(call("getwc", {static_cast<GuestAddr>(file)}) == 0x1f680);
  CHECK(call("fclose", {static_cast<GuestAddr>(file)}) == 0);
}
TEST_CASE(
    "libc B: epoll edges rearm after drain and preserve duplicate "
    "descriptions") {
  Thread thread;
  int pipes[2];
  REQUIRE(call("pipe2", {h2g(pipes), o_nonblock}) == 0);
  auto ep = call("epoll_create1", {0});
  struct Event {
    std::uint32_t events, pad;
    std::uint64_t data;
  } event{0x80000001u, 0, 77}, out[2]{};
  REQUIRE(call("epoll_ctl",
               {static_cast<unsigned>(ep), 1, static_cast<unsigned>(pipes[0]), h2g(&event)}) == 0);
  REQUIRE(fd_write(pipes[1], "ab", 2) == 2);
  CHECK(call("epoll_wait", {static_cast<unsigned>(ep), h2g(out), 2, 0}) == 1);
  CHECK(call("epoll_wait", {static_cast<unsigned>(ep), h2g(out), 2, 0}) == 0);
  char byte;
  REQUIRE(fd_read(pipes[0], &byte, 1) == 1);
  CHECK(call("epoll_wait", {static_cast<unsigned>(ep), h2g(out), 2, 0}) == 0);
  REQUIRE(fd_read(pipes[0], &byte, 1) == 1);
  REQUIRE(fd_write(pipes[1], "c", 1) == 1);
  CHECK(call("epoll_wait", {static_cast<unsigned>(ep), h2g(out), 2, 0}) == 1);
  auto duplicate = FdTable::get().duplicate(pipes[0], 0, false);
  FdTable::get().close(pipes[0]);
  int replacement[2];
  REQUIRE(call("pipe2", {h2g(replacement), o_nonblock}) == 0);
  REQUIRE(replacement[0] == pipes[0]);
  event.data = 88;
  REQUIRE(call("epoll_ctl", {static_cast<unsigned>(ep), 1, static_cast<unsigned>(replacement[0]),
                             h2g(&event)}) == 0);
  REQUIRE(fd_write(replacement[1], "x", 1) == 1);
  CHECK(call("epoll_wait", {static_cast<unsigned>(ep), h2g(out), 2, 0}) == 1);
  CHECK(out[0].data == 88);
  for (int fd : {replacement[0], replacement[1], pipes[1], duplicate, static_cast<int>(ep)})
    FdTable::get().close(fd);
}

TEST_CASE("libc B: socket timeouts WAITALL PEEK and half-close") {
  Thread thread;
  int pair[2];
  REQUIRE(call("socketpair", {1, 1, 0, h2g(pair)}) == 0);
  Timeval timeout{0, 3000};
  REQUIRE(call("setsockopt", {static_cast<unsigned>(pair[0]), 1, 20, h2g(&timeout), 16}) == 0);
  char data[8]{};
  CHECK(call("recv", {static_cast<unsigned>(pair[0]), h2g(data), 1, 0}) == -1);
  CHECK(*thread.thread.errno_location() == err::eagain);
  REQUIRE(fd_write(pair[1], "ab", 2) == 2);
  CHECK(call("recv", {static_cast<unsigned>(pair[0]), h2g(data), 2, 2}) == 2);
  CHECK(std::string(data, 2) == "ab");
  CHECK(call("recv", {static_cast<unsigned>(pair[0]), h2g(data), 2, 0}) == 2);
  timeout = {0, 0};
  REQUIRE(call("setsockopt", {static_cast<unsigned>(pair[0]), 1, 20, h2g(&timeout), 16}) == 0);
  std::thread writer([&] {
    Thread t(1070);
    REQUIRE(fd_write(pair[1], "12", 2) == 2);
    sleep_until(t.thread, monotonic_ns() + 3000000);
    REQUIRE(fd_write(pair[1], "34", 2) == 2);
    CHECK(call("shutdown", {static_cast<unsigned>(pair[1]), 1}) == 0);
  });
  CHECK(call("recv", {static_cast<unsigned>(pair[0]), h2g(data), 4, 0x100}) == 4);
  CHECK(std::string(data, 4) == "1234");
  CHECK(call("recv", {static_cast<unsigned>(pair[0]), h2g(data), 1, 0}) == 0);
  writer.join();
  FdTable::get().close(pair[0]);
  FdTable::get().close(pair[1]);
}
