#include "common/environment.h"
#include "common/file_ops.h"
#include "common/platform/read_file.h"
#include <doctest/doctest.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>
#include <fstream>
#include <set>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif

using namespace venture;
TEST_CASE("Venture migration renames atomically and preserves existing defaults") {
  const auto root = fs::temp_directory_path() / ("venture-migrate-" + random_account_key());
  struct Cleanup { fs::path root; ~Cleanup() { remove_tree(root.parent_path(), root); } } cleanup{root};
  const auto old = root / "legacy", current = root / "current";
  CHECK(paths::migrate_data_dir(current, old) == current);
  paths::atomic_write(old / "accounts/index.json", "unchanged index");
  CHECK(paths::migrate_data_dir(current, old) == current);
  CHECK_FALSE(fs::exists(old));
  CHECK(paths::read(current / "accounts/index.json") == "unchanged index");
  paths::atomic_write(old / "keep", "older profile");
  CHECK(paths::migrate_data_dir(current, old) == current);
  CHECK(paths::read(old / "keep") == "older profile");
}
TEST_CASE("Venture migration failure keeps legacy data and retries") {
  const auto root = fs::temp_directory_path() / ("venture-retry-" + random_account_key());
  struct Cleanup { fs::path root; ~Cleanup() { remove_tree(root.parent_path(), root); } } cleanup{root};
  const auto old = root / "legacy", current = root / "missing-parent/current";
  paths::atomic_write(old / "save", "game save");
  CHECK(paths::migrate_data_dir(current, old) == old);
  CHECK(paths::read(old / "save") == "game save");
  fs::create_directory(current.parent_path());
  CHECK(paths::migrate_data_dir(current, old) == current);
  CHECK(paths::read(current / "save") == "game save");
  CHECK_FALSE(fs::exists(old));
}
TEST_CASE("OBB file publication and cleanup support long per-account paths") {
  const auto root = fs::temp_directory_path() / ("venture-long-" + random_account_key());
  struct Cleanup { fs::path root; ~Cleanup() { remove_tree(root.parent_path(), root); } } cleanup{root};
  const auto view = root / std::string(80, 'a') / std::string(80, 'b');
  fs::create_directories(view);
  const auto target = view / (std::string(100, 'c') + ".bundle");
  REQUIRE(target.native().size() > 260);
  paths::atomic_write(root / "source", "downloaded bytes");
  paths::replace_file(root / "source", target);
  CHECK_FALSE(is_link(target));
  CHECK(paths::read(target) == "downloaded bytes");
  // Publication must open its temporary file through the extended namespace,
  // not only support a long destination in replace_file().
  paths::atomic_write(target, "replacement generation");
  CHECK(paths::read(target) == "replacement generation");
  remove_tree(root, target);
  CHECK_FALSE(fs::exists(target));
}
static void check_publication(std::size_t first_size, std::size_t second_size, int rounds) {
  const auto root = fs::temp_directory_path() / ("venture-read-" + random_account_key());
  struct Cleanup {
    fs::path root;
    ~Cleanup() { remove_tree(root.parent_path(), root); }
  } cleanup{root};
  const auto file = root / "manifest";
  const std::string first(first_size, 'A'), second(second_size, 'B');
  paths::atomic_write(file, first);
  std::atomic<bool> ready = false, done = false;
  std::exception_ptr reader_error, writer_error;
  std::uint64_t reads = 0;
  std::jthread reader([&] {
    try {
      do {
        ready = true;
        if (!paths::within(root, file))
          throw std::runtime_error("Published manifest escaped its root");
        auto text = paths::read(file);
        if (text != first && text != second)
          throw std::runtime_error("Reader saw a partial generation");
        ++reads;
      } while (!done);
    } catch (...) { reader_error = std::current_exception(); }
  });
  while (!ready) std::this_thread::yield();
  try {
    for (int i = 0; i < rounds; ++i) paths::atomic_write(file, i % 2 ? first : second);
  } catch (...) { writer_error = std::current_exception(); }
  done = true;
  reader.join();
  std::string reader_message, writer_message;
  if (reader_error) {
    try { std::rethrow_exception(reader_error); }
    catch (const std::exception& e) { reader_message = e.what(); }
  }
  if (writer_error) {
    try { std::rethrow_exception(writer_error); }
    catch (const std::exception& e) { writer_message = e.what(); }
  }
  INFO(reader_message, " / ", writer_message);
  CHECK_FALSE(reader_error);
  REQUIRE_FALSE(writer_error);
  CHECK(reads > 0);
  CHECK(paths::read(file) == first);
  CHECK(paths::read(root / "manifest", first.size()) == first);
  CHECK_THROWS(paths::read(file, first.size() - 1));
  paths::atomic_write(file, "");
  CHECK(paths::read(file).empty());
  CHECK_THROWS(paths::read(root / "absent"));
}

TEST_CASE("local readers permit atomic publication and see a complete generation") {
  check_publication(4u << 20, 4u << 20, 32);
  check_publication(127, 16385, 512);
}

