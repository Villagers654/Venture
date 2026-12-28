package android.widget;

import android.content.Context;
import android.content.res.Resources;
import android.view.animation.Interpolator;

/** Motion shared by Scroller and OverScroller. Constants and sample precision
 * follow AOSP core/java/android/widget/Scroller.java, android-16.0.0_r1. */
final class ScrollPhysics {
  private ScrollPhysics() {}
  static final int DEFAULT_DURATION = 250;

  static int target(Context context) {
    if (context != null) {
      try {
        var app = context.getApplicationInfo();
        if (app != null) return app.targetSdkVersion;
      } catch (IllegalStateException unavailable) {
        // Standalone framework clients can have resources before app startup.
        if (com.venture.runtime.RuntimeEnvironment.current() != null) throw unavailable;
      }
    }
    return android.os.Build.VERSION.SDK_INT;
  }
  static float gravity(Context context) {
    Resources r = context == null ? Resources.getSystem() : context.getResources();
    float pixelsPerInch = r.getDisplayMetrics().density * 160f;
    return 9.80665f * 39.37f * pixelsPerInch;
  }

  // Inputs are integer offsets or float velocities. Squaring either in
  // double has ample range, including values close to Float.MIN_VALUE.
  static float magnitude(double x, double y) {
    return (float) Math.sqrt(x * x + y * y);
  }

  private static float fluid(float t) {
    float x = 8 * t;
    if (x < 1) return x - (1 - (float) Math.exp(-x));
    float start = 0.36787944117f;
    return start + (1 - (float) Math.exp(1 - x)) * (1 - start);
  }
  private static final float NORMALIZE = 1 / fluid(1);
  private static final float OFFSET = 1 - NORMALIZE * fluid(1);
  static final Interpolator DEFAULT = t -> {
    float v = NORMALIZE * fluid(t);
    return v > 0 ? v + OFFSET : v;
  };

  private static final float INFLECTION = 0.35f;
  private static final float RATE = (float) (Math.log(0.78) / Math.log(0.9));
  static double drag(float speed, float resistance) {
    return Math.log(INFLECTION * speed / resistance);
  }
  static int duration(double drag) {
    return (int) (1000 * Math.exp(drag / (RATE - 1.0)));
  }
  static double distance(double drag, float resistance) {
    return resistance * Math.exp(RATE / (RATE - 1.0) * drag);
  }

  // Build the curves only on the first fling. The position and its
  // derivative come from the same segment. Retain the rounded sample
  // times when computing slopes so integer endpoints match Android.
  static final class Spline {
    private static final int N = 100;
    private static final float[] POSITION = new float[N + 1];
    private static final float[] TIME = new float[N + 1];
    private static final float[] FRACTION = new float[N + 1];
    private static final float[] SLOPE = new float[N + 1];
    static {
      for (int i = 0; i <= N; ++i) FRACTION[i] = (float) i / N;
      sample(POSITION, false);
      sample(TIME, true);
      for (int i = 0; i < N; ++i)
        SLOPE[i] = (POSITION[i + 1] - POSITION[i]) / (FRACTION[i + 1] - FRACTION[i]);
    }
    private static float point(float t, boolean time) {
      float a = time ? 0.5f * INFLECTION : 0.5f;
      float b = time ? 1 - (1 - INFLECTION) : 1;
      return 3 * t * (1 - t) * ((1 - t) * a + t * b) + t * t * t;
    }
    private static void sample(float[] values, boolean inverse) {
      float low = 0;
      for (int i = 0; i < N; ++i) {
        float high = 1;
        for (;;) {
          float mid = low + (high - low) * 0.5f;
          float error = point(mid, !inverse) - FRACTION[i];
          if (Math.abs(error) < 1e-5) {
            values[i] = point(mid, inverse);
            break;
          }
          if (error < 0) low = mid;
          else high = mid;
        }
      }
      values[N] = 1;
    }
    static int segment(float t) { return Math.clamp((int) (t * N), 0, N); }
    static float slope(int segment) { return SLOPE[segment]; }
    static float position(float t, int segment) {
      return POSITION[segment] + (t - FRACTION[segment]) * SLOPE[segment];
    }
    static int timeToEdge(int duration, float distance) {
      int i = segment(distance);
      if (i == N) return duration;
      float t = (distance - FRACTION[i]) / (FRACTION[i + 1] - FRACTION[i]);
      return (int) (duration * (TIME[i] + t * (TIME[i + 1] - TIME[i])));
    }
  }
}
