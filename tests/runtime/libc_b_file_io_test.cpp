#include "libc_b/test.h"
#include "common/file_ops.h"
#include "core/document_roots.h"
#include <algorithm>
#include <array>
#include <fstream>
#include <thread>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#include "platform/win32/file_mutation.h"
#include <winioctl.h>
#else
#include <unistd.h>
#endif
using namespace venture;
using namespace venture::hle::libc;
using namespace venture::test::libc_b;

TEST_CASE("Memory streams preserve input and only terminate writes at the data end") {
  Thread thread;
  char bytes[] = {'a', 'b', 'c', 'd'};
  auto open = [&](const char* mode, std::uint64_t n = 4) {
    return static_cast<GuestAddr>(call("fmemopen", {h2g(bytes), n, h2g(mode)}));
  };
  auto f = open("r");
  REQUIRE(f != 0);
  CHECK(call("fgetc", {f}) == 'a');
  CHECK(call("fflush", {f}) == 0);
  CHECK(std::string_view(bytes, 4) == "abcd");
  CHECK(call("fclose", {f}) == 0);
  CHECK(std::string_view(bytes, 4) == "abcd");

  f = open("r+");
  REQUIRE(f != 0);
  CHECK(call("fseek", {f, 1, 0}) == 0);
  CHECK(call("fputc", {'X', f}) == 'X');
  CHECK(call("fclose", {f}) == 0);
  CHECK(std::string_view(bytes, 4) == "aXcd");

  f = open("r", 0);
  REQUIRE(f != 0);
  CHECK(static_cast<int>(call("fgetc", {f})) == -1);
  CHECK(call("feof", {f}) != 0);
  CHECK(call("fclose", {f}) == 0);
  CHECK(std::string_view(bytes, 4) == "aXcd");

  f = open("w");
  REQUIRE(f != 0);
  CHECK(call("fwrite", {h2g("test"), 1, 4, f}) == 3);
  CHECK(call("ferror", {f}) != 0);
  CHECK(call("fclose", {f}) == 0);
  CHECK(std::memcmp(bytes, "tes", 4) == 0);

  f = open("w+");
  REQUIRE(f != 0);
  CHECK(call("fwrite", {h2g("abc"), 1, 4, f}) == 4);
  CHECK(call("ftell", {f}) == 4);
  CHECK(call("fclose", {f}) == 0);
  CHECK(std::memcmp(bytes, "abc", 4) == 0);

  bytes[1] = 0;
  f = open("a+");
  REQUIRE(f != 0);
  CHECK(call("ftell", {f}) == 1);
  CHECK(call("fseek", {f, 0, 0}) == 0);
  CHECK(call("fputc", {'!', f}) == '!');
  CHECK(call("fclose", {f}) == 0);
  CHECK(std::memcmp(bytes, "a!", 3) == 0);
}

TEST_CASE("Growing memory streams publish the position and preserve the tail") {
  Thread thread;
  char* output = nullptr;
  std::uint64_t size = 1;
  auto f = static_cast<GuestAddr>(call("open_memstream", {h2g(&output), h2g(&size)}));
  REQUIRE(f != 0);
  REQUIRE(output != nullptr);
  CHECK(size == 0);
  std::string page(4096, 'x');
  REQUIRE(call("fwrite", {h2g(page.data()), 1, page.size(), f}) == 4096);
  REQUIRE(call("fseek", {f, 1, 0}) == 0);
  REQUIRE(call("fputc", {'z', f}) == 'z');
  REQUIRE(call("fflush", {f}) == 0);
  CHECK(size == 2);
  CHECK(std::string_view(output, 3) == "xzx");
  REQUIRE(call("fseek", {f, 0, 2}) == 0);
  CHECK(call("fflush", {f}) == 0);
  REQUIRE(size == 4096);
  CHECK(output[size] == 0);
  REQUIRE(call("fseek", {f, 8192, 0}) == 0);
  REQUIRE(call("fputc", {'!', f}) == '!');
  REQUIRE(call("fclose", {f}) == 0);
  REQUIRE(size == 8193);
  CHECK(output[1] == 'z');
  CHECK(output[4095] == 'x');
  CHECK(std::all_of(output + 4096, output + 8192, [](char c) { return !c; }));
  CHECK(output[8192] == '!');
  CHECK(output[8193] == 0);
  call("free", {h2g(output)});
}

TEST_CASE("getdelim stops on both high bytes and NUL without consuming the next field") {
  Thread thread;
  char input[] = {'a', static_cast<char>(0xff), 'c', 0, 'e'};
  auto f = static_cast<GuestAddr>(call("fmemopen", {h2g(input), sizeof(input), h2g("r")}));
  REQUIRE(f != 0);
  char* line = nullptr;
  std::uint64_t capacity = 0;
  auto next = [&](unsigned end) { return call("getdelim", {h2g(&line), h2g(&capacity), end, f}); };
  REQUIRE(next(255) == 2);
  CHECK(std::memcmp(line, input, 2) == 0);
  CHECK(line[2] == 0);
  REQUIRE(next(0) == 2);
  CHECK(std::memcmp(line, input + 2, 2) == 0);
  CHECK(line[2] == 0);
  CHECK(call("fgetc", {f}) == 'e');
  CHECK(call("fclose", {f}) == 0);
  call("free", {h2g(line)});
}

TEST_CASE("Stream scans and line reads share pushback, offsets and end of file") {
  Thread thread;
  std::string input = "\n 123\n-7.25x\n" + std::string(32768, 'm') + "\nlast";
  auto f = static_cast<GuestAddr>(call("fmemopen", {h2g(input.data()), input.size(), h2g("r")}));
  REQUIRE(f != 0);
  int integer = 0, consumed = -1;
  double value = 0;
  CHECK(call("fscanf", {f, h2g("%d%lf%n"), h2g(&integer), h2g(&value), h2g(&consumed)}) == 2);
  CHECK(integer == 123);
  CHECK(value == -7.25);
  CHECK(consumed == 11);
  CHECK(call("ftell", {f}) == consumed);
  CHECK(call("fscanf", {f, h2g("%d"), h2g(&integer)}) == 0);
  CHECK(call("fgetc", {f}) == 'x');
  CHECK(call("ungetc", {'Q', f}) == 'Q');
  char* line = nullptr;
  std::uint64_t capacity = 0;
  auto next = [&] { return call("getline", {h2g(&line), h2g(&capacity), f}); };
  REQUIRE(next() == 2);
  CHECK(std::string_view(line) == "Q\n");
  REQUIRE(next() == 32769);
  CHECK(std::string_view(line, 32769) == std::string_view(input).substr(13, 32769));
  CHECK(line[32769] == 0);
  CHECK(call("feof", {f}) == 0);
  REQUIRE(next() == 4);
  CHECK(std::string_view(line) == "last");
  CHECK(call("feof", {f}) != 0);
  CHECK(next() == -1);
  CHECK(call("ungetc", {'\n', f}) == '\n');
  CHECK(call("feof", {f}) == 0);
  REQUIRE(next() == 1);
  CHECK(std::string_view(line) == "\n");
  CHECK(call("ferror", {f}) == 0);
  CHECK(call("fclose", {f}) == 0);
  CHECK(input.back() == 't');
  call("free", {h2g(line)});
}

