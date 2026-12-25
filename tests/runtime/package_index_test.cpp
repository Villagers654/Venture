#include "android/package_assets.h"
#include "android_fixtures.h"
#include "common/android/archive.h"

#include <doctest/doctest.h>
#include <algorithm>
#include <array>
#include <barrier>
#include <fstream>
#include <stdexcept>
#include <thread>

using namespace venture;
using namespace venture::android;

TEST_CASE("android ZIP: importer preserves exact names, order and original file ordinals") {
  Archive archive(test::android_fixture_dir() / "indexed.apk");
  const auto& entries = archive.entries();
  REQUIRE(entries.size() == 260);
  CHECK(entries[0].index == 1);  // The ZIP starts with an explicit directory.
  CHECK(entries[2].name == entries[0].name);
  CHECK(archive.find("assets/names/File") == &entries[0]);
  CHECK(archive.find("assets/names/file") == &entries[1]);
  CHECK_FALSE(archive.find("assets/names/FILE"));
  CHECK_FALSE(archive.find("assets/names/"));
  auto read = [&](const Archive::Entry& entry) {
    const auto data = archive.read(entry);
    return std::string(data.begin(), data.end());
  };
  CHECK(read(entries[0]) == "first");
  CHECK(read(entries[1]) == "lower");
  CHECK(read(entries[2]) == "second");
  for (unsigned i = 0; i < 256; ++i) {
    auto* entry = archive.find("assets/batch/" + std::to_string(i));
    REQUIRE(entry == &entries[4 + i]);
    CHECK(read(*entry) == std::to_string(i));
  }
}

TEST_CASE("android ZIP: streamed members preserve bytes and recover after a cancelled or failed sink") {
  Archive archive(test::android_fixture_dir() / "test.apk");
  for (auto name : {"assets/empty.bin", "assets/plain.bin", "assets/random.bin", "assets/sub/nested.txt"}) {
    CAPTURE(name);
    const auto* entry = archive.find(name);
    REQUIRE(entry);
    std::stop_source stop;
    stop.request_stop();
    CHECK_THROWS(archive.extract(*entry, [](auto) {}, stop.get_token()));
    if (entry->size)
      CHECK_THROWS(archive.extract(*entry, [](auto) { throw std::runtime_error("sink failed"); }));
    std::vector<std::uint8_t> bytes;
    archive.extract(*entry, [&](auto chunk) { bytes.insert(bytes.end(), chunk.begin(), chunk.end()); });
    CHECK(bytes == archive.read(*entry));
  }
  Archive bad(test::android_fixture_dir() / "bad-crc.apk");
  const auto* damaged = bad.find("assets/deflated.bin");
  REQUIRE(damaged);
  CHECK_THROWS(bad.extract(*damaged, [](auto) {}));
}

TEST_CASE("android ZIP: forward skips and seeks account for local names and extra fields") {
  Archive archive(test::android_fixture_dir() / "zip-gaps.apk");
  for (unsigned gap : {256, 15, 410, 257, 255, 256}) {
    CAPTURE(gap);
    const auto* entry = archive.find(std::string(gap - 8, 'x'));
    REQUIRE(entry);
    const std::vector<std::uint8_t> expected(gap + 2, static_cast<std::uint8_t>(gap % 251));
    CHECK(archive.read(*entry) == expected);
    std::vector<std::uint8_t> streamed;
    archive.extract(*entry, [&](auto chunk) { streamed.insert(streamed.end(), chunk.begin(), chunk.end()); });
    CHECK(streamed == expected);
  }
}

