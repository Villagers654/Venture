#include "platform/thread_priority.h"
#include "common/log.h"
#include "platform/cpu_affinity.h"
#include "platform/profile.h"
#include <intrin.h>
#include "core/error.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <memory>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace venture::platform {
void lower_background_thread_priority() {
  SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
}
void enter_background_process_mode() {
  // The idle class is inherited by child processes (the Java converter); background mode adds very
  // low I/O and memory priority for this process. Threads keep their relative priorities inside.
  SetPriorityClass(GetCurrentProcess(), IDLE_PRIORITY_CLASS);
  SetPriorityClass(GetCurrentProcess(), PROCESS_MODE_BACKGROUND_BEGIN);
}
void lower_worker_thread_priority() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }
namespace {
struct Entry { HANDLE handle; bool scoped_audio = false; bool has_guest_affinity = false; std::atomic<bool> exiting{false}; std::atomic<bool> audio{false}; std::atomic<int> nice{0}; int fifo = 0; bool realtime_request = false; Entry* previous = nullptr; std::unique_ptr<AudioThreadPriority> priority; };
struct Threads { std::mutex mutex; std::map<std::int32_t, std::unique_ptr<Entry>> handles; };
thread_local Entry* current_entry = nullptr;
thread_local unsigned mmcss_depth = 0, realtime_depth = 0;

// Logical processor index (group * 64 + number) -> Windows CPU set ID.
const std::map<std::uint32_t, ULONG>& cpu_set_ids() {
  static const auto ids = [] {
    std::map<std::uint32_t, ULONG> out;
    ULONG size = 0;
    GetSystemCpuSetInformation(nullptr, 0, &size, GetCurrentProcess(), 0);
    std::vector<std::byte> buffer(size);
    if (!size || !GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buffer.data()), size, &size,
                                             GetCurrentProcess(), 0))
      return out;
    for (ULONG at = 0; at < size;) {
      const auto* item = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buffer.data() + at);
      if (item->Type == CpuSetInformation)
        out[item->CpuSet.Group * 64u + item->CpuSet.LogicalProcessorIndex] = item->CpuSet.Id;
      at += item->Size;
    }
    return out;
  }();
  return ids;
}

// On hybrid desktops that have at least as many P-core threads as guest CPUs
// (where cpu_topology collapses to one performance class), keep game logic,
// render, and job-worker guest threads off slow E-cores via Windows CPU sets.
// Venture's own background workers and low-priority (nice >= 10) guest threads
// remain free to run on E-cores. Disable with VENTURE_PREFER_P_CORES=0.
const std::vector<ULONG>& performance_cpu_set_ids() {
  static const std::vector<ULONG> ids = [] {
    std::vector<ULONG> out;
    if (!thread_hints_enabled()) return out;
    if (const auto* env = environment::getenv("VENTURE_PREFER_P_CORES"); env && env[0] == '0') return out;
    std::vector<HostCpu> cpus;
    try { cpus = host_cpus(); } catch (...) { return out; }
    if (cpus.empty() || !std::ranges::all_of(cpus, &HostCpu::efficiency_known)) return out;
    const auto [low, high] = std::ranges::minmax(cpus, {}, &HostCpu::efficiency_class);
    if (low.efficiency_class == high.efficiency_class) return out;
    const auto& known = cpu_set_ids();
    for (const auto& cpu : cpus) {
      if (cpu.efficiency_class == high.efficiency_class) {
        if (auto found = known.find(cpu.index); found != known.end()) out.push_back(found->second);
      }
    }
    const unsigned guest_cpus = std::min(usable_cpu_count(), 8u);
    if (out.size() < guest_cpus) {
      out.clear();
      return out;
    }
    log::info("qos", "Guest threads prefer performance cores: {}/{} host CPUs", out.size(), cpus.size());
    return out;
  }();
  return ids;
}

bool allow_efficiency_cores(const Entry& e) noexcept {
  return !e.audio.load(std::memory_order_relaxed) &&
         e.nice.load(std::memory_order_relaxed) >= 10 &&
         !e.exiting.load(std::memory_order_relaxed);
}

