import android.graphics.*;
import android.graphics.Shader.TileMode;
import java.util.Arrays;

public class CanvasShadersTest {
  private static final int RED = 0xffff0000, GREEN = 0xff00ff00, BLUE = 0xff0000ff;
  private static final int YELLOW = 0xffffff00, BLACK = 0xff000000, WHITE = 0xffffffff;
  private static int checks;

  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("shader check " + checks);
    ++checks;
  }
  private static void pixel(int expected, int actual, int tolerance) {
    for (int shift = 0; shift <= 24; shift += 8) {
      if (Math.abs((expected >> shift & 255) - (actual >> shift & 255)) > tolerance)
        throw new AssertionError("check " + checks + " expected " + Integer.toHexString(expected)
            + " got " + Integer.toHexString(actual));
    }
    ++checks;
  }
  private static void invalid(Runnable r) {
    try {
      r.run();
      throw new AssertionError("accepted invalid shader");
    } catch (IllegalArgumentException expected) {
      ++checks;
    }
  }
  private static Bitmap image(int w, int h) {
    return Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
  }
  private static int[] pixels(Bitmap b) {
    int w = b.getWidth(), h = b.getHeight();
    int[] data = new int[w * h];
    b.getPixels(data, 0, w, 0, 0, w, h);
    return data;
  }
  private static Paint paint(Shader shader) {
    Paint p = new Paint();
    check(p.setShader(shader) == shader);
    return p;
  }

  private static void gradients() {
    invalid(() -> new SweepGradient(0, 0, new int[]{RED}, null));
    invalid(() -> new LinearGradient(0, 0, 1, 1, new int[]{RED, BLUE}, new float[1], TileMode.CLAMP));
    invalid(() -> new RadialGradient(0, 0, 0, RED, BLUE, TileMode.CLAMP));
    invalid(() -> new RadialGradient(0, 0, -1, 2, 2, 3, new long[]{0, 0}, null, TileMode.CLAMP));
    long wide = Color.pack(1, 0, 0, 1, ColorSpace.get(ColorSpace.Named.DISPLAY_P3));
    invalid(() -> new SweepGradient(0, 0, Color.pack(RED), wide));

    int[] colors = {RED, GREEN, BLUE, YELLOW};
    float[] stops = {0, .5f, .5f, 1};
    int[][] expected = {
        {RED, 0xff808000, BLUE, 0xff808080, YELLOW, YELLOW},
        {RED, 0xff808000, BLUE, 0xff808080, RED, 0xff808000},
        {RED, 0xff808000, BLUE, 0xff808080, YELLOW, 0xff808080},
        {RED, 0xff808000, BLUE, 0xff808080, YELLOW, 0}
    };
    Bitmap row = image(6, 1);
    Canvas canvas = new Canvas(row);
    for (TileMode tile : TileMode.values()) {
      row.eraseColor(0);
      canvas.drawPaint(paint(new LinearGradient(.5f, 0, 4.5f, 0, colors, stops, tile)));
      check(Arrays.equals(expected[tile.ordinal()], pixels(row)));
      row.eraseColor(0);
      canvas.drawPaint(paint(new LinearGradient(2, 0, 2, 0, colors, stops, tile)));
      int flat = tile == TileMode.DECAL ? 0 : tile == TileMode.CLAMP ? YELLOW : 0xff808040;
      for (int value : pixels(row)) pixel(flat, value, 0);
      row.eraseColor(0);
      long[] packed = {Color.pack(RED), Color.pack(GREEN), Color.pack(BLUE), Color.pack(YELLOW)};
      Paint p = paint(new RadialGradient(.5f, .5f, 2, .5f, .5f, 2, packed, stops, tile));
      packed[0] = 0;
      canvas.drawPaint(p);
      for (int i = 0; i < 6; ++i) pixel(tile == TileMode.CLAMP && i < 2 ? RED : flat, row.getPixel(i, 0), 0);
    }
    Paint p = paint(new RadialGradient(.5f, .5f, 4, Color.pack(RED), Color.pack(BLUE), TileMode.CLAMP));
    canvas.drawPaint(p);
    pixel(RED, row.getPixel(0, 0), 0);
    pixel(0xff800080, row.getPixel(2, 0), 0);
    pixel(BLUE, row.getPixel(5, 0), 0);

    stops[1] = .25f;
    SweepGradient g = new SweepGradient(4.5f, 4.5f, colors, stops);
    colors[0] = WHITE;
    stops[1] = .5f;
    Bitmap dest = image(9, 9);
    Canvas c = new Canvas(dest);
    p.setShader(g);
    c.drawPaint(p);
    pixel(RED, dest.getPixel(4, 4), 0);
    pixel(RED, dest.getPixel(8, 4), 0);
    pixel(GREEN, dest.getPixel(4, 8), 0);
    pixel(BLUE, dest.getPixel(0, 4), 0);
    pixel(0xff808080, dest.getPixel(4, 0), 0);
    Matrix transform = new Matrix();
    check(!g.getLocalMatrix(transform));
    transform.setRotate(90, 4.5f, 4.5f);
    g.setLocalMatrix(transform);
    transform.reset();
    check(g.getLocalMatrix(transform) && !transform.isIdentity());
    transform.reset();
    c.drawPaint(p);
    pixel(RED, dest.getPixel(4, 8), 0);
    c.rotate(-90, 4.5f, 4.5f);
    c.drawPaint(p);
    pixel(RED, dest.getPixel(8, 4), 0);
    g.setLocalMatrix(null);
    check(!g.getLocalMatrix(transform));
  }

  private static void bitmapShaders() {
    Bitmap tile = image(4, 1);
    tile.setPixels(new int[]{RED, GREEN, BLUE, YELLOW}, 0, 4, 0, 0, 4, 1);
    Bitmap dst = image(12, 1);
    Canvas c = new Canvas(dst);
    Matrix m = new Matrix();
    m.setTranslate(4.5f, 0);
    int[][] rows = {
        {RED, RED, RED, RED, RED, RED, GREEN, BLUE, YELLOW, YELLOW, YELLOW, YELLOW},
        {RED, RED, GREEN, BLUE, RED, RED, GREEN, BLUE, RED, RED, GREEN, BLUE},
        {YELLOW, YELLOW, BLUE, GREEN, RED, RED, GREEN, BLUE, YELLOW, YELLOW, BLUE, GREEN},
        {0, 0, 0, 0, RED, RED, GREEN, BLUE, 0, 0, 0, 0}
    };
    for (TileMode t : TileMode.values()) {
      BitmapShader b = new BitmapShader(tile, t, TileMode.CLAMP);
      b.setLocalMatrix(m);
      b.setFilterMode(BitmapShader.FILTER_MODE_NEAREST);
      Paint p = paint(b);
      p.setFilterBitmap(true);
      dst.eraseColor(0);
      c.drawPaint(p);
      for (int i = 0; i < 12; ++i) pixel(rows[t.ordinal()][i], dst.getPixel(i, 0), 0);
      b.setMaxAnisotropy(4);
      check(b.getFilterMode() == BitmapShader.FILTER_MODE_DEFAULT && b.getMaxAnisotropy() == 4);
      b.setFilterMode(BitmapShader.FILTER_MODE_LINEAR);
      check(b.getMaxAnisotropy() == 0);
      p.setFilterBitmap(false);
      dst.eraseColor(0);
      c.drawPaint(p);
      pixel(0xff808000, dst.getPixel(5, 0), 0);
    }
    BitmapShader b = new BitmapShader(tile, TileMode.REPEAT, TileMode.CLAMP);
    Paint p = paint(b);
    p.setFilterBitmap(true);
    b.setLocalMatrix(m);
    tile.setPixel(0, 0, 0x00ff0000);
    dst.eraseColor(0);
    c.drawPaint(p);
    pixel(0x8000ff00, dst.getPixel(5, 0), 0);
    tile.setPixel(0, 0, GREEN);
    c.drawPaint(p);
    pixel(GREEN, dst.getPixel(5, 0), 0);
  }

  private static void composition() {
    Bitmap dst = image(9, 9);
    Canvas c = new Canvas(dst);
    Shader a = new LinearGradient(.5f, 0, 8.5f, 0, RED, BLUE, TileMode.CLAMP);
    Shader b = new SweepGradient(4.5f, 4.5f, GREEN, YELLOW);
    Paint p = paint(new ComposeShader(a, b, PorterDuff.Mode.SRC));
    c.drawPaint(p);
    pixel(GREEN, dst.getPixel(8, 4), 0);
    Matrix m = new Matrix();
    m.setRotate(180, 4.5f, 4.5f);
    b.setLocalMatrix(m);
    c.drawPaint(p);
    pixel(0xff80ff00, dst.getPixel(8, 4), 0);
    p.setShader(new ComposeShader(a, p.getShader(), new PorterDuffXfermode(PorterDuff.Mode.DST)));
    p.getShader().setLocalMatrix(m);
    c.drawPaint(p);
    pixel(RED, dst.getPixel(8, 4), 0);

    p.setColorFilter(new BlendModeColorFilter(BLUE, BlendMode.SRC_IN));
    p.setAlpha(128);
    p.setBlendMode(BlendMode.SRC);
    c.drawRect(1, 1, 7, 7, p);
    pixel(0x800000ff, dst.getPixel(3, 3), 1);
    pixel(RED, dst.getPixel(8, 4), 0);

    Bitmap mask = Bitmap.createBitmap(4, 1, Bitmap.Config.ALPHA_8);
    mask.setPixels(new int[]{0, 0x40000000, 0x80000000, BLACK}, 0, 4, 0, 0, 4, 1);
    p.setColorFilter(null);
    p.setShader(new LinearGradient(.5f, 0, 5.5f, 0, RED, BLUE, TileMode.CLAMP));
    p.setStyle(Paint.Style.STROKE);
    c.drawBitmap(mask, 1, 0, p);
    int[] expected = {0, 0x20cc0033, 0x40990066, 0x80660099};
    for (int i = 0; i < 4; ++i) pixel(expected[i], dst.getPixel(i + 1, 0), 3);
    check(p.getStyle() == Paint.Style.STROKE && p.getAlpha() == 128 && c.getSaveCount() == 1);
    p.setAlpha(255);
    p.setShader(new LinearGradient(0, 0, 8, 0, BLACK, WHITE, TileMode.CLAMP));
    mask.eraseColor(BLACK);
    c.drawBitmap(mask, new Rect(1, 0, 3, 1), new Rect(1, 1, 9, 3), p);
    pixel(0xff303030, dst.getPixel(1, 2), 0);
    pixel(WHITE, dst.getPixel(8, 2), 0);
    m.setScale(2, 2);
    m.postTranslate(1, 4);
    c.drawBitmap(mask, m, p);
    pixel(0xff080808, dst.getPixel(1, 5), 0);
    pixel(0xff787878, dst.getPixel(8, 5), 0);

    Bitmap photo = image(1, 1);
    photo.eraseColor(YELLOW);
    c.drawBitmap(photo, 2, 2, p);
    pixel(YELLOW, dst.getPixel(2, 2), 0);
  }

  private static void redraws() throws Exception {
    int w = 246, h = 202;
    Bitmap full = image(w, h), sections = image(w, h);
    Canvas c = new Canvas(full), clipped = new Canvas(sections);
    int[] colors = {RED, BLUE, GREEN, RED, YELLOW, WHITE};
    float[] stops = {0, .15f, .49f, .49f, .491f, 1};
    Shader g = new SweepGradient(123.5f, 101.5f, colors, stops);
    Paint p = paint(g);
    Matrix transform = new Matrix();
    for (int i = 0; i < 9; ++i) {
      transform.setRotate(23 * i, 123.5f, 101.5f);
      g.setLocalMatrix(transform);
      for (int repeat = 0; repeat < 3; ++repeat) {
        full.eraseColor(BLACK);
        c.drawPaint(p);
      }
      for (int x = 0; x < w; x += 29) {
        int count = clipped.save();
        clipped.clipRect(x, 0, x + 29, h);
        clipped.drawPaint(p);
        clipped.restoreToCount(count);
      }
      check(Arrays.equals(pixels(full), pixels(sections)));
      // Switching from the rectangle cache to shape tiles must not
      // reuse a stale shape, even if both have the same bounds.
      full.eraseColor(BLACK);
      c.drawCircle(123, 101, 101, p);
      pixel(BLACK, full.getPixel(23, 1), 0);
      c.drawRect(0, 0, w, h, p);
      check(Arrays.equals(pixels(full), pixels(sections)));
    }

    int[] expected = pixels(full);
    var pool = java.util.concurrent.Executors.newFixedThreadPool(3);
    try {
      var tasks = new java.util.ArrayList<java.util.concurrent.Future<int[]>>();
      for (int i = 0; i < 9; ++i) {
        tasks.add(pool.submit(() -> {
          Bitmap other = image(w, h);
          Canvas local = new Canvas(other);
          for (int j = 0; j < 4; ++j) local.drawPaint(new Paint(p));
          return pixels(other);
        }));
      }
      for (var task : tasks) check(Arrays.equals(expected, task.get()));
    } finally {
      pool.shutdownNow();
    }
  }

  public static void main(String[] args) throws Exception {
    gradients();
    bitmapShaders();
    composition();
    redraws();
    System.out.println("CASES canvas shader checks " + checks);
  }
}