TEST_CASE("android ZIP: file listing and concurrent first access agree on the stored range") {
  auto& assets = PackageAssets::get();
  REQUIRE(assets.open_apk(test::android_fixture("indexed.apk")));
  CHECK(assets.list("assets/names/") == std::vector<std::string>{"File", "empty", "file"});
  CHECK(assets.list_files("assets/names") == std::vector<std::string>{"File", "file"});
  CHECK(assets.list_files("assets/names/File/") == std::vector<std::string>{"child"});
  CHECK(assets.list_files("assets/names/empty").empty());
  CHECK_FALSE(assets.find("assets/names/FILE"));

  constexpr auto name = "assets/names/File";
  std::array<std::uint64_t, 8> offsets{};
  std::barrier start(static_cast<std::ptrdiff_t>(offsets.size()));
  std::vector<std::jthread> readers;
  for (std::size_t i = 0; i < offsets.size(); ++i) {
    readers.emplace_back([&, i] {
      start.arrive_and_wait();
      if (i % 2) {
        auto entry = assets.find(name);
        if (entry && entry->size == 5) offsets[i] = entry->data_offset;
      } else {
        auto stream = assets.open(name);
        std::string host;
        char bytes[5];
        if (stream && stream->read(bytes, 5) == 5 && std::string_view(bytes, 5) == "first")
          stream->file_range(&host, &offsets[i]);
      }
    });
  }
  for (auto& reader : readers) reader.join();
  REQUIRE(offsets.front() > 0);
  for (auto offset : offsets) CHECK(offset == offsets.front());
  std::ifstream file(test::android_fixture_dir() / "indexed.apk", std::ios::binary);
  file.seekg(static_cast<std::streamoff>(offsets.front()));
  char bytes[5];
  REQUIRE(file.read(bytes, 5));
  CHECK(std::string_view(bytes, 5) == "first");
  auto compressed = assets.find("assets/names/file");
  REQUIRE(compressed);
  CHECK(compressed->compressed);
  CHECK(compressed->data_offset == 0);
}

TEST_CASE("android ZIP: local header errors stay with their entry and mount") {
  auto& assets = PackageAssets::get();
  REQUIRE(assets.open_apk(test::android_fixture("bad-local.apk")));
  CHECK(assets.list_files("assets/names") == std::vector<std::string>{"File", "file"});
  CHECK_FALSE(assets.find("assets/names/file"));
  CHECK_FALSE(assets.open("assets/names/file"));
  CHECK(assets.open("assets/names/File"));
  REQUIRE(assets.open_apk(test::android_fixture("indexed.apk")));
  auto stream = assets.open("assets/names/file");
  REQUIRE(stream);
  char bytes[5];
  REQUIRE(stream->read(bytes, 5) == 5);
  CHECK(std::string_view(bytes, 5) == "lower");
}

TEST_CASE("android ZIP: expansion aliases keep their own ranges across remounts") {
  auto& assets = PackageAssets::get();
  REQUIRE(assets.open_apk(test::android_fixture("test.apk")));
  auto original = assets.open("assets/plain.bin");
  REQUIRE(original);
  auto expansion = assets.open("main.test.obb/assets/plain.bin");
  REQUIRE(expansion);
  std::string host;
  std::uint64_t offset = 0;
  REQUIRE(expansion->file_range(&host, &offset));
  CHECK(std::filesystem::path(host).filename() == "main.test.obb");
  auto entry = assets.find("main.test.obb/assets/plain.bin");
  REQUIRE(entry);
  CHECK(entry->data_offset == offset);
  CHECK(assets.list_files("main.test.obb/assets") == std::vector<std::string>{"obb.txt", "plain.bin"});

  REQUIRE(assets.open_obb(test::android_fixture("main.test.obb")));
  const auto qualified = assets.find("main.test.obb/assets/plain.bin");
  REQUIRE(qualified);
  CHECK(qualified->name == "assets/plain.bin");
  CHECK(qualified->size == expansion->length());
  auto plain = assets.find("assets/plain.bin");
  REQUIRE(plain);
  CHECK(plain->size == 262144);
  REQUIRE(assets.open_apk(test::android_fixture("indexed.apk")));
  // Both streams still point at their original archives and keep independent cursors.
  std::string text(expansion->length(), ' ');
  REQUIRE(expansion->read(text.data(), 4) == 4);
  REQUIRE(expansion->read(text.data() + 4, text.size() - 4) == static_cast<std::int64_t>(text.size() - 4));
  CHECK(text == "must not override APK");
  std::array<unsigned char, 4> bytes{};
  REQUIRE(original->seek(254, 0) == 254);
  REQUIRE(original->read(bytes.data(), bytes.size()) == 4);
  CHECK(bytes == std::array<unsigned char, 4>{254, 255, 0, 1});
  REQUIRE(original->seek(0, 0) == 0);
  REQUIRE(original->read(bytes.data(), bytes.size()) == 4);
  CHECK(bytes == std::array<unsigned char, 4>{0, 1, 2, 3});
}

