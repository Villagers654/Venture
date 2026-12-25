#include "platform/sqlite_read_vfs.h"
#include <array>
#include <cstring>
#include <doctest/doctest.h>

namespace {
struct TestFile : sqlite3_file {
  int reads, opens, views, updates;
  bool unavailable;
  int result;
};

struct View {
  TestFile& file;
  View(sqlite3_file* f, const sqlite3_io_methods&) : file(*static_cast<TestFile*>(f)) {
    ++file.opens;
    ++file.views;
  }
  ~View() { --file.views; }
  bool copy(void* out, int bytes, sqlite3_int64) {
    if (file.unavailable) return false;
    std::memset(out, 2, bytes);
    return true;
  }
};

int update(sqlite3_file* f) {
  auto& file = *static_cast<TestFile*>(f);
  CHECK(file.views == 0);
  ++file.updates;
  return SQLITE_OK;
}

struct Fixture {
  sqlite3_io_methods io{};
  sqlite3_vfs base{};
  venture::platform::SqliteReadVfs<View> adapter{};
  alignas(8) std::array<std::byte, 1024> bytes{};
  TestFile* file = nullptr;
  std::array<unsigned char, 512> page{};
  explicit Fixture(int kind = SQLITE_OPEN_MAIN_DB) {
    io.iVersion = 3;
    io.xRead = [](sqlite3_file* f, void* data, int n, sqlite3_int64) {
      auto& file = *static_cast<TestFile*>(f);
      ++file.reads;
      std::memset(data, file.result ? 0 : 1, n);
      return file.result;
    };
    io.xWrite = [](sqlite3_file* f, const void*, int, sqlite3_int64) { return update(f); };
    io.xTruncate = [](sqlite3_file* f, sqlite3_int64) { return update(f); };
    io.xUnlock = [](sqlite3_file* f, int) { return update(f); };
    io.xShmLock = [](sqlite3_file* f, int, int, int) { return update(f); };
    io.xClose = update;
    base.iVersion = 3;
    base.szOsFile = sizeof(TestFile);
    base.pAppData = &io;
    base.xOpen = [](sqlite3_vfs* v, sqlite3_filename, sqlite3_file* f, int, int*) {
      f->pMethods = static_cast<sqlite3_io_methods*>(v->pAppData);
      return SQLITE_OK;
    };
    REQUIRE(adapter.configure(&base, "test-reads"));
    REQUIRE(static_cast<std::size_t>(adapter.szOsFile) <= bytes.size());
    file = std::construct_at(reinterpret_cast<TestFile*>(bytes.data()));
    REQUIRE(adapter.xOpen(&adapter, "test", file, kind, nullptr) == SQLITE_OK);
  }
  ~Fixture() { file->pMethods->xClose(file); }
  int read(sqlite3_int64 offset) {
    return file->pMethods->xRead(file, page.data(), static_cast<int>(page.size()), offset);
  }
  void scattered(int count = 64) {
    for (int i = 0; i < count; ++i) REQUIRE(read((i + 1) * 4096) == SQLITE_OK);
  }
};

TEST_CASE("SQLite maps only scattered reads and drops views before rollback and WAL unlocks") {
  Fixture f;
  for (int i = 0; i < 100; ++i) REQUIRE(f.read(i * 512) == SQLITE_OK);
  f.scattered(63);
  CHECK(f.file->opens == 0);
  REQUIRE(f.read(64 * 4096) == SQLITE_OK);
  CHECK(f.page[0] == 2);
  CHECK(f.file->views == 1);
  REQUIRE(f.read(64 * 4096 + 512) == SQLITE_OK);
  CHECK(f.page[0] == 1);
  CHECK(f.file->reads == 164);
  REQUIRE(f.file->pMethods->xUnlock(f.file, SQLITE_LOCK_NONE) == SQLITE_OK);
  f.scattered();
  CHECK(f.file->opens == 2);
  REQUIRE(f.file->pMethods->xShmLock(f.file, 3, 1, SQLITE_SHM_UNLOCK | SQLITE_SHM_SHARED) == SQLITE_OK);
  f.scattered();
  CHECK(f.file->opens == 3);
  CHECK(f.file->views == 1);  // close must release it
}

TEST_CASE("SQLite keeps writes and truncation on the host path until the next transaction") {
  Fixture f;
  f.scattered();
  REQUIRE(f.file->pMethods->xWrite(f.file, f.page.data(), 512, 0) == SQLITE_OK);
  f.scattered();
  CHECK(f.file->opens == 1);
  REQUIRE(f.file->pMethods->xUnlock(f.file, SQLITE_LOCK_NONE) == SQLITE_OK);
  f.scattered();
  CHECK(f.file->opens == 2);
  REQUIRE(f.file->pMethods->xTruncate(f.file, 1024) == SQLITE_OK);
  CHECK(f.file->views == 0);
}

TEST_CASE("SQLite ignores occasional gaps in long sequential scans") {
  Fixture f;
  for (int group = 1; group <= 128; ++group) {
    for (int page = 0; page < 4; ++page) REQUIRE(f.read(group * 4096 + page * 512) == SQLITE_OK);
  }
  CHECK(f.file->opens == 0);
  f.scattered();
  CHECK(f.file->opens == 1);
}

TEST_CASE("SQLite falls back once per transaction and preserves host short reads") {
  Fixture f;
  f.file->unavailable = true;
  f.scattered(128);
  CHECK(f.file->opens == 1);
  CHECK(f.file->reads == 128);
  CHECK(f.file->views == 0);
  REQUIRE(f.file->pMethods->xUnlock(f.file, SQLITE_LOCK_NONE) == SQLITE_OK);
  f.scattered(63);
  f.file->result = SQLITE_IOERR_SHORT_READ;
  CHECK(f.read(100 * 4096) == SQLITE_IOERR_SHORT_READ);
  CHECK(f.page[511] == 0);
  CHECK(f.file->opens == 2);
}

TEST_CASE("SQLite leaves auxiliary files on the original VFS") {
  for (int kind : {SQLITE_OPEN_MAIN_JOURNAL, SQLITE_OPEN_WAL, SQLITE_OPEN_TEMP_DB}) {
    Fixture f(kind);
    CHECK(f.file->pMethods == &f.io);
    f.scattered();
    CHECK(f.file->opens == 0);
  }
}
}  // namespace
