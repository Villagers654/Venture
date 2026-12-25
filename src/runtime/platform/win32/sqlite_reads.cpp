#include "platform/sqlite_library.h"
#include "platform/sqlite_read_vfs.h"
#include <windows.h>
#include <cstring>
#include <cwchar>

namespace venture::platform {
namespace {
// Resolve the open handle, including junctions. Fall back for UNC, removable,
// remote, unknown and unresolvable paths.
bool local_disk(HANDLE file) {
  wchar_t path[MAX_PATH];
  const DWORD n = GetFinalPathNameByHandleW(file, path, MAX_PATH, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  if (n < 7 || n >= MAX_PATH || std::wcsncmp(path, L"\\\\?\\", 4) != 0 || path[5] != L':' || path[6] != L'\\')
    return false;
  const wchar_t drive[]{path[4], L':', L'\\', 0};
  return GetDriveTypeW(drive) == DRIVE_FIXED;
}

class ReadView {
  const std::byte* data = nullptr;
  sqlite3_int64 size = 0;

public:
  ReadView(sqlite3_file* file, const sqlite3_io_methods& host) {
    HANDLE handle = nullptr;
    LARGE_INTEGER length{};
    if (host.xFileControl(file, SQLITE_FCNTL_WIN32_GET_HANDLE, &handle) != SQLITE_OK ||
        !handle || !GetFileSizeEx(handle, &length) || length.QuadPart <= 2 * 1024 * 1024 ||
        static_cast<ULONGLONG>(length.QuadPart) > SIZE_MAX || !local_disk(handle))
      return;
    // The existing handle identifies this exact database even if its name changes.
    HANDLE mapping = CreateFileMappingW(handle, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mapping) return;
    // Require the measured extent. If the file shrank before mapping, fall back.
    data = static_cast<const std::byte*>(
        MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, static_cast<SIZE_T>(length.QuadPart)));
    CloseHandle(mapping);
    if (data) size = length.QuadPart;
  }
  ReadView(const ReadView&) = delete;
  ReadView& operator=(const ReadView&) = delete;
  ~ReadView() { if (data) UnmapViewOfFile(data); }

  bool copy(void* out, int bytes, sqlite3_int64 offset) const {
    if (!data || offset > size - bytes) return false;
    // A page-in failure must take SQLite's normal I/O error path.
    __try {
      std::memcpy(out, data + offset, static_cast<std::size_t>(bytes));
      return true;
    } __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
      return false;
    }
  }
};
}  // namespace

const char* sqlite_read_vfs() {
  static const char* const name = []() -> const char* {
    const auto find = reinterpret_cast<decltype(&sqlite3_vfs_find)>(sqlite_symbol("sqlite3_vfs_find"));
    const auto install = reinterpret_cast<decltype(&sqlite3_vfs_register)>(sqlite_symbol("sqlite3_vfs_register"));
    if (!find || !install) return nullptr;
    auto* host = find(nullptr);
    // Only the stock Windows VFS has the file and coherence semantics expected here.
    if (!host || !host->zName || std::strcmp(host->zName, "win32") != 0) return nullptr;
    static SqliteReadVfs<ReadView> vfs;
    if (!vfs.configure(host, "venture-win32-read") || install(&vfs, 0) != SQLITE_OK) return nullptr;
    return vfs.zName;
  }();
  return name;
}
}  // namespace venture::platform