TEST_CASE("android ZIP: a rejected expansion contributes no names and later patches still mount") {
  auto& assets = PackageAssets::get();
  REQUIRE(assets.open_apk(test::android_fixture("expansions/base.apk")));
  const auto check = [&] {
    CHECK(assets.list("assets/levels") == std::vector<std::string>{"base", "both", "empty", "same"});
    CHECK(assets.list_files("assets/levels") == std::vector<std::string>{"base", "both", "same"});
    CHECK(assets.list_files("assets/levels/both") == std::vector<std::string>{"child"});
    CHECK_FALSE(assets.find("assets/levels/rejected"));
    CHECK_FALSE(assets.find("patch.2.test.obb/assets/levels/rejected"));
    CHECK(assets.list("patch.2.test.obb").empty());
    const auto main = assets.find("assets/levels/same");
    const auto patch = assets.find("patch.3.test.obb/assets/levels/same");
    REQUIRE(main);
    REQUIRE(patch);
    CHECK(main->size == 4);
    CHECK(patch->size == 5);
  };
  check();
  CHECK_FALSE(assets.open_obb(test::android_fixture("expansions/patch.2.test.obb")));
  check();
}

TEST_CASE("android ZIP: growing the index preserves old keys and sorted expansion aliases") {
  auto& assets = PackageAssets::get();
  REQUIRE(assets.open_apk(test::android_fixture("indexed.apk")));
  auto early = assets.open("assets/names/file");
  REQUIRE(early);
  CHECK(assets.list("assets/scenes").empty());
  REQUIRE(assets.open_obb(test::android_fixture("catalog.obb")));
  const auto folders = assets.list("assets/scenes");
  REQUIRE(folders.size() == 401);
  CHECK(std::is_sorted(folders.begin(), folders.end()));
  CHECK(folders.back() == "empty");
  CHECK(assets.list_files("assets/scenes").empty());
  CHECK_FALSE(assets.find("assets/scenes/empty/"));
  CHECK(assets.list("catalog.obb/assets/scenes/") == folders);
  REQUIRE(assets.open_obb(test::android_fixture("catalog.obb")));
  CHECK(assets.list("assets/scenes") == folders);
  for (unsigned i = 0; i < 400; ++i) {
    auto path = "assets/scenes/" + folders[i] + "/image.bin";
    auto original = assets.find(path);
    auto alias = assets.find("catalog.obb/" + path);
    REQUIRE(original);
    REQUIRE(alias);
    CHECK(original->data_offset == alias->data_offset);
    CHECK(original->size == std::to_string(i).size());
  }
  auto base = assets.find("assets/names/File");
  auto shadow = assets.find("catalog.obb/assets/names/File");
  REQUIRE(base);
  REQUIRE(shadow);
  CHECK(base->size == 5);
  CHECK(shadow->size == 9);
  auto late = assets.open("catalog.obb/assets/scenes/277/image.bin");
  REQUIRE(late);
  REQUIRE(assets.open_apk(test::android_fixture("test.apk")));
  CHECK(assets.list("assets/scenes").empty());
  char data[5];
  REQUIRE(early->read(data, 5) == 5);
  CHECK(std::string_view(data, 5) == "lower");
  REQUIRE(late->read(data, 5) == 3);
  CHECK(std::string_view(data, 3) == "277");
}

TEST_CASE("android ZIP: concurrent first directory listings keep one complete snapshot during remount") {
  auto& assets = PackageAssets::get();
  const auto with_batch = test::android_fixture("indexed.apk");
  const auto without_batch = test::android_fixture("test.apk");
  REQUIRE(assets.open_apk(with_batch));
  std::vector<std::string> expected;
  for (unsigned i = 0; i < 256; ++i) expected.push_back(std::to_string(i));
  std::sort(expected.begin(), expected.end());
  std::array<bool, 6> valid{};
  std::barrier start(static_cast<std::ptrdiff_t>(valid.size() + 1));
  std::vector<std::jthread> readers;
  for (std::size_t i = 0; i < valid.size(); ++i) {
    readers.emplace_back([&, i] {
      start.arrive_and_wait();
      valid[i] = true;
      for (int round = 0; round < 48; ++round) {
        auto names = i % 2 ? assets.list("assets/batch") : assets.list_files("assets/batch/");
        if (!names.empty() && names != expected) valid[i] = false;
      }
    });
  }
  start.arrive_and_wait();
  for (int i = 0; i < 12; ++i) REQUIRE(assets.open_apk(i % 2 ? with_batch : without_batch));
  readers.clear();
  for (auto ok : valid) CHECK(ok);
  CHECK(assets.list_files("assets/batch") == expected);
}