TEST_CASE("Paged directory reads share one scan across duplicate descriptors and refresh on rewind") {
  struct DirectoryStub final : DirectorySource {
    int scans = 0;
    bool fail = false;
    int enumerate(Listing& out) override {
      ++scans;
      out.add(10 * scans, 8, "a");
      out.add(10 * scans + 1, 8, "bbbbbbb");
      out.add(10 * scans + 2, 8, std::string(255, 'c'));
      return fail ? -err::eio : 0;
    }
  };
  auto listing = std::make_shared<DirectoryStub>();
  auto& table = FdTable::get();
  auto fd = table.insert(listing);
  REQUIRE(fd >= 0);
  auto alias = table.duplicate(fd, 0, false);
  REQUIRE(alias >= 0);
  Dirent d{};
  CHECK(fd_getdents(fd, &d, 23) == -err::einval);
  CHECK(fd_getdents(alias, nullptr, sizeof(d)) == -err::efault);
  CHECK(listing->seek(0, 1) == 0);
  REQUIRE(fd_getdents(fd, &d, 24) == 24);
  CHECK(d.off == 1);
  CHECK(d.ino == 10);
  CHECK(d.reclen == 24);
  CHECK(std::string_view(d.name) == "a");
  CHECK(listing->seek(0, 1) == 1);
  CHECK(listing->seek(INT64_MAX, 1) == -err::einval);
  REQUIRE(fd_getdents(alias, &d, 32) == 32);
  CHECK(d.off == 2);
  CHECK(d.ino == 11);
  CHECK(d.reclen == 32);
  CHECK(std::string_view(d.name) == "bbbbbbb");
  CHECK(table.close(fd) == 0);
  REQUIRE(fd_getdents(alias, &d, sizeof(d)) == 280);
  CHECK(d.ino == 12);
  CHECK(d.off == 3);
  CHECK(d.reclen == 280);
  CHECK(std::strlen(d.name) == 255);
  CHECK(fd_getdents(alias, &d, sizeof(d)) == 0);
  CHECK(listing->scans == 1);
  REQUIRE(listing->seek(0, 0) == 0);
  REQUIRE(fd_getdents(alias, &d, 24) == 24);
  CHECK(d.ino == 20);
  REQUIRE(listing->seek(0, 0) == 0);
  listing->fail = true;
  CHECK(fd_getdents(alias, &d, 24) == -err::eio);
  listing->fail = false;
  REQUIRE(fd_getdents(alias, &d, 24) == 24);
  CHECK(d.ino == 40);
  REQUIRE(listing->seek(2, 0) == 2);
  CHECK(fd_getdents(alias, &d, sizeof(d) - 1) == -err::einval);
  CHECK(listing->seek(0, 1) == 2);
  REQUIRE(listing->seek(-1, 1) == 1);
  REQUIRE(fd_getdents(alias, &d, 32) == 32);
  CHECK(d.ino == 41);
  REQUIRE(fd_getdents(alias, &d, UINT64_MAX) == 280);
  CHECK(d.ino == 42);
  // Seeking into a completed scan must clear the EOF marker.
  REQUIRE(listing->seek(1, 0) == 1);
  REQUIRE(fd_getdents(alias, &d, 32) == 32);
  CHECK(d.ino == 51);
  // A separate opendir listing uses full-size records without disturbing the page.
  std::vector<Dirent> full;
  REQUIRE(listing->entries(full) == 0);
  REQUIRE(full.size() == 3);
  CHECK(full[0].reclen == sizeof(Dirent));
  CHECK(full[1].ino == 61);
  CHECK(std::string_view(full[1].name) == "bbbbbbb");
  CHECK(std::strlen(full[2].name) == 255);
  REQUIRE(fd_getdents(alias, &d, sizeof(d)) == 280);
  CHECK(d.ino == 52);
  CHECK(table.close(alias) == 0);
  CHECK(fd_getdents(alias, &d, sizeof(d)) == -err::ebadf);
}

TEST_CASE("Native players can discover a shared folder under /storage and read a movie") {
  Thread thread;
  struct RestoreRoots {
    std::shared_ptr<const document_roots::Roots> saved = document_roots::snapshot();
    ~RestoreRoots() { std::atomic_store(&document_roots::current_roots(), saved); }
  } restore;
  const auto movies = process_config().data_dir.parent_path() / "Shared Movies";
  std::filesystem::create_directories(movies);
  std::ofstream(movies / "movie.mp4", std::ios::binary) << "sample";
  REQUIRE(document_roots::mount("A123-B456", movies));
  std::vector<Dirent> entries;
  REQUIRE(proc_directory("/storage", &entries));
  CHECK(std::ranges::any_of(entries, [](const Dirent& d) {
    return d.type == 4 && std::string_view(d.name) == "A123-B456";
  }));
  const auto fd = fd_open("/storage/A123-B456/movie.mp4", 0, 0);
  REQUIRE(fd >= 0);
  char bytes[6]{};
  CHECK(fd_read(fd, bytes, sizeof(bytes)) == 6);
  CHECK(std::string_view(bytes, sizeof(bytes)) == "sample");
  CHECK(call("close", {std::uint64_t(fd)}) == 0);
  std::filesystem::remove(movies / "movie.mp4");
  std::filesystem::remove(movies);
}

TEST_CASE("Android external storage parents support recursive directory creation") {
  Thread thread;
  for (const auto* parent : {"/storage", "/storage/emulated", "/storage/self", "/mnt"}) {
    Stat stat{};
    REQUIRE(path_stat(parent, &stat) == 0);
    CHECK((stat.mode & 0170000) == 0040000);
    CHECK(call("mkdir", {h2g(parent), 0700}) == -1);
    CHECK(*thread.thread.errno_location() == err::eexist);
    const auto fd = fd_open(parent, 0200000, 0);
    REQUIRE(fd >= 0);
    std::vector<Dirent> entries;
    REQUIRE(FdTable::get().file(fd)->entries(entries) == 0);
    CHECK(entries.size() >= 3);
    CHECK(call("close", {std::uint64_t(fd)}) == 0);
  }
  // No host filesystem root or arbitrary sibling is exposed by the parents.
  Stat absent{};
  CHECK(path_stat("/storage/unmounted-volume", &absent) == -err::enoent);
  const auto directory = std::string("/storage/emulated/0/recursive-profile-test");
  REQUIRE(call("mkdir", {h2g(directory.c_str()), 0700}) == 0);
  const auto profile = directory + "/profile.xml";
  const auto fd = fd_open(profile.c_str(), 0100 | 0200 | 1, 0600);
  REQUIRE(fd >= 0);
  CHECK(fd_write(fd, "<profile/>", 10) == 10);
  CHECK(call("close", {std::uint64_t(fd)}) == 0);
  CHECK(call("unlink", {h2g(profile.c_str())}) == 0);
  CHECK(call("rmdir", {h2g(directory.c_str())}) == 0);
}

TEST_CASE("The APK's directory and its lib parent are directories") {
  // Mono's FileStream checks Directory.Exists on the parent of base.apk before opening it.
  Thread thread;
  const auto& lib = process_config().guest_native_lib_dir();
  const auto app = "/data/app/" + process_config().package;
  for (const auto& dir : {app, lib.substr(0, lib.rfind('/'))}) {
    Stat stat{};
    REQUIRE(path_stat(dir.c_str(), &stat) == 0);
    CHECK((stat.mode & 0170000) == 0040000);
  }
  const auto fd = fd_open(app.c_str(), 0200000, 0);
  REQUIRE(fd >= 0);
  std::vector<Dirent> entries;
  REQUIRE(FdTable::get().file(fd)->entries(entries) == 0);
  CHECK(std::any_of(entries.begin(), entries.end(), [](const Dirent& d) { return std::string_view(d.name) == "base.apk"; }));
  CHECK(call("close", {std::uint64_t(fd)}) == 0);
}

TEST_CASE("guest completed file writes are visible before close and completion markers") {
  Thread thread;
  const auto metadata = process_config().guest_data_dir() + "/write-order-data.bin";
  const auto marker = process_config().guest_data_dir() + "/write-order-complete.ver";
  std::array<unsigned char, 32768> data{}, observed{};
  for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<unsigned char>(i * 31);
  GuestAddr stream = 0;
  int fd = -1;
  SUBCASE("write has no host-side userspace buffer") {
    fd = static_cast<int>(call("open", {h2g(metadata.c_str()), 0100 | 01000 | 1, 0600}));
    REQUIRE(fd >= 0);
    REQUIRE(call("write", {std::uint64_t(fd), h2g(data.data()), data.size()}) == data.size());
  }
  SUBCASE("guest fwrite also writes through before fflush") {
    stream = static_cast<GuestAddr>(call("fopen", {h2g(metadata.c_str()), h2g("wb")}));
    REQUIRE(stream != 0);
    REQUIRE(call("fwrite", {h2g(data.data()), 32, data.size() / 32, stream}) == data.size() / 32);
  }
  // Another file description sees all acknowledged bytes while the writer is
  // still open. In particular, writing a marker cannot precede a hidden flush.
  const auto reader = call("open", {h2g(metadata.c_str()), 0, 0});
  REQUIRE(reader >= 0);
  REQUIRE(call("read", {std::uint64_t(reader), h2g(observed.data()), observed.size()}) == observed.size());
  CHECK(observed == data);
  CHECK(call("close", {std::uint64_t(reader)}) == 0);
  const auto mark = call("open", {h2g(marker.c_str()), 0100 | 01000 | 1, 0600});
  REQUIRE(mark >= 0);
  CHECK(call("write", {std::uint64_t(mark), h2g("complete"), 8}) == 8);
  CHECK(call("close", {std::uint64_t(mark)}) == 0);
  if (stream) CHECK(call("fclose", {stream}) == 0);
  else CHECK(call("close", {std::uint64_t(fd)}) == 0);
  CHECK(call("unlink", {h2g(metadata.c_str())}) == 0);
  CHECK(call("unlink", {h2g(marker.c_str())}) == 0);
}

