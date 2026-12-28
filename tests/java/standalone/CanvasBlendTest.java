import android.graphics.*;

public class CanvasBlendTest {
  private static int checks;
  private static final int SRC = 0xff336699, DST = 0xff983f71;

  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("blend check " + checks);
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

  private static Bitmap bitmap(int w, int h) {
    return Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
  }

  private static void modes() {
    Paint paint = new Paint();
    check(paint.getBlendMode() == null && paint.getXfermode() == null);
    Xfermode custom = new Xfermode();
    check(paint.setXfermode(custom) == custom);
    check(paint.getXfermode() == custom && paint.getBlendMode() == null);
    for (PorterDuff.Mode legacy : PorterDuff.Mode.values()) {
      var xfer = new PorterDuffXfermode(legacy);
      check(paint.setXfermode(xfer) == xfer && paint.getXfermode() == xfer);
      check(paint.getBlendMode() == switch (legacy) {
        case ADD -> BlendMode.PLUS;
        case MULTIPLY -> BlendMode.MODULATE;
        default -> BlendMode.valueOf(legacy.name());
      });
      Bitmap image = bitmap(3, 2);
      Canvas c = new Canvas(image);
      image.eraseColor(DST);
      c.drawColor(SRC, legacy);
      int result = image.getPixel(0, 0);
      image.eraseColor(DST);
      paint.setColor(SRC);
      c.drawPaint(paint);
      pixel(result, image.getPixel(1, 0), 0);
    }
    paint.setXfermode(null);
    check(paint.getXfermode() == null && paint.getBlendMode() == null);
    paint.setBlendMode(BlendMode.XOR);
    paint.setBlendMode(null);
    check(paint.getXfermode() == null && paint.getBlendMode() == null);
  }

  private static void opaque() {
    // Skia 144.1, one opaque SRC over DST in Android enum order.
    int[] expected = {
      0x00000000, 0xff336699, 0xff983f71, 0xff336699, 0xff983f71, 0xff336699,
      0xff983f71, 0x00000000, 0x00000000, 0xff336699, 0xff983f71, 0x00000000,
      0xffcba5ff, 0xff1e1944, 0xffad8cc6, 0xff5a3388, 0xff333f71, 0xff986699,
      0xffbe69ff, 0xff000012, 0xff3d338d, 0xff73367c, 0xff652728, 0xff8d7182,
      0xff1f1a44, 0xff3b6894, 0xffa03a74, 0xff36699c, 0xff953c6e
    };
    check(BlendMode.values().length == expected.length);
    Bitmap image = bitmap(7, 7), source = bitmap(3, 3);
    source.eraseColor(SRC);
    Canvas c = new Canvas(image);
    Paint paint = new Paint();
    paint.setColor(SRC);
    for (BlendMode mode : BlendMode.values()) {
      int want = expected[mode.ordinal()];
      paint.setBlendMode(mode);
      check(paint.getXfermode() instanceof PorterDuffXfermode);
      check(paint.getBlendMode() == mode && new Paint(paint).getBlendMode() == mode);
      for (int op = 0; op < 8; ++op) {
        image.eraseColor(DST);
        int save = c.save();
        c.clipRect(1, 1, 6, 6);
        c.clipOutRect(3, 3, 4, 4);
        c.translate(2, 2);
        switch (op) {
          case 0 -> c.drawColor(SRC, mode);
          case 1 -> c.drawColor(Color.pack(SRC), mode);
          case 2 -> c.drawRect(0, 0, 3, 3, paint);
          case 3 -> c.drawPaint(paint);
          case 4 -> c.drawBitmap(source, 0, 0, paint);
          case 5 -> c.drawBitmap(source, new Matrix(), paint);
          case 6 -> c.drawBitmap(source, null, new Rect(0, 0, 3, 3), paint);
          case 7 -> c.drawCircle(1.5f, 1.5f, 3, paint);
        }
        c.restoreToCount(save);
        pixel(want, image.getPixel(2, 2), 2);
        pixel(want, image.getPixel(4, 4), 2);
        pixel(DST, image.getPixel(3, 3), 0);
        pixel(DST, image.getPixel(0, 0), 0);
      }
    }
    paint.reset();
    check(paint.getXfermode() == null && paint.getColorFilter() == null);
  }

  private static void transparent() {
    Bitmap image = bitmap(4, 3);
    Canvas c = new Canvas(image);
    image.eraseColor(0x800000ff);
    c.drawColor(0x80ff0000, PorterDuff.Mode.MULTIPLY);
    pixel(0x40000000, image.getPixel(0, 1), 0);
    image.eraseColor(0x800000ff);
    c.drawColor(0x80ff0000, BlendMode.MULTIPLY);
    pixel(0xc0550055, image.getPixel(0, 1), 1);
    image.eraseColor(0x800000ff);
    c.drawColor(0x80ff0000, BlendMode.PLUS);
    pixel(0xff800080, image.getPixel(0, 0), 0);

    for (BlendMode mode : BlendMode.values()) {
      image.eraseColor(0x7f010101);
      c.drawColor(0xffffffff, mode);
      int actual = image.getPixel(0, 0);
      if (mode == BlendMode.COLOR_DODGE) pixel(0xffffffff, actual, 0);
      image.eraseColor(0x80ff0000);
      c.drawColor(0, mode);
      if (mode.ordinal() >= BlendMode.SCREEN.ordinal())
        pixel(0x80ff0000, image.getPixel(1, 1), 0);
    }
    image.eraseColor(0xff000000);
    c.drawColor(0xffffffff, BlendMode.COLOR_DODGE);
    pixel(0xff000000, image.getPixel(2, 1), 0);
    image.eraseColor(0xffffffff);
    c.drawColor(0xff000000, BlendMode.COLOR_BURN);
    pixel(0xffffffff, image.getPixel(1, 1), 0);
  }

