package android.graphics;

import java.awt.geom.AffineTransform;
import java.awt.geom.Area;
import java.awt.geom.Path2D;
import java.util.Arrays;
import java.util.Objects;

import static android.graphics.PathIterator.*;

// AOSP graphics/java/android/graphics/Path.java. Keep conic weights, direction
// and contour starts intact until Canvas actually needs a Java2D shape.
public class Path {
  public enum Direction { CW, CCW }
  public enum FillType { WINDING, EVEN_ODD, INVERSE_WINDING, INVERSE_EVEN_ODD }
  public enum Op { DIFFERENCE, INTERSECT, UNION, XOR, REVERSE_DIFFERENCE }

  private PathData data = PathData.EMPTY;
  private FillType fill = FillType.WINDING;
  private Path2D.Float rendered;
  private Area area;
  private boolean dirty;

  public Path() {}
  public Path(Path source) {
    if (source != null) set(source);
  }

  PathData data() { return data; }
  java.awt.Shape shape() {
    if (rendered == null || dirty) {
      if (rendered == null) {
        int capacity = Math.max(data.size, data.coords / 2 + data.conics);
        rendered = new Path2D.Float(rule(), Math.max(8, capacity));
      } else {
        rendered.reset();
        rendered.setWindingRule(rule());
      }
      // Path2D synchronizes each drawing verb. Keep the monitor for the batch.
      synchronized (rendered) {
        PathGeometry.render(data, rendered);
      }
      dirty = false;
    }
    return rendered;
  }
  // Area computes its monotone edges on construction. It copies an existing
  // Area by sharing that immutable edge list until the first operation.
  Area areaCopy() {
    if (area == null) area = new Area(shape());
    return new Area(area);
  }
  private PathData edit() {
    area = null;
    dirty = true;
    if (data.shared) data = data == PathData.EMPTY ? new PathData() : new PathData(data);
    else data.changed();
    return data;
  }
  private int rule() {
    return fill == FillType.EVEN_ODD || fill == FillType.INVERSE_EVEN_ODD
        ? Path2D.WIND_EVEN_ODD : Path2D.WIND_NON_ZERO;
  }
  public void set(Path source) {
    if (this == source) return;
    data = source.data.share();
    area = source.area;
    fill = source.fill;
    dirty = true;
  }
  public void reset() {
    data = PathData.EMPTY;
    area = null;
    rendered = null;
  }
  public void rewind() {
    // The Java reset() wrapper saves the fill type. Native rewind() goes
    // through SkPath::resetFields and restores the winding default.
    fill = FillType.WINDING;
    if (data.shared) reset();
    else {
      PathData d = edit();
      d.coords = d.conics = d.move = d.size = 0;
    }
  }
  public void incReserve(int extraPtCount) {
    if (extraPtCount <= 0 || extraPtCount > (Integer.MAX_VALUE - data.coords) / 2) return;
    PathData d = edit();
    d.reserve(d.size + extraPtCount, d.coords + 2 * extraPtCount, d.conics);
  }

  public boolean isEmpty() { return data.size == 0; }
  public int getGenerationId() { return data.id(); }
  public PathIterator getPathIterator() { return new PathIterator(this); }
  public FillType getFillType() { return fill; }
  public void setFillType(FillType type) {
    if (fill == type) return;
    fill = Objects.requireNonNull(type);
    area = null;
    if (rendered != null) rendered.setWindingRule(rule());
  }
  public boolean isInverseFillType() {
    return fill == FillType.INVERSE_WINDING || fill == FillType.INVERSE_EVEN_ODD;
  }
  public void toggleInverseFillType() {
    fill = switch (fill) {
      case WINDING -> FillType.INVERSE_WINDING;
      case EVEN_ODD -> FillType.INVERSE_EVEN_ODD;
      case INVERSE_WINDING -> FillType.WINDING;
      case INVERSE_EVEN_ODD -> FillType.EVEN_ODD;
    };
  }

