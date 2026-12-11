#include "xr/host_trace.h"

#include "common/environment.h"
#include "common/log.h"
#include "core/memory_pressure.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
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
#if !defined(_WIN32)
#include <unistd.h>
#endif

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

#if !defined(_WIN32) && !defined(__ANDROID__)
// GPU time per process from DRM fdinfo (drm-engine-* nanoseconds, kept by the
// kernel for every open GPU file), so a GPU hang shows who held the GPU in the
// seconds before it: the kernel names only the process whose work was running
// when its hang check fired. The clients are found by a /proc scan every 10 s,
// their counters read each second.
struct GpuClient {
  int pid = 0;
  std::string path;     // /proc/<pid>/fdinfo/<fd>
  std::string name;     // the process's comm
  std::uint64_t busy = 0;
  std::uint64_t resident_kib = 0;  // drm-resident-memory
  bool seen = false;
};
std::unordered_map<std::string, GpuClient> gpu_clients;  // by drm-client-id (and pdev)
int gpu_scan_countdown = 0;

std::uint64_t engine_ns(std::ifstream& in, std::string& id, std::uint64_t* resident_kib = nullptr) {
  std::uint64_t total = 0;
  std::string client, device;
  for (std::string line; std::getline(in, line);) {
    if (line.starts_with("drm-client-id:")) client = line.substr(14);
    else if (line.starts_with("drm-pdev:")) device = line.substr(9);
    else if (resident_kib && line.starts_with("drm-resident-")) {
      // "drm-resident-memory:\t118940 KiB" (or a per-region name); units KiB, MiB or bytes.
      if (const auto colon = line.find(':'); colon != std::string::npos) {
        char* end = nullptr;
        auto value = std::strtoull(line.c_str() + colon + 1, &end, 10);
        const std::string_view unit = end ? std::string_view(end) : std::string_view();
        if (unit.find("MiB") != std::string_view::npos) value <<= 10;
        else if (unit.find("KiB") == std::string_view::npos) value >>= 10;
        *resident_kib += value;
      }
    }
    else if (line.starts_with("drm-engine-") && line.find("capacity") == std::string::npos)
      if (const auto colon = line.find(':'); colon != std::string::npos)
        total += std::strtoull(line.c_str() + colon + 1, nullptr, 10);
  }
  id = client.empty() ? std::string() : client + "@" + device;
  return total;
}

// What the last scan saw, written into the trace while it finds no client (the
// diagnostic build 3 found none on a Steam Frame): processes, readable fd
// directories, GPU files, and one GPU file's fdinfo as the kernel wrote it.
struct GpuScan {
  int processes = 0, readable = 0, gpu_files = 0, clients = 0;
  std::string sample, sample_path;
} gpu_scan;
int gpu_scan_reports = 0;

void scan_gpu_clients() {
  gpu_scan = {};
  std::error_code ec;
  // Increments with an error code: a process that exits mid-scan ends its own
  // directory, never the scan (the range-for increment throws).
  for (fs::directory_iterator processes("/proc", ec), done; !ec && processes != done; processes.increment(ec)) {
    const auto& process = *processes;
    const auto pid_text = process.path().filename().string();
    if (pid_text.empty() || pid_text.find_first_not_of("0123456789") != std::string::npos) continue;
    ++gpu_scan.processes;
    std::error_code fd_ec;
    fs::directory_iterator fds(process.path() / "fd", fd_ec), fds_done;
    if (!fd_ec) ++gpu_scan.readable;
    for (; !fd_ec && fds != fds_done; fds.increment(fd_ec)) {
      const auto& fd = *fds;
      std::error_code link_ec;
      const auto target = fs::read_symlink(fd.path(), link_ec);
      // Render and primary nodes; a mount namespace may show them under another directory.
      if (link_ec || (!target.native().starts_with("/dev/dri/") &&
                      target.filename().native().find("renderD") == std::string::npos))
        continue;
      ++gpu_scan.gpu_files;
      const auto info = (process.path() / "fdinfo" / fd.path().filename()).string();
      std::ifstream in(info);
      std::string id;
      std::uint64_t resident = 0;
      const auto busy = engine_ns(in, id, &resident);
      if (gpu_scan.sample.empty() || (id.empty() && gpu_scan.clients == 0 && pid_text == std::to_string(getpid()))) {
        std::ifstream again(info);
        std::string text, line;
        for (int n = 0; n < 24 && std::getline(again, line); ++n) text += (n ? "|" : "") + line;
        gpu_scan.sample = text.empty() ? std::string("(empty)") : text;
        gpu_scan.sample_path = target.string() + " " + info;
      }
      // A kernel without drm-client-id still counts the file's engine time.
      if (id.empty()) id = info;
      ++gpu_scan.clients;
      auto& client = gpu_clients[id];
      client.resident_kib = resident;
      if (client.path.empty()) {
        client.pid = std::atoi(pid_text.c_str());
        client.path = info;
        client.busy = busy;
        std::ifstream comm(process.path() / "comm");
        std::getline(comm, client.name);
      }
    }
  }
}

