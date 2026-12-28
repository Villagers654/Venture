package android.graphics;

import java.util.Objects;

/** Shared stop interpolation in the sRGB space of Venture's bitmap canvas. */
final class Gradient {
  private final int[] colors;
  private final float[] stops;
  private final int last;
  final boolean opaque;
  private final Shader.TileMode tile;

  Gradient(long[] colors, float[] positions, Shader.TileMode tile) {
    if (colors.length < 2) throw new IllegalArgumentException("At least two colors required");
    if (positions != null && positions.length != colors.length)
      throw new IllegalArgumentException("Color and position counts must match");
    this.tile = Objects.requireNonNull(tile);
    last = colors.length - 1;
    this.colors = new int[colors.length];
    boolean solid = tile != Shader.TileMode.DECAL;
    for (int i = 0; i < colors.length; ++i) {
      if ((colors[i] & 63) != (colors[0] & 63)) throw new IllegalArgumentException("Mixed color spaces");
      this.colors[i] = Color.toPaintArgb(colors[i]);
      solid &= this.colors[i] >>> 24 == 255;
    }
    opaque = solid;
    stops = positions == null ? null : positions.clone();
    if (stops != null) {
      float previous = 0;
      for (int i = 0; i <= last; ++i) {
        float next = Math.min(1, stops[i]);
        if (next > previous) previous = next;
        stops[i] = previous;
      }
    }
  }
  static long[] pack(int[] colors) {
    long[] packed = new long[colors.length];
    for (int i = 0; i < colors.length; ++i) packed[i] = Color.pack(colors[i]);
    return packed;
  }

  // A zero-length gradient reduces to the edge, transparent black or
  // the integral of a single period, according to its tile mode.
  int constant() {
    if (tile == Shader.TileMode.CLAMP) return colors[last];
    if (tile == Shader.TileMode.DECAL) return 0;
    int color = 0;
    for (int shift = 0; shift <= 24; shift += 8) {
      double sum = 0;
      for (int i = 0; i <= last; ++i) {
        double start = i == 0 ? 0 : (stop(i - 1) + stop(i)) * .5;
        double end = i == last ? 1 : (stop(i) + stop(i + 1)) * .5;
        sum += (end - start) * (colors[i] >> shift & 255);
      }
      color |= (int) Math.round(sum) << shift;
    }
    return color;
  }
  int insideCircle() { return tile == Shader.TileMode.CLAMP ? colors[0] : constant(); }
  private double stop(int index) { return stops == null ? (double) index / last : stops[index]; }

  // A channel varies monotonically between consecutive stops. If both
  // endpoints round alike and there is no stop between, the entire
  // interval has the same color. Zero always requests a full evaluation.
  int flatColor(double from, double to) {
    if (stops == null) {
      if ((int) (from * last) != (int) (to * last)) return 0;
    } else {
      int i = java.util.Arrays.binarySearch(stops, (float) from);
      if (i >= 0 || (~i < stops.length && stops[~i] <= to)) return 0;
    }
    int color = color(from);
    return color(to) == color ? color : 0;
  }

  int color(double t) {
    if (!(t >= 0 && t <= 1) || t == 1 && tile == Shader.TileMode.REPEAT) {
      switch (tile) {
        case CLAMP -> { return t < 0 ? colors[0] : colors[last]; }
        case DECAL -> { return 0; }
        case REPEAT -> t -= Math.floor(t);
        case MIRROR -> {
          t -= 2 * Math.floor(.5 * t);
          if (t > 1) t = 2 - t;
        }
      }
    }
    int i;
    if (stops == null) {
      if (t >= 1) return colors[last];
      t *= last;
      i = (int) t;
      t -= i;
    } else {
      if (t < stops[0]) return colors[0];
      if (t >= stops[last]) return colors[last];
      // Upper bound makes duplicate stops a hard edge, with no divide by zero.
      i = 0;
      int hi = last;
      while (i + 1 < hi) {
        int mid = (i + hi) >>> 1;
        if (t < stops[mid]) hi = mid;
        else i = mid;
      }
      t = (t - stops[i]) / (stops[hi] - stops[i]);
    }
    int a = colors[i], b = colors[i + 1];
    if (a == b) return a;
    return channel(a >>> 24, b >>> 24, t) << 24
        | channel(a >> 16 & 255, b >> 16 & 255, t) << 16
        | channel(a >> 8 & 255, b >> 8 & 255, t) << 8 | channel(a & 255, b & 255, t);
  }
  private static int channel(int a, int b, double t) { return (int) (a + t * (b - a) + .5); }
}
