package android.graphics;

import java.awt.Rectangle;
import java.awt.Shape;
import java.awt.geom.PathIterator;

/**
 * Pixel coverage of a single convex contour. Integrate the two edges of
 * each horizontal strip. Only the edges need individual pixels. Interior
 * runs are opaque except in the first or last, possibly fractional row.
 * Other paths use Java2D's general winding and intersection handling.
 */
final class ConvexCoverage {
  private static final int MAX_POINTS = 1024, MAX_WIDTH = 8192;
  private static final ThreadLocal<ConvexCoverage> LOCAL = ThreadLocal.withInitial(ConvexCoverage::new);
  private final double[] x = new double[MAX_POINTS], y = new double[MAX_POINTS], point = new double[6];
  private double[] delta = new double[128];
  private int count, top;
  private double bottom;
  private final RegionSpans spans = new RegionSpans(96);
  private final Side forward = new Side(1), backward = new Side(-1);

  static Region raster(Shape shape, Rectangle box, int stride, boolean cut, CanvasClip.Edges edges) {
    Rectangle full = shape.getBounds();
    if (full.width > MAX_WIDTH || full.height > MAX_WIDTH
        || full.width - box.width > 256 || full.height - box.height > 256) return null;
    ConvexCoverage c = LOCAL.get();
    if (!c.read(shape, full)) return null;
    return c.scan(full, box, stride, cut, edges);
  }

  private boolean read(Shape shape, Rectangle box) {
    count = top = 0;
    bottom = box.y;
    boolean closed = false;
    for (PathIterator it = shape.getPathIterator(null, 0.025); !it.isDone(); it.next()) {
      int verb = it.currentSegment(point);
      if (verb == PathIterator.SEG_CLOSE) {
        closed = true;
        continue;
      }
      if (closed || (verb == PathIterator.SEG_MOVETO && count > 0) || count == MAX_POINTS)
        return false;
      double a = point[0] - box.x, b = point[1];
      if (!(a >= 0 && a <= box.width && b >= box.y && b <= box.y + box.height)) return false;
      if (count > 0 && x[count - 1] == a && y[count - 1] == b) continue;
      x[count] = a;
      y[count] = b;
      if (b < y[top]) top = count;
      bottom = Math.max(bottom, b);
      ++count;
    }
    if (count > 1 && x[count - 1] == x[0] && y[count - 1] == y[0]) --count;
    if (count < 3 || y[top] == bottom) return false;
    // Require one change from rising to falling and back. A consistent
    // turn alone would admit a star or a contour that winds twice.
    int direction = 0, turns = 0, slope = 0;
    for (int i = 0, a = count - 2, b = count - 1; i < count; a = b, b = i, ++i) {
      double dx = x[i] - x[b], dy = y[i] - y[b];
      double cross = (x[b] - x[a]) * dy - (y[b] - y[a]) * dx;
      if (cross != 0) {
        int sign = cross > 0 ? 1 : -1;
        if (direction != 0 && direction != sign) return false;
        direction = sign;
      } else if ((x[b] - x[a]) * dx + (y[b] - y[a]) * dy < 0) return false;
      if (dy != 0) {
        int sign = dy > 0 ? 1 : -1;
        if (slope != 0 && slope != sign && ++turns > 2) return false;
        slope = sign;
      }
    }
    return direction != 0;
  }

  private Region scan(Rectangle box, Rectangle visible, int stride, boolean cut, CanvasClip.Edges edges) {
    int width = box.width;
    if (count == 4 && isBox(width, box.y, box.y + box.height))
      return new Region(visible.x, visible.y, visible.x + visible.width, visible.y + visible.height);
    if (delta.length < width + 2) delta = new double[width + 2];
    forward.reset();
    backward.reset();
    spans.reset();
    for (int row = (int) Math.floor(y[top]); row < bottom && row < visible.y + visible.height; ++row) {
      double stop = Math.min(row + 1, bottom);
      forward.advance(stop);
      backward.advance(stop);
      int first = Math.min(forward.left, backward.left);
      int end = Math.max(forward.right, backward.right);
      int gap = Math.min(forward.right, backward.right);
      int next = Math.max(forward.left, backward.left);
      int start = -1, mark = spans.size();
      int begin = visible.x - box.x, limit = begin + visible.width;
      if (row < visible.y) limit = 0;
      double area = 0;
      for (int i = first; i < end; ++i) {
        if (i == gap && next > gap && Math.abs(area) >= 1 - 0.5 / 255) {
          if (start < 0 && begin < next && gap < limit) start = box.x + Math.max(gap, begin);
          i = next;
        }
        area += delta[i];
        delta[i] = 0;
        if (i < begin || i >= limit) continue;
        int alpha = Math.min(255, (int) (Math.abs(area) * 255 + 0.5));
        if (alpha > 0 && alpha < 255)
          edges.addEdge(row * stride + box.x + i, cut ? 255 - alpha : alpha);
        if (cut ? alpha == 255 : alpha != 0) {
          if (start < 0) start = box.x + i;
        } else if (start >= 0) {
          spans.add(start, row, box.x + i, row + 1);
          start = -1;
        }
      }
      if (start >= 0) spans.add(start, row, box.x + Math.min(limit, end), row + 1);
      spans.finishBand(mark);
    }
    var result = new Region();
    spans.finishCopy(result);
    return result;
  }

  private boolean isBox(int width, int t, int b) {
    for (int i = 0; i < 4; ++i)
      if ((x[i] != 0 && x[i] != width) || (y[i] != t && y[i] != b)) return false;
    return true;
  }

  private final class Side {
    private final int step;
    private int index, left, right;
    private double u, v;

    Side(int step) { this.step = step; }
    void reset() {
      index = top;
      u = x[index];
      v = y[index];
    }
    void advance(double stop) {
      left = Integer.MAX_VALUE;
      right = 0;
      while (v < stop) {
        int next = index + step;
        if (next == count) next = 0;
        if (next < 0) next = count - 1;
        double end = y[next];
        if (end <= stop) {
          if (v < end) edge(u, x[next], (end - v) * step);
          u = x[next];
          v = end;
          index = next;
        } else {
          double at = u + (x[next] - u) * (stop - v) / (end - v);
          edge(u, at, (stop - v) * step);
          u = at;
          v = stop;
        }
      }
    }
    // Each edge contributes a ramp of signed coverage to its right.
    // Store the differences so a wide opaque interior takes constant work.
    private void edge(double a, double b, double height) {
      double lo = Math.min(a, b), hi = Math.max(a, b);
      int l = (int) lo, r = (int) hi;
      left = Math.min(left, l);
      right = Math.max(right, r + 2);
      if (l == r) {
        double tail = height * ((lo + hi) * 0.5 - l);
        delta[l] += height - tail;
        delta[l + 1] += tail;
        return;
      }
      double scale = height / (hi - lo);
      double start = l + 1 - lo, end = hi - r;
      double first = scale * start * start * 0.5;
      delta[l] += first;
      delta[l + 1] += scale * start - first;
      for (int col = l + 1; col < r; ++col) {
        delta[col] += scale * 0.5;
        delta[col + 1] += scale * 0.5;
      }
      double last = scale * end * end * 0.5;
      delta[r] += scale * end - last;
      delta[r + 1] += last;
    }
  }
}