  // Drawing into an empty path starts at the origin. After close the next
  // drawing verb starts a new contour at the last move point.
  private PathData start() {
    if (isEmpty() || data.last() == VERB_CLOSE) moveTo(data.x(), data.y());
    return edit();
  }
  public void moveTo(float x, float y) {
    PathData d = edit();
    int i = d.last() == VERB_MOVE ? d.move : d.append(VERB_MOVE, 2);
    d.points[i] = x;
    d.points[i + 1] = y;
  }
  public void rMoveTo(float dx, float dy) {
    moveTo(data.x() + dx, data.y() + dy);
  }
  public void lineTo(float x, float y) {
    PathData d = start();
    int i = d.append(VERB_LINE, 2);
    d.points[i] = x;
    d.points[i + 1] = y;
  }
  public void rLineTo(float dx, float dy) {
    lineTo(data.x() + dx, data.y() + dy);
  }
  public void quadTo(float x1, float y1, float x2, float y2) {
    quadratic(x1, y1, x2, y2, 1);
  }
  public void rQuadTo(float dx1, float dy1, float dx2, float dy2) {
    float x = data.x(), y = data.y();
    quadTo(x + dx1, y + dy1, x + dx2, y + dy2);
  }
  public void conicTo(float x1, float y1, float x2, float y2, float weight) {
    if (!(weight > 0)) lineTo(x2, y2);
    else if (!Float.isFinite(weight)) {
      lineTo(x1, y1);
      lineTo(x2, y2);
    } else quadratic(x1, y1, x2, y2, weight);
  }
  private void quadratic(float x1, float y1, float x2, float y2, float weight) {
    PathData d = start();
    int i = d.append(weight == 1 ? VERB_QUAD : VERB_CONIC, 4);
    if (weight != 1) d.weights[d.conics++] = weight;
    d.points[i] = x1;
    d.points[i + 1] = y1;
    d.points[i + 2] = x2;
    d.points[i + 3] = y2;
  }
  public void rConicTo(float dx1, float dy1, float dx2, float dy2, float weight) {
    float x = data.x(), y = data.y();
    conicTo(x + dx1, y + dy1, x + dx2, y + dy2, weight);
  }
  public void cubicTo(float x1, float y1, float x2, float y2, float x3, float y3) {
    PathData d = start();
    int i = d.append(VERB_CUBIC, 6);
    d.points[i] = x1;
    d.points[i + 1] = y1;
    d.points[i + 2] = x2;
    d.points[i + 3] = y2;
    d.points[i + 4] = x3;
    d.points[i + 5] = y3;
  }
  public void rCubicTo(float dx1, float dy1, float dx2, float dy2, float dx3, float dy3) {
    float x = data.x(), y = data.y();
    cubicTo(x + dx1, y + dy1, x + dx2, y + dy2, x + dx3, y + dy3);
  }
  public void setLastPoint(float dx, float dy) {
    if (isEmpty()) moveTo(dx, dy);
    else {
      PathData d = edit();
      d.points[d.coords - 2] = dx;
      d.points[d.coords - 1] = dy;
    }
  }
  public void close() {
    if (!isEmpty() && data.last() != VERB_CLOSE) edit().append(VERB_CLOSE, 0);
  }

  public void addRect(float left, float top, float right, float bottom, Direction dir) {
    moveTo(left, top);
    if (Objects.requireNonNull(dir) == Direction.CW) {
      lineTo(right, top);
      lineTo(right, bottom);
      lineTo(left, bottom);
    } else {
      lineTo(left, bottom);
      lineTo(right, bottom);
      lineTo(right, top);
    }
    close();
  }
  public void addRect(RectF rect, Direction dir) {
    addRect(rect.left, rect.top, rect.right, rect.bottom, dir);
  }

  private static final float QUARTER_TURN = 0.70710677f;
  public void addOval(float left, float top, float right, float bottom, Direction dir) {
    oval(left, top, right, bottom, Objects.requireNonNull(dir), 0);
  }
  private void oval(float l, float t, float r, float b, Direction dir, int quarter) {
    float x = (l + r) * .5f, y = (t + b) * .5f;
    int step = dir == Direction.CW ? 1 : -1;
    float px = x, py = y;
    for (int i = 0; i <= 4; i++, quarter += step) {
      float nx = switch (quarter & 3) { case 0 -> r; case 2 -> l; default -> x; };
      float ny = switch (quarter & 3) { case 1 -> b; case 3 -> t; default -> y; };
      if (i == 0) moveTo(nx, ny);
      else if ((quarter & 1) == 0) quadratic(nx, py, nx, ny, QUARTER_TURN);
      else quadratic(px, ny, nx, ny, QUARTER_TURN);
      px = nx;
      py = ny;
    }
    close();
  }
  public void addOval(RectF oval, Direction dir) {
    addOval(oval.left, oval.top, oval.right, oval.bottom, dir);
  }
  public void addCircle(float x, float y, float radius, Direction dir) {
    if (radius > 0) addOval(x - radius, y - radius, x + radius, y + radius, dir);
  }

