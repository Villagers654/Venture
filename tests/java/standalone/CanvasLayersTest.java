import android.graphics.*;
import android.view.View;
import android.view.ViewGroup;

public class CanvasLayersTest {
  private static int checks;
  private static final int RED = 0xffff0000, BLUE = 0xff0000ff, GREEN = 0xff00ff00;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("layer check " + checks);
    ++checks;
  }
  private static Bitmap make() { return Bitmap.createBitmap(32, 24, Bitmap.Config.ARGB_8888); }
  private static void pixel(Bitmap bitmap, int x, int y, int expected) {
    int actual = bitmap.getPixel(x, y);
    for (int i = 0; i < 32; i += 8)
      if (Math.abs((actual >> i & 255) - (expected >> i & 255)) > 1)
        throw new AssertionError("pixel " + x + "," + y + " expected " + Integer.toHexString(expected)
            + " got " + Integer.toHexString(actual));
    ++checks;
  }
  private static void bounds() {
    Bitmap image = make();
    Canvas c = new Canvas(image);
    Paint p = new Paint();
    p.setAlpha(128);
    c.translate(2, 5);
    c.clipRect(0, 0, 28, 16);
    int depth = c.saveLayer(2, 1, 18, 10, p);
    check(depth == 1 && c.getSaveCount() == 2);
    check(c.getWidth() == 32 && c.getHeight() == 24);
    check(c.getClipBounds().equals(new Rect(2, 1, 18, 10)));
    float[] point = {1, 2};
    c.getMatrix().mapPoints(point);
    check(point[0] == 3 && point[1] == 7);
    p.setAlpha(230);
    p.setColor(RED);
    c.drawRect(0, 0, 15, 12, p);
    p.setColor(BLUE);
    c.drawRect(9, 1, 22, 12, p);
    check(image.getPixel(5, 8) == 0);
    int inner = c.saveLayerAlpha(new RectF(8, 2, 12, 6), 128, Canvas.ALL_SAVE_FLAG);
    check(inner == 2 && c.getSaveCount() == 3);
    c.setMatrix(null);
    check(c.getMatrix().isIdentity());
    check(c.getClipBounds().equals(new Rect(10, 7, 14, 11)));
    c.drawColor(GREEN);
    c.restoreToCount(depth);
    check(c.getSaveCount() == 1);
    pixel(image, 3, 7, 0);
    pixel(image, 4, 7, 0x80ff0000);
    pixel(image, 10, 7, 0x807f8000);
    pixel(image, 11, 7, 0x8000807f);
    pixel(image, 14, 7, 0x800000ff);
    pixel(image, 19, 14, 0x800000ff);
    pixel(image, 21, 11, 0);
    check(c.getClipBounds().equals(new Rect(0, 0, 28, 16)));

    p.setColor(GREEN);
    c.saveLayer(new RectF(1, 4, 1, 8), null);
    check(c.getClipBounds().isEmpty());
    c.drawColor(BLUE);
    c.restore();
    pixel(image, 5, 7, 0x80ff0000);
    c.drawRect(0, 0, 1, 1, p);
    pixel(image, 2, 5, GREEN);
    c.saveLayerAlpha(null, 4096);
    c.drawColor(BLUE);
    c.restore();
    pixel(image, 2, 5, BLUE);
    c.saveLayerAlpha(-3, -3, 19, 9, -1, Canvas.ALL_SAVE_FLAG);
    c.drawColor(RED);
    c.restore();
    pixel(image, 2, 5, BLUE);
    try {
      c.saveLayer(null, null, 0);
      throw new AssertionError("invalid flags");
    } catch (IllegalArgumentException expected) {
      check(c.getSaveCount() == 1);
    }
    c.saveLayer(null, null);
    c.drawColor(GREEN);
    c.setBitmap(make());
    check(c.getSaveCount() == 1 && c.getMatrix().isIdentity());
    pixel(image, 2, 5, BLUE);
    Canvas empty = new Canvas();
    check(empty.saveLayer(null, null) == 1);
    empty.drawColor(RED);
    empty.restore();
    check(empty.getWidth() == 0);
  }

  private static void mask() {
    var image = make();
    Canvas c = new Canvas(image);
    c.drawColor(BLUE);
    c.clipRect(3, 3, 28, 21);
    c.saveLayer(null, null);
    Paint paint = new Paint();
    paint.setColor(RED);
    c.drawCircle(15, 12, 8, paint);
    paint.setBlendMode(BlendMode.SRC_IN);
    paint.setColor(GREEN);
    c.drawRect(0, 0, 32, 24, paint);
    c.drawColor(0, BlendMode.DST);
    c.restore();
    pixel(image, 2, 2, BLUE);
    pixel(image, 4, 4, BLUE);
    pixel(image, 15, 12, GREEN);
    paint.setBlendMode(BlendMode.DST_IN);
    // Transparent source outside the bounds still clears the destination.
    c.saveLayer(6, 6, 10, 10, paint, Canvas.ALL_SAVE_FLAG);
    check(c.getClipBounds().equals(new Rect(3, 3, 28, 21)));
    paint.setBlendMode(null);
    c.drawRect(10, 10, 20, 16, paint);
    c.restore();
    pixel(image, 15, 12, GREEN);
    pixel(image, 2, 2, BLUE);
    pixel(image, 4, 4, 0);

    // Reused layer surfaces must start clear.
    image.eraseColor(0);
    for (int i = 0; i < 20; ++i) {
      c.saveLayerAlpha(3, 3, 28, 21, 128);
      c.drawRect(3 + i, 4, 4 + i, 5, paint);
      c.restore();
    }
    for (int i = 0; i < 20; ++i) pixel(image, 3 + i, 4, 0x8000ff00);
  }

  private static void clipped() {
    Bitmap expected = make(), actual = make();
    Path path = new Path();
    path.addCircle(16, 12, 9.25f, Path.Direction.CW);
    Canvas first = new Canvas(expected), second = new Canvas(actual);
    first.clipPath(path);
    second.clipPath(path);
    first.drawColor(GREEN);
    second.saveLayerAlpha(null, 255);
    second.drawColor(RED);
    second.drawColor(GREEN);
    second.restore();
    for (int y = 0; y < 24; ++y)
      for (int x = 0; x < 32; ++x) check(actual.getPixel(x, y) == expected.getPixel(x, y));
  }

  private static ViewGroup group() {
    return new ViewGroup(null) {
      @Override protected void onLayout(boolean changed, int l, int t, int r, int b) {}
    };
  }
  private static void views() {
    Bitmap image = make();
    Canvas c = new Canvas(image);
    ViewGroup parent = group(), row = group();
    parent.layout(0, 0, 32, 24);
    parent.addView(row);
    row.layout(3, 4, 23, 21);
    row.setAlpha(.5f);
    check(row.getHasOverlappingRendering());
    row.forceHasOverlappingRendering(false);
    check(!row.getHasOverlappingRendering());
    row.forceHasOverlappingRendering(true);

    View first = new View(null) {
      @Override protected void onDraw(Canvas canvas) { canvas.drawColor(RED); }
    };
    View second = new View(null) {
      @Override public void draw(Canvas canvas) { canvas.drawColor(BLUE); }
    };
    row.addView(first);
    row.addView(second);
    first.layout(0, 0, 15, 10);
    second.layout(6, 0, 20, 15);
    parent.draw(c);
    pixel(image, 4, 6, 0x80ff0000);
    pixel(image, 12, 6, 0x800000ff);
    pixel(image, 20, 6, 0x800000ff);
    pixel(image, 24, 6, 0);
    image.eraseColor(0);
    row.setTransitionAlpha(.5f);
    second.setAlpha(.5f);
    check(row.getTransitionAlpha() == .5f && row.getAlpha() == .5f);
    parent.draw(c);
    pixel(image, 4, 6, 0x40ff0000);
    pixel(image, 20, 6, 0x200000ff);
    check(image.getPixel(12, 6) >>> 24 == 64);

    image.eraseColor(0);
    Paint layer = new Paint();
    layer.setAlpha(128);
    layer.setColorFilter(new PorterDuffColorFilter(GREEN, PorterDuff.Mode.SRC_IN));
    row.setLayerType(View.LAYER_TYPE_SOFTWARE, layer);
    row.setTransitionAlpha(1);
    parent.draw(c);
    pixel(image, 4, 6, 0x4000ff00);
    check(layer.getAlpha() == 128 && c.getSaveCount() == 1);
    row.setLayerType(View.LAYER_TYPE_NONE, null);
    View throwing = new View(null) {
      @Override public void draw(Canvas canvas) {
        canvas.saveLayerAlpha(null, 200);
        throw new IllegalArgumentException("from view");
      }
    };
    row.addView(throwing);
    throwing.layout(1, 1, 8, 8);
    try {
      parent.draw(c);
      throw new AssertionError("exception lost");
    } catch (IllegalArgumentException e) {
      check("from view".equals(e.getMessage()));
      check(c.getSaveCount() == 1 && c.getMatrix().isIdentity());
    }
  }

  public static void main(String[] args) {
    bounds();
    mask();
    clipped();
    views();
    System.out.println("CASES layer checks " + checks);
  }
}
