import android.graphics.Path;
import android.graphics.Rect;
import android.graphics.Region;
import android.graphics.RegionIterator;
import android.os.Parcel;
import java.util.Random;
import java.util.concurrent.atomic.AtomicReference;

import static android.graphics.Region.Op.*;

public class RegionsTest {
  private static int checks;
  private static void check(boolean value) {
    if (!value) throw new AssertionError("region check " + checks);
    checks++;
  }

  private static void rectangles() {
    var r = new Region();
    var b = new Rect(1, 2, 3, 4);
    check(r.isEmpty() && !r.isRect() && !r.isComplex());
    check(!r.getBounds(b) && b.equals(new Rect()));
    check(r.set(new Region()) && r.isEmpty());
    check(!r.set(3, 4, 2, 10));
    check(!r.set(Integer.MIN_VALUE, 0, 0, 1));
    check(!r.set(0, 0, Integer.MAX_VALUE, 1));
    check(r.set(-3, -4, 9, 10));
    check(r.contains(-3, -4) && !r.contains(9, 0) && !r.contains(0, 10));
    check(!r.quickContains(0, 1, 0, 2) && r.quickReject(0, 1, 0, 2));
    check(r.quickContains(new Rect(0, 1, 1, 2)));
    check(r.quickReject(new Region(9, 0, 12, 13)));
    var copy = new Region(r);
    r.translate(Integer.MAX_VALUE, 0);
    check(r.isEmpty());
    copy.translate(3, 4, r);
    check(r.getBounds().equals(new Rect(0, 0, 12, 14)));
    check(copy.getBounds().equals(new Rect(-3, -4, 9, 10)));
    check(r.op(new Rect(0, 0, 9, 9), INTERSECT));
    check(r.op(3, 3, 6, 6, DIFFERENCE));
    check(r.isComplex() && !r.isRect() && !r.contains(3, 3) && r.contains(6, 3));
    check(!r.quickContains(0, 0, 1, 1) && !r.quickReject(new Rect(3, 3, 6, 6)));
    check(r.toString().equals("SkRegion((0,0,9,3)(0,3,3,6)(6,3,9,6)(0,6,9,9))"));
    var it = new RegionIterator(r);
    var frame = new Region(r);
    check(r.union(new Rect(3, 3, 6, 6)) && r.isRect());
    check(!r.op(r, XOR) && r.isEmpty());
    var rebuilt = new Region();
    int count = 0;
    while (it.next(b)) {
      check(rebuilt.union(b));
      ++count;
    }
    check(count == 4 && !it.next(b) && rebuilt.equals(frame) && rebuilt.hashCode() == frame.hashCode());
    var outline = frame.getBoundaryPath();
    check(rebuilt.setPath(outline, rebuilt) && rebuilt.equals(frame));
    check(!r.getBoundaryPath(outline) && outline.isEmpty());
    check(frame.getBoundaryPath(outline) && !outline.isEmpty());
    check(rebuilt.setPath(outline, new Region(-3, -3, 32, 32)) && rebuilt.equals(frame));
    check(rebuilt.op(new Rect(0, 0, 9, 9), frame, DIFFERENCE));
    check(rebuilt.equals(new Region(3, 3, 6, 6)));
    check(!rebuilt.op(frame, frame, REVERSE_DIFFERENCE));
    var shifted = new Region();
    frame.translate(-2, 4, shifted);
    check(shifted.contains(0, 5) && !shifted.contains(1, 7));
    shifted.translate(2, -4);
    check(frame.equals(shifted));
  }

