#include "android/errors.h"
#include <doctest/doctest.h>
#include "android/asset_inflater.h"
#include "android/package_assets.h"
#include "platform/thread_priority.h"
#include <chrono>
#include <cstdio>
#include "android_fixtures.h"
#include "android_test_support.h"
#include "core/guest.h"
#include "common/paths.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <barrier>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace venture;
using namespace venture::android;

namespace {
constexpr std::uint64_t checkpoint_block = 65536;
constexpr std::uint64_t checkpoint_size = 1072 * checkpoint_block + 517;

void check_checkpoint_bytes(const unsigned char* data, std::uint64_t offset, std::size_t count) {
  for (std::size_t i = 0; i < count; ++i) {
    const auto block = (offset + i) / checkpoint_block;
    const auto index = (offset + i) % checkpoint_block;
    const auto expected = index < 4 ? block >> (8 * index) : index * 17 + (index >> 10) * 31;
    if (data[i] != static_cast<unsigned char>(expected)) FAIL("wrong asset byte at ", offset + i);
  }
}
}  // namespace

TEST_CASE("android ZIP checkpoint copy failure leaves the live decoder intact") {
  using venture::android::detail::AssetInflater;
  struct Mock final : AssetInflater {
    struct Stream {
      unsigned* state{};
      const unsigned char* next_in{};
      unsigned char* next_out{};
      unsigned avail_in{}, avail_out{};
    } stream;
    ~Mock() override {
      if (stream.state) ++*stream.state;
    }
    Step decode(std::span<std::uint8_t>) override { return {Status::error, 0}; }
    std::unique_ptr<AssetInflater> snapshot() override {
      // zlib-ng copies the stream before allocating the new state.
      return venture::android::detail::copy_inflater(*this, [](Stream* dst, Stream* src) {
        *dst = *src;
        return -4;
      });
    }
  };
  unsigned releases = 0;
  {
    Mock source;
    source.stream.state = &releases;
    CHECK_FALSE(source.snapshot());
    CHECK(releases == 0);
  }
  CHECK(releases == 1);
}

TEST_CASE("android ZIP checkpoint seeks fall back when many streams share the budget" * doctest::skip()) {
  auto& assets = PackageAssets::get();
  REQUIRE(assets.open_apk(test::android_fixture("checkpoint.apk")));
  std::vector<std::unique_ptr<AssetStream>> streams;
  std::array<unsigned char, 257> bytes;
  // 65 reservations of 2 MiB exceed the shared 128 MiB limit. Only
  // materialize the first checkpoint on each stream.
  for (unsigned i = 0; i < 65; ++i) {
    auto stream = assets.open_caller_locked("assets/blocks.bin");
    REQUIRE(stream);
    constexpr auto high = 40 * checkpoint_block;
    constexpr auto low = 35 * checkpoint_block;
    REQUIRE(stream->seek(high, 0) == high);
    REQUIRE(stream->seek(low, 0) == low);
    REQUIRE(stream->read(bytes.data(), bytes.size()) == 257);
    check_checkpoint_bytes(bytes.data(), low, bytes.size());
    streams.emplace_back(std::move(stream));
  }
  auto& last = streams.back();
  for (unsigned i = 0; i < 2; ++i) {
    REQUIRE(last->seek(0, 0) == 0);
    constexpr auto at = 37 * checkpoint_block - 2;
    REQUIRE(last->seek(at, 0) == at);
    REQUIRE(last->read(bytes.data(), bytes.size()) == 257);
    check_checkpoint_bytes(bytes.data(), at, bytes.size());
    streams.front().reset();
  }
}

