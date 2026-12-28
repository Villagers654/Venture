#include "core/gpu_frames.h"
#include <doctest/doctest.h>

TEST_CASE("gpu frames: the minute's line gives the spread and the share over the display period") {
  using venture::gpu_frames::format;
  std::vector<std::int64_t> frames;
  for (int i = 1; i <= 100; ++i) frames.push_back(i * 100'000);  // 0.1 .. 10 ms
  CHECK(format(frames, 8'333'333, 0) ==
        "last minute 100 frames: GPU median 5.00 ms, 95% 9.50 ms, slowest 10.00 ms; 17.0% longer than the display "
        "period (8.33 ms)");
  CHECK(format({}, 8'333'333, 3) == "last minute no frames timed, 3 frames untimed");
}

TEST_CASE("gpu frames: a frame's time is known once its submissions are timed") {
  using namespace venture::gpu_frames;
  if (!enabled()) return;
  frame_ended(1'000, 11'111'111);  // ends whatever frame is open
  const auto a = submission_begins();
  const auto b = submission_begins();
  CHECK(a == b);
  submission_timed(a, 2'000'000);
  frame_ended(2'000, 11'111'111);
  CHECK(gpu_ns_of(2'000) == -1);  // b is still on the GPU
  submission_timed(b, 3'000'000);
  CHECK(gpu_ns_of(2'000) == 5'000'000);
  // A dropped submission does not hold its frame back.
  const auto c = submission_begins();
  submission_dropped(c);
  const auto d = submission_begins();
  submission_timed(d, 1'000'000);
  frame_ended(3'000, 11'111'111);
  CHECK(gpu_ns_of(3'000) == 1'000'000);
  CHECK(gpu_ns_of(2'500) == -1);
}

TEST_CASE("gpu frames: the display controller sees complete, fixed-age frames only") {
  using namespace venture::gpu_frames;
  if (!enabled()) return;
  const auto pending = submission_begins();
  frame_ended(4'000, 11'111'111);
  const auto dropped = submission_begins();
  submission_dropped(submission_begins());
  submission_timed(dropped, 10'000'000);
  frame_ended(5'000, 11'111'111);
  frame_ended(6'000, 11'111'111);
  frame_ended(7'000, 11'111'111);
  CHECK(completed_sample().frame == 0);
  submission_timed(pending, 13'000'000);
  CHECK(completed_sample().frame == pending);
  CHECK(completed_sample().gpu_ns == 13'000'000);
  frame_ended(8'000, 11'111'111);
  CHECK(completed_sample().frame == 0);  // a dropped submission invalidates feedback
  frame_ended(9'000, 11'111'111);
  CHECK(completed_sample().frame == 0);  // no GPU work
}
