#include "xr/host_trace.h"

#include "common/environment.h"
#include "common/log.h"
#include "core/memory_pressure.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace venture::xr::host_trace {
namespace {
namespace fs = std::filesystem;
constexpr std::uint64_t kRotateBytes = 64ull << 20;
constexpr std::size_t kSlots = 32;

struct Slot {
  std::atomic<const char*> name{nullptr};
  std::atomic<std::int64_t> begin{0};
};

struct Swapchain {
  std::string description;
  std::uint64_t released = 0;
  bool destroyed = false;
};

struct State {
  std::mutex mutex;
  std::FILE* file = nullptr;
  fs::path path;
  std::uint64_t written = 0;
  bool opened = false;
  // Quiet calls in the current second, by name (string literals).
  std::vector<std::pair<const char*, std::uint64_t>> quiet;
  std::uint64_t frames = 0;
  std::int64_t worst_wait_ns = 0, worst_end_ns = 0;
  std::unordered_map<std::uint64_t, Swapchain> swapchains;
  std::array<Slot, kSlots> slots;
  std::once_flag sampler;
};
State& state() {
  static State* value = new State;  // lives to exit: calls may come from any thread until then
  return *value;
}

std::string wall_time() {
  const auto now = std::chrono::system_clock::now();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
  return std::format("{:%Y-%m-%dT%H:%M:%S}.{:03}Z", std::chrono::floor<std::chrono::seconds>(now), ms);
}

// The process's start on the trace clock: lines carry seconds since then.
const std::int64_t process_start = now();

// Opens the file beside the runtime log on first use. A trace last written
// minutes ago is an earlier run's and moves to .1; a recent one is this run's
// (the worker relaunched) and is continued.
bool open_locked(State& s) {
  if (s.opened) return s.file != nullptr;
  s.opened = true;
  const auto log = log::file();
  if (log.empty()) return false;
  s.path = fs::path(log).concat(".xrtrace");
  std::error_code ec;
  if (fs::exists(s.path, ec)) {
    const auto age = fs::file_time_type::clock::now() - fs::last_write_time(s.path, ec);
    if (!ec && age > std::chrono::minutes(2)) fs::rename(s.path, fs::path(s.path).concat(".1"), ec);
  }
  s.file = std::fopen(s.path.string().c_str(), "ab");
  if (!s.file) return false;
  s.written = fs::exists(s.path, ec) ? fs::file_size(s.path, ec) : 0;
  const auto header = std::format("# Venture host XR trace, pid {}, started {} (times are seconds since the process "
                                  "started)\n",
#ifdef _WIN32
                                  GetCurrentProcessId(),
#else
                                  getpid(),
#endif
                                  wall_time());
  std::fwrite(header.data(), 1, header.size(), s.file);
  std::fflush(s.file);
  log::info("xr-trace", "Host XR trace: {}", s.path.string());
  return true;
}

void write_locked(State& s, std::string_view line, bool flush) {
  if (!open_locked(s)) return;
  if (s.written > kRotateBytes) {
    std::fclose(s.file);
    std::error_code ec;
    fs::rename(s.path, fs::path(s.path).concat(".1"), ec);
    s.file = std::fopen(s.path.string().c_str(), "ab");
    s.written = 0;
    if (!s.file) return;
    const auto header = std::format("# continued at {}\n", wall_time());
    std::fwrite(header.data(), 1, header.size(), s.file);
  }
  std::fwrite(line.data(), 1, line.size(), s.file);
  s.written += line.size();
  if (flush) std::fflush(s.file);
}

std::string stamp(std::int64_t ns) {
  return std::format("{:10.4f}", double(ns - process_start) / 1e9);
}

std::uint64_t thread_number() {
#ifdef _WIN32
  return GetCurrentThreadId();
#else
  return static_cast<std::uint64_t>(gettid());
#endif
}

// The once-a-second line's memory part.
std::string memory_line() {
  std::string out;
#ifdef _WIN32
  MEMORYSTATUSEX memory{.dwLength = sizeof(MEMORYSTATUSEX)};
  if (GlobalMemoryStatusEx(&memory))
    out += std::format(" ram_avail={}M commit_avail={}M", memory.ullAvailPhys >> 20, memory.ullAvailPageFile >> 20);
  PROCESS_MEMORY_COUNTERS_EX process{};
  if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&process), sizeof process))
    out += std::format(" self={}M commit={}M", process.WorkingSetSize >> 20, process.PrivateUsage >> 20);
#else
  {
    std::ifstream meminfo("/proc/meminfo");
    std::uint64_t available = 0, swap = 0;
    for (std::string line; std::getline(meminfo, line);) {
      if (line.starts_with("MemAvailable:")) available = std::strtoull(line.c_str() + 13, nullptr, 10);
      else if (line.starts_with("SwapFree:")) swap = std::strtoull(line.c_str() + 9, nullptr, 10);
    }
    out += std::format(" ram_avail={}M swap_free={}M", available >> 10, swap >> 10);
  }
  // Pressure stall information: the share of the last 10 s some task waited for memory, the CPU or IO.
  for (const char* kind : {"memory", "cpu", "io"}) {
    std::ifstream psi(std::string("/proc/pressure/") + kind);
    std::string line;
    if (std::getline(psi, line))
      if (const auto at = line.find("avg10="); at != std::string::npos)
        out += std::format(" psi_{}={}", kind, line.substr(at + 6, line.find(' ', at) - at - 6));
  }
  {
    std::ifstream statm("/proc/self/statm");
    std::uint64_t size = 0, resident = 0;
    if (statm >> size >> resident)
      out += std::format(" self={}M", resident * static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE)) >> 20);
  }