TEST_CASE("android ZIP checkpoint seeks retain the right dictionary and CRC" * doctest::skip()) {
  auto& assets = PackageAssets::get();
  for (bool corrupt : {false, true}) for (bool probe : {false, true}) {
    CAPTURE(corrupt);
    CAPTURE(probe);
    REQUIRE(assets.open_apk(test::android_fixture(corrupt ? "checkpoint-crc.apk" : "checkpoint.apk")));
    auto stream = assets.open("assets/blocks.bin");
    REQUIRE(stream);
    REQUIRE(stream->length() == checkpoint_size);
    REQUIRE(stream->seek(4 * checkpoint_block, 0) == 4 * checkpoint_block);
    std::array<unsigned char, 4096> bytes;
    // A small request followed by a 4 KiB read keeps the probe decoder.
    // A larger initial skip exercises the bulk decoder instead.
    const auto first = probe ? 37 : 65533;
    REQUIRE(stream->seek(first, 0) == first);
    REQUIRE(stream->read(bytes.data(), bytes.size()) == 4096);
    check_checkpoint_bytes(bytes.data(), first, bytes.size());

    for (auto block : {982, 132, 700, 699, 35, 980, 713, 0, 1021, 550, 1021}) {
      const auto offset = std::int64_t(block) * 65536 + 65533;
      REQUIRE(stream->seek(offset, 0) == offset);
      REQUIRE(stream->read(bytes.data(), 11) == 11);
      check_checkpoint_bytes(bytes.data(), offset, 11);
      REQUIRE(stream->seek(-7, 1) == offset + 4);
      REQUIRE(stream->read(bytes.data(), bytes.size()) == 4096);
      check_checkpoint_bytes(bytes.data(), offset + 4, bytes.size());
    }
    // Old snapshots and their input offsets belong to the old mount.
    REQUIRE(assets.open_apk(test::android_fixture("test.apk")));
    REQUIRE(stream->seek(34078719, 0) == 34078719);
    REQUIRE(stream->read(bytes.data(), bytes.size()) == 4096);
    check_checkpoint_bytes(bytes.data(), 34078719, bytes.size());
    REQUIRE(stream->seek(-1, 2) == static_cast<std::int64_t>(checkpoint_size - 1));
    if (corrupt) {
      CHECK(stream->read(bytes.data(), 1) == -err::io);
      CHECK(stream->seek(0, 0) == -err::io);
      CHECK(stream->read(bytes.data(), 1) == -err::io);
    } else {
      REQUIRE(stream->read(bytes.data(), 1) == 1);
      check_checkpoint_bytes(bytes.data(), checkpoint_size - 1, 1);
      CHECK(stream->read(bytes.data(), 1) == 0);
      REQUIRE(stream->seek(-517, 2) == static_cast<std::int64_t>(checkpoint_size - 517));
      REQUIRE(stream->read(bytes.data(), bytes.size()) == 517);
      check_checkpoint_bytes(bytes.data(), checkpoint_size - 517, 517);
    }
  }
}

TEST_CASE("android ZIP checkpoint seek benchmark" * doctest::skip()) {
  auto& assets = PackageAssets::get();
  REQUIRE(assets.open_apk(test::android_fixture("checkpoint.apk")));
  constexpr std::array offsets{963, 412, 973, 700, 560, 305, 825, 612, 881, 444, 707, 661};
  for (unsigned sample = 0; sample < 5; ++sample) {
    auto stream = assets.open_caller_locked("assets/blocks.bin");
    REQUIRE(stream);
    const auto measure = [&](const char* phase, auto run) {
      const auto start = std::chrono::steady_clock::now();
      const auto before = platform::thread_cpu_time_ns();
      const auto bytes = run();
      const auto after = platform::thread_cpu_time_ns();
      const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
      std::printf("ZIPSEEK %s %u %llu %.3f %.3f\n", phase, sample, static_cast<unsigned long long>(bytes),
                  elapsed.count(), before >= 0 && after >= before ? double(after - before) / 1e6 : -1.);
    };
    std::vector<unsigned char> bytes(checkpoint_block);
    measure("sequential", [&] {
      std::uint64_t done = 0;
      while (done < checkpoint_size) {
        const auto count = stream->read(bytes.data(), bytes.size());
        REQUIRE(count > 0);
        check_checkpoint_bytes(bytes.data(), done, 8);
        done += count;
      }
      return done;
    });
    const auto seek = [&](int block) {
      const auto at = std::int64_t(block) * 65536 - 3;
      REQUIRE(stream->seek(at, 0) == at);
      REQUIRE(stream->read(bytes.data(), 64) == 64);
      check_checkpoint_bytes(bytes.data(), at, 64);
    };
    measure("first", [&] {
      seek(1050);
      return 64;
    });
    measure("repeated", [&] {
      for (const auto block : offsets) seek(block);
      return offsets.size() * 64;
    });
  }
}