  private static void filters() {
    Bitmap image = bitmap(6, 6);
    Canvas c = new Canvas(image);
    Paint paint = new Paint();
    paint.setColor(SRC);
    BlendModeColorFilter tint = new BlendModeColorFilter(DST, BlendMode.SRC_IN);
    check(tint.equals(new BlendModeColorFilter(DST, BlendMode.SRC_IN)));
    check(!tint.equals(new BlendModeColorFilter(DST, BlendMode.SRC)));
    check(tint.getColor() == DST && tint.getMode() == BlendMode.SRC_IN);
    check(paint.setColorFilter(tint) == tint && new Paint(paint).getColorFilter() == tint);
    c.drawRect(0, 0, 2, 2, paint);
    pixel(DST, image.getPixel(1, 1), 0);
    var legacy = new PorterDuffColorFilter(DST, PorterDuff.Mode.SRC_IN);
    check(legacy.equals(new PorterDuffColorFilter(DST, PorterDuff.Mode.SRC_IN)));
    check(!legacy.equals(tint));
    paint.setColorFilter(legacy);
    paint.setAlpha(128);
    Bitmap source = bitmap(2, 2);
    source.eraseColor(0x806090ee);
    c.drawBitmap(source, 2, 2, paint);
    pixel(0x40983f71, image.getPixel(3, 2), 1);
    paint.setBlendMode(BlendMode.DST_IN);
    c.drawBitmap(source, 2, 2, paint);
    check(image.getPixel(3, 2) >>> 24 == 16);

    paint.reset();
    paint.setColor(SRC);
    var lighting = new LightingColorFilter(0x00ff8000, 0x000003fe);
    check(lighting.getColorMultiply() == 0x00ff8000 && lighting.getColorAdd() == 0x000003fe);
    paint.setColorFilter(lighting);
    c.drawPaint(paint);
    pixel(0xff3336fe, image.getPixel(0, 0), 0);
    paint.setColorFilter(null);
    c.drawBitmap(source, new Rect(0, 0, 1, 1), new RectF(3, 1, 5, 3), paint);
    pixel(0xff3336fe, image.getPixel(2, 2), 0);
  }

  private static void matrices() {
    var matrix = new ColorMatrix();
    check(matrix.equals(new ColorMatrix(matrix.getArray())));
    float[] values = matrix.getArray();
    matrix.setSaturation(0);
    ColorMatrixColorFilter gray = new ColorMatrixColorFilter(matrix);
    matrix.reset();
    check(values == matrix.getArray() && values[6] == 1 && values[5] == 0);
    var copy = new ColorMatrix();
    gray.getColorMatrix(copy);
    check(!matrix.equals(copy));
    check(copy.getArray()[0] == copy.getArray()[5]);
    copy.reset();
    gray.getColorMatrix(copy);
    check(!matrix.equals(copy));

    Bitmap image = bitmap(5, 4);
    Canvas c = new Canvas(image);
    Paint paint = new Paint();
    paint.setColor(SRC);
    paint.setColorFilter(gray);
    c.drawRect(0, 0, 3, 4, paint);
    pixel(0xff5f5f5f, image.getPixel(1, 2), 0);
    var add = new ColorMatrix();
    add.getArray()[4] = 15;
    matrix.setScale(2, .5f, 0, 1);
    matrix.preConcat(add);
    check(matrix.getArray()[4] == 30);
    matrix.postConcat(add);
    check(matrix.getArray()[4] == 45);
    paint.setColorFilter(new ColorMatrixColorFilter(values));
    matrix.reset();
    c.drawPaint(paint);
    pixel(0xff933300, image.getPixel(2, 0), 0);
    matrix.setRotate(2, 90);
    check(matrix.getArray()[1] == 1 && matrix.getArray()[5] == -1);
    matrix.setConcat(matrix, matrix);
    check(matrix.getArray()[0] == -1 && matrix.getArray()[6] == -1);
    matrix.setRGB2YUV();
    copy.setYUV2RGB();
    matrix.postConcat(copy);
    for (int i = 0; i < 20; ++i)
      check(Math.abs(values[i] - (i % 6 == 0 ? 1 : 0)) < 0.0001);
    try {
      new ColorMatrixColorFilter(new float[19]);
      throw new AssertionError("short color matrix");
    } catch (ArrayIndexOutOfBoundsException expected) {
      ++checks;
    }
  }

  public static void main(String[] args) {
    modes();
    opaque();
    transparent();
    filters();
    matrices();
    System.out.println("CASES blend checks " + checks);
  }
}