TEST_CASE("posix_fadvise accepts read-only cache hints and returns errors directly") {
  Thread thread;
  const auto path = process_config().guest_data_dir() + "/font-cache";
  const auto fd = call("open", {h2g(path.c_str()), 0100, 0600});
  REQUIRE(fd >= 0);
  const auto reader = std::uint64_t(fd);
  int pipes[2];
  REQUIRE(call("pipe2", {h2g(pipes), 0}) == 0);
  // SKYBOX's subtitle renderer advises a read-only font cache (issue 198).
  *thread.thread.errno_location() = err::enoent;
  for (const auto* name : {"posix_fadvise", "posix_fadvise64"}) {
    for (unsigned advice = 0; advice <= 5; ++advice)
      CHECK(call(name, {reader, 0, 0, advice}) == 0);
    CHECK(call(name, {reader, 0, 1ULL << 33, 3}) == 0);
    CHECK(call(name, {reader, 0, UINT64_MAX, 0}) == err::einval);
    CHECK(call(name, {reader, 0, 0, 6}) == err::einval);
    CHECK(call(name, {UINT64_MAX, 0, 0, 0}) == err::ebadf);
    CHECK(call(name, {std::uint64_t(pipes[0]), 0, 0, 0}) == err::espipe);
    CHECK(*thread.thread.errno_location() == err::enoent);
  }
  for (int pipe_fd : pipes) CHECK(call("close", {std::uint64_t(pipe_fd)}) == 0);
  CHECK(call("close", {reader}) == 0);
  CHECK(call("unlink", {h2g(path.c_str())}) == 0);
}