  private static void parcel() {
    var p = Parcel.obtain();
    try {
      var r = new Region(0, 0, 4, 4);
      for (int i = 0; i < 80; i++) r.op(i * 5, 9, i * 5 + 2, 11, UNION);
      var copy = new Region(r);
      r.writeToParcel(p, 0);
      r.setEmpty();
      r.writeToParcel(p, 0);
      p.writeIntArray(new int[]{2, 0, 4, 4, 0, 0, 3, 4});
      p.writeInt(178);
      p.setDataPosition(0);
      check(Region.CREATOR.createFromParcel(p).equals(copy));
      check(Region.CREATOR.createFromParcel(p).isEmpty());
      check(Region.CREATOR.createFromParcel(p).equals(new Region(0, 0, 4, 4)));
      check(p.readInt() == 178 && p.dataAvail() == 0);
    } finally {
      p.recycle();
    }
  }
  private static void paths() {
    var clip = new Region(-16, -14, 18, 21);
    var r = new Region(clip);
    var path = new Path();
    path.moveTo(13.405674f, 12.598584f);
    // The first control point lies beyond the clip, the curve itself stays inside.
    path.quadTo(-28.005487f, -5.5768576f, -1.4889832f, -4.727946f);
    check(r.setPath(path, r) && r.contains(-11, -2) && !r.contains(-12, -2));
    check(r.setPath(path, new Region(-60, -46, 64, 59)) && r.contains(-12, -2));
    path.rewind();
    path.addCircle(0, 0, 10, Path.Direction.CW);
    path.addCircle(0, 0, 5, Path.Direction.CW);
    check(r.setPath(path, clip) && r.contains(0, 0) && !r.contains(9, 9));
    path.setFillType(Path.FillType.EVEN_ODD);
    check(r.setPath(path, clip) && !r.contains(0, 0) && r.contains(6, -2));
    var hole = new Region(-2, -1, 2, 4);
    clip.op(hole, DIFFERENCE);
    path.setFillType(Path.FillType.INVERSE_EVEN_ODD);
    check(clip.setPath(path, clip) && !clip.contains(0, 1) && clip.contains(-3, 0));
    check(!clip.contains(6, 0) && clip.contains(12, 0));
    path.rewind();
    path.setFillType(Path.FillType.INVERSE_WINDING);
    check(r.setPath(path, clip) && r.equals(clip));
    path.lineTo(Float.NaN, 1);
    check(r.setPath(path, clip) && r.equals(clip));
    path.setFillType(Path.FillType.WINDING);
    check(!r.setPath(path, clip) && r.isEmpty());

    var wide = new Region(-900000000, -900000000, 900000000, 900000000);
    path.rewind();
    path.addRect(-500, -800000000, 700, 800000000, Path.Direction.CCW);
    check(r.setPath(path, wide) && r.equals(new Region(-500, -800000000, 700, 800000000)));
    path.rewind();
    path.moveTo(-1e9f, -1e9f);
    path.lineTo(1e9f, -1e9f);
    path.lineTo(1e9f, 1e9f);
    path.close();
    check(r.setPath(path, new Region(-20, -20, 20, 20)));
    check(!r.contains(-4, 9) && r.contains(11, 0));
  }
  private static void combinations() {
    var rnd = new Random(35480);
    var area = new Region();
    boolean[] model = new boolean[32 * 32];
    Region.Op[] ops = Region.Op.values();
    var clip = new Region(0, 0, 32, 32);
    for (int i = 0; i < 4096; i++) {
      Region.Op op = ops[rnd.nextInt(ops.length)];
      int l = rnd.nextInt(32), t = rnd.nextInt(32);
      int r = Math.min(32, l + rnd.nextInt(19)), b = Math.min(32, t + rnd.nextInt(17));
      boolean nonempty = false, ok = area.op(l, t, r, b, op);
      for (int j = 0; j < model.length; j++) {
        int x = j % 32, y = j / 32;
        boolean a = model[j], inside = x >= l && x < r && y >= t && y < b;
        model[j] = switch (op) {
          case DIFFERENCE -> a && !inside;
          case INTERSECT -> a && inside;
          case UNION -> a || inside;
          case XOR -> a != inside;
          case REVERSE_DIFFERENCE -> inside && !a;
          case REPLACE -> inside;
        };
        nonempty |= model[j];
        check(area.contains(x, y) == model[j]);
      }
      check(nonempty == ok);
      if (i % 16 == 0) {
        var other = new Region();
        check(other.setPath(area.getBoundaryPath(), clip) == ok);
        check(other.equals(area));
      }
    }
  }
  private static void independent() throws Exception {
    var clip = new Region(-31, -31, 32, 32);
    var error = new AtomicReference<Throwable>();
    var workers = new Thread[4];
    for (int k = 0; k < workers.length; k++) {
      int radius = k + 14;
      workers[k] = new Thread(() -> {
        try {
          var p = new Path();
          p.addCircle(0, 0, radius, Path.Direction.CW);
          var first = new Region();
          first.setPath(p, clip);
          var later = new Region();
          for (int i = 0; i < 1000; ++i) {
            if (!later.setPath(p, clip) || !later.equals(first)) throw new AssertionError();
            later.translate(2, 3);
            if (later.equals(first)) throw new AssertionError();
          }
        } catch (Throwable t) {
          error.set(t);
        }
      });
      workers[k].start();
    }
    for (Thread worker : workers) worker.join();
    if (error.get() != null) throw new AssertionError(error.get());
  }

  public static void main(String[] args) throws Exception {
    rectangles();
    parcel();
    paths();
    combinations();
    independent();
    System.out.println("CASES region checks " + checks);
  }
}
