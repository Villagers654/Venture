#include "core/gpu_frames.h"

#include "common/environment.h"
#include "common/log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <string_view>

namespace venture::gpu_frames {
namespace {
constexpr auto relaxed = std::memory_order_relaxed;
// Two minutes of frames at 144 Hz.
constexpr std::size_t kRing = 1 << 15;
constexpr std::int64_t kMinute = 60'000'000'000;

const bool on = [] {
  const auto* value = environment::getenv("VENTURE_GPU_FRAMES");
  return !(value && std::string_view(value) == "0");
}();

struct Entry {
  std::atomic<std::uint64_t> seq{0};  // the frame this entry holds (0: being reset)
  std::atomic<std::int64_t> end_ns{0}, gpu_ns{0};
  std::atomic<std::int32_t> pending{0};
  std::atomic<std::uint32_t> submissions{0};
  std::atomic<bool> incomplete{false};
};
std::array<Entry, kRing> ring;
std::atomic<std::uint64_t> current{0};
std::atomic<void (*)()> collector{nullptr};

Entry& entry(std::uint64_t frame) { return ring[frame % kRing]; }

void open(std::uint64_t frame) {
  auto& e = entry(frame);
  e.seq.store(0, relaxed);
  e.end_ns.store(0, relaxed);
  e.gpu_ns.store(0, relaxed);
  e.pending.store(0, relaxed);
  e.submissions.store(0, relaxed);
  e.incomplete.store(false, relaxed);
  e.seq.store(frame, std::memory_order_release);
}

std::uint64_t now_frame() noexcept {
  auto frame = current.load(std::memory_order_acquire);
  if (!frame) {
    // The first submission opens frame 1.
    std::uint64_t expected = 0;
    if (current.compare_exchange_strong(expected, std::uint64_t(-1), std::memory_order_acq_rel)) {
      open(1);
      current.store(1, std::memory_order_release);
    }
    while ((frame = current.load(std::memory_order_acquire)) == std::uint64_t(-1)) {}
  }
  return frame;
}

void collect() {
  if (auto* f = collector.load(std::memory_order_acquire)) f();
}

std::string ms(std::int64_t ns) { return std::format("{:.2f} ms", double(ns) / 1e6); }
}  // namespace

bool enabled() noexcept { return on; }

std::uint64_t submission_begins() noexcept {
  const auto frame = now_frame();
  auto& e = entry(frame);
  if (e.seq.load(std::memory_order_acquire) == frame) {
    e.pending.fetch_add(1, relaxed);
    e.submissions.fetch_add(1, relaxed);
  }
  return frame;
}

void submission_dropped(std::uint64_t frame) noexcept {
  auto& e = entry(frame);
  if (e.seq.load(std::memory_order_acquire) == frame) {
    e.submissions.fetch_sub(1, relaxed);
    e.incomplete.store(true, relaxed);
    e.pending.fetch_sub(1, std::memory_order_release);
  }
}

void submission_timed(std::uint64_t frame, std::int64_t gpu_ns) noexcept {
  auto& e = entry(frame);
  if (e.seq.load(std::memory_order_acquire) != frame) return;
  e.gpu_ns.fetch_add(gpu_ns, relaxed);
  e.pending.fetch_sub(1, std::memory_order_release);
}

void set_collector(void (*collect)()) noexcept { collector.store(collect, std::memory_order_release); }

void frame_ended(std::int64_t now_ns, std::int64_t period_ns) {
  if (!on) return;
  static std::int64_t minute_ns = 0;      // frame-ending thread only
  static std::uint64_t summarized = 0;
  const auto frame = now_frame();
  entry(frame).end_ns.store(now_ns, std::memory_order_release);
  open(frame + 1);
  current.store(frame + 1, std::memory_order_release);
  if (!minute_ns) {
    minute_ns = now_ns;
    summarized = frame;
    return;
  }
  if (now_ns - minute_ns < kMinute) return;
  minute_ns = now_ns;
  collect();
  // Frames a few back, whose submissions the GPU has finished by now.
  const std::uint64_t last = frame > 3 ? frame - 3 : 0;
  std::vector<std::int64_t> times;
  std::uint64_t untimed = 0;
  for (auto f = std::max(summarized + 1, last > kRing / 2 ? last - kRing / 2 : 1); f <= last; ++f) {
    auto& e = entry(f);
    if (e.seq.load(std::memory_order_acquire) != f || !e.submissions.load(relaxed)) continue;
    if (e.pending.load(std::memory_order_acquire) > 0) ++untimed;
    else times.push_back(e.gpu_ns.load(relaxed));
  }
  summarized = std::max(summarized, last);
  if (times.empty() && !untimed) return;
  log::info("gpu", "{}", format(std::move(times), period_ns, untimed));
}

std::int64_t gpu_ns_of(std::int64_t end_ns) noexcept {
  if (!on) return -1;
  collect();
  const auto frame = current.load(std::memory_order_acquire);
  if (!frame || frame == std::uint64_t(-1)) return -1;
  for (std::uint64_t back = 1; back < 4096 && back < frame; ++back) {
    const auto f = frame - back;
    auto& e = entry(f);
    if (e.seq.load(std::memory_order_acquire) != f) return -1;
    const auto end = e.end_ns.load(std::memory_order_acquire);
    if (end < end_ns) return -1;
    if (end != end_ns) continue;
    if (!e.submissions.load(relaxed) || e.pending.load(std::memory_order_acquire) > 0) return -1;
    return e.gpu_ns.load(relaxed);
  }
  return -1;
}

Sample completed_sample() noexcept {
  if (!on) return {};
  const auto active = current.load(std::memory_order_acquire);
  // Give the normal per-queue collector three subsequent frames to
  // deliver timestamps. This runs before ending the current frame.
  if (active <= 4 || active == std::uint64_t(-1)) return {};
  const auto frame = active - 4;
  auto& e = entry(frame);
  if (e.seq.load(std::memory_order_acquire) != frame || e.pending.load(std::memory_order_acquire) ||
      !e.submissions.load(relaxed) || e.incomplete.load(relaxed)) return {};
  const auto gpu = e.gpu_ns.load(relaxed);
  return gpu > 0 && e.seq.load(std::memory_order_acquire) == frame ? Sample{frame, gpu} : Sample{};
}

std::string format(std::vector<std::int64_t> frames, std::int64_t period_ns, std::uint64_t untimed) {
  std::string out;
  if (!frames.empty()) {
    std::ranges::sort(frames);
    const auto at = [&](double q) { return frames[std::size_t(q * double(frames.size() - 1))]; };
    const auto over = period_ns > 0 ? std::ranges::count_if(frames, [&](auto ns) { return ns > period_ns; }) : 0;
    out = std::format("last minute {} frames: GPU median {}, 95% {}, slowest {}; {:.1f}% longer than the display "
                      "period ({})",
                      frames.size(), ms(at(0.5)), ms(at(0.95)), ms(frames.back()),
                      100.0 * double(over) / double(frames.size()), ms(period_ns));
  } else {
    out = "last minute no frames timed";
  }
  if (untimed) out += std::format(", {} frames untimed", untimed);
  return out;
}
}  // namespace venture::gpu_frames