TEST_CASE("guest disk reads preserve offsets across the 2 GiB boundary") {
  Thread thread;
  constexpr std::int64_t boundary = 1LL << 31;
  const auto path = process_config().guest_data_dir() + "/large-file-offset.bin";
  const int fd = fd_open(path.c_str(), 0100 | 01000 | 2, 0600);
  REQUIRE(fd >= 0);
  struct Cleanup {
    int fd;
    const std::string& path;
    ~Cleanup() {
      FdTable::get().close(fd);
      call("unlink", {h2g(path.c_str())});
    }
  } cleanup{fd, path};
#ifdef _WIN32
  // Mark the file sparse before writing the marker. Use a separate handle so
  // the first pread still exercises the non-exported descriptor path.
  const auto host = process_config().data_dir / "large-file-offset.bin";
  HANDLE handle = CreateFileW(host.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
  REQUIRE(handle != INVALID_HANDLE_VALUE);
  DWORD returned = 0;
  const auto sparse = DeviceIoControl(handle, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr);
  CloseHandle(handle);
  REQUIRE(sparse);
#endif
  REQUIRE(fd_pwrite(fd, "abcdEFGHijkl", 12, boundary - 4) == 12);
  Stat stat{};
  REQUIRE(fd_stat(fd, &stat) == 0);
  CHECK(stat.size == boundary + 8);
  const auto guest_fd = std::uint64_t(fd);
  char bytes[12]{};
  REQUIRE(call("lseek64", {guest_fd, boundary - 1, 0}) == boundary - 1);
  REQUIRE(call("read", {guest_fd, h2g(bytes), 5}) == 5);
  CHECK(std::string_view(bytes, 5) == "dEFGH");
  REQUIRE(call("pread64", {guest_fd, h2g(bytes), 8, boundary}) == 8);
  CHECK(std::string_view(bytes, 8) == "EFGHijkl");
  REQUIRE(fd_pread(fd, bytes, 12, boundary - 4) == 12);
  CHECK(std::string_view(bytes, 12) == "abcdEFGHijkl");
  REQUIRE(fd_pread(fd, bytes, 12, boundary + 5) == 3);
  CHECK(std::string_view(bytes, 3) == "jkl");
  CHECK(fd_pread(fd, bytes, 1, boundary + 8) == 0);
  CHECK(fd_pread(fd, bytes, 1, -boundary) == -err::einval);
  CHECK(fd_seek(fd, 0, 1) == boundary + 4);
  REQUIRE(fd_read(fd, bytes, 4) == 4);
  CHECK(std::string_view(bytes, 4) == "ijkl");
  CHECK(fd_seek(fd, -8, 2) == boundary);

  const auto stream = GuestAddr(call("fopen", {h2g(path.c_str()), h2g("rb")}));
  REQUIRE(stream != 0);
  CHECK(call("fseeko64", {stream, boundary + 1, 0}) == 0);
  CHECK(call("fread", {h2g(bytes), 1, 7, stream}) == 7);
  CHECK(std::string_view(bytes, 7) == "FGHijkl");
  CHECK(call("ftello64", {stream}) == boundary + 8);
  CHECK(call("fclose", {stream}) == 0);
}

TEST_CASE("positioned file IO preserves guest and exported descriptor offsets") {
  Thread thread;
  const auto path = process_config().guest_data_dir() + "/positioned-io.bin";
  const auto moved = path + ".moved";
  const auto fd = fd_open(path.c_str(), 0100 | 01000 | 2, 0600);
  REQUIRE(fd >= 0);
  REQUIRE(fd_write(fd, "abcdef", 6) == 6);
  CHECK(call("access", {h2g(path.c_str()), 0}) == 0);
  CHECK(call("open", {h2g(path.c_str()), 0100 | 0200 | 1, 0600}) == -1);
  CHECK(*thread.thread.errno_location() == err::eexist);
  REQUIRE(fd_seek(fd, 2, 0) == 2);
  REQUIRE(fd_pwrite(fd, "XY", 2, 4) == 2);
  REQUIRE(fd_seek(fd, 0, 1) == 2);
  char bytes[6]{};
  REQUIRE(fd_pread(fd, bytes, 6, 0) == 6);
  CHECK(std::string(bytes, 6) == "abcdXY");
  REQUIRE(fd_seek(fd, 0, 1) == 2);
  REQUIRE(fd_pread(fd, bytes, 6, 100) == 0);
  REQUIRE(fd_seek(fd, 0, 1) == 2);
  // The native libz descriptor shares the sequential position with guest dup.
  const int native = FdTable::get().file(fd)->duplicate_host_fd();
  REQUIRE(native >= 0);
  auto native_read = [&](void* p, int n) {
#ifdef _WIN32
    return _read(native, p, n);
#else
    return ::read(native, p, n);
#endif
  };
  REQUIRE(native_read(bytes, 1) == 1);
  REQUIRE(bytes[0] == 'c');
  REQUIRE(fd_seek(fd, 0, 1) == 3);
  // Native reads bypass File::mutex; positioned IO must not touch their offset.
  std::int64_t write_result = -1;
  std::thread writer([&] { write_result = fd_pwrite(fd, "Z", 1, 5); });
  const auto read_result = native_read(bytes, 1);
  writer.join();
  REQUIRE(read_result == 1);
  REQUIRE(write_result == 1);
  CHECK(bytes[0] == 'd');
  REQUIRE(fd_seek(fd, 0, 1) == 4);
  REQUIRE(call("rename", {h2g(path.c_str()), h2g(moved.c_str())}) == 0);
  REQUIRE(call("unlink", {h2g(moved.c_str())}) == 0);
  CHECK(call("access", {h2g(moved.c_str()), 0}) == -1);
  CHECK(*thread.thread.errno_location() == err::enoent);
  REQUIRE(fd_pread(fd, bytes, 6, 0) == 6);
  CHECK(std::string(bytes, 6) == "abcdXZ");
  CHECK(call("fsync", {std::uint64_t(fd)}) == 0);
  {
    // LevelDB fsyncs the database folder after each new manifest and Linux
    // fsyncs read-only descriptors; neither may fail with EACCES (Skybox's
    // rime user dictionaries never opened, issue 198).
    const auto data = process_config().guest_data_dir();
    const auto folder = std::uint64_t(call("open", {h2g(data.c_str()), 0, 0}));
    REQUIRE(static_cast<std::int64_t>(folder) >= 0);
    CHECK(call("fsync", {folder}) == 0);
    CHECK(call("fdatasync", {folder}) == 0);
    CHECK(call("close", {folder}) == 0);
    const auto readonly = data + "/fsync-readonly.bin";
    const auto created = std::uint64_t(call("open", {h2g(readonly.c_str()), 0100 | 01000 | 1, 0600}));
    REQUIRE(static_cast<std::int64_t>(created) >= 0);
    CHECK(call("close", {created}) == 0);
    const auto reader = std::uint64_t(call("open", {h2g(readonly.c_str()), 0, 0}));
    REQUIRE(static_cast<std::int64_t>(reader) >= 0);
    CHECK(call("fsync", {reader}) == 0);
    CHECK(call("close", {reader}) == 0);
    CHECK(call("unlink", {h2g(readonly.c_str())}) == 0);
  }
#ifdef _WIN32
  CHECK(_close(native) == 0);
#else
  CHECK(::close(native) == 0);
#endif
  CHECK(FdTable::get().close(fd) == 0);
}

TEST_CASE("file path containment rechecks redirected children") {
  Thread thread;
  const auto root = process_config().data_dir;
  const auto inside = root / "containment-inside";
  const auto outside = root.parent_path() / "containment-outside";
  const auto link = root / "containment-link";
  REQUIRE(std::filesystem::create_directory(inside));
  REQUIRE(std::filesystem::create_directory(outside));
  const auto guest = process_config().guest_data_dir() + "/containment-link/missing.bin";
  MappedPath mapped;
  REQUIRE(std::filesystem::create_directory(link));
  CHECK(resolve_path(guest, at_cwd, &mapped) == 0);
  REQUIRE(std::filesystem::remove(link));
  auto make_link = [&](const std::filesystem::path& target) {
#ifdef _WIN32
    // Directory junctions exercise the same redirection without requiring the
    // owner's symlink privilege or Developer Mode setting.
    REQUIRE(std::filesystem::create_directory(link));
    const auto substitute = L"\\??\\" + target.lexically_normal().wstring();
    struct Junction {
      DWORD tag;
      WORD length, reserved, substitute_offset, substitute_length, print_offset, print_length;
      wchar_t paths[4096];
    } data{};
    data.tag = IO_REPARSE_TAG_MOUNT_POINT;
    data.substitute_length = WORD(substitute.size() * sizeof(wchar_t));
    data.print_offset = data.substitute_length + sizeof(wchar_t);
    data.length = 8 + data.print_offset + sizeof(wchar_t);
    std::copy(substitute.begin(), substitute.end(), data.paths);
    auto h = CreateFileW(link.wstring().c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    DWORD returned;
    const auto ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, &data, data.length + 8,
                                   nullptr, 0, &returned, nullptr);
    REQUIRE(CloseHandle(h));
    REQUIRE(ok);
#else
    std::filesystem::create_directory_symlink(target, link);
#endif
  };
  make_link(std::filesystem::absolute(outside));
  CHECK(resolve_path(guest, at_cwd, &mapped) == -err::eacces);
  REQUIRE(std::filesystem::remove(link));
  make_link(std::filesystem::absolute(inside));
  CHECK(resolve_path(guest, at_cwd, &mapped) == 0);
  const auto link_guest = process_config().guest_data_dir() + "/containment-link";
  CHECK(call("access", {h2g(link_guest.c_str()), 0}) == 0);
  // A link inside the mount may become dangling between calls.
  REQUIRE(std::filesystem::remove(inside));
  CHECK(call("access", {h2g(link_guest.c_str()), 0}) == -1);
  CHECK(*thread.thread.errno_location() == err::enoent);
  CHECK(call("faccessat", {std::uint64_t(at_cwd), h2g(link_guest.c_str()), 0, 0x100}) == 0);
  REQUIRE(std::filesystem::remove(link));
  REQUIRE(std::filesystem::remove(outside));
}

TEST_CASE("POSIX file mutation unlinks an open file and immediately reuses its name") {
  Thread thread;
  const auto path = process_config().guest_data_dir() + "/posix-unlink-open.bin";
  struct Cleanup {
    std::vector<int> fds;
    std::string path;
    ~Cleanup() {
      for (auto fd : fds) FdTable::get().close(fd);
      call("unlink", {h2g(path.c_str())});
    }
  } cleanup{{}, path};
  const auto original = fd_open(path.c_str(), 0100 | 01000 | 2, 0600);
  REQUIRE(original >= 0); cleanup.fds.push_back(original);
  REQUIRE(fd_write(original, "old", 3) == 3);
  REQUIRE(call("unlink", {h2g(path.c_str())}) == 0);
  CHECK(call("access", {h2g(path.c_str()), 0}) == -1);
  CHECK(*thread.thread.errno_location() == err::enoent);
  const auto replacement = fd_open(path.c_str(), 0100 | 0200 | 2, 0600);
  REQUIRE(replacement >= 0); cleanup.fds.push_back(replacement);
  REQUIRE(fd_write(replacement, "new", 3) == 3);
  char bytes[3]{};
  REQUIRE(fd_pread(original, bytes, 3, 0) == 3);
  CHECK(std::memcmp(bytes, "old", 3) == 0);
  REQUIRE(fd_pread(replacement, bytes, 3, 0) == 3);
  CHECK(std::memcmp(bytes, "new", 3) == 0);
  Stat before{}, after{};
  REQUIRE(call("fstat", {static_cast<GuestAddr>(original), h2g(&before)}) == 0);
  REQUIRE(call("fstat", {static_cast<GuestAddr>(replacement), h2g(&after)}) == 0);
  CHECK(before.ino != after.ino);
}

TEST_CASE("POSIX file mutation replaces an open destination and preserves its aliases and mapping") {
  Thread thread;
  const auto path = process_config().guest_data_dir() + "/posix-rename-open.bin";
  const auto source = path + ".new", alias = path + ".alias", second_alias = path + ".alias2";
  struct Cleanup {
    std::vector<int> fds;
    std::vector<std::string> paths;
    GuestAddr view = 0;
    ~Cleanup() {
      if (view) call("munmap", {view, 4096});
      for (auto fd : fds) FdTable::get().close(fd);
      for (const auto& path : paths) call("unlink", {h2g(path.c_str())});
    }
  } cleanup{{}, {path, source, alias, second_alias}};
  const auto old = fd_open(path.c_str(), 0100 | 01000 | 2, 0600);
  REQUIRE(old >= 0); cleanup.fds.push_back(old);
  REQUIRE(fd_write(old, "old", 3) == 3);
  REQUIRE(call("ftruncate", {static_cast<GuestAddr>(old), 4096}) == 0);
  REQUIRE(call("link", {h2g(path.c_str()), h2g(alias.c_str())}) == 0);
  const auto incoming = fd_open(source.c_str(), 0100 | 01000 | 2, 0600);
  REQUIRE(incoming >= 0); cleanup.fds.push_back(incoming);
  REQUIRE(fd_write(incoming, "new", 3) == 3);
  const auto mapped = call("mmap", {0, 4096, 1, 2, static_cast<GuestAddr>(old), 0});
  REQUIRE(mapped > 0); cleanup.view = static_cast<GuestAddr>(mapped);
  REQUIRE(call("rename", {h2g(source.c_str()), h2g(path.c_str())}) == 0);
  CHECK(call("access", {h2g(source.c_str()), 0}) == -1);
  char bytes[3]{};
  REQUIRE(fd_pread(old, bytes, 3, 0) == 3);
  CHECK(std::memcmp(bytes, "old", 3) == 0);
  CHECK(std::memcmp(g2h(cleanup.view), "old", 3) == 0);
  const auto fresh = fd_open(path.c_str(), 0, 0);
  REQUIRE(fresh >= 0); cleanup.fds.push_back(fresh);
  REQUIRE(fd_pread(fresh, bytes, 3, 0) == 3);
  CHECK(std::memcmp(bytes, "new", 3) == 0);
  const auto linked = fd_open(alias.c_str(), 0, 0);
  REQUIRE(linked >= 0); cleanup.fds.push_back(linked);
  REQUIRE(fd_pread(linked, bytes, 3, 0) == 3);
  CHECK(std::memcmp(bytes, "old", 3) == 0);
  REQUIRE(fd_pwrite(old, "OLD", 3, 0) == 3);
  REQUIRE(fd_pread(linked, bytes, 3, 0) == 3);
  CHECK(std::memcmp(bytes, "OLD", 3) == 0);
  REQUIRE(call("link", {h2g(alias.c_str()), h2g(second_alias.c_str())}) == 0);
  REQUIRE(call("rename", {h2g(alias.c_str()), h2g(second_alias.c_str())}) == 0);
  CHECK(call("access", {h2g(alias.c_str()), 0}) == 0);
  CHECK(call("access", {h2g(second_alias.c_str()), 0}) == 0);
  REQUIRE(fd_pread(fresh, bytes, 3, 0) == 3);
  CHECK(std::memcmp(bytes, "new", 3) == 0);
}

// libc++ std::filesystem::remove_all opens every entry with O_DIRECTORY |
// O_NOFOLLOW, removes it as a file on ENOTDIR or ELOOP and recurses otherwise.
// ARM numbers those flags 040000 and 0100000; Scotland2 failed to clear
// files/libs when a file opened as a directory.
TEST_CASE("guest open flags use the ARM numbering for O_DIRECTORY and O_NOFOLLOW") {
  Thread thread;
  constexpr std::uint64_t o_directory = 040000, o_nofollow = 0100000, o_direct = 0200000, cloexec = 02000000;
  const auto directory = process_config().guest_data_dir() + "/remove-all-test";
  const auto file = directory + "/libmod.so", child = directory + "/child", nested = child + "/nested.so";
  struct Cleanup {
    std::string file, nested, child, directory;
    ~Cleanup() {
      for (const auto* p : {&file, &nested}) call("unlink", {h2g(p->c_str())});
      for (const auto* p : {&child, &directory}) call("rmdir", {h2g(p->c_str())});
    }
  } cleanup{file, nested, child, directory};
  REQUIRE(call("mkdir", {h2g(directory.c_str()), 0700}) == 0);
  REQUIRE(call("mkdir", {h2g(child.c_str()), 0700}) == 0);
  for (const auto* p : {&file, &nested}) {
    const auto fd = call("open", {h2g(p->c_str()), 0100 | 01000 | 1, 0600});
    REQUIRE(fd >= 0);
    CHECK(call("close", {std::uint64_t(fd)}) == 0);
  }
  CHECK(call("open", {h2g(file.c_str()), o_directory | cloexec}) == -1);
  CHECK(*thread.thread.errno_location() == err::enotdir);
  // O_DIRECT is a hint that leaves regular files openable.
  const auto direct = call("open", {h2g(file.c_str()), o_direct});
  REQUIRE(direct >= 0);
  CHECK((std::uint64_t(call("fcntl", {std::uint64_t(direct), 3})) & 0740000) == o_direct);
  CHECK(call("close", {std::uint64_t(direct)}) == 0);
  const auto name = std::string("libmod.so"), child_name = std::string("child");
  const std::uint64_t top = call("open", {h2g(directory.c_str()), o_directory | o_nofollow | cloexec});
  REQUIRE(static_cast<std::int64_t>(top) >= 0);
  CHECK((std::uint64_t(call("fcntl", {top, 3})) & 0740000) == (o_directory | o_nofollow));
  CHECK(call("openat", {top, h2g(name.c_str()), o_directory | o_nofollow | cloexec}) == -1);
  CHECK(*thread.thread.errno_location() == err::enotdir);
  CHECK(call("unlinkat", {top, h2g(name.c_str()), 0}) == 0);
  const std::uint64_t sub = call("openat", {top, h2g(child_name.c_str()), o_directory | o_nofollow | cloexec});
  REQUIRE(static_cast<std::int64_t>(sub) >= 0);
  const auto nested_name = std::string("nested.so");
  CHECK(call("openat", {sub, h2g(nested_name.c_str()), o_directory | o_nofollow | cloexec}) == -1);
  CHECK(call("unlinkat", {sub, h2g(nested_name.c_str()), 0}) == 0);
  CHECK(call("unlinkat", {top, h2g(child_name.c_str()), 0x200}) == 0);
  CHECK(call("close", {sub}) == 0);
  // The directory is removed while its own descriptor is still open, as remove_all does.
  CHECK(call("rmdir", {h2g(directory.c_str())}) == 0);
  CHECK(call("close", {top}) == 0);
  CHECK(call("access", {h2g(directory.c_str()), 0}) == -1);
}
// lstat reports Venture's junctions (the OBB view into an install on another
// drive) as links, and O_NOFOLLOW agrees: libc++ remove_all, which opens each
// entry with O_DIRECTORY | O_NOFOLLOW and unlinks it on ELOOP, removes the
// junction and never walks into the install's files.
TEST_CASE("O_NOFOLLOW agrees with lstat on junctions, so remove_all removes only the junction") {
  Thread thread;
  constexpr std::uint64_t o_directory = 040000, o_nofollow = 0100000, cloexec = 02000000;
  const auto root = process_config().data_dir;
  const auto target = root / "nofollow-target", parent = root / "nofollow-parent";
  const auto guest_target = process_config().guest_data_dir() + "/nofollow-target";
  const auto guest_parent = process_config().guest_data_dir() + "/nofollow-parent";
  const auto guest_link = process_config().guest_data_dir() + "/nofollow-symlink";
  struct Cleanup {
    std::filesystem::path parent, target;
    std::string link;
    ~Cleanup() {
      call("unlink", {h2g(link.c_str())});
      std::error_code ec;
      std::filesystem::remove(parent / "obb", ec);  // the link, not its target
      std::filesystem::remove(parent, ec);
      std::filesystem::remove_all(target, ec);
    }
  } cleanup{parent, target, guest_link};
  REQUIRE(std::filesystem::create_directory(target));
  REQUIRE(std::filesystem::create_directory(parent));
  std::ofstream(target / "main.obb") << "obb";
  link_directory(parent / "obb", std::filesystem::absolute(target));
  const auto guest_junction = guest_parent + "/obb";
  Stat stat{};
  REQUIRE(path_stat(guest_junction.c_str(), &stat, at_cwd, false) == 0);
  CHECK((stat.mode & 0170000) == 0120000);
  REQUIRE(path_stat(guest_junction.c_str(), &stat, at_cwd, true) == 0);
  CHECK((stat.mode & 0170000) == 0040000);
  // Without O_NOFOLLOW the junction opens as the directory it points to.
  const auto followed = call("open", {h2g(guest_junction.c_str()), o_directory | cloexec});
  REQUIRE(followed >= 0);
  CHECK(call("close", {std::uint64_t(followed)}) == 0);
  // remove_all's sequence over the parent.
  const std::uint64_t top = call("open", {h2g(guest_parent.c_str()), o_directory | o_nofollow | cloexec});
  REQUIRE(static_cast<std::int64_t>(top) >= 0);
  const auto name = std::string("obb");
  CHECK(call("openat", {top, h2g(name.c_str()), o_directory | o_nofollow | cloexec}) == -1);
  CHECK(*thread.thread.errno_location() == err::enotdir);  // as Linux, with O_DIRECTORY
  CHECK(call("unlinkat", {top, h2g(name.c_str()), 0}) == 0);
  CHECK(call("close", {top}) == 0);
  CHECK(call("rmdir", {h2g(guest_parent.c_str())}) == 0);
  CHECK(std::filesystem::exists(target / "main.obb"));
  const auto obb = guest_target + "/main.obb";
  CHECK(call("access", {h2g(obb.c_str()), 0}) == 0);
  // A guest symlink: creating one needs Developer Mode or the privilege on Windows.
  if (call("symlink", {h2g(guest_target.c_str()), h2g(guest_link.c_str())}) != 0) {
    MESSAGE("symbolic links unavailable here; guest symlink case not run");
    return;
  }
  REQUIRE(path_stat(guest_link.c_str(), &stat, at_cwd, false) == 0);
  CHECK((stat.mode & 0170000) == 0120000);
  CHECK(call("open", {h2g(guest_link.c_str()), o_directory | o_nofollow | cloexec}) == -1);
  CHECK(*thread.thread.errno_location() == err::enotdir);  // as Linux, with O_DIRECTORY
  CHECK(call("open", {h2g(guest_link.c_str()), o_nofollow | cloexec}) == -1);
  CHECK(*thread.thread.errno_location() == err::eloop);
  const auto through = call("open", {h2g(guest_link.c_str()), o_directory | cloexec});
  REQUIRE(through >= 0);
  CHECK(call("close", {std::uint64_t(through)}) == 0);
}
TEST_CASE("POSIX file mutation rejects directory type mismatches without removing names") {
  Thread thread;
  const auto path = process_config().guest_data_dir() + "/posix-rename-type.bin";
  const auto directory = path + ".directory";
  struct Cleanup {
    int fd = -1;
    std::string file, directory;
    ~Cleanup() {
      if (fd >= 0) FdTable::get().close(fd);
      call("unlink", {h2g(file.c_str())});
      call("rmdir", {h2g(directory.c_str())});
    }
  } cleanup{-1, path, directory};
  cleanup.fd = static_cast<int>(fd_open(path.c_str(), 0100 | 01000 | 2, 0600));
  REQUIRE(cleanup.fd >= 0);
  REQUIRE(call("mkdir", {h2g(directory.c_str()), 0700}) == 0);
  CHECK(call("rename", {h2g(path.c_str()), h2g(directory.c_str())}) == -1);
  CHECK(*thread.thread.errno_location() == err::eisdir);
  CHECK(call("rename", {h2g(directory.c_str()), h2g(path.c_str())}) == -1);
  CHECK(*thread.thread.errno_location() == err::enotdir);
  CHECK(call("access", {h2g(path.c_str()), 0}) == 0);
  CHECK(call("access", {h2g(directory.c_str()), 0}) == 0);
}

TEST_CASE("POSIX file mutation removes and replaces readonly files in writable directories") {
  Thread thread;
  const auto path = process_config().guest_data_dir() + "/posix-readonly.bin";
  const auto source = path + ".new";
  struct Cleanup {
    std::vector<int> fds;
    std::string path, source;
    ~Cleanup() {
      for (auto fd : fds) FdTable::get().close(fd);
      for (const auto& p : {path, source}) {
        call("chmod", {h2g(p.c_str()), 0666}); call("unlink", {h2g(p.c_str())});
      }
    }
  } cleanup{{}, path, source};
  auto create = [&](const std::string& p) {
    auto fd = static_cast<int>(fd_open(p.c_str(), 0100 | 01000 | 2, 0600));
    REQUIRE(fd >= 0); cleanup.fds.push_back(fd); return fd;
  };
  const auto old = create(path);
  REQUIRE(fd_write(old, "old", 3) == 3);
  REQUIRE(call("chmod", {h2g(path.c_str()), 0444}) == 0);
  REQUIRE(call("unlink", {h2g(path.c_str())}) == 0);
  const auto target = create(path);
  REQUIRE(fd_write(target, "old", 3) == 3);
  const auto incoming = create(source);
  REQUIRE(fd_write(incoming, "new", 3) == 3);
  REQUIRE(call("chmod", {h2g(path.c_str()), 0444}) == 0);
  REQUIRE(call("chmod", {h2g(source.c_str()), 0444}) == 0);
  REQUIRE(call("rename", {h2g(source.c_str()), h2g(path.c_str())}) == 0);
  const auto fresh = static_cast<int>(fd_open(path.c_str(), 0, 0));
  REQUIRE(fresh >= 0); cleanup.fds.push_back(fresh);
  char bytes[3]{};
  REQUIRE(fd_pread(fresh, bytes, 3, 0) == 3); CHECK(std::memcmp(bytes, "new", 3) == 0);
  REQUIRE(fd_pread(target, bytes, 3, 0) == 3); CHECK(std::memcmp(bytes, "old", 3) == 0);
}

TEST_CASE("chmod accepts any mode and keeps the owner-write bit in stat") {
  // Android app storage is single-uid: loaders chmod 0775/0755 their own
  // directories and libraries and treat a failure as fatal.
  Thread thread;
  const auto directory = process_config().guest_data_dir() + "/chmod-modes";
  const auto file = directory + "/lib.so";
  struct Cleanup {
    std::string directory, file;
    ~Cleanup() {
      call("chmod", {h2g(file.c_str()), 0666});
      call("unlink", {h2g(file.c_str())});
      call("rmdir", {h2g(directory.c_str())});
    }
  } cleanup{directory, file};
  REQUIRE(call("mkdir", {h2g(directory.c_str()), 0700}) == 0);
  for (std::uint64_t mode : {0775, 0755, 0700, 0555, 02775, 0777})
    CHECK(call("chmod", {h2g(directory.c_str()), mode}) == 0);
  const auto fd = static_cast<int>(fd_open(file.c_str(), 0100 | 01000 | 2, 0600));
  REQUIRE(fd >= 0);
  auto mode_of = [&] {
    Stat s{};
    REQUIRE(path_stat(file.c_str(), &s) == 0);
    CHECK((s.mode & 0170000) == 0100000);
    return s.mode & 07777;
  };
  const auto at_cwd_arg = static_cast<std::uint64_t>(static_cast<std::int64_t>(at_cwd));
  for (std::uint64_t mode : {0775, 0755, 0644, 0600, 0700, 04755}) {
    CHECK(call("chmod", {h2g(file.c_str()), mode}) == 0);
    CHECK((mode_of() & 0200) != 0);
  }
  for (std::uint64_t mode : {0555, 0444, 0500, 0}) {
    CHECK(call("chmod", {h2g(file.c_str()), mode}) == 0);
    CHECK((mode_of() & 0222) == 0);
  }
  CHECK(call("fchmod", {static_cast<std::uint64_t>(fd), 0755}) == 0);
  CHECK((mode_of() & 0200) != 0);
  CHECK(call("fchmodat", {at_cwd_arg, h2g(file.c_str()), 0550, 0}) == 0);
  CHECK((mode_of() & 0222) == 0);
  CHECK(call("fchmodat", {at_cwd_arg, h2g(file.c_str()), 0770, 0x100}) == 0);
  CHECK((mode_of() & 0200) != 0);
  CHECK(call("fchmodat", {at_cwd_arg, h2g(file.c_str()), 0770, 0x1}) == -1);
  CHECK(*thread.thread.errno_location() == err::einval);
  // The file stays writable through the descriptor and by name.
  REQUIRE(fd_write(fd, "elf", 3) == 3);
  FdTable::get().close(fd);
  const auto again = static_cast<int>(fd_open(file.c_str(), 2, 0));
  REQUIRE(again >= 0);
  FdTable::get().close(again);
#ifdef _WIN32
  // Win32 holds only owner write: execute and group/other bits are dropped.
  CHECK(call("chmod", {h2g(file.c_str()), 0750}) == 0);
  CHECK(mode_of() == 0666);
  CHECK(call("chmod", {h2g(file.c_str()), 0550}) == 0);
  CHECK(mode_of() == 0444);
#endif
}

TEST_CASE("POSIX file mutation replaces only empty destination directories") {
  Thread thread;
  const auto from = process_config().guest_data_dir() + "/posix-dir-from";
  const auto to = from + ".to", child = to + "/child", nested = from + "/nested";
  struct Cleanup {
    std::vector<std::string> names;
    ~Cleanup() { for (const auto& p : names) call("rmdir", {h2g(p.c_str())}); }
  } cleanup{{child, nested, from, to}};
  REQUIRE(call("mkdir", {h2g(from.c_str()), 0700}) == 0);
  REQUIRE(call("mkdir", {h2g(to.c_str()), 0700}) == 0);
  REQUIRE(call("mkdir", {h2g(child.c_str()), 0700}) == 0);
  CHECK(call("rename", {h2g(from.c_str()), h2g(to.c_str())}) == -1);
  CHECK(*thread.thread.errno_location() == err::enotempty);
  CHECK(call("access", {h2g(from.c_str()), 0}) == 0);
  CHECK(call("access", {h2g(child.c_str()), 0}) == 0);
  REQUIRE(call("rmdir", {h2g(child.c_str())}) == 0);
  REQUIRE(call("mkdir", {h2g(nested.c_str()), 0700}) == 0);
  CHECK(call("rename", {h2g(from.c_str()), h2g(nested.c_str())}) == -1);
  CHECK(*thread.thread.errno_location() == err::einval);
  CHECK(call("access", {h2g(nested.c_str()), 0}) == 0);
  REQUIRE(call("rmdir", {h2g(nested.c_str())}) == 0);
  REQUIRE(call("rename", {h2g(from.c_str()), h2g(to.c_str())}) == 0);
  CHECK(call("access", {h2g(from.c_str()), 0}) == -1);
  CHECK(*thread.thread.errno_location() == err::enoent);
  CHECK(call("access", {h2g(to.c_str()), 0}) == 0);
}

#ifdef _WIN32
TEST_CASE("POSIX file mutation unsupported filesystem fails without changing names") {
  Thread thread;
  const auto file = process_config().data_dir / "unsupported-mutation.bin";
  const auto target = process_config().data_dir / "unsupported-mutation-target.bin";
  struct Cleanup { std::filesystem::path a, b; ~Cleanup() { std::filesystem::remove(a); std::filesystem::remove(b); } } cleanup{file, target};
  { std::ofstream(file) << "incoming"; std::ofstream(target) << "old"; }
  auto reader = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
  REQUIRE(reader != INVALID_HANDLE_VALUE);
  struct Close { HANDLE h; ~Close() { CloseHandle(h); } } close{reader};
  const auto unsupported = +[](HANDLE, FILE_INFO_BY_HANDLE_CLASS, LPVOID, DWORD) -> BOOL {
    SetLastError(ERROR_NOT_SUPPORTED); return FALSE;
  };
  CHECK(host::detail::unlink_posix(target.wstring(), unsupported) == -err::enotsup);
  CHECK(host::detail::rename_posix(file.wstring(), target.wstring(), unsupported) == -err::enotsup);
  CHECK(std::filesystem::exists(file)); CHECK(std::filesystem::exists(target));
  char bytes[3]{}; DWORD n = 0;
  REQUIRE(ReadFile(reader, bytes, 3, &n, nullptr)); CHECK(n == 3); CHECK(std::memcmp(bytes, "old", 3) == 0);
  const auto denied = +[](HANDLE, FILE_INFO_BY_HANDLE_CLASS, LPVOID, DWORD) -> BOOL {
    SetLastError(ERROR_ACCESS_DENIED); return FALSE;
  };
  CHECK(host::detail::unlink_posix(target.wstring(), denied) == -err::eacces);
  CHECK(host::detail::rename_posix(file.wstring(), target.wstring(), denied) == -err::eacces);
  CHECK(std::filesystem::exists(file)); CHECK(std::filesystem::exists(target));
  const auto denied_name = file.wstring() + L".denied";
  const auto denied_attributes = +[](LPCWSTR path) -> DWORD {
    if (std::wstring_view(path).ends_with(L".denied")) {
      SetLastError(ERROR_ACCESS_DENIED); return INVALID_FILE_ATTRIBUTES;
    }
    return GetFileAttributesW(path);
  };
  CHECK(host::detail::rename_posix(file.wstring(), denied_name, unsupported, denied_attributes) == -err::eacces);
  CHECK(std::filesystem::exists(file)); CHECK_FALSE(std::filesystem::exists(denied_name));
  const auto absent = file.wstring() + L".absent";
  CHECK(host::detail::rename_posix(file.wstring(), absent, unsupported) == 0);
  CHECK_FALSE(std::filesystem::exists(file)); CHECK(std::filesystem::exists(absent));
  CHECK(std::filesystem::remove(absent));
}

// An interrupted run can leave a recovery sibling, which would shift the
// replacement attempt the next run counts.
static void clear_replace_leftovers() {
  std::error_code ignored;
  std::vector<std::filesystem::path> leftovers;
  for (const auto& entry : std::filesystem::directory_iterator(process_config().data_dir, ignored))
    if (entry.path().filename().wstring().starts_with(L".venture-replace-")) leftovers.push_back(entry.path());
  for (const auto& path : leftovers) {
    std::filesystem::remove(path / "child", ignored);
    std::filesystem::remove(path, ignored);
  }
}
TEST_CASE("POSIX file mutation directory publication failure restores the original inode") {
  Thread thread;
  clear_replace_leftovers();
  const auto source = process_config().data_dir / "directory-rollback-source";
  const auto target = process_config().data_dir / "directory-rollback-target";
  const auto child = target / "child";
  struct Cleanup {
    std::filesystem::path source, target, child;
    ~Cleanup() { std::filesystem::remove(child); std::filesystem::remove(source); std::filesystem::remove(target); }
  } cleanup{source, target, child};
  REQUIRE(std::filesystem::create_directory(source));
  REQUIRE(std::filesystem::create_directory(target));
  REQUIRE(SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_HIDDEN));
  auto identity = [](const std::filesystem::path& path) {
    const auto h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    BY_HANDLE_FILE_INFORMATION info{};
    const bool ok = GetFileInformationByHandle(h, &info); CloseHandle(h);
    REQUIRE(ok); return info;
  };
  const auto before = identity(target);
  static thread_local unsigned publication_failures = 0, moves = 0;
  publication_failures = moves = 0;
  const auto fail_publication = +[](HANDLE h, FILE_INFO_BY_HANDLE_CLASS kind, LPVOID info, DWORD size) -> BOOL {
    if (kind == FileRenameInfoEx) {
      const auto* rename = static_cast<FILE_RENAME_INFO*>(info);
      if (rename->Flags & FILE_RENAME_FLAG_REPLACE_IF_EXISTS) {
        ++publication_failures; SetLastError(ERROR_ACCESS_DENIED); return FALSE;
      }
      ++moves;
    }
    return SetFileInformationByHandle(h, kind, info, size);
  };
  CHECK(host::detail::rename_posix(source.wstring(), target.wstring(), fail_publication) == -err::eacces);
  CHECK(publication_failures == 2); // Initial attempt and retry after moving the victim.
  CHECK(moves == 2); // Move aside, then restore by the same opened handle.
  CHECK(std::filesystem::is_directory(source)); CHECK(std::filesystem::is_directory(target));
  const auto after = identity(target);
  CHECK(after.dwVolumeSerialNumber == before.dwVolumeSerialNumber);
  CHECK(after.nFileIndexHigh == before.nFileIndexHigh); CHECK(after.nFileIndexLow == before.nFileIndexLow);
  CHECK(after.ftCreationTime.dwHighDateTime == before.ftCreationTime.dwHighDateTime);
  CHECK(after.ftCreationTime.dwLowDateTime == before.ftCreationTime.dwLowDateTime);
  CHECK((after.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0);
  { std::ofstream(child) << "must stay"; }
  publication_failures = moves = 0;
  CHECK(host::detail::rename_posix(source.wstring(), target.wstring(), fail_publication) == -err::enotempty);
  CHECK(publication_failures == 1); CHECK(moves == 0);
  CHECK(std::filesystem::exists(child));
}
TEST_CASE("POSIX file mutation child race restores or preserves a predictable recovery sibling") {
  Thread thread;
  const auto source = process_config().data_dir / "directory-race-source";
  const auto target = process_config().data_dir / "directory-race-target";
  static thread_local std::filesystem::path destination, victim;
  static thread_local bool recreate_destination;
  static thread_local unsigned publications;
  destination = target; victim.clear(); recreate_destination = false; publications = 0;
  SUBCASE("restore the same victim when a child appears") {}
  SUBCASE("preserve recovery sibling when destination reappears") { recreate_destination = true; }
  struct Cleanup {
    std::filesystem::path source, target;
    std::filesystem::path& victim;
    ~Cleanup() {
      // A scanner may briefly hold the child open; a destructor must not throw.
      std::error_code ignored;
      for (const auto& p : {victim, target, source}) if (!p.empty()) {
        std::filesystem::remove(p / "child", ignored); std::filesystem::remove(p, ignored);
      }
    }
  } cleanup{source, target, victim};
  for (const auto& p : {source, target}) { std::filesystem::remove(p / "child"); std::filesystem::remove(p); }
  clear_replace_leftovers();
  REQUIRE(std::filesystem::create_directory(source)); REQUIRE(std::filesystem::create_directory(target));
  const auto race = +[](HANDLE h, FILE_INFO_BY_HANDLE_CLASS kind, LPVOID info, DWORD size) -> BOOL {
    if (kind == FileRenameInfoEx) {
      const auto* rename = static_cast<FILE_RENAME_INFO*>(info);
      if (rename->Flags & FILE_RENAME_FLAG_REPLACE_IF_EXISTS) {
        ++publications; SetLastError(ERROR_ACCESS_DENIED); return FALSE;
      }
      const std::filesystem::path name(std::wstring(rename->FileName, rename->FileNameLength / sizeof(wchar_t)));
      if (name.filename().wstring().starts_with(L".venture-replace-")) {
        if (!SetFileInformationByHandle(h, kind, info, size)) return FALSE;
        victim = name;
        { std::ofstream(victim / "child") << "raced child"; }
        if (recreate_destination) std::filesystem::create_directory(destination);
        return TRUE;
      }
    }
    return SetFileInformationByHandle(h, kind, info, size);
  };
  const auto result = host::detail::rename_posix(source.wstring(), target.wstring(), race);
  CHECK(publications == 1); // Child detected after moving aside: no source publication.
  CHECK(std::filesystem::is_directory(source));
  REQUIRE_FALSE(victim.empty());
  CHECK(victim.parent_path() == target.parent_path());
  CHECK(victim.filename().wstring().starts_with(L".venture-replace-"));
  if (recreate_destination) {
    CHECK(result < 0);
    CHECK(std::filesystem::is_directory(target)); CHECK(std::filesystem::is_empty(target));
    CHECK(std::filesystem::exists(victim / "child"));
  } else {
    CHECK(result == -err::enotempty);
    CHECK(std::filesystem::exists(target / "child")); CHECK_FALSE(std::filesystem::exists(victim));
  }
}

#endif

TEST_CASE("fts walks a directory tree preorder and postorder without changing directory") {
  Thread thread;
  const auto root = std::string("/storage/emulated/0/fts-walk-test");
  const auto sub = root + "/sub";
  REQUIRE(call("mkdir", {h2g(root.c_str()), 0700}) == 0);
  REQUIRE(call("mkdir", {h2g(sub.c_str()), 0700}) == 0);
  for (const auto& file : {root + "/a.txt", sub + "/b.txt"}) {
    const auto fd = fd_open(file.c_str(), 0100 | 0200 | 1, 0600);
    REQUIRE(fd >= 0);
    CHECK(fd_write(fd, "x", 1) == 1);
    CHECK(call("close", {std::uint64_t(fd)}) == 0);
  }
  std::array<GuestAddr, 2> argv{h2g(root.c_str()), 0};
  const auto fts = call("fts_open", {h2g(argv.data()), 0x10 | 0x4, 0});  // FTS_PHYSICAL | FTS_NOCHDIR
  REQUIRE(fts != 0);
  std::vector<std::string> walk;
  while (const auto entry = call("fts_read", {std::uint64_t(fts)})) {
    const auto* bytes = g2h<const char>(GuestAddr(entry));
    std::int16_t level;
    std::uint16_t info;
    std::memcpy(&level, bytes + 100, 2);
    std::memcpy(&info, bytes + 102, 2);
    GuestAddr path;
    std::memcpy(&path, bytes + 48, 8);
    CHECK(std::string(g2h<const char>(path)).starts_with(root));
    walk.push_back(std::to_string(level) + ":" + std::to_string(info) + ":" + std::string(bytes + 120));
  }
  CHECK(*thread.thread.errno_location() == 0);
  CHECK(call("fts_close", {std::uint64_t(fts)}) == 0);
  // FTS_D = 1, FTS_DP = 6, FTS_F = 8; siblings come in directory order.
  REQUIRE(walk.size() == 6);
  CHECK(walk.front() == "0:1:" + root);  // a root's fts_name is its argv string
  CHECK(walk.back() == "0:6:" + root);
  const auto at = [&](const std::string& item) { return std::find(walk.begin(), walk.end(), item) - walk.begin(); };
  CHECK(at("1:8:a.txt") < 5);
  CHECK(at("1:1:sub") + 1 == at("2:8:b.txt"));
  CHECK(at("2:8:b.txt") + 1 == at("1:6:sub"));
  CHECK(call("unlink", {h2g((sub + "/b.txt").c_str())}) == 0);
  CHECK(call("unlink", {h2g((root + "/a.txt").c_str())}) == 0);
  CHECK(call("rmdir", {h2g(sub.c_str())}) == 0);
  CHECK(call("rmdir", {h2g(root.c_str())}) == 0);
}

TEST_CASE("system runs the shell's file commands mods use, as sh -c does") {
  // beatsaber-hook's mkpath is system("mkdir -p <path>"); Beat Saber mods make
  // their folders with it.
  Thread thread;
  const std::string base = "/storage/emulated/0/shell-test";
  auto sh = [&](const std::string& line) { return call("system", {h2g(line.c_str())}); };
  auto is_dir = [](const std::string& path) {
    Stat s{};
    return path_stat(path.c_str(), &s) == 0 && (s.mode & 0170000) == 0040000;
  };
  CHECK(call("system", {0}) == 1);  // a shell is available
  CHECK(sh("mkdir -p -m +rw " + base + "/Mods/Some\\ Mod/Playlists") == 0);  // mkpath's exact command
  CHECK(is_dir(base + "/Mods/Some Mod/Playlists"));
  CHECK(sh("mkdir -m u=rwx,go-w " + base + "/Mods/m") == 0);
  CHECK(sh("mkdir -m 0755 " + base + "/Mods/o && rmdir " + base + "/Mods/m " + base + "/Mods/o") == 0);
  CHECK(sh("mkdir -m +q " + base + "/Mods/bad") == 1 << 8);
  CHECK_FALSE(is_dir(base + "/Mods/bad"));
  CHECK(sh("mkdir -p '" + base + "/Mods'") == 0);  // already there
  CHECK(sh("mkdir " + base + "/Mods") == 1 << 8);  // without -p it exists
  CHECK(sh("/system/bin/mkdir \"" + base + "/a\" && touch " + base + "/a/f >/dev/null 2>&1") == 0);
  Stat file{};
  CHECK(path_stat((base + "/a/f").c_str(), &file) == 0);
  CHECK(sh("rm " + base + "/a") == 1 << 8);  // a directory needs -r
  CHECK(sh("false || rm -f " + base + "/missing; rmdir " + base + "/Mods/Some\\ Mod/Playlists") == 0);
  CHECK_FALSE(is_dir(base + "/Mods/Some Mod/Playlists"));
  // Programs and syntax a headset's sh has that this does not: as for a missing program.
  CHECK(sh("am start -n x/y") == 127 << 8);
  CHECK(sh("ls " + base + " | grep a") == 127 << 8);
  CHECK(sh("echo $HOME") == 127 << 8);
  CHECK(sh("rm -rf " + base) == 0);
  CHECK_FALSE(is_dir(base));
}
