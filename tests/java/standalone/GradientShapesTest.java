import android.R;
import android.content.res.ColorStateList;
import android.graphics.*;
import android.graphics.drawable.*;

public class GradientShapesTest {
  private static final int WHITE = -1, RED = 0xffff0000, GREEN = 0xff00ff00, BLUE = 0xff0000ff;
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("shape check " + checks);
    ++checks;
  }
  private static Bitmap image(int w, int h) { return Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888); }
  private static void pixel(Bitmap image, int x, int y, int expected) {
    int value = image.getPixel(x, y);
    if (value != expected) throw new AssertionError("pixel " + x + "," + y + " was "
        + Integer.toHexString(value) + " expected " + Integer.toHexString(expected));
    ++checks;
  }
  private static void strokes() {
    Paint p = new Paint();
    check(p.getStrokeMiter() == 4 && p.getPathEffect() == null);
    p.setStrokeWidth(6);
    p.setStrokeWidth(-1);
    p.setStrokeMiter(2);
    p.setStrokeJoin(Paint.Join.ROUND);
    p.setStyle(Paint.Style.STROKE);
    p.setColor(RED);
    check(p.getStrokeWidth() == 6 && p.getStrokeMiter() == 2);
    Path src = new Path(), dst = new Path();
    src.moveTo(12, 8);
    src.lineTo(48, 8);
    RectF bounds = new RectF();
    check(p.getFillPath(src, dst));
    dst.computeBounds(bounds, true);
    check(bounds.equals(new RectF(12, 5, 48, 11)));
    p.setStrokeCap(Paint.Cap.SQUARE);
    check(p.getFillPath(src, dst));
    dst.computeBounds(bounds, true);
    check(bounds.equals(new RectF(9, 5, 51, 11)));
    p.setStrokeCap(Paint.Cap.BUTT);
    float[] lengths = {6, 6};
    DashPathEffect dash = new DashPathEffect(lengths, -12);
    lengths[0] = 1;
    check(p.setPathEffect(dash) == dash && p.getPathEffect() == dash);
    Paint copy = new Paint(p);
    check(p.getFillPath(src, src));
    Bitmap out = image(64, 40);
    Canvas c = new Canvas(out);
    c.drawLine(12, 8, 48, 8, copy);
    p.reset();
    check(p.getPathEffect() == null && copy.getPathEffect() == dash && p.getStrokeMiter() == 4);
    p.setColor(GREEN);
    c.translate(0, 10);
    c.drawPath(src, p);
    copy.setPathEffect(new DashPathEffect(new float[]{6, 6}, 6));
    c.drawLine(12, 18, 48, 18, copy);
    for (int x = 0; x < 64; ++x) {
      boolean on = x >= 12 && x < 48 && x % 12 < 6;
      pixel(out, x, 8, on ? RED : 0);
      pixel(out, x, 18, on ? GREEN : 0);
      pixel(out, x, 28, !on && x >= 12 && x < 48 ? RED : 0);
    }
    copy.setPathEffect(null);
    copy.setStrokeWidth(0);
    check(!copy.getFillPath(src, dst) && !dst.isEmpty());
    copy.setStyle(Paint.Style.FILL_AND_STROKE);
    copy.setStrokeWidth(4);
    src.rewind();
    src.addRect(12, 8, 48, 28, Path.Direction.CW);
    check(copy.getFillPath(src, dst));
    dst.computeBounds(bounds, true);
    check(bounds.equals(new RectF(10, 6, 50, 30)));
    boolean failed = false;
    try { new DashPathEffect(new float[]{2}, 0); }
    catch (ArrayIndexOutOfBoundsException expected) { failed = true; }
    check(failed);
  }
  private static void linesAndPoints() {
    float[] xy = {17, 13, 3, 4, 31, 28, 5, 28, 28, 4, 31, 10, 2, 10, 9, 10};
    for (int i = 0; i < 24; ++i) {
      Paint p = new Paint(i % 2);
      p.setStrokeWidth(i / 6 * 2);
      p.setColor(0x9166ccdd);
      p.setStrokeCap(Paint.Cap.values()[i % 3]);
      if ((i & 4) != 0) p.setPathEffect(new DashPathEffect(new float[]{5, 3}, 1));
      Bitmap batch = image(40, 40), single = image(40, 40);
      Canvas left = new Canvas(batch), right = new Canvas(single);
      left.rotate(15, 17, 17);
      right.rotate(15, 17, 17);
      left.drawLines(xy, 2, 13, p);
      for (int j = 2; j < 14; j += 4) right.drawLine(xy[j], xy[j + 1], xy[j + 2], xy[j + 3], p);
      check(batch.sameAs(single));
      left.drawPoints(xy, 2, 13, p);
      for (int j = 2; j < 14; j += 2) right.drawPoint(xy[j], xy[j + 1], p);
      check(batch.sameAs(single));
    }
    Bitmap tiny = image(16, 16);
    Canvas c = new Canvas(tiny);
    Paint p = new Paint();
    p.setColor(BLUE);
    c.scale(3, 2);
    c.drawPoint(2, 3, p);
    for (int y = 0; y < 16; ++y) for (int x = 0; x < 16; ++x)
      pixel(tiny, x, y, x == 6 && y == 6 ? BLUE : 0);
    Bitmap hair = image(36, 14);
    Canvas thin = new Canvas(hair);
    for (Paint.Cap cap : Paint.Cap.values()) {
      p.setStrokeCap(cap);
      hair.eraseColor(0);
      thin.drawLine(7, 4, 32, 4, p);
      for (int x = 0; x < 36; ++x) pixel(hair, x, 4, x >= 7 && x < 32 ? BLUE : 0);
    }
    boolean failed = false;
    try { c.drawLines(xy, 2, Integer.MAX_VALUE, p); }
    catch (IndexOutOfBoundsException expected) { failed = true; }
    check(failed);
  }
  private static void turnedClips() {
    // A square cap on a diagonal can extend by more than half the stroke
    // width along an axis. Intersect the actual coverage with a separate mask.
    for (int i = 0; i < 32; ++i) {
      Bitmap[] result = {image(96, 96), image(96, 96), image(96, 96)};
      Paint p = new Paint(i % 2);
      p.setColor(GREEN);
      p.setStrokeWidth(14);
      p.setStrokeCap(Paint.Cap.SQUARE);
      for (int j = 0; j < 3; ++j) {
        Canvas c = new Canvas(result[j]);
        int save = c.save();
        c.translate(48, 48);
        c.rotate(7 + (i % 8) * 13);
        if ((i & 8) != 0) c.skew(.27f, -.14f);
        if (j != 0) check(c.clipRect(-25, -25, 25, 25));
        if (j == 1) c.drawColor(WHITE);
        else if ((i & 16) == 0) c.drawLine(-17, -17, 17, 17, p);
        else c.drawLines(new float[]{17, -17, -17, 17, -17, -17, 17, 17}, p);
        c.restoreToCount(save);
        check(c.getSaveCount() == 1);
      }
      int removed = 0;
      for (int y = 0; y < 96; ++y) for (int x = 0; x < 96; ++x) {
        int line = result[0].getPixel(x, y);
        boolean inside = result[1].getPixel(x, y) != 0;
        if (line != 0 && !inside) ++removed;
        pixel(result[2], x, y, inside ? line : 0);
      }
      check(removed > 0);
    }
  }

  private static Bitmap draw(Drawable d) {
    Bitmap b = image(72, 64);
    Canvas c = new Canvas(b);
    int save = c.getSaveCount();
    d.draw(c);
    check(save == c.getSaveCount());
    return b;
  }
  private static void shapes() {
    GradientDrawable d = new GradientDrawable();
    d.setBounds(6, 4, 66, 56);
    check(d.getColor() == null && d.getColors() == null && d.getIntrinsicWidth() == -1);
    check(d.getShape() == GradientDrawable.RECTANGLE && d.getOrientation() == GradientDrawable.Orientation.TOP_BOTTOM);
    check(d.getInnerRadiusRatio() == 3 && d.getThicknessRatio() == 9 && d.getThickness() == -1);
    pixel(draw(d), 17, 26, 0);
    d.setSize(42, 47);
    check(d.getIntrinsicWidth() == 42 && d.getIntrinsicHeight() == 47);
    d.setPadding(1, 2, 3, 4);
    Rect padding = new Rect();
    check(d.getPadding(padding) && padding.equals(new Rect(1, 2, 3, 4)));
    d.setColor(RED);
    check(d.getColor().getDefaultColor() == RED && d.getOpacity() == PixelFormat.OPAQUE);
    pixel(draw(d), 6, 4, RED);
    d.setCornerRadius(200);
    Outline outline = new Outline();
    d.getOutline(outline);
    check(outline.getRadius() == 26 && outline.getAlpha() == 1 && d.getCornerRadius() == 200);
    check(d.getOpacity() == PixelFormat.TRANSLUCENT);
    pixel(draw(d), 6, 4, 0);
    float[] corners = {19, 19, 0, 0, 0, 0, 0, 0};
    d.setCornerRadii(corners);
    corners[0] = 2;
    d.getCornerRadii()[0] = 13;
    check(d.getCornerRadii()[0] == 19);
    Bitmap a = draw(d);
    pixel(a, 6, 4, 0);
    pixel(a, 65, 4, RED);
    pixel(a, 6, 55, RED);
    d.setCornerRadius(0);
    check(d.getCornerRadii() == null);
    d.setStroke(8, GREEN);
    a = draw(d);
    pixel(a, 8, 30, GREEN);
    pixel(a, 16, 30, RED);
    d.setAlpha(128);
    a = draw(d);
    pixel(a, 24, 30, 0x80ff0000);
    pixel(a, 11, 30, 0x8000ff00);
    d.setAlpha(255);
    d.setTint(BLUE);
    a = draw(d);
    pixel(a, 8, 30, BLUE);
    pixel(a, 16, 30, BLUE);
    d.setColorFilter(WHITE, PorterDuff.Mode.SRC_IN);
    pixel(draw(d), 18, 24, WHITE);
    d.clearColorFilter();
    pixel(draw(d), 18, 24, BLUE);
    d.setTintList(null);
    ColorStateList fill = new ColorStateList(new int[][]{{R.attr.state_pressed}, {}}, new int[]{GREEN, BLUE});
    ColorStateList border = new ColorStateList(new int[][]{{-R.attr.state_focused}, {}}, new int[]{RED, WHITE});
    d.setColor(fill);
    d.setStroke(4, border);
    check(d.isStateful() && d.hasFocusStateSpecified());
    pixel(draw(d), 13, 29, BLUE);
    pixel(draw(d), 7, 29, RED);
    check(d.setState(new int[]{R.attr.state_pressed, R.attr.state_focused}));
    pixel(draw(d), 13, 29, GREEN);
    pixel(draw(d), 7, 29, WHITE);
    Drawable.ConstantState copy = d.getConstantState();
    d.mutate();
    d.setSize(42, 18);
    d.setPadding(0, 0, 0, 0);
    d.setShape(GradientDrawable.OVAL);
    d.setStroke(0, 0);
    a = draw(d);
    pixel(a, 6, 4, 0);
    pixel(a, 36, 31, GREEN);
    GradientDrawable original = (GradientDrawable) copy.newDrawable();
    check(original.getShape() == GradientDrawable.RECTANGLE && original.getIntrinsicHeight() == 47);
    check(original.getPadding(padding) && padding.equals(new Rect(1, 2, 3, 4)));
    original.setBounds(d.getBounds());
    pixel(draw(original), 7, 29, RED);
    d.setShape(GradientDrawable.LINE);
    d.setStroke(4, WHITE, 5, 3);
    a = draw(d);
    pixel(a, 10, 30, WHITE);
    pixel(a, 14, 30, 0);
    pixel(a, 14, 40, 0);
    d.setStroke(0, 0);
    d.setShape(GradientDrawable.RING);
    d.setColor(RED);
    d.setInnerRadius(12);
    d.setThickness(6);
    d.setLevel(2500);
    a = draw(d);
    pixel(a, 36, 30, 0);
    pixel(a, 46, 41, RED);
    pixel(a, 26, 41, 0);
    d.setLevel(10000);
    pixel(draw(d), 26, 19, RED);
    d.setLevel(0);
    pixel(draw(d), 46, 41, 0);
    boolean failed = false;
    try { d.setThicknessRatio(0); } catch (IllegalArgumentException expected) { failed = true; }
    check(failed);

    Bitmap b = image(48, 48);
    Canvas c = new Canvas(b);
    Paint p = new Paint();
    p.setColor(BLUE);
    c.drawDoubleRoundRect(new RectF(3, 3, 43, 43), 10, 10, new RectF(8, 8, 38, 38), 5, 5, p);
    pixel(b, 23, 4, BLUE);
    pixel(b, 3, 3, 0);
    pixel(b, 24, 24, 0);
  }

  private static void gradients() {
    int[] colors = {RED, GREEN, BLUE};
    float[] stops = {0, .27f, 1};
    GradientDrawable d = new GradientDrawable();
    d.setColors(colors, stops);
    check(d.getColor() == null && java.util.Arrays.equals(d.getColors(), colors));
    int[] returned = d.getColors();
    returned[1] = 0;
    check(d.getColors()[1] == GREEN);
    d.setBounds(4, 5, 68, 61);
    int l = 4, t = 5, r = 68, b = 61;
    for (GradientDrawable.Orientation orientation : GradientDrawable.Orientation.values()) {
      d.setOrientation(orientation);
      int[] axis = switch (orientation) {
        case TOP_BOTTOM -> new int[]{l, t, l, b};
        case TR_BL -> new int[]{r, t, l, b};
        case RIGHT_LEFT -> new int[]{r, t, l, t};
        case BR_TL -> new int[]{r, b, l, t};
        case BOTTOM_TOP -> new int[]{l, b, l, t};
        case BL_TR -> new int[]{l, b, r, t};
        case LEFT_RIGHT -> new int[]{l, t, r, t};
        case TL_BR -> new int[]{l, t, r, b};
      };
      check(d.getOrientation() == orientation);
      Shader reference = new LinearGradient(axis[0], axis[1], axis[2], axis[3],
          colors, stops, Shader.TileMode.CLAMP);
      matchesShader(d, reference);
    }
    d.setGradientCenter(.25f, .75f);
    d.setGradientRadius(37);
    check(d.getGradientRadius() == 0);
    d.setGradientType(GradientDrawable.RADIAL_GRADIENT);
    check(d.getGradientCenterX() == .25f && d.getGradientCenterY() == .75f);
    matchesShader(d, new RadialGradient(20, 47, 37, colors, stops, Shader.TileMode.CLAMP));
    d.setUseLevel(true);
    d.setLevel(5000);
    check(d.getUseLevel() && d.getGradientRadius() == 18.5f);
    matchesShader(d, new RadialGradient(20, 47, 18.5f, colors, stops, Shader.TileMode.CLAMP));
    d.setGradientType(GradientDrawable.SWEEP_GRADIENT);
    matchesShader(d, new SweepGradient(20, 47, new int[]{RED, GREEN, BLUE, BLUE}, new float[]{0, .25f, .5f, 1}));
    d.setUseLevel(false);
    matchesShader(d, new SweepGradient(20, 47, colors, stops));
    GradientDrawable fresh = (GradientDrawable) d.getConstantState().newDrawable();
    fresh.setBounds(d.getBounds());
    check(draw(fresh).sameAs(draw(d)));
    d.setColor(GREEN);
    pixel(draw(d), 38, 22, GREEN);
    check(d.getColors() == null && fresh.getColors()[0] == RED);
    d.setGradientType(GradientDrawable.LINEAR_GRADIENT);
    d.setOrientation(GradientDrawable.Orientation.LEFT_RIGHT);
    d.setBounds(0, 0, 64, 50);
    d.setColors(colors, stops);
    d.setUseLevel(true);
    for (int level : new int[]{0, 1, 2500, 4300, 9900, 10000, 2500}) {
      d.setLevel(level);
      matchesShader(d, new LinearGradient(0, 0, 64 * (level / 10000f), 0, colors, stops, Shader.TileMode.CLAMP));
    }
    d.setBounds(2, 2, 2, 2);
    check(draw(d).sameAs(image(72, 64)));
  }
  private static void matchesShader(GradientDrawable d, Shader shader) {
    Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
    p.setShader(shader);
    Bitmap expected = image(72, 64);
    new Canvas(expected).drawRect(d.getBounds(), p);
    Bitmap actual = draw(d);
    for (int y = 0; y < 64; ++y) for (int x = 0; x < 72; ++x)
      pixel(actual, x, y, expected.getPixel(x, y));
    check(actual.sameAs(draw(d)));
  }
  private static void rules() {
    for (int i = 0; i < 24; ++i) {
      boolean square = (i & 2) != 0;
      int half = 1 + (i / 4);
      Paint paint = new Paint(i % 2);
      paint.setColor(RED);
      paint.setStyle(Paint.Style.STROKE);
      paint.setStrokeWidth(half * 2);
      paint.setStrokeCap(square ? Paint.Cap.SQUARE : Paint.Cap.BUTT);
      Bitmap b = image(65, 65);
      Canvas c = new Canvas(b);
      c.translate(2, -3);
      c.clipRect(1, 8, 60, 64);
      c.drawLines(new float[]{56, 15, 6, 15, 18, 10, 18, 55, 20, 30, 20, 34}, 0, 8, paint);
      c.drawLine(36, 2, 36, 67, paint);
      int end = square ? half : 0;
      for (int y = 0; y < 65; ++y) for (int x = 0; x < 65; ++x) {
        boolean hor = x >= 8 - end && x < 58 + end && y >= 12 - half && y < 12 + half;
        boolean vert = x >= 20 - half && x < 20 + half && y >= 7 - end && y < 52 + end;
        boolean edge = x >= 38 - half && x < 38 + half;
        boolean clip = x >= 3 && x < 62 && y >= 5 && y < 61;
        pixel(b, x, y, clip && (hor || vert || edge) ? RED : 0);
      }
      check(paint.getStyle() == Paint.Style.STROKE);
    }
  }

  private static void roundLines() {
    for (int width = 1; width <= 16; ++width) {
      Bitmap out = image(43, 45);
      Paint p = new Paint();
      p.setStrokeCap(Paint.Cap.ROUND);
      p.setStrokeWidth(width);
      p.setColor(GREEN);
      Canvas c = new Canvas(out);
      c.drawLine(33, 10, 9, 10, p);
      c.drawLine(11, 23, 11, 34, p);
      for (int y = 0; y < 45; ++y) for (int x = 0; x < 43; ++x) {
        double h = Math.hypot(Math.max(0, Math.max(8.5 - x, x - 32.5)), y - 9.5);
        double v = Math.hypot(Math.max(0, Math.max(22.5 - y, y - 33.5)), x - 10.5);
        double distance = Math.min(h, v);
        if (Math.abs(distance - width * .5) > 1e-5) pixel(out, x, y, distance < width * .5 ? GREEN : 0);
      }
    }
  }

  private static void changingMasks() {
    int[] colors = {RED, BLUE, GREEN};
    Bitmap live = image(101, 91);
    Canvas shared = new Canvas(live);
    Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
    Matrix m = new Matrix();
    for (Shader shader : new Shader[]{
        new LinearGradient(1, 2, 69, 38, colors, null, Shader.TileMode.MIRROR),
        new RadialGradient(52, 47, 49, colors, null, Shader.TileMode.CLAMP),
        new SweepGradient(51, 45, colors, null)}) {
      p.setShader(shader);
      for (int i = 0; i < 144; ++i) {
        if (i % 36 == 20) {
          m.setRotate(i * 5, 38, 27);
          shader.setLocalMatrix(m);
        }
        live.eraseColor(i % 3 == 0 ? WHITE : 0);
        Bitmap expected = image(101, 91);
        expected.eraseColor(i % 3 == 0 ? WHITE : 0);
        Canvas cold = new Canvas(expected);
        p.setAlpha(i % 9 == 1 ? 150 : 255);
        for (Canvas c : new Canvas[]{shared, cold}) {
          int save = c.save();
          if (i % 7 == 0) c.clipRect(17, 11, 85, 74);
          if (i % 11 == 0) c.drawRect(0, 0, 99, 88, p);
          else if (i % 5 == 0) c.drawOval(7, 2, 89, 85, p);
          else c.drawArc(7, 3, 91, 87, i % 3 * 90, i % 4 * 85 + 18, true, p);
          c.restoreToCount(save);
        }
        check(live.sameAs(expected));
      }
    }
  }

  private static void translucentRules() {
    Bitmap actual = image(260, 13), expected = image(260, 13);
    Canvas a = new Canvas(actual), b = new Canvas(expected);
    Paint p = new Paint(), q = new Paint();
    q.setBlendMode(BlendMode.SRC_OVER);
    int[] colors = new int[260 * 13];
    for (int i = 0; i < colors.length; ++i)
      colors[i] = 0xff000000 | i % 256 << 16 | (255 - i % 256) << 8 | i * 147 & 255;
    for (int alpha = 0; alpha < 256; ++alpha) {
      int color = alpha << 24 | (alpha * 2975281 & 0xffffff);
      p.setColor(color);
      q.setColor(color);
      p.setStrokeWidth(4);
      q.setStrokeWidth(4);
      for (int mode = 0; mode < 4; ++mode) {
        actual.setPixels(colors, 0, 260, 0, 0, 260, 13);
        expected.setPixels(colors, 0, 260, 0, 0, 260, 13);
        if (mode == 3) {
          int[] mixed = colors.clone();
          for (int i = 0; i < mixed.length; ++i) mixed[i] = (i << 24) | (mixed[i] & 0xffffff);
          actual.setPixels(mixed, 0, 260, 0, 0, 260, 13);
          expected.setPixels(mixed, 0, 260, 0, 0, 260, 13);
        }
        // Hit a non-opaque pixel at the very end of the first row group.
        if (mode == 2) {
          actual.setPixel(258, 5, 0x40112233);
          expected.setPixel(258, 5, 0x40112233);
        }
        for (Canvas c : new Canvas[]{a, b}) {
          int mark = c.save();
          if (mode == 1) {
            c.clipRect(42, 5, 212, 10);
            c.translate(-2, 1);
          }
          Paint pen = c == a ? p : q;
          c.drawLine(-1, 4, 259, 4, pen);
          c.drawLines(new float[]{3, 5, 3, 12, 262, 8, 0, 8}, pen);
          c.drawRect(-5, 7, 265, 13, pen);
          int layer = c.save();
          c.clipRect(2, 1, 258, 5);
          c.drawPaint(pen);
          c.restoreToCount(layer);
          c.restoreToCount(mark);
        }
        check(actual.sameAs(expected));
        if (mode == 3) {
          a.drawColor(color);
          b.drawRect(0, 0, 260, 13, q);
          check(actual.sameAs(expected));
        }
      }
    }
  }

  public static void main(String[] args) {
    strokes();
    rules();
    roundLines();
    linesAndPoints();
    turnedClips();
    shapes();
    gradients();
    changingMasks();
    translucentRules();
    System.out.println("Gradient shape checks " + checks);
  }
}
