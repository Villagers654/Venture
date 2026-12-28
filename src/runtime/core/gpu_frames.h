#pragma once
#include <cstdint>
#include <string>
#include <vector>

// The GPU time of every frame, all session long. Each guest queue submission
// carries two timestamps (hle/vulkan/timing.h): when the GPU starts its first
// command buffer and when it finishes its last. A submission's time counts from
// that start, or from the end of the queue's previous submission if that ended
// later, so overlapping work counts once. Submissions go to the frame in which
// they were made. Once a minute the frames' GPU times go to the log as a
// "[gpu]" line (median, 95th percentile, the slowest and the share longer than
// the display period), and the slow-frame paths (core/frame_path.h) give the
// GPU time of each frame they trace, so a report tells GPU-bound frames from
// frames the GPU was idle for. VENTURE_GPU_FRAMES=0 turns it off.
namespace venture::gpu_frames {
bool enabled() noexcept;
// A submission is being made: the frame it belongs to, counted as pending
// until its time arrives or it is dropped.
std::uint64_t submission_begins() noexcept;
void submission_dropped(std::uint64_t frame) noexcept;
// A submission's GPU time arrived (any thread).
void submission_timed(std::uint64_t frame, std::int64_t gpu_ns) noexcept;
// The frame-ending thread, with the same time core/frame_path.h gets.
void frame_ended(std::int64_t now_ns, std::int64_t period_ns);
// Collects finished submissions' times now (the Vulkan side registers it).
void set_collector(void (*collect)()) noexcept;
// The GPU time of the frame that ended at end_ns, or -1 while any of its
// submissions is unfinished or the frame is unknown or long gone.
std::int64_t gpu_ns_of(std::int64_t end_ns) noexcept;

// One fixed-age, fully timed sample for the display controller. Never
// collects queries, blocks on the GPU or selects a newer, shorter frame
// just because an older one is still running. A zero frame means no data.
struct Sample {
  std::uint64_t frame{};
  std::int64_t gpu_ns{};
};
Sample completed_sample() noexcept;

// The minute's line, for tests: frame GPU times in ns.
std::string format(std::vector<std::int64_t> frames, std::int64_t period_ns, std::uint64_t untimed);
}  // namespace venture::gpu_frames
