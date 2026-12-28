import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Matrix;
import android.graphics.Path;
import android.graphics.Rect;
import java.util.Random;

public class CanvasStateTest {
  private static final int INK = 0xffcc1188;
  private static int checks;

  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("canvas state check " + checks);
    ++checks;
  }
  private static void near(float actual, double expected) {
    if (!(Math.abs(actual - expected) < .0002 * Math.max(1, Math.abs(expected))))
      throw new AssertionError(actual + " vs " + expected + " on check " + checks);
    ++checks;
  }
  private static void at(Matrix m, float x, float y, double u, double v) {
    float[] point = {x, y};
    m.mapPoints(point);
    near(point[0], u);
    near(point[1], v);
  }

  private static void matrices() {
    Matrix m = new Matrix();
    check(Matrix.IDENTITY_MATRIX.isIdentity() && Matrix.IDENTITY_MATRIX.isAffine());
    try {
      Matrix.IDENTITY_MATRIX.preSkew(1, 0);
      throw new AssertionError("identity changed");
    } catch (IllegalStateException expected) { ++checks; }
    var output = new java.io.StringWriter();
    m.dump(new java.io.PrintWriter(output));
    check(output.toString().equals("[1.0, 0.0, 0.0][0.0, 1.0, 0.0][0.0, 0.0, 1.0]"));
    check(m.toString().equals("Matrix{" + m.toShortString() + "}"));
    m.setSkew(2, 3, 7, 8);
    at(m, 9, 5, 3, 11);
    m.setScale(-4, .25f);
    near(m.mapRadius(7), 7);
    m.setSinCos(1, 0, 3, 5);
    at(m, 8, 9, -1, 10);
    Matrix second = new Matrix(m);
    check(m.setConcat(second, m));
    at(m, 8, 9, -2, 1);
    check(m.setConcat(m, m));
    at(m, 8, 9, 8, 9);
    m.setTranslate(2, 3);
    m.postScale(-2, 3, 4, 5);
    at(m, 6, 8, -4, 23);
    m.setTranslate(2, 3);
    m.preScale(-2, 3, 4, 5);
    at(m, 6, 8, 2, 17);
    m.setTranslate(1, 4);
    m.preSkew(2, 3, 7, 8);
    at(m, 9, 5, 4, 15);
    m.setTranslate(1, 4);
    m.postSkew(2, 3, 7, 8);
    at(m, 9, 5, 12, 18);
    m.setTranslate(1, 4);
    m.preRotate(90, 3, 5);
    at(m, 8, 9, 0, 14);
    m.setTranslate(1, 4);
    m.postRotate(90, 3, 5);
    at(m, 8, 9, -5, 11);
    m.setSinCos(-1, 0);
    at(m, -3, 2, 2, 3);
    m.setSkew(0, 2);
    m.preSkew(1, 0);
    m.postSkew(0, -2);
    at(m, 4, 5, 9, 5);
  }

  private static void controlPoints() {
    Matrix m = new Matrix();
    float[] src = {7, 2, 3, 6, 3, 2, 7, 6, 7, 9};
    float[] out = {4, 5, 4, 13, -4, 5, -4, 13};
    check(m.setPolyToPoly(src, 1, out, 0, 1));
    at(m, 3, 4, 5, 6);
    check(m.setPolyToPoly(src, 1, out, 0, 2));
    at(m, 5, 6, -2, 11);
    check(m.setPolyToPoly(src, 1, out, 0, 4));
    at(m, 4, 5, 0, 9);
    Matrix saved = new Matrix(m);
    out[7] += 4;
    check(!m.setPolyToPoly(src, 1, out, 0, 4) && m.equals(saved));
    check(!m.setPolyToPoly(new float[6], 0, out, 1, 3) && m.equals(saved));
    check(!m.setPolyToPoly(new float[4], 0, out, 2, 2) && m.equals(saved));
    try {
      m.setPolyToPoly(src, 0, out, 0, 5);
      throw new AssertionError("point count");
    } catch (IllegalArgumentException expected) { ++checks; }
    try {
      m.setPolyToPoly(src, 1, out, 1, 4);
      throw new AssertionError("short mapping");
    } catch (ArrayIndexOutOfBoundsException expected) { ++checks; }
    check(m.equals(saved));
    check(m.setPolyToPoly(src, 0, out, 0, 0) && m.isIdentity());

    Random random = new Random(217);
    float[] pairs = new float[13];
    for (int i = 0; i < 12000; ++i) {
      int a = random.nextInt(33) - 16, b = random.nextInt(33) - 16;
      int c = random.nextInt(33) - 16, d = random.nextInt(33) - 16;
      int tx = random.nextInt(200) - 80, ty = random.nextInt(200) - 80;
      for (int j = 0; j < 6; j += 2) {
        float x = pairs[j] = src[1 + j], y = pairs[j + 1] = src[2 + j];
        pairs[7 + j] = a * x + c * y + tx;
        pairs[8 + j] = b * x + d * y + ty;
      }
      check(m.setPolyToPoly(pairs, 0, pairs, 7, 3));
      int x = random.nextInt(128) - 64, y = random.nextInt(128) - 64;
      at(m, x, y, a * x + c * y + tx, b * x + d * y + ty);
    }
  }

  private static void canvasStack() {
    Bitmap first = Bitmap.createBitmap(48, 48, Bitmap.Config.ARGB_8888);
    Canvas canvas = new Canvas(first);
    for (int pass = 0; pass < 48; ++pass) {
      int depth = 2 + pass * 7 % 93;
      Matrix[] transforms = new Matrix[depth];
      Rect[] clips = new Rect[depth];
      for (int i = 0; i < depth; ++i) {
        transforms[i] = canvas.getMatrix();
        clips[i] = canvas.getClipBounds();
        int saved = i % 9 == 3 ? canvas.saveLayerAlpha(0, 0, 40, 40, 157) : canvas.save();
        check(saved == i + 1);
        if (i % 3 == 0) canvas.clipRect(1, 0, 42, 38);
        if (i % 6 == 0) canvas.rotate(90, 19, 19);
        else canvas.translate(.125f, .25f);
      }
      canvas.drawColor(INK);
      for (int i = depth - 1; i >= 0; --i) {
        canvas.restore();
        check(canvas.getMatrix().equals(transforms[i]));
        check(canvas.getClipBounds().equals(clips[i]));
      }
      check(canvas.getSaveCount() == 1);
    }
    canvas.save();
    canvas.saveLayerAlpha(2, 3, 8, 10, 124);
    canvas.translate(5, 9);
    Bitmap second = Bitmap.createBitmap(8, 6, Bitmap.Config.ARGB_8888);
    canvas.setBitmap(second);
    check(canvas.getSaveCount() == 1 && canvas.getMatrix().isIdentity());
    check(canvas.getClipBounds().equals(new Rect(0, 0, 8, 6)));
    try {
      canvas.restore();
      throw new AssertionError("restored discarded layer");
    } catch (IllegalStateException expected) { ++checks; }
    for (int i = 0; i < 128; ++i) {
      int base = canvas.save();
      canvas.clipRect(2, 2, 5, 4);
      canvas.drawColor(INK);
      canvas.restoreToCount(base);
      check(second.getPixel(1, 1) == 0 && second.getPixel(2, 2) == INK);
    }
  }

  private static void alternatingClips() {
    Bitmap bitmap = Bitmap.createBitmap(40, 20, Bitmap.Config.ARGB_8888);
    Canvas c = new Canvas(bitmap);
    Path path = new Path();
    path.addRect(3, 1, 37, 19, Path.Direction.CW);
    for (int i = 0; i < 128; ++i) {
      bitmap.eraseColor(0);
      int left = (i * 7) % 19;
      int base = c.save();
      check(c.clipRect(left, 0, left + 17, 20));
      check(c.clipPath(path));
      Rect outer = c.getClipBounds();
      check(outer.equals(new Rect(Math.max(3, left), 1, left + 17, 19)));
      c.save();
      check(!c.clipRect(0, 0, 1, 1));
      c.drawColor(0xff000000);
      c.restore();
      check(c.getClipBounds().equals(outer));
      c.drawColor(INK);
      c.restoreToCount(base);
      for (int x = 0; x < 40; ++x) {
        check(bitmap.getPixel(x, 9) == (x >= outer.left && x < outer.right ? INK : 0));
        check(bitmap.getPixel(x, 0) == 0);
      }
    }
  }

  private static void translatedQueries() {
    Canvas c = new Canvas(Bitmap.createBitmap(23, 17, Bitmap.Config.ARGB_8888));
    Rect clip = new Rect();
    for (int i = -32; i <= 32; ++i) {
      float dx = i * .25f, dy = (5 - i) * .5f;
      int base = c.save();
      c.translate(dx, dy);
      check(c.getClipBounds(clip) && clip.equals(new Rect(Math.round(-dx), Math.round(-dy),
          Math.round(23 - dx), Math.round(17 - dy))));
      c.restoreToCount(base);

      base = c.save();
      c.clipRect(3, 5, 17, 9);
      c.translate(dx, dy);
      check(c.getClipBounds(clip) && clip.equals(new Rect(Math.round(3 - dx), Math.round(5 - dy),
          Math.round(17 - dx), Math.round(9 - dy))));
      check(c.quickReject(-1 - dx, 5 - dy, 2 - dx, 9 - dy));
      check(!c.quickReject(-1 - dx, 5 - dy, 2.25f - dx, 9 - dy));
      check(c.quickReject(18 - dx, 6 - dy, 24 - dx, 9 - dy));
      check(!c.quickReject(17.75f - dx, 6 - dy, 24 - dx, 9 - dy));
      check(c.quickReject(5 - dx, 7 - dy, 5 - dx, 8 - dy));
      c.clipRect(0, 0, 0, 0);
      check(!c.getClipBounds(clip) && clip.isEmpty());
      check(c.quickReject(-100, -100, 100, 100));
      c.restoreToCount(base);
    }
  }

  public static void main(String[] args) {
    matrices();
    controlPoints();
    canvasStack();
    alternatingClips();
    translatedQueries();
    System.out.println("CASES canvas state checks " + checks);
  }
}