void apply_default_cpu_set(HANDLE handle, bool allow_efficiency) {
  const auto& p_ids = performance_cpu_set_ids();
  if (p_ids.empty()) return;
  SetThreadSelectedCpuSets(handle, allow_efficiency ? nullptr : p_ids.data(),
                           allow_efficiency ? 0 : static_cast<ULONG>(p_ids.size()));
}

void refresh_default_cpu_set(const Entry& e) {
  if (!e.has_guest_affinity) apply_default_cpu_set(e.handle, allow_efficiency_cores(e));
}
struct Avrt {
  HMODULE library = LoadLibraryW(L"avrt.dll");
  using Set = HANDLE (WINAPI*)(LPCWSTR, LPDWORD);
  using Revert = BOOL (WINAPI*)(HANDLE);
  Set set = library ? reinterpret_cast<Set>(GetProcAddress(library, "AvSetMmThreadCharacteristicsW")) : nullptr;
  Revert revert = library ? reinterpret_cast<Revert>(GetProcAddress(library, "AvRevertMmThreadCharacteristics")) : nullptr;
};
Avrt& avrt() { static Avrt value; return value; }
Threads& threads() { static auto* value = new Threads; return *value; }
}
AudioThreadPriority::AudioThreadPriority() {
  if (current_audio_priority_class() != AudioPriorityClass::normal) return;
  previous_priority_ = GetThreadPriority(GetCurrentThread());
  auto& api = avrt();
  DWORD index = 0;
  if (api.set && api.revert) task_ = api.set(L"Pro Audio", &index);
  if (task_) ++mmcss_depth;
  else if ((changed_ = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL))) ++realtime_depth;
}
AudioThreadPriority::~AudioThreadPriority() {
  if (task_) { avrt().revert(task_); --mmcss_depth; }
  else if (changed_) { SetThreadPriority(GetCurrentThread(), previous_priority_); --realtime_depth; }
}
AudioPriorityClass current_audio_priority_class() {
  return mmcss_depth ? AudioPriorityClass::mmcss : realtime_depth ? AudioPriorityClass::realtime : AudioPriorityClass::normal;
}
std::int64_t thread_cpu_time_ns() {
  FILETIME created, exited, kernel, user;
  if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return -1;
  const auto ticks = ((std::uint64_t(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime)
                   + ((std::uint64_t(user.dwHighDateTime) << 32) | user.dwLowDateTime);
  return std::int64_t(ticks * 100);
}
std::int64_t thread_cpu_cycles(const ProfileThread& thread) {
  ULONG64 cycles = 0;
  return thread.handle && QueryThreadCycleTime(thread.handle.get(), &cycles) ? std::int64_t(cycles) : -1;
}
std::int64_t thread_cpu_cycles() {
  ULONG64 cycles = 0;
  return QueryThreadCycleTime(GetCurrentThread(), &cycles) ? std::int64_t(cycles) : -1;
}
const char* thread_cycles_method() { return "query_thread_cycles_tsc_estimate"; }
double thread_cycles_per_ns() {
  static const double rate = [] {
    LARGE_INTEGER frequency{}, begin{}, end{};
    if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&begin)) return 0.0;
    _mm_lfence(); const auto first = __rdtsc(); _mm_lfence();
    Sleep(25);
    _mm_lfence(); const auto last = __rdtsc(); _mm_lfence();
    if (!QueryPerformanceCounter(&end) || end.QuadPart <= begin.QuadPart || last <= first) return 0.0;
    return double(last - first) * double(frequency.QuadPart) / double(end.QuadPart - begin.QuadPart) / 1e9;
  }();
  return rate;
}
void apply_pending_thread_priority() {
  if (!current_entry) return;
  if (current_entry->audio.load(std::memory_order_acquire)) {
    if (!current_entry->priority) current_entry->priority = std::make_unique<AudioThreadPriority>();
  } else if (current_entry->priority) {
    current_entry->priority.reset();
    if (current_entry->scoped_audio) return;
    const auto nice = current_entry->nice.load(std::memory_order_relaxed);
    int priority = nice <= -10 ? THREAD_PRIORITY_HIGHEST : nice < 0 ? THREAD_PRIORITY_ABOVE_NORMAL
        : nice == 0 ? THREAD_PRIORITY_NORMAL : nice < 10 ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_LOWEST;
    if (current_entry->exiting.load(std::memory_order_relaxed)) priority = std::max(priority, int(THREAD_PRIORITY_NORMAL));
    SetThreadPriority(GetCurrentThread(), priority);
  }
}
void restore_thread_priority_for_exit(std::int32_t tid) {
  auto& state = threads();
  std::lock_guard lock(state.mutex);
  auto it = state.handles.find(tid);
  if (it == state.handles.end()) return;
  it->second->exiting.store(true, std::memory_order_relaxed);
  const int priority = GetThreadPriority(it->second->handle);
  if (priority != THREAD_PRIORITY_ERROR_RETURN && priority < THREAD_PRIORITY_NORMAL)
    SetThreadPriority(it->second->handle, THREAD_PRIORITY_NORMAL);
  refresh_default_cpu_set(*it->second);
}
int set_audio_thread_priority(std::int32_t tid, int fifo_priority) {
  if (fifo_priority != 0 && fifo_priority != 2 && fifo_priority != 3) return -err::kEINVAL;
  auto& state = threads();
  std::lock_guard lock(state.mutex);
  auto it = state.handles.find(tid);
  if (it == state.handles.end()) return -err::kESRCH;
  it->second->fifo = fifo_priority;
  // An explicit SCHED_OTHER request withdraws an earlier real-time request.
  if (!fifo_priority) it->second->realtime_request = false;
  auto nice = it->second->nice.load(std::memory_order_relaxed);
  it->second->audio = fifo_priority || nice == -16 || nice == -19;
  refresh_default_cpu_set(*it->second);
  if (it->second.get() == current_entry) apply_pending_thread_priority();
  return 0;
}
int request_realtime_thread(std::int32_t tid) {
  auto& state = threads();
  std::lock_guard lock(state.mutex);
  auto it = state.handles.find(tid);
  if (it == state.handles.end()) return -err::kESRCH;
  it->second->realtime_request = true;
  it->second->audio = true;
  refresh_default_cpu_set(*it->second);
  if (it->second.get() == current_entry) apply_pending_thread_priority();
  return 0;
}