TEST_CASE("android assets: the DEFLATE end marker can start on a fresh input chunk") {
  auto& assets = PackageAssets::get();
  REQUIRE(assets.open_apk(test::android_fixture("deflate-boundary.apk")));
  for (const auto first : {0, 1, 16384, 65530}) {
    CAPTURE(first);
    auto stream = assets.open("assets/boundary.bin");
    REQUIRE(stream);
    REQUIRE(stream->length() == 65531);
    std::vector<unsigned char> bytes(stream->length());
    REQUIRE(stream->read(bytes.data(), first) == first);
    REQUIRE(stream->read(bytes.data() + first, bytes.size() - first) == 65531 - first);
    REQUIRE(stream->read(bytes.data(), 1) == 0);
    for (std::size_t i = 0; i < bytes.size(); ++i)
      if (bytes[i] != i % 251) FAIL("unexpected byte at ", i);
    REQUIRE(stream->seek(0, 0) == 0);
    CHECK(stream->seek(0, 2) == 65531);
  }
  // Reading ahead for the second byte would cross a truncated block.
  // The first 777 bytes can still be read without touching its missing tail.
  REQUIRE(assets.open_apk(test::android_fixture("deflate-short.apk")));
  auto short_stream = assets.open("assets/boundary.bin");
  REQUIRE(short_stream);
  unsigned char prefix[778];
  REQUIRE(short_stream->read(prefix, 1) == 1);
  REQUIRE(short_stream->read(prefix + 1, 1) == 1);
  REQUIRE(short_stream->read(prefix + 2, 775) == 775);
  for (int i = 0; i < 777; ++i)
    if (prefix[i] != i % 251) FAIL("unexpected prefix byte at ", i);
  CHECK(short_stream->read(prefix + 777, 1) == -err::io);
  for (const char* file : {"deflate-truncated.apk", "deflate-trailing.apk", "deflate-overflow.apk"}) {
    CAPTURE(file);
    REQUIRE(assets.open_apk(test::android_fixture(file)));
    auto stream = assets.open("assets/boundary.bin");
    REQUIRE(stream);
    std::vector<unsigned char> bytes(stream->length() + 1, 0xff);
    CHECK(stream->read(bytes.data(), stream->length()) == -err::io);
    CHECK(bytes.back() == 0xff);
    CHECK(stream->read(bytes.data(), 1) == -err::io);
    CHECK(stream->seek(0, 0) == -err::io);
  }
}
namespace {
const std::filesystem::path fixture_dir = test::android_fixture_dir();
std::string path(const char* name) { return (fixture_dir / name).string(); }
std::vector<unsigned char> unhex(const std::string& text) {
  std::vector<unsigned char> bytes;
  for (std::size_t i = 0; i < text.size(); i += 2)
    bytes.push_back(static_cast<unsigned char>(std::stoi(text.substr(i, 2), nullptr, 16)));
  return bytes;
}
void check_oracle(const nlohmann::json& archive) {
  auto& assets = PackageAssets::get();
  // The oracle records the path it wrote; the archive is found by its name in
  // the fixture directory, wherever the tree was copied to.
  auto filename = archive.at("path").get<std::string>();
  filename = path(filename.substr(filename.find_last_of("/\\") + 1).c_str());
  CAPTURE(filename);
  REQUIRE(assets.open_apk(filename));
  for (const auto& e : archive.at("entries")) {
    auto name = e.at("name").get<std::string>();
    CAPTURE(name);
    auto found = assets.find(name);
    REQUIRE(found.has_value());
    CHECK(found->size == e.at("size").get<std::uint64_t>());
    CHECK(found->compressed == e.at("compressed").get<bool>());
  }
  std::map<std::string, std::unique_ptr<AssetStream>> streams;
  for (const auto& sample : archive.at("samples")) {
    auto name = sample.at("name").get<std::string>();
    CAPTURE(name);
    auto& stream = streams[name];
    if (!stream) stream = assets.open(name);
    REQUIRE(stream);
    auto offset = sample.at("offset").get<std::int64_t>();
    REQUIRE(stream->seek(offset, 0) == offset);
    auto expected = unhex(sample.at("hex"));
    std::vector<unsigned char> actual(127);
    auto read = stream->read(actual.data(), actual.size());
    REQUIRE(read == static_cast<std::int64_t>(expected.size()));
    actual.resize(static_cast<std::size_t>(read));
    CHECK(actual == expected);
  }
}
}  // namespace
TEST_CASE("android extraction: interrupted writes never publish a partial asset") {
  struct InterruptedStream final : AssetStream {
    std::uint64_t position = 0;
    bool interrupted = true;
    std::int64_t read(void* out, std::uint64_t count) override {
      if (interrupted && position == 65536) return -err::io;
      count = std::min(count, length() - position);
      std::memset(out, 'x', count);
      position += count;
      return count;
    }
    std::int64_t seek(std::int64_t offset, int) override { return position = offset; }
    std::uint64_t length() const override { return 131072; }
    bool file_range(std::string*, std::uint64_t*) const override { return false; }
  } stream;
  const auto target = fixture_dir / "interrupted-copy.dat";
  paths::atomic_write(target, "previous complete contents");
  CHECK_FALSE(extract_asset_atomic(stream, target));
  CHECK(paths::read(target) == "previous complete contents");
  CHECK(std::filesystem::file_size(target.string() + ".venture-part") == 65536);
  stream.position = 0;
  stream.interrupted = false;
  REQUIRE(extract_asset_atomic(stream, target));
  CHECK(paths::read(target) == std::string(131072, 'x'));
  CHECK_FALSE(std::filesystem::exists(target.string() + ".venture-part"));
}
TEST_CASE("android extraction: startup repairs metadata despite Unity completion marker") {
  auto& assets = PackageAssets::get();
  REQUIRE(assets.open_apk(path("unity-extraction.apk")));
  const auto files = fixture_dir / "extraction-recovery";
  const auto root = files / "il2cpp";
  const auto metadata = root / "Metadata" / "global-metadata.dat";
  const auto marker = root / "unity.ver";
  const auto resource = root / "Resources" / "test.dll-resources.dat";
  paths::atomic_write(marker, "Unity version");
  paths::atomic_write(metadata, "partial");
  REQUIRE(assets.prepare_unity_extraction(files));
  CHECK_FALSE(std::filesystem::exists(marker));
  CHECK(std::filesystem::file_size(metadata) == assets.find("assets/bin/Data/Managed/Metadata/global-metadata.dat")->size);
  CHECK(paths::read(resource) == "synthetic resources");
  CHECK(std::filesystem::exists(root / ".venture-complete"));
  const auto resource_time = std::filesystem::last_write_time(resource);
  paths::atomic_write(marker, "Unity version");
  REQUIRE(assets.prepare_unity_extraction(files));
  CHECK(paths::read(marker) == "Unity version");
  // A process can die while re-extracting even after our own previous marker.
  // Validate sizes on every launch, rather than trusting either marker alone.
  paths::atomic_write(metadata, "partial again");
  REQUIRE(assets.prepare_unity_extraction(files));
  CHECK_FALSE(std::filesystem::exists(marker));
  CHECK(std::filesystem::last_write_time(resource) == resource_time);
  CHECK(std::filesystem::file_size(metadata) == assets.find("assets/bin/Data/Managed/Metadata/global-metadata.dat")->size);
  std::filesystem::remove(metadata);
  paths::atomic_write(marker, "Unity version");
  REQUIRE(assets.prepare_unity_extraction(files));
  CHECK_FALSE(std::filesystem::exists(marker));
  CHECK(std::filesystem::exists(metadata));
  // Older, complete caches have no Venture marker. Creating it must not
  // replace valid engine files (including any handles already open on them).
  std::filesystem::remove(root / ".venture-complete");
  const auto metadata_time = std::filesystem::last_write_time(metadata);
  paths::atomic_write(marker, "Unity version");
  REQUIRE(assets.prepare_unity_extraction(files));
  CHECK(std::filesystem::last_write_time(metadata) == metadata_time);
  CHECK(std::filesystem::last_write_time(resource) == resource_time);
  CHECK(paths::read(marker) == "Unity version");
  // A changed package manifest must replace same-size stale contents too.
  paths::atomic_write(root / ".venture-complete", "older package inventory");
  paths::atomic_write(resource, std::string(std::string("synthetic resources").size(), 'x'));
  REQUIRE(assets.prepare_unity_extraction(files));
  CHECK_FALSE(std::filesystem::exists(marker));
  CHECK(paths::read(resource) == "synthetic resources");
}
TEST_CASE("android ZIP: Python zipfile oracle, stored/deflated/UTF8/ZIP64") {
  std::ifstream file(path("synthetic.json"));
  REQUIRE(file);
  auto oracles = nlohmann::json::parse(file);
  for (auto& oracle : oracles) check_oracle(oracle);
  REQUIRE(PackageAssets::get().open_apk(path("zip64.apk")));
  auto entry = PackageAssets::get().find("assets/large-offset.bin");
  REQUIRE(entry);
  CHECK(entry->data_offset > (1ull << 32));
}
TEST_CASE("android ZIP: seek boundaries, CRC failure and atomic index replacement") {
  auto& a = PackageAssets::get();
  REQUIRE(a.open_apk(path("test.apk")));
  auto plain = a.open("assets/plain.bin");
  REQUIRE(plain);
  CHECK(plain->seek(-1, 0) == -err::invalid);
  CHECK(plain->seek(INT64_MAX, 1) == -err::invalid);
  CHECK(plain->seek(0, 88) == -err::invalid);
  CHECK(plain->seek(0, 2) == 262144);
  char bytes[16];
  CHECK(plain->read(bytes, 16) == 0);
  CHECK(plain->seek(-8, 1) == 262136);
  CHECK(plain->read(bytes, 16) == 8);
  CHECK(plain->seek(1, 2) == -err::invalid);
  CHECK(plain->read(nullptr, 1) == -err::fault);
  std::string host;
  std::uint64_t offset;
  CHECK(plain->file_range(&host, &offset));
  CHECK(host == path("test.apk"));
  CHECK(a.list("assets/sub/") == std::vector<std::string>{"nested.txt"});
  auto children = a.list("assets");
  CHECK(std::find(children.begin(), children.end(), "empty-directory") != children.end());
  CHECK(a.find("main.test.obb/assets/obb.txt").has_value());
  CHECK(a.find("assets/plain.bin")->size == 262144);
  CHECK_FALSE(a.open_apk(path("truncated.apk")));
  CHECK(a.find("assets/plain.bin")->size == 262144);
  REQUIRE(a.open_apk(path("bad-crc.apk")));
  auto bad = a.open("assets/deflated.bin");
  REQUIRE(bad);
  std::vector<char> data(static_cast<std::size_t>(bad->length()));
  CHECK(bad->read(data.data(), data.size()) == -err::io);
  // The original stream still refers to the old APK even after replacement.
  CHECK(plain->seek(0, 0) == 0);
  CHECK(plain->read(bytes, 16) == 16);
  CHECK(bytes[15] == 15);
}
TEST_CASE("android ZIP: repeated seeks reuse decoded bytes and still validate the last read") {
  auto& assets = PackageAssets::get();
  REQUIRE(assets.open_apk(path("test.apk")));
  auto stream = assets.open("assets/random.bin");
  REQUIRE(stream);
  std::vector<unsigned char> reference(stream->length());
  REQUIRE(stream->read(reference.data(), reference.size()) == static_cast<std::int64_t>(reference.size()));
  auto other = assets.open("assets/random.bin");
  REQUIRE(other);
  REQUIRE(assets.open_apk(path("bad-crc.apk")));
  for (const auto pos : {131071, 5, 131077, 65000, 0, 260000, 90000, 262143}) {
    CAPTURE(pos);
    REQUIRE(stream->seek(pos, 0) == pos);
    unsigned char bytes[4096];
    auto n = std::min(sizeof(bytes), reference.size() - pos);
    REQUIRE(stream->read(bytes, sizeof(bytes)) == static_cast<std::int64_t>(n));
    CHECK(std::equal(bytes, bytes + n, reference.begin() + pos));
    CHECK(stream->seek(0, 1) == static_cast<std::int64_t>(pos + n));
    CHECK(other->seek(0, 1) == 0);
  }
  auto damaged = assets.open("assets/deflated.bin");
  REQUIRE(damaged);
  REQUIRE(damaged->seek(-10, 2) == 149990);
  REQUIRE(damaged->seek(5, 0) == 5);
  REQUIRE(damaged->seek(-1, 2) == 149999);
  char byte;
  CHECK(damaged->read(&byte, 1) == -err::io);
  CHECK(damaged->seek(5, 0) == -err::io);
}
TEST_CASE("android ZIP: short probes and bulk reads agree across rewind and CRC failure") {
  auto& assets = PackageAssets::get();
  const std::string_view pattern("Hello Venture!\0", 15);
  for (int first : {1, 64, 1023, 1024, 1025, 65536}) {
    CAPTURE(first);
    REQUIRE(assets.open_apk(path("test.apk")));
    auto stream = assets.open("assets/deflated.bin");
    REQUIRE(stream);
    REQUIRE(stream->length() == 150000);
    std::vector<char> bytes(stream->length());
    REQUIRE(stream->read(bytes.data(), first) == first);
    REQUIRE(stream->read(bytes.data() + first, 1) == 1);
    REQUIRE(stream->read(bytes.data() + first + 1, 149999 - first) == 149999 - first);
    for (std::size_t i = 0; i < bytes.size(); ++i)
      if (bytes[i] != pattern[i % pattern.size()]) FAIL("unexpected byte at ", i);
    REQUIRE(stream->seek(0, 0) == 0);
    std::vector<char> again(bytes.size());
    REQUIRE(stream->read(again.data(), again.size()) == 150000);
    CHECK(again == bytes);

    REQUIRE(assets.open_apk(path("bad-crc.apk")));
    auto damaged = assets.open("assets/deflated.bin");
    REQUIRE(damaged);
    REQUIRE(damaged->read(bytes.data(), first) == first);
    REQUIRE(damaged->read(bytes.data() + first, 149999 - first) == 149999 - first);
    CHECK(damaged->read(bytes.data(), 1) == -err::io);
    CHECK(damaged->read(bytes.data(), 1) == -err::io);
  }
}
TEST_CASE("android ZIP: a header probe followed by a large read keeps the same cursor and CRC") {
  auto& assets = PackageAssets::get();
  const std::string_view pattern("Hello Venture!\0", 15);
  for (int prefix : {1, 64, 1023, 1024}) {
    for (int next : {16383, 16384, 65536}) {
      CAPTURE(prefix);
      CAPTURE(next);
      REQUIRE(assets.open_apk(path("test.apk")));
      auto stream = assets.open("assets/deflated.bin");
      REQUIRE(stream);
      std::vector<char> bytes(stream->length());
      REQUIRE(stream->read(bytes.data(), prefix) == prefix);
      REQUIRE(stream->read(bytes.data() + prefix, next) == next);
      CHECK(stream->seek(0, 1) == prefix + next);
      const auto rest = static_cast<std::int64_t>(bytes.size()) - prefix - next;
      REQUIRE(stream->read(bytes.data() + prefix + next, rest) == rest);
      for (std::size_t i = 0; i < bytes.size(); ++i)
        if (bytes[i] != pattern[i % pattern.size()]) FAIL("unexpected byte at ", i);
      REQUIRE(stream->seek(prefix, 0) == prefix);
      REQUIRE(stream->seek(next, 1) == prefix + next);
      char byte;
      REQUIRE(stream->read(&byte, 1) == 1);
      CHECK(byte == pattern[(prefix + next) % pattern.size()]);
      REQUIRE(assets.open_apk(path("bad-crc.apk")));
      auto bad = assets.open("assets/deflated.bin");
      REQUIRE(bad);
      REQUIRE(bad->read(bytes.data(), prefix) == prefix);
      REQUIRE(bad->read(bytes.data(), next) == next);
      CHECK(bad->read(bytes.data(), rest) == -err::io);
    }
  }
}
TEST_CASE("android ZIP: buffered reads after rewind stop at the failing byte") {
  auto& assets = PackageAssets::get();
  REQUIRE(assets.open_apk(path("deflate-short.apk")));
  auto stream = assets.open("assets/boundary.bin");
  REQUIRE(stream);
  // Enough rewinds to exercise the retained prefix when memory permits.
  for (int i = 0; i < 30; ++i) {
    REQUIRE(stream->seek(700, 0) == 700);
    REQUIRE(stream->seek(10, 0) == 10);
  }
  unsigned char data[4096];
  int pos = 10;
  while (pos < 777) {
    auto n = stream->read_window(data, std::min(16, 777 - pos), sizeof(data));
    REQUIRE(n > 0);
    REQUIRE(n <= 777 - pos);
    for (int i = 0; i < n; ++i)
      if (data[i] != (pos + i) % 251) FAIL("unexpected byte at ", pos + i);
    pos += static_cast<int>(n);
  }
  CHECK(stream->seek(0, 1) == 777);
  CHECK(stream->read_window(data, 1, sizeof(data)) == -err::io);
}
TEST_CASE("android ZIP: concurrent reads on one default stream each advance the cursor once") {
  auto& assets = PackageAssets::get();
  REQUIRE(assets.open_apk(path("test.apk")));
  auto stream = assets.open("assets/random.bin");
  REQUIRE(stream);
  using Chunk = std::array<unsigned char, 63>;
  REQUIRE(stream->length() == 4161 * sizeof(Chunk));
  std::vector<Chunk> expected(4161);
  REQUIRE(stream->read(expected.data(), stream->length()) == 262143);
  REQUIRE(stream->seek(0, 0) == 0);
  std::array<std::vector<Chunk>, 4> parts;
  std::barrier start(4);
  std::vector<std::thread> workers;
  for (auto& part : parts) {
    workers.emplace_back([&stream, &start, &part] {
      start.arrive_and_wait();
      Chunk chunk{};
      while (stream->read(chunk.data(), chunk.size()) == 63) part.push_back(chunk);
    });
  }
  for (auto& worker : workers) worker.join();
  std::vector<Chunk> actual;
  for (auto& part : parts) actual.insert(actual.end(), part.begin(), part.end());
  std::sort(expected.begin(), expected.end());
  std::sort(actual.begin(), actual.end());
  CHECK(actual == expected);
  CHECK(stream->seek(0, 1) == 262143);
}
TEST_CASE("android assets: HLE read seek buffer descriptor and directory semantics") {
  using test::android_call;
  REQUIRE(PackageAssets::get().open_apk(path("test.apk")));
  auto call = [](const char* name, std::initializer_list<std::uint64_t> args = {}) {
    return test::android_call("libandroid.so", name, args).x0;
  };
  CHECK(call("AAssetManager_fromJava", {0, 0}) == 0);
  auto manager = call("AAssetManager_fromJava", {0, 1});
  REQUIRE(manager);
  auto asset = call("AAssetManager_open", {manager, h2g("plain.bin"), 2});
  REQUIRE(asset);
  CHECK(call("AAsset_getLength64", {asset}) == 262144);
  CHECK(call("AAsset_seek", {asset, 513, 0}) == 513);
  unsigned char bytes[16]{};
  CHECK(call("AAsset_read", {asset, h2g(bytes), 16}) == 16);
  CHECK(bytes[0] == 1);
  auto buffer = call("AAsset_getBuffer", {asset});
  REQUIRE(buffer);
  CHECK(g2h<unsigned char>(buffer)[255] == 255);
  CHECK(call("AAsset_getRemainingLength", {asset}) == 262144 - 529);
  CHECK(call("AAsset_isAllocated", {asset}) == 1);
  std::int64_t start = -1, len = -1;
  auto fd = static_cast<int>(call("AAsset_openFileDescriptor64", {asset, h2g(&start), h2g(&len)}));
  REQUIRE(fd >= 0);
  CHECK(start > 0);
  CHECK(len == 262144);
  CHECK(test::android_fd_path(fd) == path("test.apk"));
  test::android_close_fd(fd);
  call("AAsset_close", {asset});
  CHECK(static_cast<std::int64_t>(call("AAsset_read", {asset, h2g(bytes), 1})) == -1);
  auto compressed = call("AAssetManager_open", {manager, h2g("deflated.bin"), 1});
  REQUIRE(compressed);
  CHECK(static_cast<std::int64_t>(call("AAsset_openFileDescriptor", {compressed, h2g(&start), h2g(&len)})) ==
        -1);
  REQUIRE(call("AAsset_seek64", {compressed, 75001, 0}) == 75001);
  auto contents = call("AAsset_getBuffer", {compressed});
  REQUIRE(contents != 0);
  CHECK(call("AAsset_getBuffer", {compressed}) == contents);
  CHECK(call("AAsset_getRemainingLength64", {compressed}) == 74999);
  REQUIRE(call("AAsset_read", {compressed, h2g(bytes), 16}) == 16);
  CHECK(std::memcmp(bytes, g2h<unsigned char>(contents) + 75001, 16) == 0);
  CHECK(call("AAsset_seek64", {compressed, 0, 1}) == 75017);
  CHECK(static_cast<std::int64_t>(call("AAsset_seek64", {compressed, INT64_MAX, 1})) == -1);
  CHECK(call("AAsset_getRemainingLength", {compressed}) == 74983);
  REQUIRE(call("AAsset_seek64", {compressed, std::uint64_t(-15), 2}) == 149985);
  CHECK(call("AAsset_read", {compressed, h2g(bytes), 16}) == 15);
  CHECK(std::memcmp(bytes, "Hello Venture!", 15) == 0);
  CHECK(call("AAsset_read", {compressed, h2g(bytes), 1}) == 0);
  CHECK(call("AAsset_seek", {compressed, 0, 0}) == 0);
  CHECK(call("AAsset_getRemainingLength", {compressed}) == 150000);
  CHECK(static_cast<std::int64_t>(call("AAsset_openFileDescriptor", {compressed, h2g(&start), h2g(&len)})) == -1);
  call("AAsset_close", {compressed});
  auto dir = call("AAssetManager_openDir", {manager, h2g("")});
  REQUIRE(dir);
  std::vector<std::string> names;
  while (auto name = call("AAssetDir_getNextFileName", {dir})) names.emplace_back(g2h<char>(name));
  CHECK(std::find(names.begin(), names.end(), "plain.bin") != names.end());
  CHECK(std::find(names.begin(), names.end(), "sub") == names.end());
  call("AAssetDir_rewind", {dir});
  CHECK(call("AAssetDir_getNextFileName", {dir}) != 0);
  call("AAssetDir_close", {dir});
  // AOSP returns an empty directory, never NULL, for names with no entries.
  for (const char* missing : {"/sdcard/Android/obb/com.example", "absent", "../plain.bin"}) {
    auto empty = call("AAssetManager_openDir", {manager, h2g(missing)});
    REQUIRE(empty);
    CHECK(call("AAssetDir_getNextFileName", {empty}) == 0);
    call("AAssetDir_close", {empty});
  }
  REQUIRE(PackageAssets::get().open_apk(path("asset-paths.apk")));
  for (int n : {246, 247, 248, 249, 250, 2046}) {
    CAPTURE(n);
    std::string folder(n, 's');
    auto name = folder + "/x";
    auto file = call("AAssetManager_open", {manager, h2g(name.c_str()), 1});
    REQUIRE(file);
    REQUIRE(call("AAsset_read", {file, h2g(bytes), 1}) == 1);
    CHECK(bytes[0] == n % 256);
    call("AAsset_close", {file});
    for (const auto& prefix : {folder, folder + "//"}) {
      auto d = call("AAssetManager_openDir", {manager, h2g(prefix.c_str())});
      REQUIRE(d);
      auto entry = call("AAssetDir_getNextFileName", {d});
      REQUIRE(entry);
      CHECK(std::string_view(g2h<char>(entry)) == "x");
      CHECK(call("AAssetDir_getNextFileName", {d}) == 0);
      call("AAssetDir_close", {d});
    }
  }
}
