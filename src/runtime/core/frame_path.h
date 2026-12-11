#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// What held up each slow frame. Every guest wait of 100 us or more (futex
// waits and sleeps, with the thread that woke it) goes into a ring, beside
// the host calls core/stall_watch records (xrWaitFrame, fence waits, queue
// submits). When a frame comes later than one and a half display periods, a
// background thread walks back from the thread that ended it: the longest
// wait in that frame, then the thread that ended that wait, and so on, until
// a thread that was running rather than waiting. Once a minute the commonest
// paths and the time they cost go to the log as "[frame-path]" lines, which
// the debug report collects; each path's worst frame also gives its GPU time
// (core/gpu_frames.h) and, where a thread's own work held it up, where that
// thread was running meanwhile (core/hot_spots.h's samples). VENTURE_FRAME_PATH=0
// turns it off.
namespace venture::frame_path {
enum class Kind : std::uint8_t { futex, timeout, sleep, host };

// A guest wait ended. `waker` is the guest thread that woke it (0: none, a
// timeout or an interrupt). Any thread; a few relaxed stores when recorded.
void wait_ended(std::int32_t tid, Kind kind, std::uint64_t object, std::int64_t begin_ns, std::int64_t end_ns,
                std::int32_t waker) noexcept;
bool enabled() noexcept;
// A frame was submitted by guest thread `tid` (the thread ending frames).
void frame_ended(std::int32_t tid, std::int64_t now_ns, std::int64_t period_ns);

// The analysis, for tests.
struct Interval {
  std::int32_t tid = 0;      // guest thread (0: unknown, matched by os_tid)
  std::uint32_t os_tid = 0;  // OS thread (0: unknown)
  Kind kind = Kind::futex;
  std::string name;  // host calls: the call
  std::uint64_t object = 0;
  std::int64_t begin_ns = 0, end_ns = 0;
  std::int32_t waker = 0;
};
struct Step {
  std::string thread;
  std::string what;  // "ran", "futex", "timeout", "sleep" or the host call's name
  std::int64_t ns = 0;
  std::size_t waits = 1;  // how many waits of that kind, ended by the same thread, add up to ns
  std::string woken_by;  // the next step's thread, when it woke this wait
  // A "ran" step: its guest thread (0: unknown) and the span it ran in, and where
  // it was sampled running then.
  std::int32_t tid = 0;
  std::int64_t begin_ns = 0, end_ns = 0;
  std::string detail;
};
using Names = std::map<std::int32_t, std::string>;
std::vector<Step> path(const std::vector<Interval>& waits, std::int32_t tid, std::uint32_t os_tid, std::int64_t begin_ns,
                       std::int64_t end_ns, const Names& names);
// The steps without their times: frames held up the same way share it.
std::string signature(const std::vector<Step>& steps);
std::string describe(const std::vector<Step>& steps);
}  // namespace venture::frame_path
