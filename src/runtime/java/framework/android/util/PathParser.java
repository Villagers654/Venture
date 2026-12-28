package android.util;

import android.graphics.Path;
import java.util.Arrays;

// Shared reader for Android vector and animator pathData. Expand commands as
// we go, without splitting the string or building a node for every segment.
public final class PathParser {
  private final String text;
  private int index;

  private PathParser(String text) { this.text = text; }

  public static Path createPathFromPathData(String data) {
    if (data == null) throw new IllegalArgumentException("Path string can not be null.");
    Path out = new Path();
    draw(out, new PathParser(data), null);
    return out;
  }

  /** Parsed Android path commands. Command layout is immutable. Only the
   *  flat array of numeric parameters is copied or interpolated per frame. */
  public static class PathData {
    private char[] verbs;
    private int[] ends;
    private float[] points;

    public PathData() {
      verbs = new char[0];
      ends = new int[0];
      points = new float[0];
    }
    public PathData(PathData source) { setPathData(source); }
    public PathData(String data) {
      if (data == null) throw new IllegalArgumentException("Missing pathData");
      PathParser reader = new PathParser(data);
      char[] commands = new char[8];
      int[] offsets = new int[8];
      float[] values = new float[32];
      int count = 0, size = 0;
      for (;;) {
        char verb = reader.next();
        if (reader.index == data.length()) break;
        int stride = switch (Character.toUpperCase(verb)) {
          case 'Z' -> 0;
          case 'H', 'V' -> 1;
          case 'M', 'L', 'T' -> 2;
          case 'Q', 'S' -> 4;
          case 'C' -> 6;
          case 'A' -> 7;
          default -> throw reader.invalid();
        };
        ++reader.index;
        int begin = size;
        while (!letter(reader.next()) && reader.index < data.length()) {
          if (size == values.length) values = Arrays.copyOf(values, size * 2);
          values[size++] = reader.number();
        }
        if (stride == 0 ? size != begin : (size - begin) % stride != 0) throw reader.invalid();
        if (count == commands.length) {
          commands = Arrays.copyOf(commands, count * 2);
          offsets = Arrays.copyOf(offsets, count * 2);
        }
        commands[count] = verb;
        offsets[count++] = size;
      }
      if (count == 0) throw reader.invalid();
      verbs = Arrays.copyOf(commands, count);
      ends = Arrays.copyOf(offsets, count);
      points = Arrays.copyOf(values, size);
    }
    private void layout(PathData source) {
      verbs = source.verbs;
      ends = source.ends;
      if (points == null || points.length != source.points.length) points = new float[source.points.length];
    }
    public void setPathData(PathData source) {
      if (source == this) return;
      layout(source);
      System.arraycopy(source.points, 0, points, 0, points.length);
    }
  }

  public static boolean canMorph(PathData a, PathData b) {
    return Arrays.equals(a.verbs, b.verbs) && Arrays.equals(a.ends, b.ends);
  }
  public static boolean interpolatePathData(PathData out, PathData from, PathData to, float fraction) {
    if (!canMorph(from, to)) return false;
    out.layout(from);
    for (int i = 0; i < out.points.length; ++i)
      out.points[i] = (1 - fraction) * from.points[i] + fraction * to.points[i];
    return true;
  }
  public static void createPathFromPathData(Path out, PathData data) {
    var fill = out.getFillType();
    out.rewind();
    out.setFillType(fill);
    draw(out, null, data);
  }

  private IllegalArgumentException invalid() {
    return new IllegalArgumentException("Invalid pathData at position " + index);
  }

  private char peek() { return index < text.length() ? text.charAt(index) : 0; }

  private char next() {
    char c = peek();
    while (c == ',' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      index++;
      c = peek();
    }
    return c;
  }

