import android.graphics.Path;
import android.util.PathParser;
import android.util.PathParser.PathData;
import java.util.Arrays;
import java.util.Random;

/** Compare the retained command representation with the streaming vector reader. */
public final class PathMorphTest {
  private static int checks;

  private static void check(boolean value) {
    if (!value) throw new AssertionError("path morph check " + checks);
    ++checks;
  }

  private static void compare(Path actual, String text) {
    Path expected = PathParser.createPathFromPathData(text);
    var a = actual.getPathIterator();
    var b = expected.getPathIterator();
    float[] first = new float[8], second = new float[8];
    while (b.hasNext()) {
      check(a.next(first, 0) == b.next(second, 0));
      check(Arrays.equals(first, second));
    }
    check(!a.hasNext());
  }

  private static String shape(int[] from, int[] to, float t) {
    StringBuilder text = new StringBuilder("M");
    int i = 0;
    for (String segment : new String[]{"....", "h..", "V..", "q....", "t....",
        "C......", "s....", "A8 13 30 0 1 ..", "z", "m....", "l....", "Z"}) {
      for (char c : segment.toCharArray()) {
        if (c != '.') text.append(c);
        else {
          text.append(' ').append((1 - t) * from[i] + t * to[i]);
          ++i;
        }
      }
    }
    return text.toString();
  }

  public static void main(String[] args) {
    var random = new Random(5986);
    var drawing = new Path();
    drawing.setFillType(Path.FillType.EVEN_ODD);
    var result = new PathData();
    for (int i = 0; i < 128; ++i) {
      int[] from = random.ints(36, -80, 81).toArray();
      int[] to = random.ints(36, -80, 81).toArray();
      String first = shape(from, to, 0), last = shape(from, to, 1);
      var a = new PathData(first);
      var b = new PathData(last);
      check(PathParser.canMorph(a, b));
      for (int step = -4; step <= 36; ++step) {
        float t = step / 32f;
        check(PathParser.interpolatePathData(result, a, b, t));
        PathParser.createPathFromPathData(drawing, result);
        check(drawing.getFillType() == Path.FillType.EVEN_ODD);
        compare(drawing, shape(from, to, t));
      }
      var copy = new PathData(a);
      check(PathParser.interpolatePathData(a, a, b, .5f));
      PathParser.createPathFromPathData(drawing, a);
      compare(drawing, shape(from, to, .5f));
      PathParser.createPathFromPathData(drawing, copy);
      compare(drawing, first);
      result.setPathData(b);
      result.setPathData(result);
      check(!PathParser.interpolatePathData(result, a, new PathData("M0 0L3 2Z"), .5f));
      PathParser.createPathFromPathData(drawing, result);
      compare(drawing, last);
    }
    check(!PathParser.canMorph(new PathData("M1 2L3 4 5 6"), new PathData("M1 2L3 4L5 6")));
    check(!PathParser.canMorph(new PathData("M1 2L3 4"), new PathData("M1 2l3 4")));
    for (String text : new String[]{"M.2.4L1e-3-1", "M2 3cM4,7", "m1,2 3,4zm4 6v9"}) {
      PathParser.createPathFromPathData(drawing, new PathData(text));
      compare(drawing, text);
    }
    for (String text : new String[]{"M0", "M1 2X1 2", "M1 2Q3 4", "M3 4Z5 6", "M1e+ 2"}) {
      try {
        new PathData(text);
        throw new AssertionError("unexpected path " + text);
      } catch (IllegalArgumentException expected) { ++checks; }
    }
    System.out.println("CASES path morph " + checks);
  }
}
