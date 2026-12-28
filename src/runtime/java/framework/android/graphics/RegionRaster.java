package android.graphics;

import java.awt.geom.PathIterator;
import java.util.Arrays;

// Convert a path to horizontal runs at pixel centers. The active edges
// carry 16.16 intersections like Skia's non-antialiased scan converter.
// Memory depends on the edges and output bands, not the clip's area.
final class RegionRaster {
  private static final ThreadLocal<RegionRaster> LOCAL = ThreadLocal.withInitial(RegionRaster::new);
  private final Rect bounds = new Rect();
  private final float[] points = new float[6];
  private final RegionSpans out = new RegionSpans(64);
  private final RegionCurves curves = new RegionCurves(this, bounds);
  private int[] active = new int[16];
  private long[] order = new long[16], x = new long[16], slope = new long[16];
  private int[] bottom = new int[16], winding = new int[16];
  private int count;

  static boolean fill(Path path, Region clip, Region dst) {
    var fill = path.getFillType();
    boolean inverse = fill == Path.FillType.INVERSE_EVEN_ODD || fill == Path.FillType.INVERSE_WINDING;
    boolean even = fill == Path.FillType.EVEN_ODD || fill == Path.FillType.INVERSE_EVEN_ODD;
    if (clip.isEmpty()) {
      dst.setEmpty();
      return false;
    }
    RegionRaster raster = LOCAL.get();
    clip.getBounds(raster.bounds);
    raster.count = 0;
    raster.out.reset();
    if (!raster.edges(path) || raster.count == 0) {
      if (inverse) dst.set(clip);
      else dst.setEmpty();
      return !dst.isEmpty();
    }
    Region result = clip == dst ? new Region() : dst;
    raster.scan(even, result);
    if (inverse) return dst.op(clip, result, Region.Op.DIFFERENCE);
    if (!clip.isRect()) return dst.op(clip, result, Region.Op.INTERSECT);
    if (result != dst) dst.set(result);
    return !dst.isEmpty();
  }

  private boolean edges(Path path) {
    float[] p = points;
    boolean firstCurve = true;
    var shape = path.shape();
    float sx = 0, sy = 0, x = 0, y = 0;
    for (var it = shape.getPathIterator(null); !it.isDone(); it.next()) {
      int kind = it.currentSegment(p);
      if (kind == PathIterator.SEG_CLOSE) {
        line(x, y, sx, sy);
        x = sx;
        y = sy;
        continue;
      }
      int n = kind == PathIterator.SEG_CUBICTO ? 6 : kind == PathIterator.SEG_QUADTO ? 4 : 2;
      for (int i = 0; i < n; i++) if (!Float.isFinite(p[i])) return false;
      if (n > 2) {
        if (firstCurve) {
          curves.start(shape);
          firstCurve = false;
        }
        curves.add(x, y, p, n / 2);
      } else if (kind == PathIterator.SEG_MOVETO) {
        line(x, y, sx, sy);
        sx = p[0];
        sy = p[1];
      } else line(x, y, p[0], p[1]);
      x = p[n - 2];
      y = p[n - 1];
    }
    line(x, y, sx, sy);
    return true;
  }

  private static long subpixel(double f) { return (long) (64 * f); }
  private static double cut(double a, double b, double c, double d, int at) {
    if (Math.abs(d - b) < 1.0 / 4096) return (a + c) / 2;
    double value = (float) (a + (at - b) * (c - a) / (d - b));
    return Math.max(Math.min(a, c), Math.min(Math.max(a, c), value));
  }
  void line(double x0, double y0, double x1, double y1) {
    if (y0 == y1) return;
    int sign = y0 < y1 ? 1 : -1;
    if (sign < 0) {
      double tx = x0, ty = y0;
      x0 = x1; y0 = y1;
      x1 = tx; y1 = ty;
    }
    if (y1 <= bounds.top || y0 >= bounds.bottom) return;
    // Cut the segment before fixed-point conversion. A portion outside
    // either vertical side still contributes winding along the clip edge.
    if (y0 < bounds.top || y1 > bounds.bottom) {
      double first = y0 < bounds.top ? cut(x0, y0, x1, y1, bounds.top) : x0;
      if (y1 > bounds.bottom) x1 = cut(x0, y0, x1, y1, bounds.bottom);
      x0 = first;
      y0 = Math.max(y0, bounds.top);
      y1 = Math.min(y1, bounds.bottom);
    }
    int l = bounds.left, r = bounds.right;
    if (x0 <= l && x1 <= l) x0 = x1 = l;
    else if (x0 >= r && x1 >= r) x0 = x1 = r;
    else if (x0 < l || x1 < l || x0 > r || x1 > r) {
      double a = x0, b = y0;
      if (x0 < l || x0 > r) {
        int fixed = x0 < l ? l : r;
        double y = cut(y0, x0, y1, x1, fixed);
        edge(subpixel(fixed), subpixel(y0), subpixel(fixed), subpixel(y), sign);
        x0 = fixed;
        y0 = y;
      }
      if (x1 < l || x1 > r) {
        int fixed = x1 < l ? l : r;
        double y = cut(b, a, y1, x1, fixed);
        edge(subpixel(fixed), subpixel(y), subpixel(fixed), subpixel(y1), sign);
        x1 = fixed;
        y1 = y;
      }
    }
    edge(subpixel(x0), subpixel(y0), subpixel(x1), subpixel(y1), sign);
  }