  public void addRoundRect(RectF rect, float rx, float ry, Direction dir) {
    addRoundRect(rect.left, rect.top, rect.right, rect.bottom, rx, ry, dir);
  }
  public void addRoundRect(float left, float top, float right, float bottom, float rx, float ry, Direction dir) {
    if (rx < 0 || ry < 0) return;
    if (right < left) { float swap = left; left = right; right = swap; }
    if (bottom < top) { float swap = top; top = bottom; bottom = swap; }
    if (!(rx > 0 && ry > 0) || !Float.isFinite(rx) || !Float.isFinite(ry)) rx = ry = 0;
    else {
      float scale = Math.min(1, Math.min((right - left) / (2 * rx), (bottom - top) / (2 * ry)));
      rx *= scale;
      ry *= scale;
    }
    rounded(left, top, right, bottom, rx, ry, rx, ry, rx, ry, rx, ry, dir);
  }
  public void addRoundRect(RectF rect, float[] radii, Direction dir) {
    addRoundRect(rect.left, rect.top, rect.right, rect.bottom, radii, dir);
  }
  public void addRoundRect(float left, float top, float right, float bottom, float[] radii, Direction dir) {
    if (radii.length < 8) throw new ArrayIndexOutOfBoundsException("radii[] needs 8 values");
    if (right < left) { float swap = left; left = right; right = swap; }
    if (bottom < top) { float swap = top; top = bottom; bottom = swap; }
    float[] r = Arrays.copyOf(radii, 8);
    for (float radius : r) {
      if (!Float.isFinite(radius)) {
        addRoundRect(left, top, right, bottom, 0, 0, dir);
        return;
      }
    }
    for (int i = 0; i < 8; i += 2) {
      if (r[i] <= 0 || r[i + 1] <= 0)
        r[i] = r[i + 1] = 0;
    }
    double w = (double) right - left, h = (double) bottom - top;
    double scale = Math.min(Math.min(fit(w, r[0], r[2]), fit(h, r[3], r[5])),
                            Math.min(fit(w, r[4], r[6]), fit(h, r[7], r[1])));
    fitSide(r, 0, 2, w, scale);
    fitSide(r, 3, 5, h, scale);
    fitSide(r, 4, 6, w, scale);
    fitSide(r, 7, 1, h, scale);
    for (int i = 0; i < 8; i += 2) if (r[i] == 0 || r[i + 1] == 0) r[i] = r[i + 1] = 0;
    rounded(left, top, right, bottom, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], dir);
  }
  private static double fit(double side, double a, double b) {
    return a + b > side ? side / (a + b) : 1;
  }
  private static void fitSide(float[] radii, int i, int j, double side, double scale) {
    int big = radii[i] > radii[j] ? i : j;
    int small = big == i ? j : i;
    if (radii[small] + radii[big] == radii[big]) radii[small] = 0;
    if (scale >= 1) return;
    radii[small] *= scale;
    radii[big] *= scale;
    // Float rounding can put an edge just past its end and reverse the tangent.
    if (radii[small] + radii[big] > side) {
      radii[big] = (float) (side - radii[small]);
      while (radii[small] + radii[big] > side) radii[big] = Math.nextDown(radii[big]);
    }
  }
  private void rounded(float l, float t, float r, float b, float ax, float ay, float bx, float by,
                       float cx, float cy, float dx, float dy, Direction dir) {
    boolean cw = Objects.requireNonNull(dir) == Direction.CW;
    // Skia's rounded contours start on the left edge at indices 6 and 7.
    if (!(r > l && b > t) || (ax == 0 && bx == 0 && cx == 0 && dx == 0)) {
      if (cw) {
        moveTo(l, b);
        lineTo(l, t);
        lineTo(r, t);
        lineTo(r, b);
        close();
      } else addRect(l, t, r, b, dir);
    } else if (ax == bx && ax == cx && ax == dx && ay == by && ay == cy && ay == dy &&
               ax >= (r - l) / 2 && ay >= (b - t) / 2) {
      oval(l, t, r, b, dir, 2);
    } else if (cw) {
      moveTo(l, b - dy);
      lineTo(l, t + ay);
      quadratic(l, t, l + ax, t, QUARTER_TURN);
      lineTo(r - bx, t);
      quadratic(r, t, r, t + by, QUARTER_TURN);
      lineTo(r, b - cy);
      quadratic(r, b, r - cx, b, QUARTER_TURN);
      lineTo(l + dx, b);
      quadratic(l, b, l, b - dy, QUARTER_TURN);
      close();
    } else {
      moveTo(l, t + ay);
      lineTo(l, b - dy);
      quadratic(l, b, l + dx, b, QUARTER_TURN);
      lineTo(r - cx, b);
      quadratic(r, b, r, b - cy, QUARTER_TURN);
      lineTo(r, t + by);
      quadratic(r, t, r - bx, t, QUARTER_TURN);
      lineTo(l + ax, t);
      quadratic(l, t, l, t + ay, QUARTER_TURN);
      close();
    }
  }

  public void addArc(RectF oval, float startAngle, float sweepAngle) {
    addArc(oval.left, oval.top, oval.right, oval.bottom, startAngle, sweepAngle);
  }
  public void addArc(float l, float t, float r, float b, float startAngle, float sweepAngle) {
    if (!(r > l && b > t) || sweepAngle == 0) return;
    float turns = startAngle % 360 / 90;
    int quarter = Math.round(turns);
    if (Math.abs(sweepAngle) >= 360 && Math.abs(turns - quarter) < 1f / 4096)
      oval(l, t, r, b, sweepAngle > 0 ? Direction.CW : Direction.CCW, quarter);
    else arcTo(l, t, r, b, startAngle, sweepAngle, true);
  }
  public void arcTo(RectF oval, float startAngle, float sweepAngle) {
    arcTo(oval, startAngle, sweepAngle, false);
  }
  public void arcTo(RectF oval, float startAngle, float sweepAngle, boolean forceMoveTo) {
    arcTo(oval.left, oval.top, oval.right, oval.bottom, startAngle, sweepAngle, forceMoveTo);
  }
  public void arcTo(float l, float t, float r, float b, float startAngle, float sweepAngle, boolean forceMoveTo) {
    if (r < l || b < t || !Float.isFinite(startAngle) || !Float.isFinite(sweepAngle)) return;
    float x = (l + r) / 2, y = (t + b) / 2, rx = (r - l) / 2, ry = (b - t) / 2;
    float radians = (float) (Math.PI / 180);
    float angle = (startAngle % 360) * radians;
    float u = snap(Math.cos(angle)), v = snap(Math.sin(angle));
    float ax = rx * u, ay = ry * v;
    float bx = -rx * v, by = ry * u;
    float sx = x + ax, sy = y + ay;
    if (forceMoveTo || isEmpty()) moveTo(sx, sy);
    else if (Math.abs(data.x() - sx) > 1f / 4096 || Math.abs(data.y() - sy) > 1f / 4096) lineTo(sx, sy);
    if (rx == 0 && ry == 0) return;

    // The transformed axes are the endpoints of a quarter-turn. Rotating
    // them by a right angle needs no additional trigonometry.
    if (sweepAngle < 0) {
      bx = -bx;
      by = -by;
    }
    float end = (startAngle % 360 + sweepAngle) * radians;
    float ex = snap(Math.cos(end)), ey = snap(Math.sin(end));
    float cosine = u * ex + v * ey, sine = u * ey - v * ex;
    if (sweepAngle < 0) sine = -sine;
    float remaining = Math.abs(sweepAngle % 360);
    while (remaining >= 90) {
      quadratic(x + (ax + bx), y + (ay + by), x + bx, y + by, QUARTER_TURN);
      float fx = ax, fy = ay;
      ax = bx;
      ay = by;
      bx = -fx;
      by = -fy;
      float old = cosine;
      cosine = sine;
      sine = -old;
      remaining -= 90;
    }
    if (remaining > 0 && cosine < 1) {
      float weight = (float) Math.sqrt((1 + cosine) * .5f);
      float sum = 1 + cosine;
      double scale = (1f / weight) / Math.sqrt((double) sum * sum + (double) sine * sine);
      float tx = (float) (sum * scale), ty = (float) (sine * scale);
      conicTo(x + (ax * tx + bx * ty), y + (ay * tx + by * ty),
              x + (ax * cosine + bx * sine), y + (ay * cosine + by * sine), weight);
    }
  }
  private static float snap(double v) {
    return Math.abs(v) < 1f / 65536 ? 0 : (float) v;
  }

  public void addPath(Path src) {
    edit().add(src.data);
  }
  public void addPath(Path src, float dx, float dy) {
    int start = data.coords;
    addPath(src);
    translate(start, dx, dy);
  }
  public void addPath(Path src, Matrix matrix) {
    AffineTransform transform = matrix.transform();
    int start = data.coords;
    addPath(src);
    transform.transform(data.points, start, data.points, start, (data.coords - start) / 2);
  }
  public void transform(Matrix matrix) {
    transform(matrix, this);
  }
  public void transform(Matrix matrix, Path dst) {
    AffineTransform transform = matrix.transform();
    if (dst == null) dst = this;
    if (dst != this) dst.set(this);
    if (!transform.isIdentity()) {
      PathData d = dst.edit();
      transform.transform(d.points, 0, d.points, 0, d.coords / 2);
    }
  }
  public void offset(float dx, float dy, Path dst) {
    if (dst == null) dst = this;
    if (dst != this) dst.set(this);
    dst.offset(dx, dy);
  }
  public void offset(float dx, float dy) {
    if (dx != 0 || dy != 0) {
      edit();
      translate(0, dx, dy);
    }
  }
  private void translate(int start, float dx, float dy) {
    for (int i = start; i < data.coords; i += 2) {
      data.points[i] += dx;
      data.points[i + 1] += dy;
    }
  }

  public void computeBounds(RectF bounds, boolean exact) {
    computeBounds(bounds);
  }
  public void computeBounds(RectF bounds) {
    int n = data.coords;
    if (n == 0) {
      bounds.set(0, 0, 0, 0);
      return;
    }
    float[] p = data.points;
    float l = p[0], t = p[1], r = l, b = t;
    for (int i = 2; i < n; i += 2) {
      l = Math.min(l, p[i]);
      t = Math.min(t, p[i + 1]);
      r = Math.max(r, p[i]);
      b = Math.max(b, p[i + 1]);
    }
    if (Float.isFinite(l) && Float.isFinite(t) && Float.isFinite(r) && Float.isFinite(b))
      bounds.set(l, t, r, b);
    else bounds.set(0, 0, 0, 0);
  }
  public boolean isRect(RectF rect) {
    if (!PathGeometry.isRect(data)) return false;
    if (rect != null) computeBounds(rect);
    return true;
  }
  public boolean isConvex() {
    return PathGeometry.isConvex(data);
  }
  public boolean op(Path path, Op op) {
    return op(this, path, op);
  }
  public boolean op(Path path1, Path path2, Op op) {
    return PathGeometry.combine(path1, path2, op, this);
  }
  public float[] approximate(float acceptableError) {
    if (acceptableError < 0) throw new IllegalArgumentException("negative approximation error");
    return PathGeometry.approximate(data, acceptableError);
  }
  public boolean isInterpolatable(Path otherPath) {
    PathData a = data, b = otherPath.data;
    return a == b || (a.size == b.size && a.conics == b.conics &&
        Arrays.equals(a.verbs, 0, a.size, b.verbs, 0, b.size) &&
        Arrays.equals(a.weights, 0, a.conics, b.weights, 0, b.conics));
  }
  public boolean interpolate(Path otherPath, float t, Path interpolatedPath) {
    if (!isInterpolatable(otherPath)) return false;
    PathData a = data, b = otherPath.data;
    // Android's native Path.cpp forwards t as the weight of the first
    // path to SkPathRef::interpolate.
    if (t == 0 || t == 1) {
      interpolatedPath.set(t == 1 ? this : otherPath);
    } else {
      PathData result = new PathData(a);
      for (int i = 0; i < a.coords; i++) result.points[i] = a.points[i] * t + b.points[i] * (1 - t);
      interpolatedPath.area = null;
      interpolatedPath.data = result;
      interpolatedPath.fill = fill;
      interpolatedPath.dirty = true;
    }
    return true;
  }
}
