#include "platform/memory.h"
#include "platform/process_info.h"
#include "core/address_space.h"
#include "core/error.h"
#include <windows.h>
#include <psapi.h>
#include <io.h>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <bit>
#include <string>
#include <vector>

namespace venture::platform {
std::uint64_t host_user_address_limit() {
  static const std::uint64_t limit = [] {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    const auto top = reinterpret_cast<std::uint64_t>(info.lpMaximumApplicationAddress);
    return top ? std::bit_ceil(top + 1) : std::uint64_t{1} << 47;
  }();
  return limit;
}
#include "platform/native_memory.inc"
namespace {
int native_memory_filter(EXCEPTION_POINTERS* exception, NativeMemoryCall& call) {
  const auto* record = exception->ExceptionRecord;
  if ((record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && record->ExceptionCode != EXCEPTION_IN_PAGE_ERROR) ||
      record->NumberParameters < 2 || record->ExceptionInformation[0] > 1)
    return EXCEPTION_CONTINUE_SEARCH;
  if (!native_fault_matches(call, record->ExceptionInformation[1], record->ExceptionInformation[0] == 1))
    return EXCEPTION_CONTINUE_SEARCH;
  call.fault = {record->ExceptionInformation[1], record->ExceptionInformation[0] == 1,
      record->ExceptionCode == EXCEPTION_IN_PAGE_ERROR};
  return EXCEPTION_EXECUTE_HANDLER;
}
}
bool native_memory(NativeMemoryOp op, GuestAddr destination, GuestAddr source, std::size_t size,
                   int value, std::uint64_t& result, NativeMemoryFault& fault, bool source_guest) {
  NativeMemoryCall call{op, destination, source, size, value};
  call.source_guest = source_guest;
  if (!native_ranges_valid(call)) { fault = call.fault; return false; }
  __try {
    invoke_native_memory(call);
  } __except(native_memory_filter(GetExceptionInformation(), call)) {
    fault = call.fault; return false;
  }
  result = call.result; return true;
}
namespace {
// Keep the CRT invocation behind a potentially throwing C++ call. Clang's GNU
// Windows driver ignores -fasync-exceptions, and its SEH scope otherwise ends
// before a nounwind CRT builtin. This leaf owns no C++ cleanup state.
template<NativeMemoryOp Op>
int invoke_native_fixed(GuestAddr destination, GuestAddr source, std::size_t size, int value) {
  if constexpr (Op == NativeMemoryOp::copy) std::memcpy(g2h<void>(destination), g2h<const void>(source), size);
  if constexpr (Op == NativeMemoryOp::move) std::memmove(g2h<void>(destination), g2h<const void>(source), size);
  if constexpr (Op == NativeMemoryOp::fill) std::memset(g2h<void>(destination), value, size);
  if constexpr (Op == NativeMemoryOp::compare) return std::memcmp(g2h<const void>(destination), g2h<const void>(source), size);
  return 0;
}
template<NativeMemoryOp Op>
bool native_fixed(GuestAddr destination, GuestAddr source, std::size_t size, int value,
                  int* result, NativeMemoryFault& fault) {
  NativeMemoryCall call{Op, destination, source, size, value};
  if (!native_ranges_valid(call)) { fault = call.fault; return false; }
  int comparison = 0;
  __try {
    if (size) comparison = invoke_native_fixed<Op>(destination, source, size, value);
  } __except(native_memory_filter(GetExceptionInformation(), call)) {
    fault = call.fault; return false;
  }
  if constexpr (Op == NativeMemoryOp::compare) *result = comparison;
  return true;
}
}
bool native_copy(GuestAddr d, GuestAddr s, std::size_t n, NativeMemoryFault& f) {
  return native_fixed<NativeMemoryOp::copy>(d, s, n, 0, nullptr, f);
}
bool native_move(GuestAddr d, GuestAddr s, std::size_t n, NativeMemoryFault& f) {
  return native_fixed<NativeMemoryOp::move>(d, s, n, 0, nullptr, f);
}
bool native_fill(GuestAddr d, int v, std::size_t n, NativeMemoryFault& f) {
  return native_fixed<NativeMemoryOp::fill>(d, 0, n, v, nullptr, f);
}
bool native_compare(GuestAddr a, GuestAddr b, std::size_t n, int& result, NativeMemoryFault& f) {
  return native_fixed<NativeMemoryOp::compare>(a, b, n, 0, &result, f);
}
std::string first_mapping(GuestAddr address, std::uint64_t size) {
  for (GuestAddr p = address; p < address + size;) {
    MEMORY_BASIC_INFORMATION m{};
    if (!VirtualQuery(g2h(p), &m, sizeof(m))) return "unqueryable";
    if (m.State != MEM_FREE) {
      wchar_t name[MAX_PATH]{};
      std::string file;
      if (m.Type != MEM_PRIVATE && GetMappedFileNameW(GetCurrentProcess(), m.BaseAddress, name, MAX_PATH)) {
        for (const wchar_t* c = name; *c; ++c) file += *c < 128 ? char(*c) : '?';
      }
      char text[160];
      std::snprintf(text, sizeof(text), "%s %s at %#llx (allocation %#llx), %#llx bytes",
                    m.Type == MEM_IMAGE ? "image" : m.Type == MEM_MAPPED ? "mapped" : "private",
                    m.State == MEM_COMMIT ? "committed" : "reserved", static_cast<unsigned long long>(h2g(m.BaseAddress)),
                    static_cast<unsigned long long>(h2g(m.AllocationBase)), static_cast<unsigned long long>(m.RegionSize));
      return file.empty() ? text : std::string(text) + " " + file;
    }
    p = h2g(m.BaseAddress) + m.RegionSize;
  }
  return {};
}
std::vector<std::pair<GuestAddr, GuestAddr>> free_ranges(GuestAddr address, std::uint64_t size) {
  std::vector<std::pair<GuestAddr, GuestAddr>> ranges;
  const auto end = address + size;
  for (GuestAddr p = address; p < end;) {
    MEMORY_BASIC_INFORMATION m{};
    if (!VirtualQuery(g2h(p), &m, sizeof(m))) return {};
    const auto next = std::min(end, h2g(m.BaseAddress) + m.RegionSize);
    if (m.State == MEM_FREE) {
      if (!ranges.empty() && ranges.back().second == p) ranges.back().second = next;
      else ranges.push_back({p, next});
    }
    p = next;
  }
  return ranges;
}
std::optional<std::uint64_t> committed_bytes(GuestAddr address, std::uint64_t size) {
  if (address + size < address) return std::nullopt;
  const auto end = address + size;
  std::uint64_t bytes = 0;
  MEMORY_BASIC_INFORMATION region{};
  while (address < end) {
    if (!VirtualQuery(g2h(address), &region, sizeof(region))) return std::nullopt;
    const auto next = std::min(end, h2g(region.BaseAddress) + region.RegionSize);
    if (next <= address) return std::nullopt;
    // Private allocations and mapped views (the dual-mapped JIT cache is a section).
    if (region.State == MEM_COMMIT && region.Type != MEM_IMAGE) bytes += next - address;
    address = next;
  }
  return bytes;
}
bool process_debugger_attached() { return IsDebuggerPresent(); }
bool user_shadow_stack_active() {
  PROCESS_MITIGATION_USER_SHADOW_STACK_POLICY policy{};
  return GetProcessMitigationPolicy(GetCurrentProcess(), ProcessUserShadowStackPolicy, &policy, sizeof(policy)) &&
         policy.EnableUserShadowStack;
}
std::string mutex_owner_thread(std::recursive_mutex& m) {
  // libc++'s Windows recursive_mutex is a CRITICAL_SECTION; OwningThread holds
  // the owner's thread id. A racy read is fine for a diagnostic.
  static_assert(sizeof(*m.native_handle()) >= sizeof(CRITICAL_SECTION));
  const auto* section = reinterpret_cast<const CRITICAL_SECTION*>(m.native_handle());
  const auto tid = static_cast<DWORD>(reinterpret_cast<std::uintptr_t>(
      reinterpret_cast<const volatile HANDLE&>(section->OwningThread)));
  if (!tid) return "none";
  std::string name;
  using Description = HRESULT (WINAPI*)(HANDLE, PWSTR*);
  static const auto describe = reinterpret_cast<Description>(
      GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetThreadDescription"));
  if (HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid)) {
    PWSTR wide = nullptr;
    if (describe && SUCCEEDED(describe(thread, &wide)) && wide) {
      if (const int n = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr); n > 1) {
        name.resize(n - 1);
        WideCharToMultiByte(CP_UTF8, 0, wide, -1, name.data(), n, nullptr, nullptr);
      }
      LocalFree(wide);
    }
    CloseHandle(thread);
  }
  return std::to_string(tid) + " (" + name + ")";
}
bool process_resident_memory(ProcessResidentMemory& out) {
  PROCESS_MEMORY_COUNTERS counters{};
  counters.cb = sizeof(counters);
  if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) return false;
  out = {counters.WorkingSetSize / 1024, counters.PeakWorkingSetSize / 1024};
  return true;
}
bool memory_headroom(MemoryHeadroom& out) {
  // ullAvailPageFile: the system's remaining commit; ullTotalPageFile: its limit.
  MEMORYSTATUSEX status{};
  status.dwLength = sizeof(status);
  if (!GlobalMemoryStatusEx(&status) || !status.ullTotalPageFile) return false;
  MemoryHeadroom result{status.ullAvailPageFile, status.ullTotalPageFile};
  // GlobalMemoryStatusEx does not see a job's commit limit: a job-wide limit
  // (the harness's --commit-cap) or a per-process one fails allocations first.
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION job{};
  if (QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &job, sizeof(job), nullptr)) {
    const auto tighter = [&](std::uint64_t limit, std::uint64_t used) {
      const auto left = limit > used ? limit - used : 0;
      if (left < result.available || (left == result.available && limit < result.limit)) result = {left, limit};
    };
    const auto flags = job.BasicLimitInformation.LimitFlags;
    JOBOBJECT_LIMIT_VIOLATION_INFORMATION usage{};
    if ((flags & JOB_OBJECT_LIMIT_JOB_MEMORY) &&
        QueryInformationJobObject(nullptr, JobObjectLimitViolationInformation, &usage, sizeof(usage), nullptr))
      tighter(job.JobMemoryLimit, usage.JobMemory);
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if ((flags & JOB_OBJECT_LIMIT_PROCESS_MEMORY) &&
        K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)))
      tighter(job.ProcessMemoryLimit, counters.PrivateUsage);
  }
  out = result;
  return true;
}
bool gpu_engine_times(std::vector<GpuEngineTime>& out) {
  // PDH "\GPU Engine(pid_<pid>_luid_..._phys_N_eng_M_engtype_X)\Running Time", in 100 ns
  // units. pdh.dll is loaded on first use; the query stays open and re-expands the
  // wildcard on every collection, so engines first used later appear too.
  out.clear();
  struct RawCounter { DWORD status; FILETIME time; LONGLONG first, second; DWORD count; };
  struct RawItem { wchar_t* name; RawCounter value; };
  using Open = LONG (WINAPI*)(const wchar_t*, DWORD_PTR, HANDLE*);
  using Add = LONG (WINAPI*)(HANDLE, const wchar_t*, DWORD_PTR, HANDLE*);
  using Collect = LONG (WINAPI*)(HANDLE);
  using Array = LONG (WINAPI*)(HANDLE, DWORD*, DWORD*, RawItem*);
  struct Pdh {
    Collect collect = nullptr;
    Array array = nullptr;
    HANDLE query = nullptr, counter = nullptr;
    std::wstring prefix;
  };
  static const Pdh pdh = [] {
    Pdh p;
    const auto library = LoadLibraryExW(L"pdh.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) return p;
    const auto open = reinterpret_cast<Open>(GetProcAddress(library, "PdhOpenQueryW"));
    const auto add = reinterpret_cast<Add>(GetProcAddress(library, "PdhAddEnglishCounterW"));
    p.collect = reinterpret_cast<Collect>(GetProcAddress(library, "PdhCollectQueryData"));
    p.array = reinterpret_cast<Array>(GetProcAddress(library, "PdhGetRawCounterArrayW"));
    p.prefix = L"pid_" + std::to_wstring(GetCurrentProcessId()) + L"_";
    const auto path = L"\\GPU Engine(" + p.prefix + L"*)\\Running Time";
    if (!open || !add || !p.collect || !p.array || open(nullptr, 0, &p.query) != 0 ||
        add(p.query, path.c_str(), 0, &p.counter) != 0)
      p.collect = nullptr;
    return p;
  }();
  if (!pdh.collect || pdh.collect(pdh.query) != 0) return false;
  DWORD bytes = 0, count = 0;
  constexpr LONG more_data = static_cast<LONG>(0x800007D2);  // PDH_MORE_DATA
  if (pdh.array(pdh.counter, &bytes, &count, nullptr) != more_data || !bytes) return false;
  std::vector<std::byte> buffer(bytes);
  auto* items = reinterpret_cast<RawItem*>(buffer.data());
  if (pdh.array(pdh.counter, &bytes, &count, items) != 0) return false;
  for (DWORD i = 0; i < count; ++i) {
    std::wstring name = items[i].name ? items[i].name : L"";
    if (name.rfind(pdh.prefix, 0) == 0) name.erase(0, pdh.prefix.size());
    std::string engine(name.begin(), name.end());  // ASCII instance names
    out.push_back({std::move(engine), static_cast<std::uint64_t>(items[i].value.first) * 100});  // wraps; diffs stay right
  }
  return !out.empty();
}
bool gpu_clock(const std::string& engine, GpuClock& out) {
  // gpu_engine_times names an engine "luid_0x<high>_0x<low>_phys_<adapter>_eng_<node>_engtype_<type>".
  // d3dkmthk.h: D3DKMTOpenAdapterFromLuid, D3DKMTQueryAdapterInfo with KMTQAITYPE_NODEPERFDATA (61)
  // and KMTQAITYPE_ADAPTERPERFDATA (62); mingw's headers lack these, so they are declared here.
  out = {};
  unsigned long high = 0, low = 0;
  unsigned adapter = 0, node = 0;
  if (std::sscanf(engine.c_str(), "luid_0x%lx_0x%lx_phys_%u_eng_%u", &high, &low, &adapter, &node) != 4) return false;
  struct OpenFromLuid { LUID luid; UINT adapter; };
  struct Query { UINT adapter; int type; void* data; UINT size; };
  struct NodePerf {
    UINT32 node, physical_adapter;
    ULONGLONG frequency, max_frequency, max_frequency_oc;
    ULONG voltage, voltage_max, voltage_max_oc;
    ULONGLONG max_transition_latency;
  };
  struct AdapterPerf {
    UINT32 physical_adapter;
    ULONGLONG memory_frequency, max_memory_frequency, max_memory_frequency_oc, memory_bandwidth, pcie_bandwidth;
    ULONG fan_rpm, power, temperature;  // power in tenths of a percent, temperature in tenths of a degree C
    UCHAR power_state_override;
  };
  using OpenFn = LONG (APIENTRY*)(OpenFromLuid*);
  using QueryFn = LONG (APIENTRY*)(const Query*);
  struct Kmt { OpenFn open = nullptr; QueryFn query = nullptr; };
  static const Kmt kmt = [] {
    Kmt k;
    if (const auto gdi = LoadLibraryExW(L"gdi32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
      k.open = reinterpret_cast<OpenFn>(reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid")));
      k.query = reinterpret_cast<QueryFn>(reinterpret_cast<void*>(GetProcAddress(gdi, "D3DKMTQueryAdapterInfo")));
    }
    return k;
  }();
  if (!kmt.open || !kmt.query) return false;
  // One adapter handle per LUID for the process (the timeline asks once a minute).
  static std::vector<std::pair<std::uint64_t, UINT>> opened;
  const std::uint64_t key = std::uint64_t(high) << 32 | low;
  UINT handle = 0;
  if (const auto it = std::ranges::find(opened, key, &std::pair<std::uint64_t, UINT>::first); it != opened.end()) {
    handle = it->second;
  } else {
    OpenFromLuid open{};
    open.luid.HighPart = static_cast<LONG>(high);
    open.luid.LowPart = static_cast<DWORD>(low);
    if (kmt.open(&open) < 0) return false;
    handle = open.adapter;
    opened.emplace_back(key, handle);
  }
  NodePerf node_perf{};
  node_perf.node = node;
  node_perf.physical_adapter = adapter;
  const Query node_query{handle, 61, &node_perf, sizeof(node_perf)};
  if (kmt.query(&node_query) >= 0) {
    out.hz = node_perf.frequency;
    out.max_hz = node_perf.max_frequency;
  }
  AdapterPerf adapter_perf{};
  adapter_perf.physical_adapter = adapter;
  const Query adapter_query{handle, 62, &adapter_perf, sizeof(adapter_perf)};
  if (kmt.query(&adapter_query) >= 0) out.celsius = adapter_perf.temperature / 10.0;
  return out.hz || out.celsius > 0;
}
bool commit_charge(CommitCharge& out) {
  PERFORMANCE_INFORMATION system{};
  system.cb = sizeof(system);
  PROCESS_MEMORY_COUNTERS_EX counters{};
  counters.cb = sizeof(counters);
  if (!K32GetPerformanceInfo(&system, sizeof(system)) ||
      !K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                               sizeof(counters)))
    return false;
  out = {std::uint64_t(system.CommitTotal) * system.PageSize, std::uint64_t(system.CommitLimit) * system.PageSize,
         counters.PrivateUsage, true};
  return true;
}
namespace {
// SYSTEM_PROCESS_INFORMATION.HardFaultCount (Windows 7+), which winternl.h keeps in
// Reserved1 after WorkingSetPrivateSize: the only per-process count of page-ins.
std::int64_t hard_faults() {
  using Query = LONG(WINAPI*)(int, PVOID, ULONG, PULONG);
  constexpr int kSystemProcessInformation = 5;
  static const auto query = reinterpret_cast<Query>(
      reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation")));
  if (!query) return -1;
  // One buffer for every caller (the session timeline, the stall finder and the
  // capture writer ask from their own threads): a second query filling or
  // growing it under a walk sent the walk through freed or torn records.
  static std::mutex lock;
  std::lock_guard hold(lock);
  static std::vector<std::uint64_t> buffer(1 << 17);  // grows to what the system needs; stall diagnostics only
  for (int attempt = 0; attempt < 4; ++attempt) {
    ULONG needed = 0;
    const auto bytes = static_cast<ULONG>(buffer.size() * sizeof(buffer[0]));
    const auto status = query(kSystemProcessInformation, buffer.data(), bytes, &needed);
    if (status == LONG(0xC0000004)) {  // STATUS_INFO_LENGTH_MISMATCH
      buffer.resize(std::max<std::size_t>(needed, bytes) / sizeof(buffer[0]) * 2);
      continue;
    }
    if (status < 0) return -1;
    // x64 layout, read by offset: SDK headers disagree on the member names.
    constexpr std::size_t kHardFaults = 16, kProcessId = 80;
    static_assert(sizeof(void*) == 8);
    const auto self = static_cast<ULONG_PTR>(GetCurrentProcessId());
    const auto* at = reinterpret_cast<const unsigned char*>(buffer.data());
    for (;;) {
      ULONG next = 0, count = 0;
      ULONG_PTR id = 0;
      std::memcpy(&next, at, sizeof(next));
      std::memcpy(&id, at + kProcessId, sizeof(id));
      if (id == self) {
        std::memcpy(&count, at + kHardFaults, sizeof(count));
        return count;
      }
      if (!next) return -1;
      at += next;
    }
  }
  return -1;
}
}
bool process_activity(ProcessActivity& out) {
  FILETIME created, exited, kernel, user;
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return false;
  const auto ticks = [](FILETIME t) { return std::uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
  out = {};
  out.cpu_ns = (ticks(kernel) + ticks(user)) * 100;
  PROCESS_MEMORY_COUNTERS memory{};
  memory.cb = sizeof(memory);
  if (K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory))) out.faults = memory.PageFaultCount;
  IO_COUNTERS io{};
  if (GetProcessIoCounters(GetCurrentProcess(), &io)) out.read_bytes = io.ReadTransferCount;
  out.hard_faults = hard_faults();
  return true;
}
bool cpu_clock(CpuClock& out) {
  // PROCESSOR_POWER_INFORMATION (powerbase.h), from powrprof.dll, loaded here.
  struct Info { ULONG number, max_mhz, current_mhz, limit_mhz, max_idle_state, current_idle_state; };
  using Query = LONG(WINAPI*)(int, PVOID, ULONG, PVOID, ULONG);
  static const auto query = [] {
    const auto module = LoadLibraryExW(L"powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return module ? reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(module, "CallNtPowerInformation"))) : nullptr;
  }();
  if (!query) return false;
  SYSTEM_INFO system{};
  GetSystemInfo(&system);
  std::vector<Info> cpus(system.dwNumberOfProcessors ? system.dwNumberOfProcessors : 1);
  constexpr int kProcessorInformation = 11;
  if (query(kProcessorInformation, nullptr, 0, cpus.data(), ULONG(cpus.size() * sizeof(Info))) != 0) return false;
  std::uint64_t sum = 0;
  out = {};
  for (const auto& cpu : cpus) {
    sum += cpu.current_mhz;
    out.max_mhz = std::max<std::uint64_t>(out.max_mhz, cpu.max_mhz);
  }
  out.mean_mhz = sum / cpus.size();
  return out.mean_mhz != 0;
}
bool system_cpu_times(std::uint64_t& busy_ns, std::uint64_t& total_ns) {
  FILETIME idle, kernel, user;
  if (!GetSystemTimes(&idle, &kernel, &user)) return false;
  const auto ticks = [](FILETIME t) { return std::uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
  total_ns = (ticks(kernel) + ticks(user)) * 100;  // kernel time includes idle time
  busy_ns = total_ns - std::min(total_ns, ticks(idle) * 100);
  return true;
}
bool process_memory(ProcessMemory& out) {
  // PSAPI_WORKING_SET_INFORMATION/PSAPI_WORKING_SET_BLOCK (psapi.h).
  // ShareCount is capped at 7 by Windows; proportional shared residency is
  // consequently an upper bound when a page is shared by more processes.
  std::vector<ULONG_PTR> buffer(8192);
  for (unsigned attempt = 0; attempt < 8; ++attempt) {
    auto* ws = reinterpret_cast<PSAPI_WORKING_SET_INFORMATION*>(buffer.data());
    if (K32QueryWorkingSet(GetCurrentProcess(), ws,
                          static_cast<DWORD>(buffer.size() * sizeof(ULONG_PTR)))) {
      SYSTEM_INFO system{};
      GetSystemInfo(&system);
      std::uint64_t private_bytes = 0;
      double shared_bytes = 0;
      for (ULONG_PTR i = 0; i < ws->NumberOfEntries; ++i) {
        const auto& page = ws->WorkingSetInfo[i];
        if (!page.Shared || page.ShareCount <= 1) private_bytes += system.dwPageSize;
        else shared_bytes += double(system.dwPageSize) / page.ShareCount;
      }
      out = {private_bytes / 1024, static_cast<std::uint64_t>(shared_bytes / 1024)};
      return true;
    }
    if (GetLastError() != ERROR_BAD_LENGTH) return false;
    const auto capacity = std::max(buffer.size() * 2, std::size_t(ws->NumberOfEntries) + 4096);
    if (capacity > MAXDWORD / sizeof(ULONG_PTR)) return false;
    buffer.resize(capacity);
  }
  return false;
}
namespace {
__attribute__((target("cx16"))) bool cas128(GuestAddr p, const void* value, const void* expected) {
  unsigned __int128 v, e;
  std::memcpy(&v, value, 16); std::memcpy(&e, expected, 16);
  return __sync_bool_compare_and_swap(g2h<unsigned __int128>(p), e, v);
}
DWORD protection(std::uint32_t prot) {
  if (prot & kProtWrite) return PAGE_READWRITE;
  if (prot & (kProtRead | kProtExec)) return PAGE_READONLY;
  return PAGE_NOACCESS;
}
// Lazily committed ranges (commit_lazy): reserved pages that take their guest
// protection and get committed on first touch, as Linux backs an overcommitted
// anonymous mapping. The table holds non-overlapping [start, end) ranges with the
// protection their committed pages have. Committing on a fault happens under the
// shared lock, so a protection change (exclusive) never races a commit with a
// stale protection.
struct LazyRange { GuestAddr end; std::uint32_t prot; };
SRWLOCK lazy_lock = SRWLOCK_INIT;
std::map<GuestAddr, LazyRange> lazy_ranges;
std::atomic<bool> lazy_any{false};
constexpr std::uint64_t kLazyChunk = 64 * 1024;
// Splits so that no range crosses `at`. Exclusive lock held.
void lazy_split(GuestAddr at) {
  auto it = lazy_ranges.upper_bound(at);
  if (it == lazy_ranges.begin()) return;
  --it;
  if (it->first < at && at < it->second.end) {
    lazy_ranges.emplace(at, it->second);
    it->second.end = at;
  }
}
// Calls f(start, end, range) for each lazy piece of [a, b), after splitting at
// a and b. Exclusive lock held.
template <class F> void lazy_each(GuestAddr a, GuestAddr b, F&& f) {
  lazy_split(a); lazy_split(b);
  for (auto it = lazy_ranges.lower_bound(a); it != lazy_ranges.end() && it->first < b; ++it)
    f(it->first, it->second.end, it->second);
}
bool lazy_overlaps(GuestAddr a, GuestAddr b) {
  auto it = lazy_ranges.upper_bound(a);
  if (it != lazy_ranges.begin() && std::prev(it)->second.end > a) return true;
  return it != lazy_ranges.end() && it->first < b;
}
// VirtualProtect only the committed blocks of [a, b); reserved pages have no protection to change.
bool protect_committed(GuestAddr a, GuestAddr b, std::uint32_t prot) {
  MEMORY_BASIC_INFORMATION region{};
  for (auto pos = a; pos < b;) {
    if (!VirtualQuery(g2h(pos), &region, sizeof(region))) return false;
    const auto end = std::min<GuestAddr>(b, h2g(region.BaseAddress) + region.RegionSize);
    DWORD previous;
    if (region.State == MEM_COMMIT && !VirtualProtect(g2h(pos), end - pos, protection(prot), &previous)) return false;
    pos = end;
  }
  return true;
}
bool access_allowed(std::uint32_t prot, bool write, bool execute) {
  return write ? (prot & kProtWrite) : execute ? (prot & kProtExec) : (prot & (kProtRead | kProtWrite | kProtExec));
}
// Commits the chunk of a lazy range around `address` when the range allows the
// access. False when the address is not lazy, the access is refused, or the
// system commit limit refuses it too (then the fault stays a fault).
bool lazy_fault(GuestAddr address, bool write, bool execute) {
  if (!lazy_any.load(std::memory_order_acquire)) return false;
  AcquireSRWLockShared(&lazy_lock);
  bool committed = false;
  auto it = lazy_ranges.upper_bound(address);
  if (it != lazy_ranges.begin()) {
    --it;
    if (address < it->second.end && access_allowed(it->second.prot, write, execute)) {
      const auto start = std::max<GuestAddr>(it->first, address & ~(kLazyChunk - 1));
      const auto end = std::min<GuestAddr>(it->second.end, (address & ~(kLazyChunk - 1)) + kLazyChunk);
      committed = VirtualAlloc(g2h(start), end - start, MEM_COMMIT, protection(it->second.prot)) != nullptr;
    }
  }
  ReleaseSRWLockShared(&lazy_lock);
  return committed;
}
// Commits every lazy page of [address, address + size) that allows the access,
// so callers that query page state first (memory_accessible) see them.
void lazy_touch(GuestAddr address, std::size_t size, bool write) {
  if (!lazy_any.load(std::memory_order_acquire) || !size) return;
  for (auto pos = address & ~(kLazyChunk - 1); pos < address + size; pos += kLazyChunk)
    lazy_fault(std::max(pos, address), write, false);
}
bool guarded_access_ready();
}
bool commit_lazy(GuestAddr address, std::uint64_t size, std::uint32_t prot) {
  if (!guarded_access_ready()) return false;
  AcquireSRWLockExclusive(&lazy_lock);
  lazy_each(address, address + size, [](GuestAddr, GuestAddr, LazyRange&) {});
  lazy_ranges.erase(lazy_ranges.lower_bound(address), lazy_ranges.lower_bound(address + size));
  lazy_ranges.emplace(address, LazyRange{address + size, prot});
  const bool ok = protect_committed(address, address + size, prot);
  lazy_any.store(true, std::memory_order_release);
  ReleaseSRWLockExclusive(&lazy_lock);
  return ok;
}
void forget_lazy(GuestAddr address, std::uint64_t size) {
  if (!lazy_any.load(std::memory_order_acquire)) return;
  AcquireSRWLockExclusive(&lazy_lock);
  lazy_split(address); lazy_split(address + size);
  lazy_ranges.erase(lazy_ranges.lower_bound(address), lazy_ranges.lower_bound(address + size));
  ReleaseSRWLockExclusive(&lazy_lock);
}
std::uint64_t reservation_granularity() { return 65536; }
GuestAddr reserve(GuestAddr address, std::uint64_t size, bool exact) {
  auto p = VirtualAlloc(g2h(address), size, MEM_RESERVE, PAGE_NOACCESS);
  if (!p && !exact) p = VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_TOP_DOWN, PAGE_NOACCESS);
  return h2g(p);
}
void release(GuestAddr address, std::uint64_t) { VirtualFree(g2h(address), 0, MEM_RELEASE); }
namespace {
// Applies a commit or protection change to [a, b) where lazy ranges overlap it:
// their pages take the new protection (committed ones now, reserved ones on
// first touch), the rest goes to `other`. Exclusive lock held.
template <class F> bool lazy_apply(GuestAddr a, GuestAddr b, std::uint32_t prot, F&& other) {
  bool ok = true;
  GuestAddr pos = a;
  lazy_each(a, b, [&](GuestAddr start, GuestAddr end, LazyRange& range) {
    if (pos < start) ok = ok && other(pos, start);
    range.prot = prot;
    ok = ok && protect_committed(start, end, prot);
    pos = end;
  });
  if (pos < b) ok = ok && other(pos, b);
  return ok;
}
}
bool commit(GuestAddr address, std::uint64_t size, std::uint32_t prot) {
  const auto direct = [prot](GuestAddr a, GuestAddr b) {
    return VirtualAlloc(g2h(a), b - a, MEM_COMMIT, protection(prot)) != nullptr;
  };
  if (!lazy_any.load(std::memory_order_acquire)) return direct(address, address + size);
  AcquireSRWLockExclusive(&lazy_lock);
  const bool ok = lazy_overlaps(address, address + size) ? lazy_apply(address, address + size, prot, direct)
                                                         : direct(address, address + size);
  ReleaseSRWLockExclusive(&lazy_lock);
  return ok;
}
// Decommitted lazy pages stay lazy: the next touch commits fresh zero pages, as
// after MADV_DONTNEED. Unmapping forgets them (forget_lazy).
bool decommit(GuestAddr address, std::uint64_t size) {
  return VirtualFree(g2h(address), size, MEM_DECOMMIT) != 0;
}
bool discard(GuestAddr address, std::uint64_t size, std::uint32_t prot) {
  return decommit(address, size) && (!prot || commit(address, size, prot));
}
bool protect(GuestAddr address, std::uint64_t size, std::uint32_t prot) {
  const auto direct = [prot](GuestAddr a, GuestAddr b) {
    DWORD previous;
    return VirtualProtect(g2h(a), b - a, protection(prot), &previous) != 0;
  };
  if (!lazy_any.load(std::memory_order_acquire)) return direct(address, address + size);
  AcquireSRWLockExclusive(&lazy_lock);
  const bool ok = lazy_overlaps(address, address + size) ? lazy_apply(address, address + size, prot, direct)
                                                         : direct(address, address + size);
  ReleaseSRWLockExclusive(&lazy_lock);
  return ok;
}
int map_shared_file(int fd, std::uint64_t offset, std::uint64_t size, std::uint32_t prot, FileMapping& out, GuestAddr at) {
  if (at) return -err::kENOMEM;
  const auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
  if (handle == INVALID_HANDLE_VALUE) return -err::kEBADF;
  LARGE_INTEGER length;
  if (!GetFileSizeEx(handle, &length)) return -err::kEIO;
  if (offset >= static_cast<std::uint64_t>(length.QuadPart)) return -err::kEOPNOTSUPP;
  const auto available = static_cast<std::uint64_t>(length.QuadPart) - offset;
  // Linux permits the zero-filled remainder of the final file page. Windows
  // MapViewOfFile takes a byte length bounded by EOF and rounds the view itself.
  // Entire pages beyond EOF need SIGBUS support and are still rejected.
  if (size > align_up(available, kGuestPageSize)) return -err::kEOPNOTSUPP;
  const auto backed_size = std::min(size, available);
  auto mapping = CreateFileMappingW(handle, nullptr, (prot & kProtWrite) ? PAGE_READWRITE : PAGE_READONLY, 0, 0, nullptr);
  if (!mapping) return GetLastError() == ERROR_ACCESS_DENIED ? -err::kEACCES : -err::kENOMEM;
  const auto aligned = align_down(offset, reservation_granularity());
  const auto delta = offset - aligned;
  auto* view = MapViewOfFile(mapping, (prot & kProtWrite) ? FILE_MAP_WRITE : FILE_MAP_READ,
                             static_cast<DWORD>(aligned >> 32), static_cast<DWORD>(aligned), backed_size + delta);
  auto error = GetLastError();
  CloseHandle(mapping);
  if (!view) return error == ERROR_ACCESS_DENIED ? -err::kEACCES : -err::kENOMEM;
  out = {h2g(view), h2g(view) + delta, backed_size + delta};
  if (!protect(out.address, align_up(size, kGuestPageSize), prot)) {
    UnmapViewOfFile(view); out = {}; return -err::kEACCES;
  }
  return 0;
}
void unmap_shared_file(const FileMapping& mapping) { UnmapViewOfFile(g2h(mapping.base)); }
int sync_shared_file(GuestAddr address, std::uint64_t size, bool) {
  return FlushViewOfFile(g2h(address), size) ? 0 : -err::kEIO;
}
bool write_memory(GuestAddr address, const void* data, std::size_t size) {
  SIZE_T copied = 0;
  // WriteProcessMemory can override read-only protections. Check first.
  if (!memory_accessible(address, size, true)) return false;
  return WriteProcessMemory(GetCurrentProcess(), g2h(address), data, size, &copied) && copied == size;
}
bool memory_accessible(GuestAddr address, std::size_t size, bool write) {
  if (address + size < address) return false;
  lazy_touch(address, size, write);
  MEMORY_BASIC_INFORMATION region{};
  for (auto pos = address; pos < address + size;) {
    if (!VirtualQuery(g2h(pos), &region, sizeof(region)) || region.State != MEM_COMMIT ||
        (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
        (write && !(region.Protect & (PAGE_READWRITE | PAGE_WRITECOPY)))) return false;
    pos = h2g(region.BaseAddress) + region.RegionSize;
  }
  return true;
}
bool compare_exchange(GuestAddr address, const void* value, void* expected, std::size_t size) {
  MEMORY_BASIC_INFORMATION region{};
  lazy_touch(address, size, true);
  if ((address & (size - 1)) || !VirtualQuery(g2h(address), &region, sizeof(region)) ||
      region.State != MEM_COMMIT || region.Protect != PAGE_READWRITE ||
      address + size > h2g(region.BaseAddress) + region.RegionSize) return false;
  // The JIT's fast path uses the same locked x86 compare/exchange semantics.
  switch (size) {
    case 1: return __atomic_compare_exchange_n(g2h<std::uint8_t>(address), static_cast<std::uint8_t*>(expected), *static_cast<const std::uint8_t*>(value), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    case 2: return __atomic_compare_exchange_n(g2h<std::uint16_t>(address), static_cast<std::uint16_t*>(expected), *static_cast<const std::uint16_t*>(value), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    case 4: return __atomic_compare_exchange_n(g2h<std::uint32_t>(address), static_cast<std::uint32_t*>(expected), *static_cast<const std::uint32_t*>(value), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    case 8: return __atomic_compare_exchange_n(g2h<std::uint64_t>(address), static_cast<std::uint64_t*>(expected), *static_cast<const std::uint64_t*>(value), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    case 16: {
      return cas128(address, value, expected);
    }
    default: return false;
  }
}
}

// Microsoft x64 calling convention: rcx, rdx, r8, r9.
#define VENTURE_A0 "%rcx"
#define VENTURE_A1 "%rdx"
#define VENTURE_A2 "%r8"
#define VENTURE_A3 "%r9"
#include "platform/guarded_atomics.inc"

namespace venture::platform {
namespace {
// Vectored handlers run before frame-based (and Dynarmic's function-table)
// handlers, so an access violation in a guarded routine never reaches them.
// Guard-page and other exceptions are left to the rest of the chain.
LONG CALLBACK guarded_fault(EXCEPTION_POINTERS* exception) {
  const auto code = exception->ExceptionRecord->ExceptionCode;
  // A lazily committed page gets committed and the access retried, from guest
  // code, the JIT or host code alike.
  if (code == EXCEPTION_ACCESS_VIOLATION && exception->ExceptionRecord->NumberParameters >= 2 &&
      lazy_fault(h2g(reinterpret_cast<void*>(exception->ExceptionRecord->ExceptionInformation[1])),
                 exception->ExceptionRecord->ExceptionInformation[0] == 1,
                 exception->ExceptionRecord->ExceptionInformation[0] == 8))
    return EXCEPTION_CONTINUE_EXECUTION;
  if ((code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_IN_PAGE_ERROR &&
       code != EXCEPTION_GUARD_PAGE) ||
      !guarded_ip(exception->ContextRecord->Rip))
    return EXCEPTION_CONTINUE_SEARCH;
  if (code == EXCEPTION_GUARD_PAGE) {
    // The system disarmed the guard to report it; a guarded routine only
    // fails its access, so re-arm it for the page's owner (e.g. stack growth).
    auto* page = reinterpret_cast<void*>(exception->ExceptionRecord->ExceptionInformation[1]);
    MEMORY_BASIC_INFORMATION region{};
    DWORD old = 0;
    if (VirtualQuery(page, &region, sizeof(region)))
      VirtualProtect(page, 1, region.Protect | PAGE_GUARD, &old);
  }
  exception->ContextRecord->Rip = reinterpret_cast<DWORD64>(venture_guarded_fault);
  return EXCEPTION_CONTINUE_EXECUTION;
}
bool guarded_access_ready() {
  static const bool ready = AddVectoredExceptionHandler(1, guarded_fault) != nullptr;
  return ready;
}
}
bool guarded_access_ip(std::uintptr_t ip) { return guarded_ip(ip); }
// Same result as ReadProcessMemory (false when any byte is unreadable,
// including guard pages), without a system call per read.
bool read_memory(GuestAddr address, void* out, std::size_t size) { return guarded_read(address, out, size); }
}
