#include "xr/clock_offset.h"
#include <doctest/doctest.h>
#include <cmath>
#include <cstdint>

using venture::xr::ClockOffset;

TEST_CASE("XrTime offset follows a runtime clock that runs at another rate than the monotonic clock") {
  // SteamVR with a PS VR2 on Linux: XrTime ran 45 ppm off CLOCK_MONOTONIC, so the
  // offset taken at start was 24 ms wrong after nine minutes.
  ClockOffset offset;
  const double rate = 1.0 + 45e-6;
  const std::int64_t epoch = 1'000'000'000'000;
  auto runtime_time = [&](std::int64_t mono) { return epoch + std::int64_t(std::llround(double(mono) * rate)); };
  std::int64_t mono = 5'000'000'000, worst = 0;
  int samples = 0;
  for (; mono < 5'000'000'000 + 600'000'000'000; mono += 11'111'111) {
    std::int64_t off = 0;
    const int r = offset.get(mono, [&](std::int64_t* time, std::int64_t* m) {
      ++samples;
      *m = mono;
      *time = runtime_time(mono);
      return 0;
    }, &off);
    REQUIRE(r == 0);
    worst = std::max(worst, std::abs(mono + off - runtime_time(mono)));
  }
  // At most one refresh interval of drift: 45 ppm of 0.5 s is 22.5 us.
  CHECK(worst <= 23'000);
  CHECK(samples >= 1150);  // a frame past each 0.5 s
  CHECK(samples <= 1201);
}

TEST_CASE("XrTime offset reports a failed first sample, then keeps a good offset through failed resamples") {
  ClockOffset offset;
  std::int64_t off = 0;
  CHECK(offset.get(0, [](std::int64_t*, std::int64_t*) { return -1; }, &off) < 0);
  // A failure is retried once the refresh interval passes.
  CHECK(offset.get(ClockOffset::refresh_ns, [](std::int64_t* t, std::int64_t* m) { *t = 700; *m = 200; return 0; }, &off) == 0);
  CHECK(off == 500);
  CHECK(offset.get(2 * ClockOffset::refresh_ns, [](std::int64_t*, std::int64_t*) { return -2; }, &off) == 0);
  CHECK(off == 500);
  // Within the interval no resample is taken.
  CHECK(offset.get(2 * ClockOffset::refresh_ns + 1, [](std::int64_t*, std::int64_t*) { FAIL("resampled"); return 0; }, &off) == 0);
}