#endif
  std::uint64_t usage = 0, budget = 0;
  if (memory_pressure::gpu_memory(usage, budget)) out += std::format(" gpu={}/{}M", usage >> 20, budget >> 20);
  return out;
}

void sampler_loop() {
  auto& s = state();
  for (;;) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    const auto t = now();
    std::string line = stamp(t) + " SECOND " + wall_time() + memory_line();
    {
      std::lock_guard lock(s.mutex);
      line += std::format(" frames={} worst_wait={:.1f}ms worst_end={:.1f}ms", s.frames, s.worst_wait_ns / 1e6,
                          s.worst_end_ns / 1e6);
      s.frames = 0;
      s.worst_wait_ns = s.worst_end_ns = 0;
      for (auto& [name, count] : s.quiet)
        if (count) line += std::format(" {}x{}", name, count), count = 0;
    }
    // Calls the runtime has not answered for a second or more.
    for (auto& slot : s.slots) {
      const char* name = slot.name.load(std::memory_order_acquire);
      const auto begin = slot.begin.load(std::memory_order_relaxed);
      if (name && begin && t - begin >= 1'000'000'000)
        line += std::format(" STALL {} running {:.1f}s", name, double(t - begin) / 1e9);
    }
    line += '\n';
    std::lock_guard lock(s.mutex);
    write_locked(s, line, true);
  }
}

void start_sampler() {
  std::call_once(state().sampler, [] { std::thread(sampler_loop).detach(); });
}
}  // namespace

bool enabled() noexcept {
  static const bool value = [] {
    const auto* e = environment::getenv("VENTURE_XR_TRACE");
    if (e && *e) return std::string_view(e) != "0";
#ifdef VENTURE_XR_TRACE_BUILD
    return true;
#else
    return false;
#endif
  }();
  return value;
}

std::int64_t now() noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void call(const char* name, int result, std::int64_t begin_ns, std::int64_t end_ns, std::string_view detail) {
  if (!enabled()) return;
  start_sampler();
  auto line = std::format("{} {} {} {} {}us{}{}{}\n", stamp(begin_ns), thread_number(), name, result,
                          (end_ns - begin_ns) / 1000, result < 0 ? " FAIL" : "", detail.empty() ? "" : " ", detail);
  auto& s = state();
  std::lock_guard lock(s.mutex);
  const std::string_view n(name);
  if (n == "xrWaitFrame") s.worst_wait_ns = std::max(s.worst_wait_ns, end_ns - begin_ns);
  if (n == "xrEndFrame") {
    ++s.frames;
    s.worst_end_ns = std::max(s.worst_end_ns, end_ns - begin_ns);
  }
  // Each frame's last call, events and failures reach the disk at once.
  write_locked(s, line, n == "xrEndFrame" || n == "xrPollEvent" || result < 0);
}

void quiet_call(const char* name, int result, std::int64_t begin_ns, std::int64_t end_ns) {
  if (!enabled()) return;
  if (result < 0) return call(name, result, begin_ns, end_ns);
  start_sampler();
  auto& s = state();
  std::lock_guard lock(s.mutex);
  for (auto& [quiet, count] : s.quiet)
    if (quiet == name || std::strcmp(quiet, name) == 0) {
      ++count;
      return;
    }
  s.quiet.emplace_back(name, 1);
}

int started(const char* name, std::int64_t begin_ns) noexcept {
  auto& slots = state().slots;
  for (std::size_t i = 0; i < kSlots; ++i) {
    const char* expected = nullptr;
    if (slots[i].name.compare_exchange_strong(expected, name, std::memory_order_acq_rel)) {
      slots[i].begin.store(begin_ns, std::memory_order_relaxed);
      return int(i);
    }
  }
  return -1;
}

void finished(int slot) noexcept {
  if (slot < 0) return;
  auto& s = state().slots[std::size_t(slot)];
  s.begin.store(0, std::memory_order_relaxed);
  s.name.store(nullptr, std::memory_order_release);
}

void swapchain_created(std::uint64_t handle, std::string_view description) {
  auto& s = state();
  std::lock_guard lock(s.mutex);
  s.swapchains[handle] = {std::string(description), 0, false};
}

void swapchain_destroyed(std::uint64_t handle) {
  auto& s = state();
  std::lock_guard lock(s.mutex);
  s.swapchains[handle].destroyed = true;
}

void swapchain_released(std::uint64_t handle) {
  auto& s = state();
  std::lock_guard lock(s.mutex);
  ++s.swapchains[handle].released;
}

std::string_view swapchain_problem(std::uint64_t handle) {
  auto& s = state();
  std::lock_guard lock(s.mutex);
  const auto it = s.swapchains.find(handle);
  if (it == s.swapchains.end()) return "unknown swapchain";
  if (it->second.destroyed) return "destroyed swapchain";
  if (!it->second.released) return "swapchain with no released image";
  return {};
}

void note(std::string_view text) {
  if (!enabled()) return;
  start_sampler();
  auto line = std::format("{} {} NOTE {}\n", stamp(now()), thread_number(), text);
  auto& s = state();
  std::lock_guard lock(s.mutex);
  write_locked(s, line, true);
}
}  // namespace venture::xr::host_trace
