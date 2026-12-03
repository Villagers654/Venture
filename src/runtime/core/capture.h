#pragma once
#include <cstdint>
#include <span>
#include <string_view>

// Session capture, the diagnostic build's recorder (VENTURE_DIAG_BUILD turns it
// on by default; VENTURE_CAPTURE=0 or 1 overrides). Everything the light
// diagnostics summarize goes here in full, to a file beside the runtime log
// (<log>.vcap) that tools/capture_report.py reads:
//
// - every guest wait of 20 us or more (futex, timed wait, sleep), with the
//   guest code that made it, the thread that woke it and, for a wait that ran
//   out, how late it came back;
// - every blocking host call core/stall_watch brackets (XR frame calls, Vulkan
//   submits, fence waits, presents) of 20 us or more;
// - every frame, with its GPU time once known;
// - core/hot_spots' samples at a higher rate, with each sample's guest call
//   stack (frame records);
// - each second's process counters: CPU, page faults, disk reads, the whole
//   machine's CPU, the CPU clock and temperature, memory, JIT compiles;
// - each second, every logical CPU's clock, and each busy guest thread's CPU
//   time, run-queue delay (runnable, waiting for a CPU) and context switches;
// - per minute, the host CPUs each thread's samples found it on.
//
// Samples, waits and host calls are summed per minute (by thread, stack, call
// site); the raw events are kept for the seconds around every hitch (a frame
// 50 ms or three display periods late), and for five seconds every five minutes.
// Writers store into one lock-free ring (a fetch_add and a few relaxed stores);
// a background thread does the rest.
namespace venture::capture {
bool enabled() noexcept;
// Wait kinds match core/frame_path's.
// `site` is the guest code that called the wait, `caller` the return address in
// its caller's frame record (wrappers such as Unity's futex call share a site).
void wait(std::int32_t tid, std::uint8_t kind, std::uint64_t object, std::uint64_t site, std::uint64_t caller,
          std::int64_t begin_ns, std::int64_t end_ns, std::int32_t waker, std::int64_t late_ns) noexcept;
// `name` is a string literal (stall_watch's names are).
void host_call(std::int32_t tid, std::uint8_t kind, const char* name, std::uint64_t object, std::int64_t begin_ns,
               std::int64_t end_ns) noexcept;
void frame(std::int32_t tid, std::int64_t end_ns, std::int64_t period_ns) noexcept;
// The sampler thread only. kind and value as core/hot_spots' places; stack:
// guest return addresses, innermost first.
// processor: the host CPU it ran on (-1 unknown).
void sample(std::int32_t tid, std::int64_t ns, std::uint8_t kind, std::uint64_t value,
            std::span<const std::uint64_t> stack, int processor = -1) noexcept;
// A guest thread's CPU time in the last second (the sampler, once a second),
// with the scheduler's account of that second when `sched`: time runnable but
// waiting for a CPU, and context switches made (blocking) and suffered (preempted).
void thread_cpu(std::int32_t tid, std::uint64_t ns, bool sched = false, std::uint64_t runq_ns = 0,
                std::uint32_t voluntary = 0, std::uint32_t involuntary = 0) noexcept;
// Translated code at host address `host` is guest PC `pc` (a sample's owner
// looked it up).
void code(std::uint64_t host, std::uint64_t pc) noexcept;
void mark(std::string_view text);
// Flushes what is buffered (at exit and before a debug report reads the file).
void flush() noexcept;
}  // namespace venture::capture
