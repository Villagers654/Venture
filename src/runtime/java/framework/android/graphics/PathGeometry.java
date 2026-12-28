package android.graphics;

import java.awt.geom.Area;
import java.awt.geom.Path2D;
import java.util.Arrays;

import static android.graphics.PathIterator.*;

// Canvas and boolean operations use Java2D. Keep the conversion separate
// from measurement, iteration and interpolation, which use the source verbs.
final class PathGeometry {
  private PathGeometry() {}

  static void render(PathData data, Path2D.Float out) {
    int offset = 0, weight = 0;
    float[] p = data.points;
    for (int i = 0; i < data.size; i++) {
      int j = offset;
      switch (data.verbs[i]) {
        case VERB_MOVE -> {
          out.moveTo(p[j], p[j + 1]);
          offset += 2;
        }
        case VERB_LINE -> {
          out.lineTo(p[j], p[j + 1]);
          offset += 2;
          while (i + 1 < data.size && data.verbs[i + 1] == VERB_LINE) {
            out.lineTo(p[offset], p[offset + 1]);
            offset += 2;
            ++i;
          }
        }
        case VERB_QUAD -> {
          out.quadTo(p[j], p[j + 1], p[j + 2], p[j + 3]);
          offset += 4;
        }
        case VERB_CONIC -> {
          conic(out, p[j - 2], p[j - 1], p[j], p[j + 1], p[j + 2], p[j + 3], data.weights[weight++]);
          offset += 4;
        }
        case VERB_CUBIC -> {
          out.curveTo(p[j], p[j + 1], p[j + 2], p[j + 3], p[j + 4], p[j + 5]);
          offset += 6;
        }
        case VERB_CLOSE -> out.closePath();
      }
    }
  }

  // A cubic matching the two endpoint tangents and the rational midpoint.
  // For a quarter-circle this is the usual 0.55228475 control distance.
  private static void conic(Path2D.Float out, double x, double y, double cx, double cy,
                            double ex, double ey, double w) {
    if (w < .7 || w > 1.4) {
      double mx = (x + w * cx) / (1 + w), my = (y + w * cy) / (1 + w);
      double nx = (ex + w * cx) / (1 + w), ny = (ey + w * cy) / (1 + w);
      double k = Math.sqrt((1 + w) / 2);
      conic(out, x, y, mx, my, (mx + nx) / 2, (my + ny) / 2, k);
      conic(out, (mx + nx) / 2, (my + ny) / 2, nx, ny, ex, ey, k);
    } else {
      double k = 4 * w / (3 * (1 + w));
      out.curveTo(x + (cx - x) * k, y + (cy - y) * k,
                  ex + (cx - ex) * k, ey + (cy - ey) * k, ex, ey);
    }
  }

  static boolean isRect(PathData d) {
    if (d.size < 4 || !d.finite()) return false;
    int n = d.last() == VERB_CLOSE ? d.size - 1 : d.size;
    int first = -1, previous = -1, turns = 0, direction = 0;
    for (int i = 1; i <= n; i++) {
      if (i != n && d.verbs[i] != VERB_LINE) return false;
      int a = 2 * (i - 1), b = i == n ? 0 : a + 2;
      float dx = d.points[b] - d.points[a], dy = d.points[b + 1] - d.points[a + 1];
      if (dx != 0 && dy != 0) return false;
      if (dx == 0 && dy == 0) continue;
      int edge = dx > 0 ? 0 : dy > 0 ? 1 : dx < 0 ? 2 : 3;
      if (previous == -1) first = edge;
      else if (edge != previous) {
        int delta = (edge - previous) & 3;
        if (delta == 2 || (direction != 0 && direction != delta)) return false;
        direction = delta;
        ++turns;
      }
      previous = edge;
    }
    return turns + (first == previous ? 0 : 1) == 4;
  }

