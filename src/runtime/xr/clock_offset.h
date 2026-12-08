#pragma once
#include <atomic>
#include <cstdint>
#include <limits>
namespace venture::xr {
// The offset between the host runtime's clock (XrTime) and Venture's monotonic
// clock. The two need not tick at the same rate: on Linux CLOCK_MONOTONIC
// follows NTP's frequency correction, which a runtime timing from another clock
// does not, so a one-time offset drifted by tens of ppm (SteamVR with a PS VR2:
// 2.7 ms a minute, frames ever later against their predicted display times).
// get() resamples once the last sample is refresh_ns old; whichever caller finds
// it stale samples, the others keep the previous value. A failed resample keeps
// a good offset. Sample(time, monotonic) returns an XrResult-like int (< 0 fails).
class ClockOffset {
public:
  static constexpr std::int64_t refresh_ns = 500'000'000;
  template <class Sample> int get(std::int64_t now, Sample&& sample, std::int64_t* out) {
    constexpr auto never = std::numeric_limits<std::int64_t>::min();
    const auto last = sampled_at_.load(std::memory_order_acquire);
    if ((last == never || now - last >= refresh_ns) && !sampling_.test_and_set(std::memory_order_acquire)) {
      std::int64_t time = 0, mono = 0;
      const int r = sample(&time, &mono);
      if (r >= 0) {
        offset_.store(time - mono, std::memory_order_relaxed);
        result_.store(r, std::memory_order_relaxed);
      } else if (result_.load(std::memory_order_relaxed) < 0) {
        result_.store(r, std::memory_order_relaxed);
      }
      sampled_at_.store(now, std::memory_order_release);
      sampled_at_.notify_all();
      sampling_.clear(std::memory_order_release);
    } else if (last == never) {
      sampled_at_.wait(never, std::memory_order_acquire);  // another caller takes the first sample
    }
    *out = offset_.load(std::memory_order_relaxed);
    return result_.load(std::memory_order_relaxed);
  }

private:
  std::atomic<int> result_{-1};
  std::atomic<std::int64_t> offset_{0};
  std::atomic<std::int64_t> sampled_at_{std::numeric_limits<std::int64_t>::min()};
  std::atomic_flag sampling_ = ATOMIC_FLAG_INIT;
};
} // namespace venture::xr