int get_audio_thread_scheduler(std::int32_t tid, int* policy, int* priority) {
  auto& state = threads();
  std::lock_guard lock(state.mutex);
  auto it = state.handles.find(tid);
  if (it == state.handles.end()) return -err::kESRCH;
  *policy = it->second->fifo ? 1 : 0;
  *priority = it->second->fifo;
  return 0;
}
void name_native_thread(std::int32_t tid, std::string_view name) {
  using SetDescription = HRESULT(WINAPI*)(HANDLE, PCWSTR);
  static const auto set_description = reinterpret_cast<SetDescription>(
      reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription")));
  if (!set_description || name.empty()) return;
  std::wstring wide(name.size(), L'\0');
  const int length = MultiByteToWideChar(CP_UTF8, 0, name.data(), int(name.size()), wide.data(), int(wide.size()));
  if (length <= 0) return;
  wide.resize(std::size_t(length));
  auto& state = threads();
  std::lock_guard lock(state.mutex);
  if (auto it = state.handles.find(tid); it != state.handles.end()) set_description(it->second->handle, wide.c_str());
}
void bind_thread_priority(std::int32_t tid) {
  HANDLE handle{};
  if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &handle,
                       THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION | SYNCHRONIZE, FALSE, 0))
    throw std::runtime_error("Cannot retain native thread for guest scheduling");
  auto& state = threads();
  std::lock_guard lock(state.mutex);
  auto entry = std::make_unique<Entry>();
  entry->handle = handle;
  entry->previous = current_entry;
  if (current_entry) current_entry->priority.reset();
  entry->scoped_audio = current_audio_priority_class() != AudioPriorityClass::normal;
  auto [it, inserted] = state.handles.emplace(tid, std::move(entry));
  if (!inserted) { CloseHandle(handle); throw std::runtime_error("Duplicate scheduling tid"); }
  current_entry = it->second.get();
  apply_default_cpu_set(handle, false);
}
void unbind_thread_priority(std::int32_t tid) {
  auto& state = threads();
  std::lock_guard lock(state.mutex);
  if (auto it = state.handles.find(tid); it != state.handles.end()) {
    current_entry->priority.reset();
    current_entry = it->second->previous;
    if (!current_entry && !performance_cpu_set_ids().empty())
      SetThreadSelectedCpuSets(it->second->handle, nullptr, 0);
    CloseHandle(it->second->handle); state.handles.erase(it);
    apply_pending_thread_priority();
  }
}
int get_thread_priority(std::int32_t tid, int* nice) {
  auto& state = threads();
  std::lock_guard lock(state.mutex);
  auto it = state.handles.find(tid);
  if (it == state.handles.end()) return -err::kESRCH;
  *nice = it->second->nice.load(std::memory_order_relaxed);
  return 0;
}
int set_thread_affinity(std::int32_t tid, std::span<const std::uint32_t> host_cpus) {
  auto& state = threads();
  std::lock_guard lock(state.mutex);
  auto it = state.handles.find(tid);
  if (it == state.handles.end() || WaitForSingleObject(it->second->handle, 0) == WAIT_OBJECT_0) return -err::kESRCH;
  // CPU sets, not hard affinity: they span processor groups and leave the
  // scheduler's hybrid-core policy in charge within the chosen cores.
  std::vector<ULONG> ids;
  const auto& known = cpu_set_ids();
  for (auto cpu : host_cpus)
    if (auto found = known.find(cpu); found != known.end()) ids.push_back(found->second);
  if (!host_cpus.empty() && ids.empty()) return -err::kEINVAL;
  const bool lifted = host_cpus.empty() || ids.size() == known.size();
  it->second->has_guest_affinity = !lifted;
  if (lifted) {
    const auto& p_ids = performance_cpu_set_ids();
    if (!p_ids.empty() && !allow_efficiency_cores(*it->second)) {
      if (!SetThreadSelectedCpuSets(it->second->handle, p_ids.data(), static_cast<ULONG>(p_ids.size())))
        return GetLastError() == ERROR_ACCESS_DENIED ? -err::kEPERM : -err::kEINVAL;
      return 0;
    }
  }
  if (!SetThreadSelectedCpuSets(it->second->handle, lifted ? nullptr : ids.data(), lifted ? 0 : static_cast<ULONG>(ids.size())))
    return GetLastError() == ERROR_ACCESS_DENIED ? -err::kEPERM : -err::kEINVAL;
  return 0;
}
int set_thread_priority(std::int32_t tid, int nice) {
  if (nice < -20 || nice > 19) return -err::kEINVAL;
  auto& state = threads();
  std::lock_guard lock(state.mutex);
  auto it = state.handles.find(tid);
  if (it == state.handles.end() || WaitForSingleObject(it->second->handle, 0) == WAIT_OBJECT_0) return -err::kESRCH;
  if (nice == -16 || nice == -19 || it->second->fifo) {
    it->second->nice = nice;
    it->second->audio = true;
    refresh_default_cpu_set(*it->second);
    // Remote requests enter MMCSS on the target's next guest entry.
    if (it->second.get() == current_entry) apply_pending_thread_priority();
    return 0;
  }
  // Map Android's nice bands to ordinary Win32 scheduling priorities. Avoid
  // time-critical priority: Windows has no one-to-one Linux nice equivalent.
  int priority = nice <= -10 ? THREAD_PRIORITY_HIGHEST : nice < 0 ? THREAD_PRIORITY_ABOVE_NORMAL
      : nice == 0 ? THREAD_PRIORITY_NORMAL : nice < 10 ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_LOWEST;
  if (it->second->exiting.load(std::memory_order_relaxed)) priority = std::max(priority, int(THREAD_PRIORITY_NORMAL));
  if (it->second->scoped_audio || SetThreadPriority(it->second->handle, priority)) {
    it->second->nice = nice;
    it->second->audio = it->second->realtime_request;
    refresh_default_cpu_set(*it->second);
    if (it->second.get() == current_entry) apply_pending_thread_priority();
    return 0;
  }
  return GetLastError() == ERROR_ACCESS_DENIED ? -err::kEPERM : -err::kEINVAL;
}
}