  private static boolean letter(char c) { return c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z'; }
  private static boolean digit(char c) { return c >= '0' && c <= '9'; }

  // A second dot or a sign outside an exponent starts a new number, so
  // "M.2.4L1e-3-1" needs no whitespace. Common decimals use one rounded
  // division of two exactly representable integers.
  private float number() {
    char c = next();
    int start = index;
    if (c == '+' || c == '-') index++;
    int decimal = -1, value = 0, digits = 0;
    for (;;) {
      char v = peek();
      if (digit(v)) {
        if (++digits <= 7) value = 10 * value + (v - '0');
      } else if (v == '.' && decimal == -1) decimal = digits;
      else break;
      index++;
    }
    if (digits == 0) throw invalid();
    char exponent = peek();
    if (exponent == 'e' || exponent == 'E') {
      index++;
      if (peek() == '-' || peek() == '+') index++;
      if (!digit(peek())) throw invalid();
      do index++; while (digit(peek()));
    } else if (digits <= 7) {
      float result = decimal < 0 ? value : value / POWERS[digits - decimal];
      return c == '-' ? -result : result;
    }
    float result = Float.parseFloat(text.substring(start, index));
    if (!Float.isFinite(result)) throw invalid();
    return result;
  }
  private static final float[] POWERS = {1, 10, 100, 1000, 10000, 100000, 1000000, 10000000};

  private static float number(PathParser parser, PathData data, int index) {
    return data == null ? parser.number() : data.points[index];
  }

  // Static XML paths still stream directly from the string. A morph reuses
  // exactly the same command expansion without reparsing or allocating.
  private static void draw(Path path, PathParser parser, PathData data) {
    float x = 0, y = 0, startX = 0, startY = 0, cx = 0, cy = 0;
    int verb = 0, index = 0, end = 0;
    char command = 0, last = 0;
    while (true) {
      if (data != null) {
        if (index == end) {
          if (verb == data.verbs.length) return;
          command = data.verbs[verb];
          end = data.ends[verb++];
          if (index == end && Character.toUpperCase(command) != 'Z') {
            last = Character.toUpperCase(command);
            continue;
          }
        }
      } else {
        char c = parser.next();
        if (parser.index == parser.text.length()) {
          if (last == 0) throw parser.invalid();
          return;
        }
        if (letter(c)) {
          command = c;
          parser.index++;
          // Some framework vectors have an empty 'c' before a move.
          char kind = Character.toUpperCase(c);
          if (kind != 'Z' && (letter(parser.next()) || parser.index == parser.text.length())) {
            if ("MLHVQTCSA".indexOf(kind) < 0) throw parser.invalid();
            last = kind;
            continue;
          }
        }
      }
      boolean relative = command >= 'a';
      float dx = relative ? x : 0, dy = relative ? y : 0;
      char kind = Character.toUpperCase(command);
      switch (kind) {
        case 'M' -> {
          x = startX = dx + number(parser, data, index++);
          y = startY = dy + number(parser, data, index++);
          path.moveTo(x, y);
          command = relative ? 'l' : 'L';
        }
        case 'L', 'H', 'V' -> {
          if (kind != 'V') x = dx + number(parser, data, index++);
          if (kind != 'H') y = dy + number(parser, data, index++);
          path.lineTo(x, y);
        }
        case 'Q', 'T' -> {
          if (kind == 'Q') {
            cx = dx + number(parser, data, index++);
            cy = dy + number(parser, data, index++);
          } else if (last == 'Q' || last == 'T') {
            cx = 2 * x - cx;
            cy = 2 * y - cy;
          } else {
            cx = x;
            cy = y;
          }
          x = dx + number(parser, data, index++);
          y = dy + number(parser, data, index++);
          path.quadTo(cx, cy, x, y);
        }
        case 'C', 'S' -> {
          float ax = x, ay = y;
          if (kind == 'C') {
            ax = dx + number(parser, data, index++);
            ay = dy + number(parser, data, index++);
          } else if (last == 'C' || last == 'S') {
            ax = 2 * x - cx;
            ay = 2 * y - cy;
          }
          cx = dx + number(parser, data, index++);
          cy = dy + number(parser, data, index++);
          x = dx + number(parser, data, index++);
          y = dy + number(parser, data, index++);
          path.cubicTo(ax, ay, cx, cy, x, y);
        }
        case 'A' -> {
          float rx = number(parser, data, index++), ry = number(parser, data, index++), angle = number(parser, data, index++);
          boolean large = number(parser, data, index++) != 0, sweep = number(parser, data, index++) != 0;
          float endX = dx + number(parser, data, index++), endY = dy + number(parser, data, index++);
          arc(path, x, y, rx, ry, angle, large, sweep, endX, endY);
          x = endX;
          y = endY;
        }
        case 'Z' -> {
          path.close();
          x = startX;
          y = startY;
          path.moveTo(x, y);
          command = 0;
        }
        default -> throw parser.invalid();
      }
      last = kind;
    }
  }

  // W3C SVG endpoint-to-center conversion. In the unit circle the center
  // lies on the chord's perpendicular bisector. Split the sweep at most
  // every 120 degrees as Skia does, keeping each piece an exact conic.
  private static void arc(Path p, float x, float y, float rx, float ry, float angle,
                          boolean large, boolean sweep, float endX, float endY) {
    if (rx == 0 || ry == 0 || x == endX && y == endY) {
      p.lineTo(endX, endY);
      return;
    }
    rx = Math.abs(rx);
    ry = Math.abs(ry);
    float radians = angle * ((float) Math.PI / 180);
    float c = snap(Math.cos(radians)), s = snap(Math.sin(radians));
    float dx = (x - endX) * .5f, dy = (y - endY) * .5f;
    float a = dx * c + dy * s, b = dy * c - dx * s;
    float scale = a * a / (rx * rx) + b * b / (ry * ry);
    if (scale > 1) {
      float factor = (float) Math.sqrt(scale);
      rx *= factor;
      ry *= factor;
    }
    float u = 1 / rx, v = 1 / ry;
    float x0 = x * (c * u) + y * (s * u), y0 = y * (c * v) - x * (s * v);
    float x1 = endX * (c * u) + endY * (s * u), y1 = endY * (c * v) - endX * (s * v);
    float h = x1 - x0, k = y1 - y0;
    float offset = (float) Math.sqrt(Math.max(0, 1 / (h * h + k * k) - .25f));
    if (sweep == large) offset = -offset;
    float mx = (x0 + x1) * .5f - k * offset, my = (y0 + y1) * .5f + h * offset;
    float t = (float) Math.atan2(y0 - my, x0 - mx);
    float delta = (float) Math.atan2(y1 - my, x1 - mx) - t;
    if (sweep && delta < 0) delta += 2 * (float) Math.PI;
    if (!sweep && delta > 0) delta -= 2 * (float) Math.PI;
    if (!(Math.abs(delta) >= Math.PI * 1e-6)) {
      p.lineTo(endX, endY);
      return;
    }
    int pieces = (int) Math.ceil(Math.abs(delta) / (2 * (float) Math.PI / 3));
    float step = delta / pieces, tangent = (float) Math.tan(step * .5f);
    float weight = (float) Math.sqrt(.5f + .5f * (float) Math.cos(step));
    boolean align = Math.abs(Math.abs(step) - Math.PI / 2) < 1.0 / 4096 &&
        rx == Math.rint(rx) && ry == Math.rint(ry) && endX == Math.rint(endX) && endY == Math.rint(endY);
    for (int i = 1; i <= pieces; i++) {
      t += step;
      float cos = snap(Math.cos(t)), sin = snap(Math.sin(t));
      float e = mx + cos, f = my + sin;
      float g = e + tangent * sin, j = f - tangent * cos;
      float cx = (c * rx) * g - (s * ry) * j, cy = (s * rx) * g + (c * ry) * j;
      float px = (c * rx) * e - (s * ry) * f, py = (s * rx) * e + (c * ry) * f;
      if (align) {
        cx = Math.round(cx);
        cy = Math.round(cy);
        px = Math.round(px);
        py = Math.round(py);
      }
      p.conicTo(cx, cy, i == pieces ? endX : px, i == pieces ? endY : py, weight);
    }
  }

  private static float snap(double x) { return Math.abs(x) <= 1.0 / 65536 ? 0 : (float) x; }
}
