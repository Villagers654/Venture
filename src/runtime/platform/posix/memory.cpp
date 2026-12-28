#include "platform/memory.h"
#include "platform/guarded_strings.h"
#include "platform/posix/arm64_memory_fault.h"
#include "platform/process_info.h"
#include "core/address_space.h"
#include "core/error.h"
#include <cctype>
#include <charconv>
#include <cerrno>
#include <dirent.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#if defined(__linux__)
#include <sys/auxv.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <bit>
#include <optional>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <string>
#include <sstream>

namespace venture::platform {
std::string first_mapping(GuestAddr address, std::uint64_t size) {
  std::FILE* maps = std::fopen("/proc/self/maps", "r");
  if (!maps) return "unqueryable";
  char line[512];
  std::string found;
  while (std::fgets(line, sizeof(line), maps)) {
    unsigned long long begin = 0, end = 0;
    if (std::sscanf(line, "%llx-%llx", &begin, &end) == 2 && begin < address + size && end > address) {
      found = line;
      if (!found.empty() && found.back() == '\n') found.pop_back();
      break;
    }
  }
  std::fclose(maps);
  return found;
}
std::vector<std::pair<GuestAddr, GuestAddr>> free_ranges(GuestAddr address, std::uint64_t size) {
  std::FILE* maps = std::fopen("/proc/self/maps", "r");
  if (!maps) return {};
  std::vector<std::pair<GuestAddr, GuestAddr>> ranges;
  const GuestAddr end = address + size;
  GuestAddr p = address;
  char line[512];
  while (p < end && std::fgets(line, sizeof(line), maps)) {  // sorted by address
    unsigned long long begin = 0, stop = 0;
    if (std::sscanf(line, "%llx-%llx", &begin, &stop) != 2 || stop <= p) continue;
    if (begin > p) ranges.push_back({p, std::min<GuestAddr>(begin, end)});
    p = stop;
  }
  if (p < end) ranges.push_back({p, end});
  std::fclose(maps);
  return ranges;
}
std::optional<std::uint64_t> committed_bytes(GuestAddr, std::uint64_t) {
  // Linux anonymous mappings use overcommit; resident pages are not commit.
  return std::nullopt;
}
bool process_debugger_attached() {
  std::ifstream input("/proc/self/status");
  for (std::string line; std::getline(input, line);)
    if (line.starts_with("TracerPid:")) return std::stoul(line.substr(10)) != 0;
  throw std::runtime_error("Cannot query process debugger state");
}
bool user_shadow_stack_active() {
#if defined(__linux__) && defined(__x86_64__)
  // arch_prctl(ARCH_SHSTK_STATUS) from Linux asm/prctl.h: bit 0 is
  // ARCH_SHSTK_SHSTK. Kernels without user shadow stacks fail the call.
  constexpr int arch_shstk_status = 0x5005;
  unsigned long features = 0;
  return syscall(SYS_arch_prctl, arch_shstk_status, &features) == 0 && (features & 1);
#else
  return false;
#endif
}
std::string mutex_owner_thread(std::recursive_mutex& m) {
#if defined(__linux__) && defined(__GLIBC__)
  // glibc records the owner's kernel TID in the mutex; a racy read is fine here.
  const int tid = m.native_handle()->__data.__owner;
  if (!tid) return "none";
  std::ifstream comm("/proc/self/task/" + std::to_string(tid) + "/comm");
  std::string name;
  std::getline(comm, name);
  return std::to_string(tid) + " (" + name + ")";
#else
  (void)m;
  return "unknown";
#endif
}
bool process_memory(ProcessMemory& out) {
  // Linux Documentation/filesystems/proc.rst: smaps_rollup Pss includes the
  // proportional share of mapped pages; Private_Clean/Dirty are unshared.
  std::ifstream input("/proc/self/smaps_rollup");
  std::uint64_t pss = 0, private_kib = 0;
  bool found = false;
  for (std::string line; std::getline(input, line);) {
    std::istringstream fields(line);
    std::string key;
    std::uint64_t value;
    if (!(fields >> key >> value)) continue;
    if (key == "Pss:") { pss = value; found = true; }
    if (key == "Private_Clean:" || key == "Private_Dirty:" || key == "Private_Hugetlb:")
      private_kib += value;
  }
  if (!found) return false;
  out = {private_kib, pss > private_kib ? pss - private_kib : 0};
  return true;
}
namespace {
std::optional<std::uint64_t> read_number(const char* path) {
  std::ifstream input(path);
  std::string text;
  if (!(input >> text) || text == "max") return std::nullopt;
  try { return std::stoull(text); } catch (...) { return std::nullopt; }
}
}  // namespace
bool memory_headroom(MemoryHeadroom& out) {
  std::ifstream input("/proc/meminfo");
  std::uint64_t total = 0, available = 0, commit_limit = 0, committed = 0;
  unsigned found = 0;
  for (std::string line; std::getline(input, line);) {
    std::istringstream fields(line);
    std::string key;
    std::uint64_t kib;
    if (!(fields >> key >> kib)) continue;
    if (key == "MemTotal:") { total = kib << 10; found |= 1; }
    else if (key == "MemAvailable:") { available = kib << 10; found |= 2; }
    else if (key == "CommitLimit:") { commit_limit = kib << 10; found |= 4; }
    else if (key == "Committed_AS:") { committed = kib << 10; found |= 8; }
  }
  if ((found & 3) != 3 || !total) return false;
  MemoryHeadroom result{available, total};
  // vm.overcommit_memory=2 refuses allocations past CommitLimit, as Windows does.
  if (read_number("/proc/sys/vm/overcommit_memory") == 2u && (found & 12) == 12)
    result = {commit_limit > committed ? commit_limit - committed : 0, commit_limit};
  // cgroup v2 limit of this process (systemd scopes, containers): the OOM killer acts there first.
  std::ifstream cgroup("/proc/self/cgroup");
  for (std::string line; std::getline(cgroup, line);) {
    if (line.rfind("0::", 0) != 0) continue;
    const auto base = "/sys/fs/cgroup" + line.substr(3);
    const auto max = read_number((base + "/memory.max").c_str());
    const auto current = read_number((base + "/memory.current").c_str());
    if (max && current && *max < result.limit) result = {*max > *current ? std::min(result.available, *max - *current) : 0, *max};
  }
  out = result;
  return true;
}
bool gpu_engine_times(std::vector<GpuEngineTime>& out) {
  // Linux Documentation/gpu/drm-usage-stats.rst: each open DRM file reports
  // "drm-engine-<name>: <ns> ns" per client; duplicated fds share a drm-client-id.
  out.clear();
  std::vector<std::pair<std::string, std::string>> seen;  // (pdev, client id)
  auto* directory = opendir("/proc/self/fdinfo");
  if (!directory) return false;
  while (auto* entry = readdir(directory)) {
    if (entry->d_name[0] == '.') continue;
    std::ifstream file(std::string("/proc/self/fdinfo/") + entry->d_name);
    std::string line, pdev, client;
    std::vector<std::pair<std::string, std::uint64_t>> engines;
    while (std::getline(file, line)) {
      const auto colon = line.find(':');
      if (colon == std::string::npos) continue;
      const auto key = line.substr(0, colon);
      std::istringstream value(line.substr(colon + 1));
      if (key == "drm-pdev") value >> pdev;
      else if (key == "drm-client-id") value >> client;
      else if (key.rfind("drm-engine-", 0) == 0 && key.find("capacity") == std::string::npos) {
        std::uint64_t ns = 0;
        if (value >> ns) engines.emplace_back(key.substr(11), ns);
      }
    }
    if (engines.empty() || client.empty()) continue;
    if (std::find(seen.begin(), seen.end(), std::pair{pdev, client}) != seen.end()) continue;
    seen.emplace_back(pdev, client);
    for (auto& [name, ns] : engines) {
      const auto key = pdev + " " + name;
      auto it = std::find_if(out.begin(), out.end(), [&](const GpuEngineTime& e) { return e.engine == key; });
      if (it == out.end()) out.push_back({key, ns});
      else it->ns += ns;
    }
  }
  closedir(directory);
  return !out.empty();
}
bool gpu_clock(const std::string& engine, GpuClock& out) {
  // gpu_engine_times names an engine "<drm-pdev> <engine>"; Documentation/hwmon/sysfs-interface.rst:
  // freqN_input in Hz (amdgpu: freq1 is the shader clock), tempN_input in millidegrees Celsius.
  out = {};
  const auto pdev = engine.substr(0, engine.find(' '));
  if (pdev.empty() || pdev.find('/') != std::string::npos) return false;
  const auto base = "/sys/bus/pci/devices/" + pdev + "/hwmon";
  auto* directory = opendir(base.c_str());
  if (!directory) return false;
  while (auto* entry = readdir(directory)) {
    if (std::strncmp(entry->d_name, "hwmon", 5) != 0) continue;
    const auto hwmon = base + "/" + entry->d_name;
    std::uint64_t value = 0;
    if (std::ifstream f(hwmon + "/freq1_input"); f >> value) out.hz = value;
    if (std::ifstream f(hwmon + "/temp1_input"); f >> value) out.celsius = value / 1000.0;
    if (out.hz || out.celsius > 0) break;
  }
  closedir(directory);
  return out.hz || out.celsius > 0;
}
bool commit_charge(CommitCharge& out) {
  // Linux Documentation/filesystems/proc.rst (meminfo) and mm/overcommit-accounting.rst.
  std::ifstream meminfo("/proc/meminfo");
  CommitCharge result;
  unsigned found = 0;
  for (std::string line; std::getline(meminfo, line);) {
    std::istringstream fields(line);
    std::string key;
    std::uint64_t value;
    if (!(fields >> key >> value)) continue;
    if (key == "CommitLimit:") { result.system_limit = value * 1024; found |= 1; }
    if (key == "Committed_AS:") { result.system_used = value * 1024; found |= 2; }
  }
  if (found != 3) return false;
  int mode = 0;
  std::ifstream("/proc/sys/vm/overcommit_memory") >> mode;
  result.enforced = mode == 2;
  std::ifstream status("/proc/self/status");
  for (std::string line; std::getline(status, line);) {
    std::istringstream fields(line);
    std::string key;
    std::uint64_t value;
    if (!(fields >> key >> value)) continue;
    if (key == "RssAnon:" || key == "VmSwap:") result.process += value * 1024;
  }
  out = result;
  return true;
}
bool process_activity(ProcessActivity& out) {
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage)) return false;
  const auto ns = [](timeval t) { return std::uint64_t(t.tv_sec) * 1'000'000'000 + std::uint64_t(t.tv_usec) * 1000; };
  out = {};
  out.cpu_ns = ns(usage.ru_utime) + ns(usage.ru_stime);
  out.faults = std::uint64_t(usage.ru_minflt) + std::uint64_t(usage.ru_majflt);
  out.hard_faults = usage.ru_majflt;
  std::ifstream io("/proc/self/io");
  for (std::string line; std::getline(io, line);)
    if (line.starts_with("rchar: ")) { out.read_bytes = std::strtoull(line.c_str() + 7, nullptr, 10); break; }
  return true;
}
bool cpu_clock(CpuClock& out) {
  out = {};
  std::uint64_t sum = 0, count = 0;
  const auto read_number = [](const std::string& path, double& value) {
    std::ifstream in(path);
    return bool(in >> value);
  };
  for (unsigned cpu = 0; cpu < 1024; ++cpu) {
    const auto base = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq/";
    double khz = 0;
    if (!read_number(base + "scaling_cur_freq", khz)) {
      if (access(("/sys/devices/system/cpu/cpu" + std::to_string(cpu)).c_str(), F_OK)) break;
      continue;  // offline or no cpufreq
    }
    sum += std::uint64_t(khz / 1000);
    ++count;
    if (double max = 0; read_number(base + "cpuinfo_max_freq", max)) out.max_mhz = std::max(out.max_mhz, std::uint64_t(max / 1000));
  }
  if (count) out.mean_mhz = sum / count;
  if (DIR* zones = opendir("/sys/class/thermal")) {
    while (const dirent* entry = readdir(zones)) {
      const std::string name = entry->d_name;
      if (!name.starts_with("thermal_zone")) continue;
      std::ifstream type_file("/sys/class/thermal/" + name + "/type");
      std::string type;
      std::getline(type_file, type);
      for (auto& c : type) c = char(std::tolower(static_cast<unsigned char>(c)));
      if (type.find("cpu") == std::string::npos && type.find("x86_pkg") == std::string::npos) continue;
      if (double milli = 0; read_number("/sys/class/thermal/" + name + "/temp", milli) && milli > 0 && milli < 200'000)
        out.celsius = std::max(out.celsius, milli / 1000);
    }
    closedir(zones);
  }
  return out.mean_mhz || out.celsius > 0;
}
bool system_cpu_times(std::uint64_t& busy_ns, std::uint64_t& total_ns) {
  std::ifstream in("/proc/stat");
  std::string label;
  if (!(in >> label) || label != "cpu") return false;
  std::uint64_t values[8]{}, total = 0;
  for (auto& v : values) {
    if (!(in >> v)) break;
    total += v;
  }
  const auto idle = values[3] + values[4];  // idle, iowait
  const long hz = sysconf(_SC_CLK_TCK);
  if (hz <= 0) return false;
  const auto ns = 1'000'000'000ull / std::uint64_t(hz);
  total_ns = total * ns;
  busy_ns = (total - std::min(total, idle)) * ns;
  return true;
}
bool process_resident_memory(ProcessResidentMemory& out) {
  std::ifstream input("/proc/self/status");
  ProcessResidentMemory result;
  unsigned found = 0;
  for (std::string line; std::getline(input, line);) {
    std::istringstream fields(line);
    std::string key;
    std::uint64_t value;
    if (!(fields >> key >> value)) continue;
    if (key == "VmRSS:") { result.resident_kib = value; found |= 1; }
    if (key == "VmHWM:") { result.peak_resident_kib = value; found |= 2; }
  }
  if (found != 3) return false;
  out = result;
  return true;
}
namespace {
std::atomic<bool> guest_code_executable{false};
int protection(std::uint32_t p) {
  return ((p & (kProtRead | kProtExec)) ? PROT_READ : 0) | ((p & kProtWrite) ? PROT_WRITE : 0) |
         ((p & kProtExec) && guest_code_executable.load(std::memory_order_relaxed) ? PROT_EXEC : 0);
}
}
void set_guest_code_executable(bool executable) { guest_code_executable.store(executable, std::memory_order_relaxed); }
std::uint64_t reservation_granularity() { return 4096; }
// MAP_NORESERVE: Linux charges a private range against the commit limit when
// it becomes writable, and its default heuristic refuses one larger than RAM
// plus swap (DOWNSHOT's Unreal makes 48 GiB writable at start, which a Quest
// allows). Pages are then backed as they are touched, as on Android. Strict
// accounting (overcommit_memory=2) ignores the flag and still enforces it.
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
GuestAddr reserve(GuestAddr address, std::uint64_t size, bool exact) {
  auto p = mmap(g2h(address), size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE |
                (exact ? MAP_FIXED_NOREPLACE : 0), -1, 0);
  return p == MAP_FAILED ? 0 : h2g(p);
}
void release(GuestAddr address, std::uint64_t size) { munmap(g2h(address), size); }
bool commit(GuestAddr address, std::uint64_t size, std::uint32_t prot) { return protect(address, size, prot); }
bool commit_lazy(GuestAddr address, std::uint64_t size, std::uint32_t prot) { return commit(address, size, prot); }
void forget_lazy(GuestAddr, std::uint64_t) {}
bool decommit(GuestAddr address, std::uint64_t size) {
  return mprotect(g2h(address), size, PROT_NONE) == 0 && madvise(g2h(address), size, MADV_DONTNEED) == 0;
}
bool discard(GuestAddr address, std::uint64_t size, std::uint32_t) {
  return madvise(g2h(address), size, MADV_DONTNEED) == 0;
}
bool protect(GuestAddr address, std::uint64_t size, std::uint32_t prot) { return mprotect(g2h(address), size, protection(prot)) == 0; }
int map_shared_file(int fd, std::uint64_t offset, std::uint64_t size, std::uint32_t prot, FileMapping& out, GuestAddr at) {
  auto* view = mmap(at ? g2h(at) : nullptr, size, protection(prot), MAP_SHARED | (at ? MAP_FIXED : 0), fd,
                    static_cast<off_t>(offset));
  if (view == MAP_FAILED) {
    switch (errno) { case EACCES: return -err::kEACCES; case EBADF: return -err::kEBADF;
      case EINVAL: return -err::kEINVAL; default: return -err::kENOMEM; }
  }
  out = {h2g(view), h2g(view), size}; return 0;
}
void unmap_shared_file(const FileMapping& mapping) { munmap(g2h(mapping.base), mapping.size); }
int sync_shared_file(GuestAddr address, std::uint64_t size, bool synchronous) {
  return msync(g2h(address), size, synchronous ? MS_SYNC : MS_ASYNC) == 0 ? 0 : -err::kEIO;
}
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#define VENTURE_POSIX_GUARDED 1
#else
#define VENTURE_POSIX_GUARDED 0
#endif
[[gnu::cold]] static bool read_via_kernel(GuestAddr address, void* out, std::size_t size) {
  iovec local{out, size}, remote{g2h(address), size};
  return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(size);
}
[[gnu::cold]] static bool write_via_kernel(GuestAddr address, const void* data, std::size_t size) {
  iovec local{const_cast<void*>(data), size}, remote{g2h(address), size};
  return process_vm_writev(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(size);
}
std::uint64_t host_user_address_limit() {
  static const std::uint64_t limit = [] {
    std::uint64_t top = 0;
#if defined(__linux__)
    // AT_RANDOM's bytes lie on the initial stack, which Linux places just below
    // the top of the default user address space (mmap goes below the stack).
    top = getauxval(AT_RANDOM);
#endif
    return top ? std::bit_ceil(top + 1) : std::uint64_t{1} << 47;
  }();
  return limit;
}
#if defined(PROCMAP_QUERY)
namespace {
// Linux 6.11 can find a mapping by address. Open the current process
// for each check. A cached descriptor could refer to a parent after
// fork, and cached permissions would miss a native mprotect.
std::optional<bool> query_permissions(int fd, GuestAddr cursor, GuestAddr limit, bool write) {
  const std::uint64_t required = PROCMAP_QUERY_VMA_READABLE | (write ? PROCMAP_QUERY_VMA_WRITABLE : 0);
  while (cursor < limit) {
    procmap_query query{};
    query.size = sizeof(query);
    query.query_addr = cursor;
    if (ioctl(fd, PROCMAP_QUERY, &query) < 0) {
      if (errno == ENOENT) return false;  // no mapping covers this byte
      return std::nullopt;
    }
    if (query.vma_start > cursor || query.vma_end <= cursor || (query.vma_flags & required) != required)
      return false;
    cursor = query.vma_end;
  }
  return true;
}
}  // namespace
#endif
bool memory_accessible(GuestAddr address, std::size_t size, bool write) {
  if (!size) return true;
  const auto limit = address + size;
  if (limit < address) return false;
#if defined(PROCMAP_QUERY)
  static std::atomic<bool> supported{true};
  if (supported.load(std::memory_order_relaxed)) {
    const int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
      const auto result = query_permissions(fd, address, limit, write);
      const auto error = errno;
      close(fd);
      if (result.has_value()) return *result;
      if (error == ENOTTY) supported.store(false, std::memory_order_relaxed);
    }
  }
#endif
  // Older headers and kernels, emulated ioctls and restricted environments.
  std::ifstream maps("/proc/self/maps");
  std::string line;
  auto cursor = address;
  while (cursor < limit && std::getline(maps, line)) {
    const auto* last = line.data() + line.size();
    GuestAddr start, end;
    const auto lo = std::from_chars(line.data(), last, start, 16);
    if (lo.ec != std::errc{} || lo.ptr == last || *lo.ptr != '-') continue;
    if (start > cursor) return false;
    const auto hi = std::from_chars(lo.ptr + 1, last, end, 16);
    if (hi.ec != std::errc{} || cursor >= end) continue;
    if (last - hi.ptr < 3 || hi.ptr[0] != ' ' || hi.ptr[1] != 'r' || (write && hi.ptr[2] != 'w')) return false;
    cursor = end;
  }
  return cursor >= limit;
}
}

