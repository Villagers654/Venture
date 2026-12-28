package android.graphics;

import java.awt.Shape;
import java.awt.geom.PathIterator;

// Split at extrema before clipping. Android rasterizes the monotone pieces
// with a power-of-two number of steps and 1/64 pixel edge coordinates.
// See Skia src/core/SkEdge.cpp and SkEdgeClipper.cpp.
final class RegionCurves {
  private final RegionRaster raster;
  private final Rect bounds;
  private boolean clipped;
  // Up to three pieces along each axis, then a temporary for clipping.
  private final float[] p = new float[48];

  RegionCurves(RegionRaster raster, Rect clip) {
    this.raster = raster;
    bounds = clip;
  }
  void start(Shape shape) {
    clipped = needsClip(shape, bounds);
  }
  // Android's bounds include the control points. Shape.getBounds2D can
  // be tighter and thereby select a different curve subdivision.
  private boolean needsClip(Shape shape, Rect bounds) {
    double slack = .5 - 1.5 / 64;
    float[] points = p;
    for (var it = shape.getPathIterator(null); !it.isDone(); it.next()) {
      int n = switch (it.currentSegment(points)) {
        case PathIterator.SEG_CLOSE -> 0;
        case PathIterator.SEG_QUADTO -> 4;
        case PathIterator.SEG_CUBICTO -> 6;
        default -> 2;
      };
      for (int i = 0; i < n; i += 2) {
        if (points[i] <= bounds.left - slack || points[i] >= bounds.right + slack ||
            points[i + 1] <= bounds.top - slack || points[i + 1] >= bounds.bottom + slack) return true;
      }
    }
    return false;
  }
  void add(float x, float y, float[] curve, int degree) {
    if (degree == 3 && quarterOval(x, y, curve)) return;
    p[0] = x;
    p[1] = y;
    System.arraycopy(curve, 0, p, 2, degree * 2);
    split(0, degree, 1);
  }

  // Java2D encodes each quarter of an axis-aligned oval as a cubic.
  // Recognize that conversion to keep circles and rounded corners on
  // the same conic subdivision grid used for Android touch regions.
  private boolean quarterOval(float x, float y, float[] c) {
    float u = c[4], v = c[5], cx, cy;
    if (x == u || y == v) return false;
    if (c[0] == x && c[3] == v) { cx = x; cy = v; }
    else if (c[1] == y && c[2] == u) { cx = u; cy = y; }
    else return false;
    if (!isArcControl(x, cx, c[0]) || !isArcControl(y, cy, c[1]) ||
        !isArcControl(u, cx, c[2]) || !isArcControl(v, cy, c[3])) return false;
    float weight = (float) Math.sqrt(.5);
    double error = Math.hypot(u - x, v - y) * (1 - weight) / (4 * (1 + weight));
    int depth = 0;
    while (error > .25 && depth < 5) {
      ++depth;
      error *= .25;
    }
    arc(x, y, cx, cy, u, v, weight, depth);
    return true;
  }
  private static boolean isArcControl(float start, float corner, float value) {
    double control = start + .5522847498307936 * (corner - start);
    return Math.abs(control - value) <= 3 * Math.ulp(Math.max(Math.abs(start), Math.abs(corner)));
  }
  private void arc(float x, float y, float a, float b, float u, float v, float w, int depth) {
    if (depth == 0) {
      p[0] = x; p[1] = y;
      p[2] = a; p[3] = b;
      p[4] = u; p[5] = v;
      piece(0, 2, 0);
      return;
    }
    float k = 1 / (1 + w);
    float cx = a * (w * k), cy = b * (w * k);
    float mx = .5f * (x * k) + cx + .5f * (u * k);
    float my = .5f * (y * k) + cy + .5f * (v * k);
    float half = (float) Math.sqrt((1 + w) * .5f);
    arc(x, y, x * k + cx, y * k + cy, mx, my, half, depth - 1);
    arc(mx, my, u * k + cx, v * k + cy, u, v, half, depth - 1);
  }

