// SPDX-License-Identifier: GPL-3.0-or-later
// A finger on a list, as Android's own lists read it: how fast it was going
// when it let go (VelocityTracker) and how far and how long the list then
// carries on (OverScroller). No UI here: the launcher's touch scrolling
// (ui::touch_scroll) uses it, and the tests check it.
#pragma once
#include <optional>
#include <span>
#include <utility>

namespace venture::launcher::ui {
// Android's numbers for a finger (ViewConfiguration): how far it moves before
// it drags (px), the slowest and fastest fling (px/s), the scroll friction and
// the display density (px per dp).
struct TouchTuning {
  float slop = 0, min_fling = 0, max_fling = 0, friction = 0, density = 0;
};
// AOSP's defaults (TOUCH_SLOP 8 dp, MINIMUM_FLING_VELOCITY 50 dp/s,
// MAXIMUM_FLING_VELOCITY 8000 dp/s, SCROLL_FRICTION 0.015) at `density`.
TouchTuning aosp_touch_defaults(float density);

// How fast the finger moved (px/s) when it let go at `released` (s), from its
// samples (time in s, position in px): AOSP's VelocityTracker, a quadratic
// least-squares fit of the last 100 ms (HORIZON) and its slope at the last
// sample; 0 when it stopped 40 ms before letting go (ASSUME_POINTER_STOPPED_TIME).
float release_velocity(std::span<const std::pair<double, float>> samples, double released);

// A fling as AOSP's OverScroller runs one: how far it goes (px, the sign of the
// velocity) and how long it lasts (s). None below the slowest fling; the
// speed is capped at the fastest.
struct Fling {
  float distance = 0;
  double duration = 0;
};
std::optional<Fling> fling(float velocity, const TouchTuning& tuning);

// How far along its distance a fling is (0 to 1) at `t` of its duration (0 to
// 1): OverScroller's spline.
float fling_progress(double t);
}  // namespace venture::launcher::ui