  static boolean isConvex(PathData d) {
    if (!d.finite()) return false;
    int n = d.coords;
    // A final move contributes no geometry.
    if (d.last() == VERB_MOVE) n -= 2;
    for (int i = 1; i < d.size - 1; ++i)
      if (d.verbs[i] == VERB_MOVE) return false;
    if (n <= 4) return true;
    double ux = 0, uy = 0, firstX = 0, firstY = 0;
    int sign = 0, crossings = 0;
    for (int i = 0; i <= n; i += 2) {
      int a = i == n ? 0 : i;
      int b = a + 2 == n ? 0 : a + 2;
      double vx = (double) d.points[b] - d.points[a], vy = (double) d.points[b + 1] - d.points[a + 1];
      if (i == n) {
        vx = firstX;
        vy = firstY;
      }
      if (vx == 0 && vy == 0) continue;
      if (ux == 0 && uy == 0) {
        firstX = vx;
        firstY = vy;
      } else {
        double cross = ux * vy - uy * vx;
        if (cross != 0) {
          int turn = cross > 0 ? 1 : -1;
          if (sign != 0 && sign != turn) return false;
          sign = turn;
        }
        // A convex outline changes vertical direction only twice. This
        // also catches stars whose local turns all have the same sign.
        if ((uy > 0) != (vy > 0) && ++crossings > 2) return false;
      }
      ux = vx;
      uy = vy;
    }
    return true;
  }

  // Keep straight edges exact for rectangular clipping and for borders.
  private static boolean rectangles(RectF a, RectF b, boolean onlyA, boolean onlyB,
                                    boolean overlap, boolean inverse, Path dst) {
    float l = Math.max(a.left, b.left), r = Math.min(a.right, b.right);
    float t = Math.max(a.top, b.top), bottom = Math.min(a.bottom, b.bottom);
    boolean separate = l >= r || t >= bottom;
    boolean insideA = l == b.left && r == b.right && t == b.top && bottom == b.bottom;
    boolean insideB = l == a.left && r == a.right && t == a.top && bottom == a.bottom;
    if (onlyA || onlyB) {
      if (!separate && !insideA && !insideB) return false;
      if (l == r || t == bottom) return false;  // touching edges need merging
      if (insideA != insideB && (a.left == b.left || a.right == b.right ||
                                 a.top == b.top || a.bottom == b.bottom)) return false;
    }
    dst.rewind();
    dst.setFillType(inverse ? Path.FillType.INVERSE_EVEN_ODD : Path.FillType.EVEN_ODD);
    if (separate) {
      if (onlyA) dst.addRect(a, Path.Direction.CW);
      if (onlyB) dst.addRect(b, Path.Direction.CW);
    } else if (insideA || insideB) {
      boolean outer = insideA ? onlyA : onlyB;
      if (outer && !(insideA && insideB)) dst.addRect(insideA ? a : b, Path.Direction.CW);
      if (insideA && insideB ? overlap : outer != overlap)
        dst.addRect(l, t, r, bottom, Path.Direction.CW);
    } else if (overlap) dst.addRect(l, t, r, bottom, Path.Direction.CW);
    return true;
  }
  private static boolean apply(Path.Op op, boolean a, boolean b) {
    return switch (op) {
      case DIFFERENCE -> a && !b;
      case INTERSECT -> a && b;
      case UNION -> a || b;
      case XOR -> a != b;
      case REVERSE_DIFFERENCE -> b && !a;
    };
  }
  static boolean combine(Path left, Path right, Path.Op op, Path dst) {
    if (!left.data().finite() || !right.data().finite()) return false;
    // Decide the fill outside both outlines first. The three bounded
    // regions can then be combined without an arbitrary clipping rectangle.
    boolean l = left.isInverseFillType(), r = right.isInverseFillType();
    boolean inverse = apply(op, l, r);
    boolean onlyA = apply(op, !l, r) != inverse;
    boolean onlyB = apply(op, l, !r) != inverse;
    boolean overlap = apply(op, !l, !r) != inverse;
    if (left.isRect(null) && right.isRect(null)) {
      RectF a = new RectF(), b = new RectF();
      left.computeBounds(a);
      right.computeBounds(b);
      if (rectangles(a, b, onlyA, onlyB, overlap, inverse, dst)) return true;
    }
    Area a = left.areaCopy(), b = right.areaCopy();
    dst.rewind();
    dst.setFillType(inverse ? Path.FillType.INVERSE_EVEN_ODD : Path.FillType.EVEN_ODD);
    // Disjoint and nested outlines need no curve intersections. Use the
    // normalized boundaries, so winding and holes survive even-odd filling.
    var outer = a.getBounds2D();
    var inner = b.getBounds2D();
    if (outer.getMaxX() < inner.getMinX() || inner.getMaxX() < outer.getMinX() ||
        outer.getMaxY() < inner.getMinY() || inner.getMaxY() < outer.getMinY() ||
        a.isEmpty() || b.isEmpty()) {
      if (onlyA) append(dst, a);
      if (onlyB) append(dst, b);
      return true;
    }
    if (inside(a, inner)) {
      if (onlyA) append(dst, a);
      if (onlyA != overlap) append(dst, b);
      return true;
    }
    if (inside(b, outer)) {
      if (onlyB) append(dst, b);
      if (onlyB != overlap) append(dst, a);
      return true;
    }
    if (onlyA && onlyB) {
      if (overlap) a.add(b);
      else a.exclusiveOr(b);
    } else if (onlyA) {
      if (!overlap) a.subtract(b);
    } else if (onlyB) {
      if (!overlap) b.subtract(a);
      a = b;
    } else a.intersect(b);
    append(dst, a);
    return true;
  }

