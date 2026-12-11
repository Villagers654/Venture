// The mirror window process's channel on Windows (xr/mirror_process.h): two
// anonymous pipes carrying length-prefixed messages, polled with
// PeekNamedPipe. Handles go to the window process by DuplicateHandle.
#include "xr/mirror_process.h"
#include "common/process.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <charconv>
#include <format>
#include <string>

namespace venture::xr {
namespace {
struct Header {
  std::uint32_t type = 0, size = 0, handles = 0;
};
constexpr std::uint32_t max_message = 64 * 1024;
constexpr std::uint32_t max_handles = 8;

std::string last_error(const char* what) { return std::format("{} failed ({})", what, GetLastError()); }

class PipeMirrorChannel final : public MirrorChannel {
 public:
  PipeMirrorChannel(HANDLE read, HANDLE write, HANDLE process) : read_(read), write_(write), process_(process) {}
  ~PipeMirrorChannel() override {
    for (auto h : {read_, write_, process_})
      if (h) CloseHandle(h);
  }
  bool send(MirrorMessageType type, std::span<const std::uint8_t> data, std::span<const std::intptr_t> handles) override {
    if (!write_ || data.size() > max_message || handles.size() > max_handles || (!handles.empty() && !process_))
      return false;
    std::vector<std::uint8_t> bytes(sizeof(Header) + handles.size() * sizeof(std::uint64_t) + data.size());
    const Header header{std::uint32_t(type), std::uint32_t(data.size()), std::uint32_t(handles.size())};
    std::memcpy(bytes.data(), &header, sizeof header);
    for (std::size_t i = 0; i < handles.size(); ++i) {
      HANDLE remote = nullptr;
      if (!DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(handles[i]), process_, &remote, 0, FALSE,
                           DUPLICATE_SAME_ACCESS))
        return false;
      const auto value = std::uint64_t(reinterpret_cast<std::uintptr_t>(remote));
      std::memcpy(bytes.data() + sizeof header + i * sizeof value, &value, sizeof value);
    }
    if (!data.empty())
      std::memcpy(bytes.data() + sizeof header + handles.size() * sizeof(std::uint64_t), data.data(), data.size());
    DWORD written = 0;
    if (!WriteFile(write_, bytes.data(), DWORD(bytes.size()), &written, nullptr) || written != bytes.size()) {
      CloseHandle(std::exchange(write_, nullptr));
      return false;
    }
    return true;
  }
  int receive(MirrorMessage& out) override {
    if (!read_) return -1;
    DWORD available = 0;
    if (!PeekNamedPipe(read_, nullptr, 0, nullptr, &available, nullptr)) {
      CloseHandle(std::exchange(read_, nullptr));
      return -1;
    }
    Header header;
    if (available < sizeof header) return 0;
    DWORD got = 0;
    if (!PeekNamedPipe(read_, &header, sizeof header, &got, nullptr, nullptr) || got != sizeof header) return 0;
    if (header.size > max_message || header.handles > max_handles) {
      CloseHandle(std::exchange(read_, nullptr));
      return -1;
    }
    const std::size_t total = sizeof header + header.handles * sizeof(std::uint64_t) + header.size;
    if (available < total) return 0;
    std::vector<std::uint8_t> bytes(total);
    if (!ReadFile(read_, bytes.data(), DWORD(total), &got, nullptr) || got != total) {
      CloseHandle(std::exchange(read_, nullptr));
      return -1;
    }
    out.type = MirrorMessageType(header.type);
    out.handles.resize(header.handles);
    for (std::uint32_t i = 0; i < header.handles; ++i) {
      std::uint64_t value = 0;
      std::memcpy(&value, bytes.data() + sizeof header + i * sizeof value, sizeof value);
      out.handles[i] = std::intptr_t(value);
    }
    const auto* data = bytes.data() + sizeof header + header.handles * sizeof(std::uint64_t);
    out.data.assign(data, data + header.size);
    return 1;
  }
  int receive_blocking(MirrorMessage& out) override {
    Header header;
    if (!read_exact(&header, sizeof header) || header.size > max_message || header.handles > max_handles) return -1;
    std::vector<std::uint64_t> handles(header.handles);
    out.data.resize(header.size);
    if (!read_exact(handles.data(), handles.size() * sizeof(std::uint64_t)) || !read_exact(out.data.data(), header.size))
      return -1;
    out.type = MirrorMessageType(header.type);
    out.handles.assign(handles.begin(), handles.end());
    return 1;
  }
  void shutdown() override {
    if (write_) CloseHandle(std::exchange(write_, nullptr));
    // Its write end closes with it, ending a pending read here.
    if (process_ && WaitForSingleObject(process_, 500) == WAIT_TIMEOUT) TerminateProcess(process_, 1);
  }
  std::optional<int> exit_code() override {
    DWORD code = 0;
    if (!process_ || WaitForSingleObject(process_, 0) != WAIT_OBJECT_0 || !GetExitCodeProcess(process_, &code))
      return std::nullopt;
    return int(code);
  }

