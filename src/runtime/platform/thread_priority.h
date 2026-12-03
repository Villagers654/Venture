#pragma once
#include "common/environment.h"
#include <cstdint>
#include <span>
#include <string_view>
namespace venture::platform {
// Measurement switch: VENTURE_THREAD_HINTS=0 keeps the earlier advisory-only
// hints and setpriority EPERM, for same-binary comparisons.
inline bool thread_hints_enabled() {
  static const bool enabled = [] { const auto* v = environment::getenv("VENTURE_THREAD_HINTS"); return !v || v[0] != '0'; }();
  return enabled;
}
struct ProfileThread;
// elevated: a raised ordinary priority (Linux nice) where real-time
// scheduling is not permitted.
enum class AudioPriorityClass { normal, mmcss, realtime, elevated };
// Scoped on the calling thread; restores its scheduling when audio work ends.
class AudioThreadPriority {
 public:
  AudioThreadPriority();
  ~AudioThreadPriority();
  AudioThreadPriority(const AudioThreadPriority&) = delete;
  AudioThreadPriority& operator=(const AudioThreadPriority&) = delete;
 private:
  [[maybe_unused]] void* task_ = nullptr;
  [[maybe_unused]] int previous_policy_ = 0;
  int previous_priority_ = 0;
  bool changed_ = false;
  [[maybe_unused]] int previous_nice_ = 0;
  [[maybe_unused]] bool niced_ = false;
};
AudioPriorityClass current_audio_priority_class();
// Cumulative CPU time for the calling native thread; -1 if unavailable.
// Platform resolution may be coarser than the nominal nanosecond unit.
std::int64_t thread_cpu_time_ns();
// Raw native CPU accounting cycles, not elapsed time; -1 if unavailable.
std::int64_t thread_cpu_cycles();
std::int64_t thread_cpu_cycles(const ProfileThread&);
// Startup TSC/QPC calibration; zero when the platform cannot provide it.
double thread_cycles_per_ns();
// What thread_cpu_cycles counts: TSC-estimated cycles (Windows) or exact
// thread CPU nanoseconds from the scheduler clock (Linux, rate 1).
const char* thread_cycles_method();
// MMCSS must be entered/reverted by the target thread, at its next guest entry.
void apply_pending_thread_priority();
// For a dedicated background worker only; its lowered priority lasts until exit.
void lower_background_thread_priority();
// The whole process, before it starts threads or child processes (both inherit it): the
// OS's idle CPU priority, with background I/O and memory priority where the host has them.
// For work nobody waits for (venture-runtime --prepare).
void enter_background_process_mode();
// For a worker whose output is usually not awaited yet: below normal, so game
// threads run first, without background mode's I/O and memory priority.
void lower_worker_thread_priority();
int set_audio_thread_priority(std::int32_t tid, int fifo_priority);
int get_audio_thread_scheduler(std::int32_t tid, int* policy, int* priority);
// A guest request for SCHED_FIFO/SCHED_RR that Android refuses an app (EPERM,
// which the guest still gets): the engine marks the thread time-critical, as
// Wwise, Meta XR Audio and UE4 do for their audio renderers. The host runs it
// with audio scheduling (MMCSS Pro Audio / best-effort SCHED_FIFO) so its
// deadline survives contention a headset's reserved cores never see; until
// the thread asks for SCHED_OTHER again. Zero or a negative Linux errno.
int request_realtime_thread(std::int32_t tid);
// Retain the native thread identity while its guest thread is attached.
// Gives a bound guest thread's native thread the guest's name, so host tools (and the
// session timeline) show it; not the process's main thread on Linux, whose name is the
// process name.
void name_native_thread(std::int32_t tid, std::string_view name);
void bind_thread_priority(std::int32_t tid);
void unbind_thread_priority(std::int32_t tid);
// Linux nice range [-20,19]; returns zero or a negative Linux errno.
int set_thread_priority(std::int32_t tid, int nice);
int get_thread_priority(std::int32_t tid, int* nice);
// Restrict a bound guest thread to these host logical CPUs (indices as
// host_cpus() reports them); an empty list or every CPU lifts the restriction.
// Zero or a negative Linux errno.
int set_thread_affinity(std::int32_t tid, std::span<const std::uint32_t> host_cpus);
// A guest thread stopped for process exit or OS quit must run to leave its host
// call. A lowered (background) priority goes back to normal, as far as the host
// permits, and stays there: on Windows a thread below normal priority waits for
// the scheduler's starvation boost (about 4 s) while normal work keeps every
// core busy, past the quit drain's bound. Raised and audio priorities are kept.
void restore_thread_priority_for_exit(std::int32_t tid);
}
