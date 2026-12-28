import android.graphics.*;
import android.graphics.drawable.ColorDrawable;
import android.view.*;

@SuppressWarnings("deprecation")
public class CanvasClipsTest {
  private static int checks;
  private static final int RED = 0xffff0000, BLUE = 0xff0000ff;
  private static void check(boolean value, String label) {
    checks++;
    if (!value) throw new AssertionError(label);
  }
  private static Bitmap make(int w, int h) {
    return Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
  }
  private static void rects() {
    Bitmap b = make(32, 24);
    Canvas c = new Canvas(b);
    check(c.getClipBounds().equals(new Rect(0, 0, 32, 24)), "surface bounds");
    int depth = c.save();
    c.translate(4, 2);
    c.scale(2, 2);
    check(c.getClipBounds().equals(new Rect(-2, -1, 14, 11)), "local bounds");
    check(c.clipRect(new RectF(-8, 0, 10, 12), Region.Op.INTERSECT), "intersect");
    check(c.getClipBounds().equals(new Rect(-2, 0, 10, 11)), "limited");
    check(c.clipOutRect(1, 2, 4, 5), "cut rectangle");
    check(c.clipRect(new Rect(6, 3, 7, 7), Region.Op.DIFFERENCE), "cut with op");
    c.setMatrix(null);
    check(c.getClipBounds().equals(new Rect(0, 2, 24, 24)), "device bounds");
    check(c.quickReject(30, 0, 40, 20) && !c.quickReject(new RectF(0, 0, 5, 5)), "reject");
    c.drawColor(RED);
    for (int y = 0; y < 24; ++y) for (int x = 0; x < 32; ++x) {
      boolean filled = x < 24 && y >= 2 && !(x >= 6 && x < 12 && y >= 6 && y < 12)
          && !(x >= 16 && x < 18 && y >= 8 && y < 16);
      check(b.getPixel(x, y) == (filled ? RED : 0), "rectangles");
    }
    c.restoreToCount(depth);
    check(c.clipOutRect(new Rect(80, 0, 90, 10)), "outside subtraction");
    check(c.clipRect(1.4f, 2.7f, 7.8f, 10.2f), "fractional rect");
    check(c.getClipBounds().equals(new Rect(1, 3, 8, 10)), "hard rounding");
    check(!c.clipOutRect(new RectF(0, 0, 32, 24)), "subtract all");
    Rect out = new Rect(1, 2, 3, 4);
    check(!c.getClipBounds(out) && out.isEmpty(), "clear bounds");
    c.setBitmap(b);
    c.scale(0, 1);
    check(!c.getClipBounds(out) && out.isEmpty(), "singular matrix");
    c.setBitmap(null);
    check(c.getClipBounds().isEmpty() && !c.clipRect(0, 0, 20, 20), "no pixels");
  }

  private static Path donut(Path.FillType type) {
    Path p = new Path();
    p.addRect(2, 2, 18, 18, Path.Direction.CW);
    p.addRect(5, 5, 15, 15, Path.Direction.CW);
    p.setFillType(type);
    return p;
  }
  private static void paths() {
    Paint paint = new Paint();
    paint.setColor(BLUE);
    for (Path.FillType type : Path.FillType.values()) for (int op = 0; op < 4; ++op) {
      var b = make(20, 20);
      var c = new Canvas(b);
      Path p = donut(type);
      if (op == 0) c.drawPath(p, paint);
      else {
        if (op == 1) c.clipPath(p);
        if (op == 2) c.clipOutPath(p);
        if (op == 3) c.clipPath(p, Region.Op.DIFFERENCE);
        p.reset();
        c.drawColor(BLUE);
      }
      for (int y = 0; y < 20; ++y) for (int x = 0; x < 20; ++x) {
        boolean inside = x >= 2 && x < 18 && y >= 2 && y < 18;
        boolean evenOdd = type == Path.FillType.EVEN_ODD || type == Path.FillType.INVERSE_EVEN_ODD;
        if (evenOdd && x >= 5 && x < 15 && y >= 5 && y < 15) inside = false;
        if (type == Path.FillType.INVERSE_EVEN_ODD || type == Path.FillType.INVERSE_WINDING)
          inside = !inside;
        if (op >= 2) inside = !inside;
        check(b.getPixel(x, y) == (inside ? BLUE : 0), "winding or inverse");
      }
    }
    var c = new Canvas(make(12, 12));
    Path empty = new Path();
    check(c.clipOutPath(empty), "empty cut");
    empty.setFillType(Path.FillType.INVERSE_WINDING);
    check(c.clipPath(empty) && !c.quickReject(empty), "unbounded inverse");
    check(!c.clipOutPath(empty), "empty result");
    try {
      c.clipPath(empty, Region.Op.UNION);
      throw new AssertionError("expanding op");
    } catch (IllegalArgumentException expected) {}
  }

  private static void coverage() {
    var b = make(48, 48);
    var c = new Canvas(b);
    var image = make(48, 48);
    new Canvas(image).drawColor(RED);
    Path circle = new Path();
    circle.addCircle(0, 0, 16, Path.Direction.CW);
    int depth = c.save();
    c.translate(24, 24);
    c.rotate(47);
    c.clipPath(circle);
    c.setMatrix(null);
    c.drawBitmap(image, 0, 0, null);
    int smooth = 0;
    for (int y = 0; y < 48; y++) for (int x = 0; x < 48; x++) {
      int pixel = b.getPixel(x, y);
      double distance = Math.hypot(x - 23.5, y - 23.5);
      if (distance < 15) check(pixel == RED, "opaque center");
      if (distance > 17) check(pixel == 0, "outside");
      if ((pixel >>> 24) > 0 && (pixel >>> 24) < 255) {
        ++smooth;
        check((pixel & 0xffffff) == 0xff0000, "straight alpha");
      }
    }
    check(smooth > 50, "smooth circle");
    c.save();
    c.clipOutRect(0, 0, 24, 48);
    c.drawColor(BLUE);
    check(b.getPixel(19, 24) == RED && b.getPixel(27, 24) == BLUE, "nested clips");
    c.restore();
    c.drawColor(0, PorterDuff.Mode.CLEAR);
    check(b.getPixel(19, 24) == 0 && b.getPixel(27, 24) == 0, "clipped clear");
    c.restoreToCount(depth);
    c.drawColor(RED);
    check(b.getPixel(0, 0) == RED, "clip restored");
  }