// " gpu_busy=<total>ms top=name(pid):ms,..." for the last second; the clients
// that used the GPU most first.
std::string gpu_line() {
  if (gpu_scan_countdown-- <= 0) {
    scan_gpu_clients();
    gpu_scan_countdown = 9;
  }
  std::vector<std::pair<std::uint64_t, const GpuClient*>> used;
  std::uint64_t total = 0;
  for (auto it = gpu_clients.begin(); it != gpu_clients.end();) {
    std::ifstream in(it->second.path);
    std::string id;
    // Reading to the end sets the stream's fail bit: test the open, not the stream.
    const bool open = in.is_open();
    const auto busy = open ? engine_ns(in, id) : 0;
    if (!open || id.empty() || it->first != id) {
      it = gpu_clients.erase(it);  // closed, or the fd now names another file
      continue;
    }
    const auto delta = busy >= it->second.busy ? busy - it->second.busy : 0;
    it->second.busy = busy;
    if (delta >= 1'000'000) used.emplace_back(delta, &it->second);
    total += delta;
    ++it;
  }
  std::string out;
  if (gpu_clients.empty() || (gpu_scan_countdown == 9 && gpu_scan_reports < 3)) {
    // The first scan, and the first scans that find nothing, say what they saw.
    if (gpu_scan_reports < 3 && gpu_scan_countdown == 9) {
      ++gpu_scan_reports;
      out = std::format(" gpu_scan=procs:{},readable:{},gpu_files:{},clients:{} gpu_sample=[{}] {}",
                        gpu_scan.processes, gpu_scan.readable, gpu_scan.gpu_files, gpu_scan.clients,
                        gpu_scan.sample_path, gpu_scan.sample);
    }
    if (gpu_clients.empty()) return out;
  }
  if (gpu_scan_countdown == 9) {
    // Each scan: the processes holding GPU files, how many files (contexts)
    // each holds and their resident GPU memory, largest first.
    struct Holder { std::string name; int files = 0; std::uint64_t kib = 0; };
    std::unordered_map<int, Holder> holders;
    for (const auto& [id, c] : gpu_clients) {
      auto& h = holders[c.pid];
      h.name = c.name;
      ++h.files;
      h.kib += c.resident_kib;
    }
    std::vector<std::pair<int, Holder>> sorted(holders.begin(), holders.end());
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second.kib > b.second.kib; });
    out += " gpu_holders=";
    for (std::size_t i = 0; i < sorted.size() && i < 12; ++i)
      out += std::format("{}{}({}):{}f/{}M", i ? "," : "", sorted[i].second.name, sorted[i].first, sorted[i].second.files,
                         sorted[i].second.kib >> 10);
  }
  std::sort(used.begin(), used.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  out += std::format(" gpu_busy={}ms", total / 1'000'000);
  for (std::size_t i = 0; i < used.size() && i < 6; ++i)
    out += std::format("{}{}({}):{}", i ? "," : " top=", used[i].second->name, used[i].second->pid,
                       used[i].first / 1'000'000);
  // The GPU clock (devfreq): a GPU held at a low clock or pinned at its top while frames stop.
  static const std::string freq = [] {
    std::error_code ec;
    for (const auto& device : fs::directory_iterator("/sys/class/devfreq", ec))
      if (device.path().filename().string().find("gpu") != std::string::npos) return (device.path() / "cur_freq").string();
    return std::string();
  }();
  if (!freq.empty()) {
    std::ifstream in(freq);
    std::uint64_t hz = 0;
    if (in >> hz) out += std::format(" gpu_mhz={}", hz / 1'000'000);
  }
  return out;
}
#endif

#if !defined(_WIN32) && !defined(__ANDROID__)
// The desktop and VR compositors' processes: a line when one starts or ends,
// so a restart (KDE's compositor, gamescope's Xwayland, SteamVR's compositor)
// is placed against the frames. The first scan lists those already running.
std::string watch_processes(const std::string& prefix) {
  static constexpr std::string_view watched[] = {"kwin_wayland", "kwin_x11", "Xwayland", "gamescope", "gamescope-wl",
                                                 "gamescopereaper", "vrcompositor", "vrserver", "vrmonitor",
                                                 "vrstartup", "plasmashell", "steam", "steamwebhelper"};
  static std::unordered_map<int, std::string> known;
  static bool first = true;
  std::unordered_map<int, std::string> now;
  std::error_code ec;
  for (fs::directory_iterator it("/proc", ec), done; !ec && it != done; it.increment(ec)) {
    const auto pid_text = it->path().filename().string();
    if (pid_text.empty() || pid_text.find_first_not_of("0123456789") != std::string::npos) continue;
    std::ifstream comm(it->path() / "comm");
    std::string name;
    if (!std::getline(comm, name)) continue;
    // comm keeps 15 characters.
    if (std::ranges::any_of(watched, [&](std::string_view w) { return w.substr(0, 15) == name; }))
      now.emplace(std::atoi(pid_text.c_str()), name);
  }
  std::string out;
  for (const auto& [pid, name] : now)
    if (!known.contains(pid)) out += std::format("{} NOTE process {} {}({})\n", prefix, first ? "running" : "started", name, pid);
  for (const auto& [pid, name] : known)
    if (!now.contains(pid)) out += std::format("{} NOTE process ended {}({})\n", prefix, name, pid);
  known = std::move(now);
  first = false;
  return out;
}
#endif

void sampler_loop() {
  auto& s = state();
  for (;;) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    const auto t = now();
    std::string line = stamp(t) + " SECOND " + wall_time() + memory_line();
#if !defined(_WIN32) && !defined(__ANDROID__)
    line += gpu_line();
#endif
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
#if !defined(_WIN32) && !defined(__ANDROID__)
    line += watch_processes(stamp(t));
#endif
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
