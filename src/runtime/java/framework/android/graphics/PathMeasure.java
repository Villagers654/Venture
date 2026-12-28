package android.graphics;

import java.util.Arrays;
import java.util.Objects;

import static android.graphics.PathIterator.*;

// AOSP PathMeasure and Skia SkContourMeasure. Keep a table of distances
// along the current contour. Only arc length is approximated. A lookup
// interpolates the original parameter and samples the curve itself.
public class PathMeasure {
  public static final int POSITION_MATRIX_FLAG = 1, TANGENT_MATRIX_FLAG = 2;

  private PathIterator source;
  private boolean forceClosed, closed;
  private int count, steps;
  private float length;
  // A curve uses the same eight-float record as PathIterator.next().
  private byte[] verbs = new byte[4];
  private float[] points = new float[32];
  private float[] distances = new float[16], parameters = new float[16];
  private int[] records = new int[16];
  private final float[] scratch = new float[8];

  public PathMeasure() {}
  public PathMeasure(Path path, boolean forceClosed) {
    setPath(path, forceClosed);
  }
  public void setPath(Path path, boolean forceClosed) {
    this.forceClosed = forceClosed;
    source = path == null || !path.data().finite() ? null : new PathIterator(path.data().share());
    nextContour();
  }
  public float getLength() { return length; }
  public boolean isClosed() { return closed; }

  public boolean nextContour() {
    do {
      length = 0;
      count = steps = 0;
      closed = false;
      if (source == null || !source.hasNext()) return false;
      source.next(scratch, 0);
      float startX = scratch[0], startY = scratch[1];
      float x = startX, y = startY;
      closed = forceClosed;
      while (source.hasNext() && source.peek() != VERB_MOVE) {
        int kind = source.next(scratch, 0);
        if (kind == VERB_CLOSE) {
          closed = true;
          break;
        }
        int end = kind == VERB_LINE ? 2 : kind == VERB_CUBIC ? 6 : 4;
        x = scratch[end];
        y = scratch[end + 1];
        measure(kind);
      }
      if (closed && (x != startX || y != startY)) {
        scratch[0] = x;
        scratch[1] = y;
        scratch[2] = startX;
        scratch[3] = startY;
        measure(VERB_LINE);
      }
    } while (steps == 0 || !Float.isFinite(length));
    return true;
  }

