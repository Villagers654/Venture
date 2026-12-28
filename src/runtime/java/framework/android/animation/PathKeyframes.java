package android.animation;

import android.graphics.Path;
import android.graphics.PointF;

/** Immutable samples shared by the two axes and by animator clones. */
final class PathKeyframes {
  private final float[] samples;

  PathKeyframes(Path path) {
    if (path == null || path.isEmpty()) throw new IllegalArgumentException("Expected a nonempty path");
    samples = path.approximate(0.5f);
  }

  void sample(float fraction, PointF out) {
    int last = samples.length / 3 - 1;
    if (fraction == 0 || fraction == 1) {
      point(fraction == 0 ? 0 : last, out);
      return;
    }
    int low = 0, high = last;
    // Match Android's tie-breaking at moveTo jumps with repeated fractions.
    while (low <= high) {
      int mid = (low + high) >>> 1;
      float time = samples[mid * 3];
      if (fraction < time) high = mid - 1;
      else if (fraction > time) low = mid + 1;
      else {
        point(mid, out);
        return;
      }
    }
    int start = Math.clamp(high, 0, last - 1);
    int offset = start * 3;
    float span = samples[offset + 3] - samples[offset];
    if (span == 0) {
      // No time elapses between contours. Overshoot stays at that endpoint.
      point(high < 0 ? 0 : last, out);
      return;
    }
    float t = (fraction - samples[offset]) / span;
    float x = samples[offset + 1], y = samples[offset + 2];
    out.set(x + t * (samples[offset + 4] - x), y + t * (samples[offset + 5] - y));
  }
  private void point(int index, PointF out) {
    out.set(samples[index * 3 + 1], samples[index * 3 + 2]);
  }
}
