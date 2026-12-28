#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "gfx/blob_cache.h"

using venture::gfx::BlobStore;
namespace fs = std::filesystem;
namespace {
std::string value_for(const std::string& key, std::size_t size) {
  std::string value(size, '\0');
  for (std::size_t i = 0; i < size; ++i)
    value[i] = static_cast<char>(key[i % key.size()] + i);
  return value;
}
std::string read(const BlobStore& store, const std::string& key) {
  const auto size = store.get(key.data(), key.size(), nullptr, 0);
  std::string value(size, '\0');
  if (size) CHECK(store.get(key.data(), key.size(), value.data(), size) == size);
  return value;
}
void put(BlobStore& store, const std::string& key, const std::string& value) {
  store.set(key.data(), key.size(), value.data(), value.size());
}
struct TempDir {
  fs::path path = fs::temp_directory_path() /
                  ("venture-blob-cache-" + std::to_string(std::random_device{}()));
  TempDir() { fs::create_directories(path); }
  ~TempDir() {
    std::error_code ignored;
    fs::remove_all(path, ignored);  // plain files only
  }
};
std::string file_bytes(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
void write_bytes(const fs::path& file, const std::string& bytes) {
  std::ofstream(file, std::ios::binary | std::ios::trunc) << bytes;
}
constexpr BlobStore::Limits kLimits{64, 4096, 1 << 20};
}  // namespace

TEST_CASE("blob cache file round trip keeps every entry") {
  TempDir dir;
  const auto file = dir.path / "com.android.opengl.shaders_cache";
  BlobStore store(kLimits);
  for (int i = 0; i < 200; ++i) {
    const auto key = "program-" + std::to_string(i);
    put(store, key, value_for(key, 1 + (i * 37) % 4000));
  }
  REQUIRE(store.save(file, "angle|vendor=0x10de"));
  CHECK_FALSE(fs::exists(fs::path(file) += ".tmp"));
  BlobStore loaded(kLimits);
  REQUIRE(loaded.load(file, "angle|vendor=0x10de"));
  CHECK(loaded.entries() == 200);
  CHECK(loaded.total_bytes() == store.total_bytes());
  for (int i = 0; i < 200; ++i) {
    const auto key = "program-" + std::to_string(i);
    CHECK(read(loaded, key) == value_for(key, 1 + (i * 37) % 4000));
  }
  // Entries already in memory are newer than the file's.
  BlobStore merged(kLimits);
  put(merged, "program-0", "newer");
  REQUIRE(merged.load(file, "angle|vendor=0x10de"));
  CHECK(read(merged, "program-0") == "newer");
  CHECK(merged.entries() == 200);
}

TEST_CASE("blob cache ignores corrupt, truncated or extended files") {
  TempDir dir;
  const auto file = dir.path / "cache";
  BlobStore store(kLimits);
  for (int i = 0; i < 20; ++i) put(store, "k" + std::to_string(i), value_for("v" + std::to_string(i), 300));
  REQUIRE(store.save(file, "id"));
  const auto good = file_bytes(file);
  auto check_rejected = [&](const std::string& bytes) {
    write_bytes(file, bytes);
    BlobStore loaded(kLimits);
    CHECK_FALSE(loaded.load(file, "id"));
    CHECK(loaded.entries() == 0);
  };
  auto flipped = good;
  flipped[good.size() / 2] ^= 0x40;
  check_rejected(flipped);
  check_rejected(good.substr(0, good.size() - 7));
  check_rejected(good.substr(0, 10));
  check_rejected(good + "x");
  check_rejected("");
  BlobStore missing(kLimits);
  CHECK_FALSE(missing.load(dir.path / "absent", "id"));
  // A crash during the next save leaves only a partial temporary file.
  write_bytes(file, good);
  write_bytes(fs::path(file) += ".tmp", good.substr(0, 100));
  BlobStore loaded(kLimits);
  CHECK(loaded.load(file, "id"));
  CHECK(loaded.entries() == 20);
  REQUIRE(loaded.save(file, "id"));
  CHECK(file_bytes(file) == good);
}

TEST_CASE("blob cache keeps binary keys and writes sorted records") {
  const std::vector<std::string> keys{
      std::string(1, '\0'), "a", std::string("a\0", 2), "abcdefgh", "abcdefgh0",
      "abcdefgh1", std::string(1, '\x80'), std::string(1, '\xff')};
  BlobStore store(kLimits);
  for (auto it = keys.rbegin(); it != keys.rend(); ++it) put(store, *it, "old");
  std::string payload;
  std::size_t total = 0;
  for (const auto& key : keys) {
    const auto value = key + key;
    put(store, key, value);
    const std::uint32_t sizes[]{std::uint32_t(key.size()), std::uint32_t(value.size())};
    payload.append(reinterpret_cast<const char*>(sizes), sizeof(sizes));
    payload.append(key).append(value);
    total += key.size() + value.size();
    std::string short_buffer(value.size(), '?');
    CHECK(store.get(key.data(), key.size(), short_buffer.data(), value.size() - 1) == value.size());
    CHECK(short_buffer == std::string(value.size(), '?'));
  }
  CHECK(store.entries() == keys.size());
  CHECK(store.total_bytes() == total);
  TempDir dir;
  const auto file = dir.path / "cache";
  REQUIRE(store.save(file, "id"));
  const auto bytes = file_bytes(file);
  REQUIRE(bytes.size() == 32 + 2 + payload.size());
  CHECK(bytes.substr(32 + 2) == payload);
  BlobStore loaded(kLimits);
  CHECK_FALSE(loaded.load(file, "no"));
  CHECK(loaded.entries() == 0);
  REQUIRE(loaded.load(file, "id"));
  for (const auto& key : keys) CHECK(read(loaded, key) == key + key);
}

TEST_CASE("blob cache enforces limits and accounts for eviction and replacement") {
  BlobStore store({2, 8, 40});
  put(store, "", "skip");
  put(store, "skip", "value");
  put(store, "k", "");
  put(store, "k", "too large");
  store.set(nullptr, 1, "v", 1);
  store.set("k", 1, nullptr, 1);
  CHECK(store.entries() == 0);
  for (int i = 10; i < 14; ++i) put(store, std::to_string(i), "12345678");
  CHECK(store.total_bytes() == 40);
  put(store, "11", "a");
  CHECK(store.total_bytes() == 33);
  put(store, "11", "12345678");
  CHECK(store.entries() == 4);
  CHECK(store.total_bytes() == 40);
  for (int i = 14; i < 64; ++i) {
    put(store, std::to_string(i), "12345678");
    CHECK(read(store, std::to_string(i)) == "12345678");
    CHECK(store.entries() == (i % 2 ? 4 : 3));
    CHECK(store.total_bytes() == store.entries() * 10);
  }
  unsigned retained = 0;
  for (int i = 10; i < 64; ++i) retained += read(store, std::to_string(i)) == "12345678";
  CHECK(store.entries() == retained);
}

TEST_CASE("blob cache snapshots retain complete concurrent replacements") {
  TempDir dir;
  const auto file = dir.path / "cache";
  BlobStore store(kLimits);
  const std::string a(4096, 'a'), b(4000, 'b');
  put(store, "key", a);
  std::atomic<bool> ready{};
  std::jthread writer([&](std::stop_token stop) {
    while (!stop.stop_requested()) {
      put(store, "key", b);
      ready = true;
      put(store, "key", a);
    }
  });
  while (!ready.load()) std::this_thread::yield();
  for (unsigned i = 0; i < 16; ++i) {
    CHECK(store.save(file, "concurrent"));
    BlobStore copy(kLimits);
    CHECK(copy.load(file, "concurrent"));
    const auto value = read(copy, "key");
    CHECK((value == a || value == b));
    CHECK(copy.total_bytes() == 3 + value.size());
  }
}

TEST_CASE("blob cache program replay" * doctest::skip()) {
  using Clock = std::chrono::steady_clock;
  constexpr BlobStore::Limits limits{12 * 1024, 64 * 1024, 64u << 20};
  // The first workload approximates the 1,586 entries and 8.7 MiB
  // documented in blob_cache.cpp. Also cover small blobs and sorted input.
  const auto replay = [&](const char* name, unsigned count, unsigned mean, bool sorted) {
    TempDir dir;
    const auto file = dir.path / "cache";
    std::mt19937 random(0x45474c);
    std::vector<std::string> keys(count, std::string(32, '\0'));
    for (unsigned i = 0; i < count; ++i) {
      auto& k = keys[i];
      for (auto& c : k) c = static_cast<char>(random());
      k[0] &= 0x7f;
      std::memcpy(k.data() + 24, &i, sizeof(i));
    }
    if (sorted) std::sort(keys.begin(), keys.end());
    auto missing = keys;
    for (auto& k : missing) k[0] |= 0x80;
    std::vector<std::string> values;
    std::size_t total = 0;
    for (const auto& k : keys) {
      values.push_back(value_for(k, mean / 2 + random() % mean));
      total += k.size() + values.back().size();
    }
    BlobStore store(limits);
    const auto begin = Clock::now();
    for (unsigned i = 0; i < count; ++i) put(store, keys[i], values[i]);
    const auto inserted = Clock::now();
    REQUIRE(store.entries() == count);
    REQUIRE(store.total_bytes() == total);
    constexpr unsigned passes = 16;
    const auto query = [&](const auto& batch) {
      std::size_t bytes = 0;
      for (unsigned p = 0; p < passes; ++p)
        for (const auto& k : batch) bytes += store.get(k.data(), k.size(), nullptr, 0);
      return bytes;
    };
    const auto start = Clock::now();
    const auto hits = query(keys);
    const auto queried = Clock::now();
    const auto misses = query(missing);
    const auto missed = Clock::now();
    REQUIRE(hits == (total - keys.front().size() * count) * passes);
    REQUIRE(misses == 0);
    const auto verify = [&](const BlobStore& source) {
      std::vector<char> out(limits.value);
      unsigned correct = 0;
      for (unsigned i = 0; i < count; ++i) {
        const auto& k = keys[i];
        const auto n = source.get(k.data(), k.size(), out.data(), out.size());
        correct += n == values[i].size() && std::memcmp(out.data(), values[i].data(), n) == 0;
      }
      return correct;
    };
    const auto copy = Clock::now();
    const auto found = verify(store);
    const auto copied = Clock::now();
    REQUIRE(found == count);
    BlobStore loaded(limits);
    const auto save = Clock::now();
    REQUIRE(store.save(file, "test"));
    const auto saved = Clock::now();
    REQUIRE(loaded.load(file, "test"));
    const auto end = Clock::now();
    REQUIRE(loaded.total_bytes() == total);
    REQUIRE(verify(loaded) == count);
    const auto ns = [&](auto a, auto b) { return std::chrono::duration<double, std::nano>(b - a).count() / count; };
    std::printf("BLOB case=%s entries=%u bytes=%zu insert=%.2f hit=%.2f miss=%.2f copy=%.2f save=%.2f load=%.2f\n",
                name, count, total, ns(begin, inserted), ns(start, queried) / passes, ns(queried, missed) / passes,
                ns(copy, copied), ns(save, saved), ns(saved, end));
  };
  replay("programs", 1586, 5700, false);
  replay("small", 12288, 512, false);
  replay("sorted", 4096, 512, true);
}