 private:
  bool read_exact(void* data, std::size_t size) {
    auto* bytes = static_cast<std::uint8_t*>(data);
    while (size) {
      DWORD got = 0;
      if (!read_ || !ReadFile(read_, bytes, DWORD(size), &got, nullptr) || !got) return false;
      bytes += got;
      size -= got;
    }
    return true;
  }
  HANDLE read_, write_, process_;
};

struct OwnedHandle {
  HANDLE value = nullptr;
  ~OwnedHandle() {
    if (value) CloseHandle(value);
  }
};
}  // namespace

std::unique_ptr<MirrorChannel> MirrorChannel::start(std::string& error) {
  std::array<wchar_t, 32768> path{};
  const auto length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
  if (!length || length >= path.size()) {
    error = last_error("GetModuleFileNameW");
    return nullptr;
  }
  SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
  OwnedHandle to_child_read, to_child_write, from_child_read, from_child_write;
  if (!CreatePipe(&to_child_read.value, &to_child_write.value, &inherit, max_message * 2) ||
      !CreatePipe(&from_child_read.value, &from_child_write.value, &inherit, max_message * 2)) {
    error = last_error("CreatePipe");
    return nullptr;
  }
  SetHandleInformation(to_child_write.value, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(from_child_read.value, HANDLE_FLAG_INHERIT, 0);
  std::wstring command = quote_windows_arg(path.data());
  command += std::format(L" --desktop-mirror {},{}", reinterpret_cast<std::uintptr_t>(to_child_read.value),
                         reinterpret_cast<std::uintptr_t>(from_child_write.value));
  HANDLE inherited[] = {to_child_read.value, from_child_write.value};
  SIZE_T bytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
  std::vector<char> attributes(bytes);
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof startup;
  startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
  if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes)) {
    error = last_error("InitializeProcThreadAttributeList");
    return nullptr;
  }
  struct DeleteAttributes {
    LPPROC_THREAD_ATTRIBUTE_LIST value;
    ~DeleteAttributes() { DeleteProcThreadAttributeList(value); }
  } cleanup{startup.lpAttributeList};
  if (!UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                 sizeof inherited, nullptr, nullptr)) {
    error = last_error("UpdateProcThreadAttribute");
    return nullptr;
  }
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(path.data(), command.data(), nullptr, nullptr, TRUE,
                      EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &startup.StartupInfo,
                      &process)) {
    error = last_error("CreateProcessW");
    return nullptr;
  }
  CloseHandle(process.hThread);
  return std::make_unique<PipeMirrorChannel>(std::exchange(from_child_read.value, nullptr),
                                             std::exchange(to_child_write.value, nullptr), process.hProcess);
}

std::unique_ptr<MirrorChannel> MirrorChannel::attach(std::string_view name) {
  const auto comma = name.find(',');
  if (comma == std::string_view::npos) return nullptr;
  std::uintptr_t read = 0, write = 0;
  const auto r = name.substr(0, comma), w = name.substr(comma + 1);
  if (std::from_chars(r.data(), r.data() + r.size(), read).ec != std::errc{} ||
      std::from_chars(w.data(), w.data() + w.size(), write).ec != std::errc{})
    return nullptr;
  return std::make_unique<PipeMirrorChannel>(reinterpret_cast<HANDLE>(read), reinterpret_cast<HANDLE>(write), nullptr);
}

void close_mirror_handle(std::intptr_t handle) {
  if (handle && handle != -1) CloseHandle(reinterpret_cast<HANDLE>(handle));
}
}  // namespace venture::xr
