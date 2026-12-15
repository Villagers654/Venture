// A finger on a list, read as Android's own lists read it (launcher/ui/touch_fling).
#include "launcher/ui/touch_fling.h"

#include <cmath>
#include <doctest/doctest.h>
#include <utility>
#include <vector>

using namespace venture::launcher::ui;

namespace {
// A finger at 60 Hz for `seconds`, at `y(t)`.
template <typename F>
std::vector<std::pair<double, float>> finger(double seconds, F y) {
  std::vector<std::pair<double, float>> out;
  for (double t = 0; t <= seconds + 1e-9; t += 1.0 / 60) out.emplace_back(t, float(y(t)));
  return out;
}
}  // namespace

TEST_CASE("a finger's speed when it lets go is the slope of its last 100 ms") {
  const auto steady = finger(0.2, [](double t) { return 500 * t; });
  CHECK(release_velocity(steady, steady.back().first) == doctest::Approx(500).epsilon(1e-3));
  // Speeding up: the quadratic fit's slope at the last sample, not the average.
  const auto faster = finger(0.2, [](double t) { return 1000 * t * t; });
  CHECK(release_velocity(faster, faster.back().first) == doctest::Approx(2000 * faster.back().first).epsilon(1e-3));
  // Still for more than 40 ms before letting go: no fling.
  CHECK(release_velocity(steady, steady.back().first + 0.05) == 0);
  // A touch, not a drag.
  CHECK(release_velocity(std::vector<std::pair<double, float>>{{0.0, 10.f}}, 0.0) == 0);
}

TEST_CASE("a fling goes as far and as long as Android's OverScroller") {
  const auto aosp = aosp_touch_defaults(1);
  CHECK(aosp.slop == 8);
  CHECK(aosp.min_fling == 50);
  CHECK(aosp.max_fling == 8000);
  // OverScroller's spline at density 1 and the default friction.
  const auto slow = fling(1000, aosp);
  REQUIRE(slow);
  CHECK(slow->distance == doctest::Approx(194.31).epsilon(1e-3));
  CHECK(slow->duration == doctest::Approx(0.5552).epsilon(1e-3));
  const auto fast = fling(-4000, aosp);
  REQUIRE(fast);
  CHECK(fast->distance == doctest::Approx(-2156.95).epsilon(1e-3));
  CHECK(fast->duration == doctest::Approx(1.5407).epsilon(1e-3));
  // Below the slowest fling, none; above the fastest, the fastest.
  CHECK_FALSE(fling(40, aosp));
  CHECK(fling(20000, aosp)->distance == doctest::Approx(fling(8000, aosp)->distance));
}

TEST_CASE("a fling slows down along OverScroller's spline, from where the finger left to where it stops") {
  // The table's first point is OverScroller's bisection stopping within 1e-5 of the start, as in AOSP.
  CHECK(std::abs(fling_progress(0)) < 1e-4f);
  CHECK(fling_progress(1) == doctest::Approx(1));
  float last = 0;
  for (int i = 1; i <= 100; ++i) {
    const float p = fling_progress(i / 100.0);
    CHECK(p >= last);
    last = p;
  }
  // Fast first, slow last: past four fifths of the distance at half the time (0.858 in OverScroller's table).
  CHECK(fling_progress(0.5) == doctest::Approx(0.858).epsilon(1e-2));
}