  private static void edits() {
    var b = make(40, 24);
    var c = new Canvas(b);
    var p = new Path();
    for (int i = 0; i < 9; i++) {
      int depth = c.save();
      p.rewind();
      p.addRect(i, 0, 12 + i, 18, Path.Direction.CW);
      c.clipPath(p);
      check(new Rect(i, 0, 12 + i, 18).equals(c.getClipBounds()), "changed path");
      c.restoreToCount(depth);
    }
    c.save();
    c.clipPath(p);
    c.setBitmap(make(8, 10));
    check(c.getSaveCount() == 1 && c.getClipBounds().equals(new Rect(0, 0, 8, 10)), "new surface");
    c.setBitmap(b);
    c.save();
    c.translate(4, 0);
    c.clipPath(p);
    c.setMatrix(null);
    check(c.getClipBounds().left == 12, "changed matrix");
    c.restore();
    c.save();
    c.clipOutPath(p);
    check(c.getClipBounds().right == 40, "changed operation");
    c.restore();
    p.setFillType(Path.FillType.INVERSE_EVEN_ODD);
    c.clipPath(p);
    c.drawColor(RED);
    check(b.getPixel(12, 6) == 0 && b.getPixel(5, 5) == RED, "changed fill type");
  }

  private static void views() {
    ViewGroup root = new ViewGroup(null) {
      protected void onLayout(boolean changed, int l, int t, int r, int b) {}
    };
    root.layout(0, 0, 32, 32);
    root.setBackground(new ColorDrawable(RED) {
      @Override public void getOutline(Outline o) { o.setRoundRect(getBounds(), 10); }
    });
    var child = new View(null) {
      @Override protected void onDraw(Canvas canvas) { canvas.drawColor(BLUE); }
    };
    root.addView(child);
    child.layout(0, 0, 24, 32);
    root.setClipToOutline(true);
    var target = make(36, 36);
    var canvas = new Canvas(target);
    root.draw(canvas);
    check(root.getClipToOutline() && target.getPixel(0, 0) == 0, "rounded background clips child");
    check(target.getPixel(15, 15) == BLUE && target.getPixel(27, 15) == RED, "child bounds");
    check(canvas.getSaveCount() == 1 && target.getPixel(34, 34) == 0, "restore view");
    root.setClipChildren(false);
    root.setPadding(3, 4, 5, 6);
    canvas.drawColor(0, PorterDuff.Mode.CLEAR);
    root.draw(canvas);
    check(target.getPixel(2, 16) == RED && target.getPixel(25, 16) == BLUE, "padding");
    root.setOutlineProvider(ViewOutlineProvider.PADDED_BOUNDS);
    root.setClipToPadding(false);
    root.invalidateOutline();
    canvas.drawColor(0, PorterDuff.Mode.CLEAR);
    root.draw(canvas);
    check(target.getPixel(2, 16) == 0 && target.getPixel(26, 25) == BLUE, "padded outline");
    var rect = new Rect(8, 8, 16, 16);
    root.setClipBounds(rect);
    rect.setEmpty();
    check(root.getClipBounds(rect) && rect.left == 8, "copy clip bounds");
    root.getClipBounds().setEmpty();
    check(root.getClipBounds().right == 16, "defensive bounds");
    canvas.drawColor(0, PorterDuff.Mode.CLEAR);
    root.draw(canvas);
    check(target.getPixel(15, 15) == BLUE && target.getPixel(16, 15) == 0, "view clip");
    root.setClipBounds(null);
    root.setOutlineProvider(null);
    root.setClipChildren(true);
    child.setVisibility(View.INVISIBLE);
    root.draw(canvas);
    check(root.getClipBounds() == null && target.getPixel(0, 0) == RED, "disable outline");
    var outline = new Outline();
    outline.setRoundRect(2, 3, 8, 9, 2);
    outline.offset(4, 8);
    check(outline.getRect(rect) && rect.equals(new Rect(6, 11, 12, 17)), "offset outline");
    outline.setPath(donut(Path.FillType.WINDING));
    check(!outline.isEmpty() && !outline.getRect(rect) && Float.isInfinite(outline.getRadius()),
          "path outline");
    var drawable = new ColorDrawable(0x80ff0000);
    drawable.setBounds(0, 0, 10, 12);
    drawable.getOutline(outline);
    check(outline.getAlpha() == 128 / 255f && outline.getRect(rect) && rect.bottom == 12, "alpha");

    View failing = new View(null) {
      @Override protected void onDraw(Canvas canvas) {
        canvas.save();
        throw new IllegalStateException("expected");
      }
    };
    failing.setClipBounds(rect);
    try {
      failing.draw(canvas);
      throw new AssertionError("lost exception");
    } catch (IllegalStateException expected) {
      check(canvas.getSaveCount() == 1, "exception restores clips");
    }
  }

  public static void main(String[] args) {
    rects();
    paths();
    coverage();
    edits();
    views();
    System.out.println("CASES canvas clip checks " + checks);
  }
}
