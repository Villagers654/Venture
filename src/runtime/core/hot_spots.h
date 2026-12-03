#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace venture {
class GuestThread;
}

// Where the game's busiest threads spend their CPU time, all session long. A
// sampler thread looks at the four guest threads that used the most CPU in the
// last second, 100 times a second, and counts where each was running: a guest
// code block (by its guest PC), a host function standing in for an Android
// library (HLE), the JIT compiler, or a host module (the GPU driver, Venture).
// Translated code's guest PC is looked up by the thread itself, in one batch
// when it next waits, so the JIT's tables are never read while it compiles.
// Once a minute each thread's hottest places go to the log as "[hot]" lines:
// symbol names where the game's libraries have them, module+offset where they
// do not (IL2CPP; tools/hot_spots.py names those from the game's metadata).
// Off with VENTURE_HOT_SPOTS=0, and while VENTURE_PROFILE samples instead.
namespace venture::hot_spots {
bool enabled() noexcept;
// The owning thread, as it starts and ends running guest code.
void attach(GuestThread& thread);
void detach(GuestThread& thread);
// The owning thread, outside guest code: looks up its sampled code blocks.
// Cheap when there is nothing to look up (an atomic load). Also counts the
// time since the thread last woke against the kind of CPU core it ran on.
void resolve(GuestThread& thread) noexcept;
// The owning thread, as a wait ends.
void woke(GuestThread& thread) noexcept;
// Where guest thread `tid` was sampled running between two monotonic times in
// the last ten seconds, e.g. "41 samples: 61% libil2cpp.so+48b4538, 22%
// hle:libc.so!syscall sched_yield"; empty with fewer than three samples. Any
// thread (core/frame_path names what a slow frame's running thread ran).
std::string during(std::int32_t tid, std::int64_t begin_ns, std::int64_t end_ns);
// A libc syscall() sample's name suffix from GuestThread::syscall_detail.
std::string syscall_name(std::uint32_t detail);
// Names for core/capture: a place by its kind and value as sampled (empty for
// a host address, which the capture names offline), and a guest code address
// ("libunity.so!name" or "libil2cpp.so+48b4538"; empty outside the guest's
// libraries). Any thread; the guest libraries are read again now and then.
std::string place_name(std::uint8_t kind, std::uint64_t value);
std::string guest_address_name(std::uint64_t address);

// One minute of one thread, for the log line; tests build these.
struct Place {
  std::string name;
  std::uint64_t samples = 0;
};
// efficiency: the share of its running time on the CPU's efficiency cores
// (hybrid CPUs), or < 0 when the CPU has one kind of core or it is unknown.
std::string format(const std::string& thread, std::uint64_t samples, std::uint64_t ticks, std::vector<Place> places,
                   double efficiency = -1);
}  // namespace venture::hot_spots