  void edge(long x0, long y0, long x1, long y1, int sign) {
    int t = (int) ((y0 + 32) >> 6), b = (int) ((y1 + 32) >> 6);
    b = Math.min(b, bounds.bottom);
    if (t >= b || b <= bounds.top) return;
    if (count == order.length) {
      // Do not retain a large, one-off outline for the life of the thread.
      if (count == 512) LOCAL.remove();
      int size = count * 2;
      order = Arrays.copyOf(order, size);
      bottom = Arrays.copyOf(bottom, size);
      winding = Arrays.copyOf(winding, size);
      x = Arrays.copyOf(x, size);
      slope = Arrays.copyOf(slope, size);
    }
    long delta = ((x1 - x0) << 16) / (y1 - y0);
    long dy = (long) t * 64 + 32 - y0;
    x[count] = ((x0 + ((delta * dy) >> 16)) << 10) + 32768;
    slope[count] = delta;
    if (t < bounds.top) {
      x[count] += delta * ((long) bounds.top - t);
      t = bounds.top;
    }
    order[count] = ((long) t << 32) | count;
    bottom[count] = b;
    winding[count++] = sign;
  }
  // A nearly vertical edge can cross many scan lines before it reaches
  // the next pixel column. Skip exactly the rows with the same rounded x.
  private static int rows(long x, long dx, int remaining) {
    if (dx == 0) return remaining;
    if (dx <= -65536 || dx >= 65536 || remaining <= 8) return 1;
    int f = (int) x & 65535;
    int same = dx < 0 ? f / (int) -dx : (65535 - f) / (int) dx;
    return Math.min(same + 1, remaining);
  }
  private int pair(int a, int b, int y, int stop) {
    long l = x[a], r = x[b], dl = slope[a], dr = slope[b];
    int end = Math.min(stop, Math.min(bottom[a], bottom[b]));
    while (y < end) {
      int n = Math.min(rows(l, dl, end - y), rows(r, dr, end - y));
      int x0 = (int) Math.max(bounds.left, Math.min(l, r) >> 16);
      int x1 = (int) Math.min(bounds.right, Math.max(l, r) >> 16);
      out.single(x0, y, x1, y + n);
      l += n * dl;
      r += n * dr;
      y += n;
    }
    x[a] = l;
    x[b] = r;
    return end;
  }
  private void scan(boolean even, Region dst) {
    if (count == 2 && slope[0] == 0 && slope[1] == 0 && bottom[0] == bottom[1] &&
        order[0] >> 32 == order[1] >> 32) {
      dst.set((int) (Math.min(x[0], x[1]) >> 16), (int) (order[0] >> 32),
              (int) (Math.max(x[0], x[1]) >> 16), bottom[0]);
      return;
    }
    Arrays.sort(order, 0, count);
    if (active.length < count) active = new int[order.length];
    int n = 0, next = 0, y = (int) (order[0] >> 32);
    int mask = even ? 1 : -1;
    while (next < count || n > 0) {
      if (n == 0) y = (int) (order[next] >> 32);
      while (next < count && order[next] >> 32 == y) active[n++] = (int) order[next++];
      int stop = next == count ? bounds.bottom : (int) (order[next] >> 32);
      if (n == 2) {
        int a = active[0], b = active[1];
        y = pair(a, b, y, stop);
        n = 0;
        if (bottom[a] > y) active[n++] = a;
        if (bottom[b] > y) active[n++] = b;
        continue;
      }
      for (int i = 0; i < n; ++i) {
        int e = active[i], j = i;
        while (j > 0 && x[active[j - 1]] > x[e]) {
          active[j] = active[j - 1];
          --j;
        }
        active[j] = e;
        stop = Math.min(stop, bottom[e]);
        if (slope[e] != 0) stop = y + rows(x[e], slope[e], stop - y);
      }
      int begin = out.size(), w = 0, left = bounds.left, keep = 0;
      for (int i = 0; i < n; ++i) {
        int e = active[i];
        int at = (int) Math.max(bounds.left, Math.min(bounds.right, x[e] >> 16));
        if ((w & mask) == 0) left = at;
        w += winding[e];
        if ((w & mask) == 0) out.add(left, y, at, stop);
        if (bottom[e] > stop) {
          x[e] += slope[e] * (stop - y);
          active[keep++] = e;
        }
      }
      out.finishBand(begin);
      n = keep;
      y = stop;
    }
    out.finishCopy(dst);
  }
}