  private void measure(int kind) {
    float[] s = scratch;
    int before = steps;
    switch (kind) {
      case VERB_LINE -> step(s[0], s[1], s[2], s[3], 1);
      case VERB_QUAD -> quad(s[0], s[1], s[2], s[3], s[4], s[5], 0, 1, 0);
      case VERB_CONIC -> conic(s[0], s[1], s[4], s[5], 0, 1, 0);
      case VERB_CUBIC -> cubic(s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7], 0, 1, 0);
    }
    if (steps == before) return;
    if (count == verbs.length) {
      verbs = Arrays.copyOf(verbs, count * 2);
      points = Arrays.copyOf(points, count * 16);
    }
    System.arraycopy(s, 0, points, count * 8, 8);
    verbs[count++] = (byte) kind;
  }

  private void step(float x, float y, float u, float v, float t) {
    float dx = x - u, dy = y - v;
    float square = dx * dx + dy * dy;
    float next = length + (float) (Float.isFinite(square) ? Math.sqrt(square) : Math.hypot(dx, dy));
    // Skip zero-length pieces and lengths that cannot advance a float.
    if (!(next > length)) return;
    if (steps == distances.length) {
      distances = Arrays.copyOf(distances, steps * 2);
      parameters = Arrays.copyOf(parameters, steps * 2);
      records = Arrays.copyOf(records, steps * 2);
    }
    distances[steps] = length = next;
    parameters[steps] = t;
    records[steps++] = count;
  }

  // Match Skia's half-unit tolerance and eight subdivisions per branch.
  private static boolean bent(float dx, float dy) {
    return Math.abs(dx) > .5f || Math.abs(dy) > .5f;
  }
  private static float half(float a, float b) {
    return a + (b - a) * .5f;
  }
  private void quad(float x, float y, float a, float b, float u, float v,
                    float from, float to, int depth) {
    if (depth == 8 || !bent(.5f * a - .25f * (x + u), .5f * b - .25f * (y + v))) {
      step(x, y, u, v, to);
      return;
    }
    float ax = half(x, a), ay = half(y, b), bx = half(a, u), by = half(b, v);
    float mx = half(ax, bx), my = half(ay, by), mid = (from + to) / 2;
    quad(x, y, ax, ay, mx, my, from, mid, depth + 1);
    quad(mx, my, bx, by, u, v, mid, to, depth + 1);
  }

  private void conic(float x, float y, float u, float v, float from, float to, int depth) {
    float mid = (from + to) / 2;
    float mx = PathGeometry.at(VERB_CONIC, scratch, 0, mid);
    float my = PathGeometry.at(VERB_CONIC, scratch, 1, mid);
    if (depth == 8 || !bent(mx - (x + u) / 2, my - (y + v) / 2)) {
      step(x, y, u, v, to);
      return;
    }
    conic(x, y, mx, my, from, mid, depth + 1);
    conic(mx, my, u, v, mid, to, depth + 1);
  }

  private void cubic(float x, float y, float ax, float ay, float bx, float by, float u, float v,
                     float from, float to, int depth) {
    float dx = (u - x) * (1f / 3), dy = (v - y) * (1f / 3);
    if (depth == 8 || !(bent(x + dx - ax, y + dy - ay) || bent(x + 2 * dx - bx, y + 2 * dy - by))) {
      step(x, y, u, v, to);
      return;
    }
    float cx = half(ax, bx), cy = half(ay, by);
    ax = half(x, ax);
    ay = half(y, ay);
    bx = half(bx, u);
    by = half(by, v);
    float lx = half(ax, cx), ly = half(ay, cy);
    float rx = half(cx, bx), ry = half(cy, by);
    float mx = half(lx, rx), my = half(ly, ry), mid = (from + to) / 2;
    cubic(x, y, ax, ay, lx, ly, mx, my, from, mid, depth + 1);
    cubic(mx, my, rx, ry, bx, by, u, v, mid, to, depth + 1);
  }

  private int find(float distance) {
    int lo = 0, hi = steps - 1;
    while (lo < hi) {
      int mid = (lo + hi) >>> 1;
      if (distances[mid] < distance) lo = mid + 1;
      else hi = mid;
    }
    return lo;
  }
  private float parameter(int i, float distance) {
    float start = i == 0 ? 0 : distances[i - 1];
    float t = i > 0 && records[i - 1] == records[i] ? parameters[i - 1] : 0;
    return t + (parameters[i] - t) * (distance - start) / (distances[i] - start);
  }

  private float coordinate(int kind, int i, float t) {
    if (t == 0) return points[i];
    if (t == 1) return points[i + (kind == VERB_CUBIC ? 6 : kind == VERB_LINE ? 2 : 4)];
    return PathGeometry.at(kind, points, i, t);
  }
  // Constant factors cancel on normalization. For cubics this is one
  // third of the derivative, also used when trimming a cubic.
  private float slope(int kind, int i, float t) {
    float a = points[i], b = points[i + 2];
    if (kind == VERB_LINE) return b - a;
    float c = points[i + 4];
    if (kind == VERB_QUAD) return (1 - t) * (b - a) + t * (c - b);
    if (kind == VERB_CONIC) {
      float w = points[(i & ~1) + 6];
      float start = w * (b - a);
      return (((w - 1) * (c - a)) * t + (c - a - 2 * start)) * t + start;
    }
    float d = points[i + 6], u = 1 - t;
    return u * u * (b - a) + 2 * t * u * (c - b) + t * t * (d - c);
  }

  public boolean getPosTan(float distance, float[] pos, float[] tan) {
    if ((pos != null && pos.length < 2) || (tan != null && tan.length < 2))
      throw new ArrayIndexOutOfBoundsException();
    if (steps == 0 || Float.isNaN(distance)) return false;
    distance = Math.max(0, Math.min(distance, length));
    int index = find(distance), record = records[index], i = record * 8, kind = verbs[record];
    float t = parameter(index, distance);
    if (pos != null) {
      pos[0] = coordinate(kind, i, t);
      pos[1] = coordinate(kind, i + 1, t);
    }
    if (tan != null) {
      float dx = slope(kind, i, t), dy = slope(kind, i + 1, t);
      if (dx == 0 && dy == 0 && (t == 0 || t == 1)) {
        int last = kind == VERB_CUBIC ? 6 : 4;
        int a = t == 0 ? 0 : last;
        int step = t == 0 ? 2 : -2;
        for (int b = a + step; b >= 0 && b <= last; b += step) {
          dx = points[i + Math.max(a, b)] - points[i + Math.min(a, b)];
          dy = points[i + Math.max(a, b) + 1] - points[i + Math.min(a, b) + 1];
          if (dx != 0 || dy != 0) break;
        }
      }
      double norm = Math.sqrt((double) dx * dx + (double) dy * dy);
      tan[0] = norm > 0 ? (float) (dx / norm) : 0;
      tan[1] = norm > 0 ? (float) (dy / norm) : 0;
    }
    return true;
  }

  private final float[] position = new float[2], tangent = new float[2];

  public boolean getMatrix(float distance, Matrix matrix, int flags) {
    Objects.requireNonNull(matrix);
    boolean translate = (flags & POSITION_MATRIX_FLAG) != 0;
    boolean rotate = (flags & TANGENT_MATRIX_FLAG) != 0;
    if (!getPosTan(distance, translate ? position : null, rotate ? tangent : null)) return false;
    float x = rotate ? tangent[0] : 1, y = rotate ? tangent[1] : 0;
    matrix.transform().setTransform(x, y, -y, x, translate ? position[0] : 0, translate ? position[1] : 0);
    return true;
  }

  public boolean getSegment(float startD, float stopD, Path dst, boolean startWithMoveTo) {
    startD = Math.max(0, startD);
    stopD = Math.min(length, stopD);
    if (!(startD < stopD)) return false;
    int first = find(startD), last = find(stopD);
    float startT = parameter(first, startD), stopT = parameter(last, stopD);
    int begin = records[first], end = records[last];
    if (startWithMoveTo) {
      int kind = verbs[begin], i = begin * 8;
      dst.moveTo(coordinate(kind, i, startT), coordinate(kind, i + 1, startT));
    }
    for (int r = begin; r <= end; r++)
      append(dst, verbs[r], r * 8, r == begin ? startT : 0, r == end ? stopT : 1);
    return true;
  }

  private float control(int i, float t, float w, boolean left) {
    float v = points[i + 2] * w;
    return left ? points[i] + (v - points[i]) * t : v + (points[i + 4] - v) * t;
  }
  private float split(int i, float t, float w) {
    float l = control(i, t, w, true);
    return l + (control(i, t, w, false) - l) * t;
  }
  private void append(Path dst, int kind, int i, float a, float b) {
    if (a == b) {
      if (!dst.isEmpty()) dst.rLineTo(0, 0);
      return;
    }
    if (a == 0 && b == 1 && kind != VERB_LINE) {
      if (kind == VERB_CUBIC)
        dst.cubicTo(points[i + 2], points[i + 3], points[i + 4], points[i + 5], points[i + 6], points[i + 7]);
      else dst.conicTo(points[i + 2], points[i + 3], points[i + 4], points[i + 5],
                       kind == VERB_QUAD ? 1 : points[i + 6]);
      return;
    }
    float x = coordinate(kind, i, b), y = coordinate(kind, i + 1, b);
    if (kind == VERB_LINE) dst.lineTo(x, y);
    else if (kind == VERB_CUBIC) {
      float span = b - a;
      float x1 = coordinate(kind, i, a) + span * slope(kind, i, a);
      float y1 = coordinate(kind, i + 1, a) + span * slope(kind, i + 1, a);
      dst.cubicTo(x1, y1, x - span * slope(kind, i, b), y - span * slope(kind, i + 1, b), x, y);
    } else if (kind == VERB_CONIC && (a == 0 || b == 1)) {
      // At a single cut, split in homogeneous coordinates before projecting
      // the control point. Rounding a weight early can change subdivision.
      float t = a == 0 ? b : a, w = points[i + 6];
      float left = 1 + (w - 1) * t, right = w + (1 - w) * t;
      float z = left + (right - left) * t;
      float weight = a == 0 ? left : right;
      float cx = control(i, t, w, a == 0) / weight;
      float cy = control(i + 1, t, w, a == 0) / weight;
      if (a == 0) {
        x = split(i, t, w) / z;
        y = split(i + 1, t, w) / z;
      }
      dst.conicTo(cx, cy, x, y, weight / (float) Math.sqrt(z));
    } else {
      // Evaluate the quadratic blossom at (a,b) in homogeneous coordinates.
      // The endpoint weights are normalized back to one on the new conic.
      double w = kind == VERB_QUAD ? 1 : points[i + 6];
      double u = (1.0 - a) * (1.0 - b), v = w * (a * (1.0 - b) + b * (1.0 - a)), z = (double) a * b;
      double den = u + v + z;
      float cx = (float) ((u * points[i] + v * points[i + 2] + z * points[i + 4]) / den);
      float cy = (float) ((u * points[i + 1] + v * points[i + 3] + z * points[i + 5]) / den);
      if (kind == VERB_QUAD) dst.quadTo(cx, cy, x, y);
      else {
        double wa = 1 + 2 * (w - 1) * a * (1.0 - a), wb = 1 + 2 * (w - 1) * b * (1.0 - b);
        dst.conicTo(cx, cy, x, y, (float) (den / Math.sqrt(wa * wb)));
      }
    }
  }
}