  private static boolean inside(Area area, java.awt.geom.Rectangle2D r) {
    double x = Math.nextDown(r.getMinX()), y = Math.nextDown(r.getMinY());
    return area.contains(x, y, Math.nextUp(r.getMaxX() - x), Math.nextUp(r.getMaxY() - y));
  }

  static void append(Path dst, java.awt.Shape a) {
    float[] v = new float[6];
    for (var it = a.getPathIterator(null); !it.isDone(); it.next()) {
      switch (it.currentSegment(v)) {
        case java.awt.geom.PathIterator.SEG_MOVETO -> dst.moveTo(v[0], v[1]);
        case java.awt.geom.PathIterator.SEG_LINETO -> dst.lineTo(v[0], v[1]);
        case java.awt.geom.PathIterator.SEG_QUADTO -> dst.quadTo(v[0], v[1], v[2], v[3]);
        case java.awt.geom.PathIterator.SEG_CUBICTO -> dst.cubicTo(v[0], v[1], v[2], v[3], v[4], v[5]);
        case java.awt.geom.PathIterator.SEG_CLOSE -> dst.close();
      }
    }
  }

  // Evaluate one coordinate of the original curve, starting at index i.
  static float at(int kind, float[] p, int i, float t) {
    float a = p[i], b = p[i + 2];
    if (kind == VERB_LINE) return a + t * (b - a);
    float c = p[i + 4];
    if (kind == VERB_QUAD) return ((c - 2 * b + a) * t + 2 * (b - a)) * t + a;
    if (kind == VERB_CONIC) {
      float w = p[(i & ~1) + 6];
      float control = w * b, k = 2 * (w - 1);
      return (((c - 2 * control + a) * t + 2 * (control - a)) * t + a) / ((k - k * t) * t + 1);
    }
    float d = p[i + 6];
    return (((d + 3 * (b - c) - a) * t + 3 * (c - 2 * b + a)) * t + 3 * (b - a)) * t + a;
  }

  static float[] approximate(PathData data, float error) {
    Approximation result = new Approximation(data.size);
    if (data.finite()) {
      PathIterator it = new PathIterator(data);
      float[] p = result.curve;
      float x = 0, y = 0;
      while (it.hasNext()) {
        int verb = it.next(p, 0);
        switch (verb) {
          case VERB_MOVE -> {
            x = p[0];
            y = p[1];
            if (it.hasNext() || result.size == 0) result.add(x, y, true);
          }
          case VERB_LINE -> result.add(p[2], p[3], false);
          case VERB_CLOSE -> result.add(x, y, false);
          case VERB_CONIC -> result.conic(error * .5f);
          default -> result.bezier(verb == VERB_CUBIC, error * error, 0);
        }
      }
    }
    return result.finish();
  }

  private static final class Approximation {
    final float[] curve = new float[8];
    float tolerance;
    boolean cubic, checkInflection;
    float[] triples;
    int size;
    float length;

    Approximation(int verbs) {
      // One sample per verb is exact for most polylines. Limit spare
      // capacity when degenerate segments may collapse to a point.
      triples = new float[3 * Math.clamp(verbs, 8, 128)];
    }