TEST_CASE("local file reads require complete chunks") {
  using paths::detail::read_sized;
  unsigned calls = 0;
  const auto parts = [&](char* out, std::size_t size) noexcept {
    const auto n = std::min<std::size_t>(size, 7);
    std::fill_n(out, n, static_cast<char>('a' + calls++));
    return n;
  };
  CHECK(read_sized(0, parts).empty());
  CHECK(calls == 0);
  CHECK(read_sized(17, parts) == "aaaaaaabbbbbbbccc");
  CHECK(calls == 3);
  const auto truncated = [&](char* out, std::size_t size) noexcept {
    return calls == 3 ? parts(out, size) : std::size_t{0};
  };
  CHECK_THROWS_AS(read_sized(8, truncated), std::runtime_error);
  CHECK(calls == 4);
}

TEST_CASE("local file reads keep binary bytes and enforce limits") {
  const auto root = fs::temp_directory_path() / ("venture-binary-" + random_account_key());
  struct Cleanup { fs::path root; ~Cleanup() { remove_tree(root.parent_path(), root); } } cleanup{root};
  const auto file = root / "cache";
  for (const auto length : {0u, 1u, 15u, 16u, 22u, 23u, 4097u, 16383u, 16384u, 16385u, 131111u}) {
    CAPTURE(length);
    std::string value(length, '\0');
    for (unsigned i = 0; i < length; ++i) value[i] = char(i * 17u);
    paths::atomic_write(file, value);
    CHECK(paths::read(file, length) == value);
    if (length) CHECK_THROWS_AS(paths::read(file, length - 1), std::runtime_error);
  }
  CHECK_THROWS_AS(paths::read(root), std::runtime_error);
#ifdef _WIN32
  // Holding delete access makes this read fail if it loses FILE_SHARE_DELETE.
  struct Owner {
    HANDLE handle;
    ~Owner() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
  } owner{CreateFileW(file.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
  REQUIRE(owner.handle != INVALID_HANDLE_VALUE);
  CHECK(paths::read(file).size() == 131111);
#endif
#ifdef __linux__
  // procfs reports size zero even when the file has content.
  const fs::path comm = "/proc/self/comm";
  if (fs::exists(comm)) {
    const auto name = paths::read(comm);
    REQUIRE(!name.empty());
    CHECK(paths::read(comm, name.size()) == name);
    CHECK_THROWS_AS(paths::read(comm, name.size() - 1), std::runtime_error);
  }
#endif
}

TEST_CASE("cache file read benchmark" * doctest::skip()) {
  const auto root = fs::temp_directory_path() / ("venture-read-bench-" + random_account_key());
  struct Cleanup { fs::path root; ~Cleanup() { remove_tree(root.parent_path(), root); } } cleanup{root};
  const auto file = root / "cache";
  using Clock = std::chrono::steady_clock;
  struct Input { unsigned size, iterations; };
  // Warm OS page cache, from a small manifest up to a shader cache.
  for (auto [size, iterations] : {Input{256, 1024}, Input{65536, 256},
                                 Input{4u << 20, 8}, Input{16u << 20, 2}}) {
    CAPTURE(size);
    std::string input(size, '\0');
    for (unsigned i = 0; i < size; ++i) input[i] = char(i * 37u + (i >> 9));
    paths::atomic_write(file, input);
    REQUIRE(paths::read(file, size) == input);
    std::array<double, 7> samples;
    std::size_t expected = 0;
    for (unsigned i = 0; i < iterations; ++i)
      expected += input.size() + static_cast<unsigned char>(input[(i * 9973u) % size]);
    for (auto& sample : samples) {
      std::size_t sum = 0;
      const auto start = Clock::now();
      for (unsigned i = 0; i < iterations; ++i) {
        const auto text = paths::read(file, size);
        sum += text.size() + static_cast<unsigned char>(text.at((i * 9973u) % size));
      }
      sample = std::chrono::duration<double, std::nano>(Clock::now() - start).count() / iterations;
      REQUIRE(sum == expected);
    }
    std::sort(samples.begin(), samples.end());
    std::printf("cache_read bytes=%u count=%u ns=%.2f\n", size, iterations, samples[3]);
  }
}

TEST_CASE("file replacement preserves an open reader and failed publication") {
  const auto root = fs::temp_directory_path() / ("venture-replace-" + random_account_key());
  struct Cleanup { fs::path root; ~Cleanup() { remove_tree(root.parent_path(), root); } } cleanup{root};
  paths::atomic_write(root / "target", "old bytes");
#ifdef _WIN32
  // Match paths::read: Windows readers opt into replacement with SHARE_DELETE.
  struct Reader {
    HANDLE handle;
    ~Reader() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
  } reader{CreateFileW((root / "target").c_str(), GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
  REQUIRE(reader.handle != INVALID_HANDLE_VALUE);
#else
  std::ifstream reader(root / "target", std::ios::binary);
  REQUIRE(reader.is_open());
#endif
  paths::atomic_write(root / "source", "new bytes");
  paths::replace_file(root / "source", root / "target");
  CHECK(paths::read(root / "target") == "new bytes");
#ifdef _WIN32
  char bytes[9]{};
  DWORD count = 0;
  REQUIRE(ReadFile(reader.handle, bytes, sizeof(bytes), &count, nullptr));
  CHECK(std::string(bytes, count) == "old bytes");
  // A reader denying deletion must leave the old destination and source intact.
  paths::atomic_write(root / "source", "next bytes");
  {
    std::ifstream denied(root / "target", std::ios::binary);
    REQUIRE(denied.is_open());
    CHECK_THROWS(paths::replace_file(root / "source", root / "target"));
    CHECK(paths::read(root / "target") == "new bytes");
    CHECK(paths::read(root / "source") == "next bytes");
  }
  paths::replace_file(root / "source", root / "target");
  CHECK(paths::read(root / "target") == "next bytes");
  paths::atomic_write(root / "target", "new bytes");
#else
  CHECK(std::string(std::istreambuf_iterator<char>(reader), {}) == "old bytes");
#endif
  CHECK_FALSE(fs::exists(root / "source"));
  CHECK_THROWS(paths::replace_file(root / "missing", root / "target"));
  CHECK(paths::read(root / "target") == "new bytes");
}
TEST_CASE("UTF-8 path conversions never throw on bytes that are not UTF-8") {
  // libc++ path(u8string) and u8string() throw runtime_error("locale not
  // supported") for these; a guest file name may be any bytes (AimXR crash).
  const std::string latin1 = "save-\xE9t\xE9.dat", truncated = "a\xC3", overlong = "\xC0\xAF/x",
                    lone_cesu = "x\xED\xA0\x80", stray = "\x80\xBF\xFE\xFF";
  for (const auto& bytes : {latin1, truncated, overlong, lone_cesu, stray}) {
    fs::path path;
    CHECK_NOTHROW(path = paths::from_utf8(bytes));
    std::string back;
    CHECK_NOTHROW(back = paths::utf8(path));
    CHECK_NOTHROW((void)paths::generic_utf8(path));
    CHECK_NOTHROW((void)paths::utf16(bytes));
#ifdef _WIN32
    // utf8() is always valid UTF-8, so libc++ (and JSON) accept it.
    CHECK_NOTHROW((void)fs::path(std::u8string(back.begin(), back.end())));
    if (bytes != lone_cesu) CHECK(paths::guest_name(back) == bytes);
#else
    CHECK(back == bytes);
#endif
  }
  CHECK(paths::from_utf8(latin1) != paths::from_utf8("save-\xC3\xA9t\xC3\xA9.dat"));
  // Well-formed UTF-8, including 4-byte sequences, round trips unchanged.
  const std::string text = "Configura\xC3\xA7\xC3\xB5" "es/\xE6\x97\xA5\xE6\x9C\xAC/\xF0\x9F\x8E\xAF.json";
  CHECK(paths::utf8(paths::from_utf8(text)) == text);
  CHECK(paths::generic_utf8(paths::from_utf8(text)) == text);
  CHECK(paths::utf16(text) == u"Configurações/日本/\U0001F3AF.json");
  // Java's modified UTF-8 (a CESU-8 surrogate pair) names the same file.
  CHECK(paths::utf16("\xED\xA0\xBC\xED\xBE\xAF.json") == paths::utf16("\xF0\x9F\x8E\xAF.json"));
#ifdef _WIN32
  CHECK(paths::from_utf8("\xED\xA0\xBC\xED\xBE\xAF.json") == paths::from_utf8("\xF0\x9F\x8E\xAF.json"));
  CHECK(paths::utf8(fs::path(std::wstring{L'a', wchar_t(0xD800), L'b'})) == "a\xEF\xBF\xBD" "b");
  CHECK(paths::generic_utf8(fs::path(L"a\\b/c")) == "a/b/c");
#endif
}
TEST_CASE("files with non-UTF-8 and non-ASCII names keep their guest names") {
  const auto dir = fs::temp_directory_path() /
                   paths::from_utf8("venture-\xC3\xA7\xC3\xA3o-\xE6\x97\xA5-" + random_account_key());
  struct Cleanup { fs::path root; ~Cleanup() { remove_tree(root.parent_path(), root); } } cleanup{dir};
  fs::create_directories(dir);
  const std::string names[]{"\xE9t\xE9.sav", "Usu\xC3\xA1rio.json", "a:b"};
  for (const auto& name : names) paths::atomic_write(dir / paths::from_utf8(paths::host_name(name)), name);
  std::set<std::string> listed;
  for (const auto& entry : fs::directory_iterator(dir))
    listed.insert(paths::guest_name(paths::utf8(entry.path().filename())));
  CHECK(listed == std::set<std::string>(std::begin(names), std::end(names)));
  CHECK(paths::read(dir / paths::from_utf8(names[0])) == names[0]);
}
