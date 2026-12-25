#pragma once
namespace venture::platform {
// The host operating system's SQLite (winsqlite3.dll from System32 on Windows,
// libsqlite3.so.0 elsewhere), loaded on first use and kept for process
// lifetime. Returns nullptr when the library or the symbol is unavailable.
void* sqlite_symbol(const char* name);
// Optional named VFS for connections opened by the framework.
#ifdef _WIN32
const char* sqlite_read_vfs();
#else
inline const char* sqlite_read_vfs() { return nullptr; }
#endif
}  // namespace venture::platform