  // De Casteljau subdivision. The first part replaces its input and
  // the second is written to a free slot in the scratch array.
  private void divide(int at, int n, float t, int other) {
    int last = at + 2 * n;
    for (int i = 0; i <= n; i++) {
      if (i > 0) {
        for (int j = last + 1; j >= at + 2 * i; --j)
          p[j] = p[j - 2] + (p[j] - p[j - 2]) * t;
      }
      int j = other + 2 * (n - i);
      p[j] = p[last];
      p[j + 1] = p[last + 1];
    }
  }
  private void split(int at, int n, int axis) {
    int i = at + axis;
    float a = p[i], b = p[i + 2], c = p[i + 4];
    float first = 0, last = 0;
    if (n == 2) {
      if ((b < a && b < c) || (b > a && b > c)) first = (a - b) / (a - b - b + c);
    } else {
      // Solve the quadratic derivative, keeping only interior extrema.
      float u = p[i + 6] - a + 3 * (b - c), v = a - b - b + c, w = b - a;
      double d = (double) v * v - (double) u * w;
      if (u == 0) {
        if (v != 0) first = -w / (2 * v);
      } else if (d > 0) {
        float q = -v - Math.copySign((float) Math.sqrt(d), v);
        first = Math.min(q / u, w / q);
        last = Math.max(q / u, w / q);
      }
    }
    int next = axis == 1 ? 8 : 24;
    if (first > 0 && first < 1 && last > first && last < 1) {
      // Split both extrema on the original cubic. Subdividing an
      // already-rounded remainder can move an edge by a subpixel.
      System.arraycopy(p, at, p, next, 8);
      divide(at, 3, first, 40);
      divide(next, 3, last, next + 8);
      for (int k = 0; k < 2; k++) {
        float a0 = p[at + 4 + k], a1 = p[next + 4 + k];
        p[next + k] = p[at + 6 + k];
        p[next + 2 + k] = a0 + (p[42 + k] - a0) * last;
        p[next + 4 + k] = a1 + (p[next + 10 + k] - a1) * first;
        p[next + 6 + k] = p[next + 8 + k];
      }
      flatten(at, next, 3, axis);
      flatten(next, next + 8, 3, axis);
      piece(at, n, axis);
      piece(next, n, axis);
      piece(next + 8, n, axis);
      return;
    }
    float t = first > 0 && first < 1 ? first : last;
    if (t > 0 && t < 1) {
      divide(at, n, t, next);
      flatten(at, next, n, axis);
      piece(at, n, axis);
      at = next;
    }
    piece(at, n, axis);
  }
  private void flatten(int at, int next, int n, int axis) {
    // The tangent is parallel to the other axis at the split.
    p[at + axis + 2 * (n - 1)] = p[next + axis + 2] = p[next + axis];
  }
  private void piece(int at, int n, int axis) {
    if (axis == 1 && clipped) {
      split(at, n, 0);
      return;
    }
    if (clipped && (!clip(at, n, 1, bounds.top, bounds.bottom) ||
                    !clip(at, n, 0, bounds.left, bounds.right))) return;
    int last = at + 2 * n;
    if (p[at + 1] == p[last + 1]) return;
    int step = p[at + 1] < p[last + 1] ? 2 : -2;
    int i = step > 0 ? at : last;
    if (n == 2) quadratic(i, step);
    else cubic(i, step);
  }
  private boolean clip(int at, int n, int axis, int lo, int hi) {
    int i = at + axis, j = i + 2 * n;
    if (p[i] <= lo && p[j] <= lo || p[i] >= hi && p[j] >= hi) {
      if (axis == 0) {
        int x = p[i] <= lo ? lo : hi;
        raster.line(x, p[i + 1], x, p[j + 1]);
      }
      return false;
    }
    if (p[i] < lo || p[i] > hi) {
      int limit = p[i] < lo ? lo : hi;
      divide(at, n, root(i, n, limit), 40);
      if (axis == 0) raster.line(limit, p[i + 1], limit, p[j + 1]);
      System.arraycopy(p, 40, p, at, 2 * n + 2);
      p[i] = limit;
    }
    if (p[j] < lo || p[j] > hi) {
      int limit = p[j] < lo ? lo : hi;
      divide(at, n, root(i, n, limit), 40);
      if (axis == 0) raster.line(limit, p[j + 1], limit, p[40 + 2 * n + 1]);
      p[j] = limit;
    }
    return true;
  }
  private float root(int i, int n, int target) {
    double a = p[i], b = p[i + 2], c = p[i + 4], d = n == 3 ? p[i + 6] : c;
    if (n == 2) {
      float u = p[i] - p[i + 2] - p[i + 2] + p[i + 4];
      float v = p[i + 2] - p[i], w = p[i] - target;
      double disc = (double) v * v - (double) u * w;
      float q = -v - Math.copySign((float) Math.sqrt(disc), v);
      float root = w / q;
      if (root > 0 && root < 1) return root;
      root = q / u;
      if (root > 0 && root < 1) return root;
    }
    boolean increasing = a < d;
    double lo = 0, hi = 1;
    for (int k = 0; k < 27; k++) {
      double t = (lo + hi) / 2, s = 1 - t;
      double f = n == 2 ? (s * a + 2 * t * b) * s + c * t * t :
          (s * a + 3 * t * b) * s * s + (3 * s * c + t * d) * t * t;
      if ((f < target) == increasing) lo = t;
      else hi = t;
    }
    return (float) ((lo + hi) / 2);
  }
  private long unit(int i) { return (long) (64.0 * p[i]); }
  private static int divisions(long dx, long dy, int scale) {
    dx = Math.abs(dx);
    dy = Math.abs(dy);
    long distance = Math.max(dx, dy) + (Math.min(dx, dy) >> 1);
    long error = (distance + (1L << (scale - 1))) >> scale;
    int power = (64 - Long.numberOfLeadingZeros(error)) / 2;
    return Math.max(1, Math.min(6, scale == 3 ? power : power + 1));
  }
  private void quadratic(int i, int step) {
    long x = unit(i), y = unit(i + 1);
    long bx = unit(i + step) - x, by = unit(i + step + 1) - y;
    long ax = unit(i + 2 * step) - x - 2 * bx, ay = unit(i + 2 * step + 1) - y - 2 * by;
    int shift = divisions(-ax >> 2, -ay >> 2, 3), n = 1 << shift;
    long u = x << 10, v = y << 10;
    long ddx = ax << (10 - shift), ddy = ay << (10 - shift);
    long dx = (bx << 10) + (ddx >> 1), dy = (by << 10) + (ddy >> 1);
    for (int j = 1; j < n; ++j) {
      long tx = u + (dx >> (shift - 1)), ty = v + (dy >> (shift - 1));
      raster.edge(u >> 10, v >> 10, tx >> 10, ty >> 10, step / 2);
      u = tx;
      v = ty;
      dx += ddx;
      dy += ddy;
    }
    raster.edge(u >> 10, v >> 10, unit(i + 2 * step), unit(i + 2 * step + 1), step / 2);
  }
  // Estimate deviation from a straight segment near t=1/3 and t=2/3.
  private static long deviation(long a, long b, long c, long d) {
    long s = (8 * a - 15 * b + 6 * c + d) * 19 >> 9;
    long t = (a + 6 * b - 15 * c + 8 * d) * 19 >> 9;
    return Math.max(Math.abs(s), Math.abs(t));
  }
  private void cubic(int i, int step) {
    long x = unit(i), y = unit(i + 1);
    long bx = unit(i + step), by = unit(i + step + 1);
    long cx = unit(i + 2 * step), cy = unit(i + 2 * step + 1);
    long ex = unit(i + 3 * step), ey = unit(i + 3 * step + 1);
    int shift = divisions(deviation(x, bx, cx, ex), deviation(y, by, cy, ey), 5);
    int n = 1 << shift, scale = Math.max(6, 10 - shift), down = shift + scale - 10;
    // Advance the cubic by fixed-point forward differences. Keep guard
    // bits in the increments and pin the last step to the exact endpoint.
    long ax = (ex - x + 3 * (bx - cx)) << scale;
    long ay = (ey - y + 3 * (by - cy)) << scale;
    long sx = 3 * (x - 2 * bx + cx) << scale;
    long sy = 3 * (y - 2 * by + cy) << scale;
    long dx = (3 * (bx - x) << scale) + (sx >> shift) + (ax >> (shift * 2));
    long dy = (3 * (by - y) << scale) + (sy >> shift) + (ay >> (shift * 2));
    long dddx = 6 * ax >> shift, dddy = 6 * ay >> shift;
    long ddx = 2 * sx + dddx, ddy = 2 * sy + dddy;
    long u = x << 10, v = y << 10;
    for (int j = 1; j < n; ++j) {
      long tx = u + (dx >> down), ty = v + Math.max(0, dy >> down);
      raster.edge(u >> 10, v >> 10, tx >> 10, ty >> 10, step / 2);
      u = tx;
      v = ty;
      dx += ddx >> shift;
      dy += ddy >> shift;
      ddx += dddx;
      ddy += dddy;
    }
    raster.edge(u >> 10, v >> 10, ex, ey, step / 2);
  }
}