    void add(float x, float y, boolean move) {
      if (!move && size != 0) {
        float dx = x - triples[size - 2], dy = y - triples[size - 1];
        if (dx == 0 && dy == 0) return;
        float square = dx * dx + dy * dy;
        length += (float) (Float.isFinite(square) ? Math.sqrt(square) : Math.hypot(dx, dy));
      }
      if (size == triples.length) triples = Arrays.copyOf(triples, size * 2);
      triples[size++] = length;
      triples[size++] = x;
      triples[size++] = y;
    }

    boolean outside(float x, float y, float a, float b, float c, float d) {
      float dx = x - (a + c) * .5f, dy = y - (b + d) * .5f;
      return dx * dx + dy * dy > tolerance;
    }

    // Android's approximation uses Bernstein coordinates. PathMeasure
    // uses Skia's polynomial evaluation instead. Their rounding can put
    // the same sample on opposite sides of the subdivision threshold.
    private float coordinate(int i, float t) {
      float a = curve[i], b = curve[i + 2], c = curve[i + 4], s = 1 - t;
      if (!cubic) return s * (s * a + t * b) + t * (s * b + t * c);
      float u = s * s, v = t * t;
      return u * s * a + 3 * u * t * b + 3 * s * v * c + v * t * curve[i + 6];
    }
    void bezier(boolean cubic, float tolerance, int depth) {
      this.tolerance = tolerance;
      this.cubic = checkInflection = cubic;
      int end = cubic ? 6 : 4;
      subdivide(0, curve[0], curve[1], 1, curve[end], curve[end + 1], depth);
    }
    private void subdivide(float t0, float x, float y, float t1, float u, float v, int depth) {
      float t = (t0 + t1) * .5f;
      float mx = coordinate(0, t), my = coordinate(1, t);
      boolean split = outside(mx, my, x, y, u, v);
      // A cubic can cross the chord exactly at the midpoint. Once the
      // extra quarter sample catches an inflection we can stop checking.
      if (!split && checkInflection) {
        float q = (t0 + t) * .5f;
        if (outside(coordinate(0, q), coordinate(1, q), x, y, mx, my)) {
          split = true;
          checkInflection = false;
        }
      }
      if (split && depth < 12) {
        subdivide(t0, x, y, t, mx, my, depth + 1);
        subdivide(t, mx, my, t1, u, v, depth + 1);
      } else add(u, v, false);
    }

    // libhwui first converts a rational quadratic into up to 32 ordinary
    // quadratics. The half error serves as both the conic tolerance and
    // the squared deviation threshold when flattening those quadratics.
    void conic(float error) {
      float w = curve[6];
      float k = (w - 1) / (4 * (1 + w));
      float dx = k * (curve[0] - 2 * curve[2] + curve[4]);
      float dy = k * (curve[1] - 2 * curve[3] + curve[5]);
      int count = 0;
      for (float e = (float) Math.sqrt(dx * dx + dy * dy); count < 5 && e > error; e *= .25f)
        ++count;
      splitConic(curve[0], curve[1], curve[2], curve[3], curve[4], curve[5], w, count, count, error);
    }

    private void splitConic(float x, float y, float cx, float cy, float u, float v,
                            float weight, int left, int depth, float error) {
      if (left == 0) {
        curve[0] = x;
        curve[1] = y;
        curve[2] = cx;
        curve[3] = cy;
        curve[4] = u;
        curve[5] = v;
        bezier(false, error, depth);
        return;
      }
      float scale = 1 / (1 + weight), w = (float) Math.sqrt((1 + weight) * .5f);
      float ax = x * scale, ay = y * scale, bx = u * scale, by = v * scale;
      float px = cx * (weight * scale), py = cy * (weight * scale);
      float mx = ax * .5f + px + bx * .5f, my = ay * .5f + py + by * .5f;
      splitConic(x, y, ax + px, ay + py, mx, my, w, left - 1, depth, error);
      splitConic(mx, my, px + bx, py + by, u, v, w, left - 1, depth, error);
    }

    float[] finish() {
      if (size == 0) add(0, 0, true);
      if (length == 0) {
        length = 1;
        add(triples[size - 2], triples[size - 1], true);
      }
      for (int i = 0; i < size; i += 3) triples[i] /= length;
      return size == triples.length ? triples : Arrays.copyOf(triples, size);
    }
  }
}
