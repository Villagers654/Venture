// SPDX-License-Identifier: GPL-3.0-or-later
#include "launcher/ui/touch_fling.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace venture::launcher::ui {
namespace {
// OverScroller's (SplineOverScroller) constants.
constexpr float kInflexion = 0.35f, kStartTension = 0.5f, kEndTension = 1.f;
constexpr int kSplineSamples = 100;
const float kDecelerationRate = float(std::log(0.78) / std::log(0.9));
// VelocityTracker's.
constexpr double kHorizon = 0.100, kStopped = 0.040;

const std::array<float, kSplineSamples + 1>& spline_position() {
  static const auto table = [] {
    std::array<float, kSplineSamples + 1> out{};
    const float p1 = kStartTension * kInflexion, p2 = 1.f - kEndTension * (1.f - kInflexion);
    float x_min = 0.f;
    for (int i = 0; i < kSplineSamples; ++i) {
      const float alpha = float(i) / kSplineSamples;
      float x_max = 1.f, x = 0.f, coef = 0.f;
      while (true) {
        x = x_min + (x_max - x_min) / 2.f;
        coef = 3.f * x * (1.f - x);
        const float tx = coef * ((1.f - x) * p1 + x * p2) + x * x * x;
        if (std::abs(tx - alpha) < 1e-5f) break;
        if (tx > alpha)
          x_max = x;
        else
          x_min = x;
      }
      out[i] = coef * ((1.f - x) * kStartTension + x) + x * x * x;
    }
    out[kSplineSamples] = 1.f;
    return out;
  }();
  return table;
}

double det3(const double m[3][3]) {
  return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
         m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}
}  // namespace

TouchTuning aosp_touch_defaults(float density) {
  return {8.f * density, 50.f * density, 8000.f * density, 0.015f, density};
}

float release_velocity(std::span<const std::pair<double, float>> samples, double released) {
  if (samples.size() < 2 || released - samples.back().first > kStopped) return 0.f;
  const double last = samples.back().first;
  double s[5] = {}, sy[3] = {};
  int n = 0;
  for (const auto& [t, y] : samples) {
    if (last - t > kHorizon) continue;
    const double tau = t - last;
    double p = 1;
    for (int k = 0; k < 5; ++k, p *= tau) s[k] += p;
    sy[0] += y, sy[1] += y * tau, sy[2] += y * tau * tau;
    ++n;
  }
  if (n < 2) return 0.f;
  if (n == 2) {
    const double d = s[0] * s[2] - s[1] * s[1];
    return d == 0 ? 0.f : float((s[0] * sy[1] - s[1] * sy[0]) / d);
  }
  // y = a + b tau + c tau^2, tau = 0 at the last sample: the velocity is b (Cramer's rule).
  const double m[3][3] = {{s[0], s[1], s[2]}, {s[1], s[2], s[3]}, {s[2], s[3], s[4]}};
  const double d = det3(m);
  if (d == 0) return 0.f;
  double mb[3][3];
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 3; ++c) mb[r][c] = c == 1 ? sy[r] : m[r][c];
  return float(det3(mb) / d);
}

std::optional<Fling> fling(float velocity, const TouchTuning& tuning) {
  if (std::abs(velocity) < tuning.min_fling || tuning.friction <= 0 || tuning.density <= 0) return std::nullopt;
  const float speed = std::min(std::abs(velocity), tuning.max_fling);
  // OverScroller: the physical coefficient (g, inches per meter, the display's pixels per inch, 0.84), then the
  // spline's deceleration, duration and distance.
  const double physical = 9.80665 * 39.37 * (tuning.density * 160.0) * 0.84;
  const double l = std::log(kInflexion * speed / (tuning.friction * physical));
  const double rate = kDecelerationRate;
  const double distance = tuning.friction * physical * std::exp(rate / (rate - 1.0) * l);
  return Fling{float(std::copysign(distance, double(velocity))), std::exp(l / (rate - 1.0))};
}

float fling_progress(double t) {
  const auto& table = spline_position();
  const double f = std::clamp(t, 0.0, 1.0);
  const int i = std::min(int(f * kSplineSamples), kSplineSamples - 1);
  const float a = float(i) / kSplineSamples, b = float(i + 1) / kSplineSamples;
  return table[i] + (float(f) - a) / (b - a) * (table[i + 1] - table[i]);
}
}  // namespace venture::launcher::ui
