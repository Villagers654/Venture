#pragma once
#include <sqlite3.h>

#include <climits>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

namespace venture::platform {

// A named, non-default SQLite VFS. Leave journals, WAL files, temporary files and
// other SQLite users on the original path. The underlying file stays at offset 0.
template<class View>
class SqliteReadVfs : public sqlite3_vfs {
  static constexpr unsigned threshold = 64;
  struct File : sqlite3_io_methods {
    const sqlite3_io_methods* original;
    std::optional<View> view;
    sqlite3_int64 next = 0;
    unsigned seeks = 0;

    explicit File(const sqlite3_io_methods* host) : sqlite3_io_methods(*host), original(host) {
      xRead = read;
      xWrite = write;
      xTruncate = truncate;
      xClose = close;
      xUnlock = unlock;
      if (host->xShmLock) xShmLock = shm_lock;
    }
    void release() {
      view.reset();
      next = 0;
      seeks = 0;
    }
    // A writer may change the file length. Stay on the host path until unlock.
    void writing() {
      view.reset();
      seeks = threshold;
    }
  };
  static File& state(sqlite3_file* file) {
    return *static_cast<File*>(const_cast<sqlite3_io_methods*>(file->pMethods));
  }
  static int read(sqlite3_file* file, void* out, int bytes, sqlite3_int64 offset) {
    auto& f = state(file);
    if (offset >= 0 && bytes > 0 && offset <= INT64_MAX - bytes) {
      const bool scattered = offset != f.next && bytes >= 512;
      f.next = offset + bytes;
      if (!scattered) {
        // A table scan occasionally skips a page. Cancel a pending seek
        // for each sequential read so those gaps alone never open a view.
        if (f.seeks > 0 && f.seeks < threshold) --f.seeks;
      } else {
        if (f.seeks < threshold && ++f.seeks == threshold) f.view.emplace(file, *f.original);
        if (f.view) {
          if (f.view->copy(out, bytes, offset)) return SQLITE_OK;
          f.view.reset();  // Unavailable or short view. Retry only in a new transaction.
        }
      }
    }
    // Preserve the host's read-ahead, short-read zero filling and I/O error codes.
    return f.original->xRead(file, out, bytes, offset);
  }
  static int write(sqlite3_file* file, const void* data, int bytes, sqlite3_int64 offset) {
    auto& f = state(file);
    f.writing();
    return f.original->xWrite(file, data, bytes, offset);
  }
  static int truncate(sqlite3_file* file, sqlite3_int64 size) {
    auto& f = state(file);
    f.writing();
    return f.original->xTruncate(file, size);
  }
  static int unlock(sqlite3_file* file, int level) {
    auto& f = state(file);
    if (level == SQLITE_LOCK_NONE) f.release();
    return f.original->xUnlock(file, level);
  }
  static int shm_lock(sqlite3_file* file, int offset, int count, int flags) {
    auto& f = state(file);
    // In WAL mode a read ends by giving up a shared lock in the WAL index.
    if (flags == (SQLITE_SHM_UNLOCK | SQLITE_SHM_SHARED)) f.release();
    return f.original->xShmLock(file, offset, count, flags);
  }
  static int close(sqlite3_file* file) {
    auto& f = state(file);
    file->pMethods = f.original;
    std::destroy_at(&f);
    return file->pMethods->xClose(file);
  }

  sqlite3_vfs* host = nullptr;
  std::size_t extra_offset = 0;
  static int open(sqlite3_vfs* vfs, sqlite3_filename name, sqlite3_file* file, int flags, int* actual) {
    auto& self = *static_cast<SqliteReadVfs*>(vfs);
    const int rc = self.host->xOpen(self.host, name, file, flags, actual);
    if (rc != SQLITE_OK || !(flags & SQLITE_OPEN_MAIN_DB) || !file->pMethods || file->pMethods->iVersion != 3)
      return rc;
    auto* storage = reinterpret_cast<std::byte*>(file) + self.extra_offset;
    file->pMethods = std::construct_at(reinterpret_cast<File*>(storage), file->pMethods);
    return rc;
  }

public:
  bool configure(sqlite3_vfs* base, const char* name) {
    static_assert(alignof(File) <= 8);  // SQLite's sqlite3_file alignment
    if (!base || base->iVersion != 3 || base->szOsFile <= 0) return false;
    extra_offset = (static_cast<std::size_t>(base->szOsFile) + alignof(File) - 1) & ~(alignof(File) - 1);
    if (extra_offset + sizeof(File) > INT_MAX) return false;
    host = base;
    static_cast<sqlite3_vfs&>(*this) = *base;
    pNext = nullptr;
    zName = name;
    szOsFile = static_cast<int>(extra_offset + sizeof(File));
    xOpen = open;
    return true;
  }
};
}  // namespace venture::platform