#if VENTURE_POSIX_GUARDED
#include <csignal>
#include <ucontext.h>
#include <csetjmp>
// System V AMD64 calling convention: rdi, rsi, rdx, rcx.
#define VENTURE_A0 "%rdi"
#define VENTURE_A1 "%rsi"
#define VENTURE_A2 "%rdx"
#define VENTURE_A3 "%rcx"
#include "platform/guarded_atomics.inc"

namespace venture::platform {
#include "platform/native_memory.inc"
namespace {
struct NativeMemoryScope {
  sigjmp_buf recovery; NativeMemoryCall call; NativeMemoryScope* previous;
  volatile GuestAddr fault_address{}; volatile bool fault_write{}, fault_bus{};
};
// The fault handler is the only reader during a CRT call. A plain TLS
// store can disappear under optimization even when that call may fault.
static_assert(std::atomic<NativeMemoryScope*>::is_always_lock_free);
thread_local std::atomic<NativeMemoryScope*> native_memory_scope{nullptr};
struct sigaction previous_segv{}, previous_bus{};
// Installed on first use, so it runs before (and chains to) handlers installed
// earlier, such as Dynarmic's fastmem handler.
#if defined(__aarch64__)
// The fault's ESR from the signal frame's records (arch/arm64/include/uapi/asm/sigcontext.h).
std::uint64_t fault_esr(mcontext_t& machine) {
  auto* p = reinterpret_cast<unsigned char*>(machine.__reserved);
  auto* const end = p + sizeof machine.__reserved;
  while (p + 8 <= end) {
    std::uint32_t magic, size;
    std::memcpy(&magic, p, 4);
    std::memcpy(&size, p + 4, 4);
    if (!magic || size < 8) break;
    if (magic == 0x45535201u && size >= 16) {
      std::uint64_t esr;
      std::memcpy(&esr, p + 8, 8);
      return esr;
    }
    p += size;
  }
  return 0;
}
#endif
void guarded_fault(int signal, siginfo_t* info, void* raw_context) {
  auto& machine = static_cast<ucontext_t*>(raw_context)->uc_mcontext;
#if defined(__aarch64__)
  auto& pc = machine.pc;
  auto& status = machine.regs[0];
  auto& address = machine.regs[1];
#else
  auto& pc = machine.gregs[REG_RIP];
  auto& status = machine.gregs[REG_RAX];
  auto& address = machine.gregs[REG_RDX];
#endif
  const auto ip = static_cast<std::uintptr_t>(pc);
  if (const auto* recovery = guarded_recovery(ip)) {
    if (recovery != venture_guarded_fault || ip < reinterpret_cast<std::uintptr_t>(venture_guarded_transfer)) {
      pc = reinterpret_cast<std::uintptr_t>(recovery);
      return;
    }
    // The final leaf returns both fault details without a per-thread scope.
    // Keep user-generated signals on the existing handler chain.
    if (info->si_code > 0) {
      status = signal == SIGBUS ? GuardedReadResult::bus : 0;
      address = h2g(info->si_addr);
      pc = reinterpret_cast<std::uintptr_t>(venture_guarded_resume);
      return;
    }
  }
#if defined(__aarch64__)
  const auto esr = fault_esr(machine);
#else
  const bool write = (machine.gregs[REG_ERR] & 2) != 0;
  const bool execute = (machine.gregs[REG_ERR] & 16) != 0;
#endif
  if (auto* scope = native_memory_scope.load(std::memory_order_acquire); scope && info->si_code > 0) {
    const auto fault_address = h2g(info->si_addr);
#if defined(__aarch64__)
    const auto access = detail::arm64_memory_access(esr, machine.pc, fault_address,
        native_fault_matches(scope->call, fault_address, false),
        native_fault_matches(scope->call, fault_address, true));
    const bool write = access == detail::Arm64MemoryAccess::write;
    const bool matched = access != detail::Arm64MemoryAccess::unrelated;
#else
    const bool matched = !execute && native_fault_matches(scope->call, fault_address, write);
#endif
    if (matched) {
      scope->fault_address = fault_address; scope->fault_write = write;
      scope->fault_bus = signal == SIGBUS;
      // sigsetjmp(..., 0) avoids a mask-query syscall on every successful CRT
      // call. Restore the interrupted mask only on this fault path.
      sigprocmask(SIG_SETMASK, &static_cast<ucontext_t*>(raw_context)->uc_sigmask, nullptr);
      siglongjmp(scope->recovery, 1);
    }
  }
  const auto& previous = signal == SIGSEGV ? previous_segv : previous_bus;
  if (previous.sa_flags & SA_SIGINFO) return previous.sa_sigaction(signal, info, raw_context);
  if (previous.sa_handler == SIG_IGN) return;
  if (previous.sa_handler == SIG_DFL) {
    std::signal(signal, SIG_DFL);  // the faulting instruction re-executes with the default action
    return;
  }
  previous.sa_handler(signal);
}
bool guarded_access_ready() {
  // Keep the one-time sigaction setup out of the hot access paths.
  static const bool ready = [] [[gnu::cold, gnu::noinline]] {
    struct sigaction action{};
    action.sa_sigaction = guarded_fault;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigemptyset(&action.sa_mask);
    // Snapshot both previous actions before the handler can run: a fault on
    // another thread must never chain through an empty snapshot (SIG_DFL).
    return sigaction(SIGSEGV, nullptr, &previous_segv) == 0 && sigaction(SIGBUS, nullptr, &previous_bus) == 0 &&
           sigaction(SIGSEGV, &action, nullptr) == 0 && sigaction(SIGBUS, &action, nullptr) == 0;
  }();
  return ready;
}
}
bool native_memory(NativeMemoryOp op, GuestAddr destination, GuestAddr source, std::size_t size,
                   int value, std::uint64_t& result, NativeMemoryFault& fault, bool source_guest) {
  if (!guarded_access_ready()) { fault = {source, false}; return false; }
  // sigsetjmp initializes the opaque recovery buffer. Avoid clearing it
  // on every guest memory call.
  NativeMemoryScope scope;
  scope.call = {op, destination, source, size, value};
  scope.previous = native_memory_scope.load(std::memory_order_relaxed);
  scope.call.source_guest = source_guest;
  if (!native_ranges_valid(scope.call)) { fault = scope.call.fault; return false; }
  if (sigsetjmp(scope.recovery, 0)) {
    native_memory_scope.store(scope.previous, std::memory_order_release);
    fault = {scope.fault_address, scope.fault_write, scope.fault_bus}; return false;
  }
  // Publish the complete recovery state and keep even inlined memory
  // accesses between publication and restoration on this thread.
  native_memory_scope.store(&scope, std::memory_order_release);
  std::atomic_signal_fence(std::memory_order_seq_cst);
  invoke_native_memory(scope.call);
  std::atomic_signal_fence(std::memory_order_seq_cst);
  native_memory_scope.store(scope.previous, std::memory_order_release);
  result = scope.call.result; return true;
}
bool guarded_access_ip(std::uintptr_t ip) { return guarded_recovery(ip) != nullptr; }
}
#else
namespace venture::platform {
bool guarded_access_ip(std::uintptr_t) { return false; }
StringScan guarded_string(GuestAddr address, std::size_t count, unsigned char needle) {
  if (count > kGuestPageSize - (address & (kGuestPageSize - 1)) || address + count < address) return {};
  for (std::uint32_t i = 0; i < count; ++i) {
    unsigned char byte;
    if (!read_memory(address + i, &byte, 1)) return {};
    if (byte == needle || !byte) return {i, byte == needle, true};
  }
  return {std::uint32_t(count), false, true};
}
bool native_memory(NativeMemoryOp, GuestAddr, GuestAddr source, std::size_t, int,
                   std::uint64_t&, NativeMemoryFault& fault, bool) {
  fault = {source, false}; return false;
}
// Hosts without the guarded routines check the mapping first; a racing unmap
// remains fatal there.
#if defined(__x86_64__)
__attribute__((target("cx16")))
#endif
bool compare_exchange_pair(GuestAddr address, const AtomicPair& expected, const AtomicPair& desired,
                           AtomicPair& old) {
  if ((address & 15) || !memory_accessible(address, 16, true)) return false;
  using Wide = unsigned __int128;
  old = std::bit_cast<AtomicPair>(__sync_val_compare_and_swap(
      g2h<Wide>(address), std::bit_cast<Wide>(expected), std::bit_cast<Wide>(desired)));
  return true;
}
bool atomic_rmw(GuestAddr address, unsigned size, AtomicRmw op, std::uint64_t value,
                std::uint64_t desired, std::uint64_t& old) {
  if ((size != 1 && size != 2 && size != 4 && size != 8) || (address & (size - 1)) ||
      !memory_accessible(address, size, true))
    return false;
  const auto apply = [&]<class T>(T* target) {
    T previous{};
    switch (op) {
      case AtomicRmw::add: previous = __atomic_fetch_add(target, static_cast<T>(value), __ATOMIC_SEQ_CST); break;
      case AtomicRmw::exchange: previous = __atomic_exchange_n(target, static_cast<T>(value), __ATOMIC_SEQ_CST); break;
      case AtomicRmw::compare_exchange:
        previous = static_cast<T>(value);
        __atomic_compare_exchange_n(target, &previous, static_cast<T>(desired), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        break;
    }
    old = previous;
    return true;
  };
  switch (size) {
    case 1: return apply(g2h<std::uint8_t>(address));
    case 2: return apply(g2h<std::uint16_t>(address));
    case 4: return apply(g2h<std::uint32_t>(address));
    default: return apply(g2h<std::uint64_t>(address));
  }
}
bool guarded_load_words(GuestAddr address, std::uint32_t* out, std::size_t count) {
  if (!count) return true;
  if ((address & 3) || count > (kGuestPageSize - (address & (kGuestPageSize - 1))) / 4) return false;
  for (std::size_t i = 0; i < count; ++i)
    if (!guarded_load32(address + 4 * i, out[i])) return false;
  return true;
}
bool guarded_load32(GuestAddr address, std::uint32_t& value) {
  return read_memory(address, &value, sizeof(value));
}
bool guarded_store(GuestAddr address, const void* data, std::size_t size) {
  return write_memory(address, data, size);
}
}
#endif

namespace venture::platform {
bool write_memory(GuestAddr address, const void* data, std::size_t size) {
  if (address + size < address || h2g(data) + size < h2g(data)) return false;
#if VENTURE_POSIX_GUARDED
  // Signal frames, syscall results and slow CPU stores all target this
  // process. The guarded store used by A32 callbacks respects page
  // protections and also works where process_vm_writev is unavailable.
  if (guarded_access_ready()) return venture_guarded_read(g2h(address), data, size);
#endif
  return write_via_kernel(address, data, size);
}

#if VENTURE_POSIX_GUARDED
// The x86-64 leaf uses 64-byte SSE2 blocks. The ARM64 leaf moves one
// eight-byte word at a time. Keep the tuned CRT for longer ranges.
#if defined(__x86_64__)
static constexpr std::size_t short_copy_limit = 512, staging_limit = 192;
#else
static constexpr std::size_t short_copy_limit = 64, staging_limit = 64;
#endif
static bool disjoint(GuestAddr d, GuestAddr s, std::size_t n) {
  return (d > s ? d - s : s - d) >= n;
}
static bool store_short(GuestAddr d, const void* s, std::size_t n, NativeMemoryFault& f) {
  const auto result = venture_guarded_transfer(g2h(d), s, n);
  // Source and destination are disjoint and the leaf never accesses beyond
  // either range. Only a store can fault inside the destination.
  if (!result) f = {result.address, result.address - d < n, result.status == GuardedReadResult::bus};
  return result;
}
// Keep the stack buffer and startup checks out of the large CRT path.
template<NativeMemoryOp Op>
[[gnu::noinline]] static bool transfer_short(GuestAddr d, GuestAddr s, std::size_t n, int value, NativeMemoryFault& f) {
  // Keep the usual host-width checks on the fast path. Wider or wrapping
  // ranges still go through native_ranges_valid and the platform mapping query.
  if (std::max(d, s) <= host_user_address_limit() - n && guarded_access_ready()) {
    if constexpr (Op == NativeMemoryOp::fill) {
      if (!static_cast<unsigned char>(value)) {
        alignas(64) static constexpr unsigned char zeros[short_copy_limit]{};
        return store_short(d, zeros, n, f);
      }
    } else if (disjoint(d, s, n)) {
      return store_short(d, g2h(s), n, f);
    }
    if (n <= staging_limit) {
      alignas(16) unsigned char bytes[staging_limit];
      if constexpr (Op == NativeMemoryOp::fill) {
        std::memset(bytes, value, sizeof bytes);
      } else {
        // The guarded leaf copies forward. Read overlaps fully before storing.
        const auto read = venture_guarded_transfer(bytes, g2h(s), n);
        if (!read) {
          f = {read.address, false, read.status == GuardedReadResult::bus};
          return false;
        }
      }
      return store_short(d, bytes, n, f);
    }
  }
  std::uint64_t result;
  return native_memory(Op, d, s, n, value, result, f);
}
#endif
bool native_copy(GuestAddr d, GuestAddr s, std::size_t n, NativeMemoryFault& f) {
#if VENTURE_POSIX_GUARDED
  if (n <= short_copy_limit) return transfer_short<NativeMemoryOp::copy>(d, s, n, 0, f);
#endif
  std::uint64_t result;
  return native_memory(NativeMemoryOp::copy, d, s, n, 0, result, f);
}
bool native_move(GuestAddr d, GuestAddr s, std::size_t n, NativeMemoryFault& f) {
#if VENTURE_POSIX_GUARDED
  if (n <= staging_limit || (n <= short_copy_limit && disjoint(d, s, n)))
    return transfer_short<NativeMemoryOp::move>(d, s, n, 0, f);
#endif
  std::uint64_t result;
  return native_memory(NativeMemoryOp::move, d, s, n, 0, result, f);
}
bool native_fill(GuestAddr d, int v, std::size_t n, NativeMemoryFault& f) {
#if VENTURE_POSIX_GUARDED
  if (n <= staging_limit || (n <= short_copy_limit && !static_cast<unsigned char>(v)))
    return transfer_short<NativeMemoryOp::fill>(d, 0, n, v, f);
#endif
  std::uint64_t result;
  return native_memory(NativeMemoryOp::fill, d, 0, n, v, result, f);
}
bool native_compare(GuestAddr a, GuestAddr b, std::size_t n, int& result, NativeMemoryFault& f) {
  std::uint64_t value;
  if (!native_memory(NativeMemoryOp::compare, a, b, n, 0, value, f)) return false;
  result = static_cast<int>(value); return true;
}

#if VENTURE_POSIX_GUARDED
// Keep the fault record and host memcpy off the small read path.
[[gnu::noinline]] static bool read_via_memcpy(GuestAddr address, void* out, std::size_t size) {
  NativeMemoryFault fault;
  return native_copy(h2g(out), address, size, fault);
}
#endif
bool read_memory(GuestAddr address, void* out, std::size_t size) {
  if (address + size < address) return false;
#if VENTURE_POSIX_GUARDED
  if (guarded_access_ready()) {
#if defined(__x86_64__)
    // The SSE2 leaf handles unaligned blocks without setting up a sigsetjmp
    // on each call. Use the tuned host memcpy for larger ranges.
    if (size <= 2048) return venture_guarded_read(out, g2h(address), size);
#else
    // Naturally aligned guest scalars must stay a single load on Arm.
    if (size && size <= 8 && !(size & (size - 1)) && !(address & (size - 1)))
      return venture_guarded_read(out, g2h(address), size);
#endif
    return read_via_memcpy(address, out, size);
  }
#endif
  return read_via_kernel(address, out, size);
}
}
