package android.graphics;

import java.awt.geom.AffineTransform;

// AOSP graphics/java/android/graphics/Matrix.java, for the affine subset Canvas
// and Path apply (no perspective). pre* applies before the current matrix,
// post* after it, as in Skia.
public class Matrix {
  public static final int MSCALE_X = 0, MSKEW_X = 1, MTRANS_X = 2, MSKEW_Y = 3, MSCALE_Y = 4,
      MTRANS_Y = 5, MPERSP_0 = 6, MPERSP_1 = 7, MPERSP_2 = 8;
  private final AffineTransform transform = new AffineTransform();
  public Matrix() {}
  public Matrix(Matrix source) {
    if (source != null) set(source);
  }
  AffineTransform transform() {
    return transform;
  }
  public boolean isIdentity() {
    return transform.isIdentity();
  }
  public void reset() {
    transform.setToIdentity();
  }
  public void set(Matrix source) {
    if (source == null) reset();
    else transform.setTransform(source.transform);
  }
  public void setTranslate(float dx, float dy) {
    transform.setToTranslation(dx, dy);
  }
  public void setScale(float sx, float sy) {
    transform.setToScale(sx, sy);
  }
  public void setScale(float sx, float sy, float px, float py) {
    transform.setToTranslation(px, py);
    transform.scale(sx, sy);
    transform.translate(-px, -py);
  }
  public void setRotate(float degrees) {
    transform.setToRotation(Math.toRadians(degrees));
  }
  public void setRotate(float degrees, float px, float py) {
    transform.setToRotation(Math.toRadians(degrees), px, py);
  }
  public boolean preTranslate(float dx, float dy) {
    transform.translate(dx, dy);
    return true;
  }
  public boolean preScale(float sx, float sy) {
    transform.scale(sx, sy);
    return true;
  }
  public boolean preRotate(float degrees) {
    transform.rotate(Math.toRadians(degrees));
    return true;
  }
  public boolean preConcat(Matrix other) {
    transform.concatenate(other.transform);
    return true;
  }
  public boolean postTranslate(float dx, float dy) {
    transform.preConcatenate(AffineTransform.getTranslateInstance(dx, dy));
    return true;
  }
  public boolean postScale(float sx, float sy) {
    transform.preConcatenate(AffineTransform.getScaleInstance(sx, sy));
    return true;
  }
  public boolean postRotate(float degrees) {
    transform.preConcatenate(AffineTransform.getRotateInstance(Math.toRadians(degrees)));
    return true;
  }
  public boolean postConcat(Matrix other) {
    transform.preConcatenate(other.transform);
    return true;
  }
  // The nine values in Android's row-major order; the perspective row of the
  // affine subset is always 0, 0, 1, and setValues ignores it.
  public void getValues(float[] values) {
    if (values.length < 9) throw new ArrayIndexOutOfBoundsException();
    values[MSCALE_X] = (float) transform.getScaleX();
    values[MSKEW_X] = (float) transform.getShearX();
    values[MTRANS_X] = (float) transform.getTranslateX();
    values[MSKEW_Y] = (float) transform.getShearY();
    values[MSCALE_Y] = (float) transform.getScaleY();
    values[MTRANS_Y] = (float) transform.getTranslateY();
    values[MPERSP_0] = 0;
    values[MPERSP_1] = 0;
    values[MPERSP_2] = 1;
  }
  public void setValues(float[] values) {
    if (values.length < 9) throw new ArrayIndexOutOfBoundsException();
    transform.setTransform(values[MSCALE_X], values[MSKEW_Y], values[MSKEW_X], values[MSCALE_Y],
        values[MTRANS_X], values[MTRANS_Y]);
  }
  public void mapPoints(float[] points) {
    transform.transform(points, 0, points, 0, points.length / 2);
  }
  private static void checkArrays(float[] dst, int dstIndex, float[] src, int srcIndex, int count) {
    // Validate both ranges before writing. A pair count must fit in an int
    // after doubling, even if adding an index would hide the overflow.
    int srcEnd = srcIndex + count * 2, dstEnd = dstIndex + count * 2;
    if ((srcIndex | dstIndex | count | srcEnd | dstEnd) < 0 || count > Integer.MAX_VALUE / 2
        || srcEnd > src.length || dstEnd > dst.length) {
      throw new ArrayIndexOutOfBoundsException();
    }
  }
  public void mapPoints(float[] dst, float[] src) {
    if (dst.length != src.length) throw new ArrayIndexOutOfBoundsException();
    mapPoints(dst, 0, src, 0, dst.length / 2);
  }
  public void mapPoints(float[] dst, int dstIndex, float[] src, int srcIndex, int pointCount) {
    checkArrays(dst, dstIndex, src, srcIndex, pointCount);
    transform.transform(src, srcIndex, dst, dstIndex, pointCount);
  }
  public void mapVectors(float[] vectors) {
    mapVectors(vectors, 0, vectors, 0, vectors.length / 2);
  }
  public void mapVectors(float[] dst, float[] src) {
    if (dst.length != src.length) throw new ArrayIndexOutOfBoundsException();
    mapVectors(dst, 0, src, 0, dst.length / 2);
  }
  public void mapVectors(float[] dst, int dstIndex, float[] src, int srcIndex, int vectorCount) {
    checkArrays(dst, dstIndex, src, srcIndex, vectorCount);
    if (vectorCount == 0) return;
    // SkMatrix maps vectors with the translation cleared to positive zero.
    float sx = (float) transform.getScaleX(), sy = (float) transform.getScaleY();
    float kx = (float) transform.getShearX(), ky = (float) transform.getShearY();
    int length = vectorCount * 2;
    boolean diagonal = kx == 0 && ky == 0;
    if (diagonal && sx == 1 && sy == 1) {
      System.arraycopy(src, srcIndex, dst, dstIndex, length);
      return;
    }
    // As with AffineTransform.transform, a forward overlap would overwrite
    // unread source pairs. Move the input first, then work in place.
    if (src == dst && srcIndex < dstIndex && dstIndex < srcIndex + length) {
      System.arraycopy(src, srcIndex, dst, dstIndex, length);
      srcIndex = dstIndex;
    }
    for (int i = 0; i < vectorCount; ++i) {
      float x = src[srcIndex++], y = src[srcIndex++];
      if (diagonal) {
        dst[dstIndex++] = x * sx + 0f;
        dst[dstIndex++] = y * sy + 0f;
      } else {
        dst[dstIndex++] = x * sx + y * kx + 0f;
        dst[dstIndex++] = x * ky + y * sy + 0f;
      }
    }
  }
  // How setRectToRect fits a source rectangle into a destination (Thumper
  // loads the enum with its views).
  public enum ScaleToFit { FILL, START, CENTER, END }
  // Skia's SkMatrix::setRectToRect: an empty source resets and fails; an empty
  // destination scales to nothing. FILL scales each axis on its own; the others
  // keep the aspect ratio and put the leftover space after, around or before.
  public boolean setRectToRect(RectF src, RectF dst, ScaleToFit stf) {
    if (src == null || dst == null || stf == null) throw new NullPointerException();
    if (src.isEmpty()) {
      reset();
      return false;
    }
    if (dst.isEmpty()) {
      transform.setTransform(0, 0, 0, 0, 0, 0);
      return true;
    }
    float sx = dst.width() / src.width(), sy = dst.height() / src.height();
    if (stf != ScaleToFit.FILL) sx = sy = Math.min(sx, sy);
    float tx = dst.left - src.left * sx, ty = dst.top - src.top * sy;
    if (stf == ScaleToFit.CENTER || stf == ScaleToFit.END) {
      float dx = dst.width() - src.width() * sx, dy = dst.height() - src.height() * sy;
      if (stf == ScaleToFit.CENTER) {
        dx *= 0.5f;
        dy *= 0.5f;
      }
      tx += dx;
      ty += dy;
    }
    transform.setTransform(sx, 0, 0, sy, tx, ty);
    return true;
  }
  // Used only for a synchronous AffineTransform call on a plain Matrix.
  private static final ThreadLocal<float[]> diagonal = ThreadLocal.withInitial(() -> new float[4]);
  // An axis-aligned transformation only needs the two diagonal corners.
  // Read both before updating dst, as it can be the source rectangle.
  private boolean tryMapAxes(RectF dst, RectF src, boolean swap) {
    double sx = swap ? transform.getShearX() : transform.getScaleX();
    double sy = swap ? transform.getShearY() : transform.getScaleY();
    if (sx == 0 || sy == 0) return false;
    double x0 = sx * (swap ? src.top : src.left);
    double x1 = sx * (swap ? src.bottom : src.right);
    double y0 = sy * (swap ? src.left : src.top);
    double y1 = sy * (swap ? src.right : src.bottom);
    double tx = transform.getTranslateX(), ty = transform.getTranslateY();
    if (canTranslate(x0, tx) && canTranslate(y0, ty) && canTranslate(x1, tx) && canTranslate(y1, ty)) {
      dst.set((float) (Math.min(x0, x1) + tx), (float) (Math.min(y0, y1) + ty),
          (float) (Math.max(x0, x1) + tx), (float) (Math.max(y0, y1) + ty));
      return true;
    }
    // A hidden zero coefficient can contribute either sign of zero.
    // On one side of each axis that contribution is constant.
    if (!sameSide(src.left, src.right) || !sameSide(src.top, src.bottom)) return false;
    float[] p = diagonal.get();
    p[0] = src.left;
    p[1] = src.top;
    p[2] = src.right;
    p[3] = src.bottom;
    transform.transform(p, 0, p, 0, 2);
    dst.set(Math.min(p[0], p[2]), Math.min(p[1], p[3]), Math.max(p[0], p[2]), Math.max(p[1], p[3]));
    return true;
  }
  private static boolean sameSide(float a, float b) {
    // Compare sign bits, including for positive and negative zero.
    return (Float.floatToRawIntBits(a) ^ Float.floatToRawIntBits(b)) >= 0;
  }
  // After composition, AffineTransform's internal state can affect
  // signed zeros and NaNs even if its visible coefficients agree. Use
  // the original point mapper for those boundary values.
  private static boolean canTranslate(double v, double shift) {
    return Double.isFinite(v) && (shift != 0 || Double.doubleToRawLongBits(v) != Double.doubleToRawLongBits(-0.0));
  }
  // The extrema of a*x + b*y over a rectangle are the sums of the
  // independent extrema of a*x and b*y. Keep the same operation order
  // and double intermediates as AffineTransform.transform.
  private boolean tryMapSkew(RectF dst, RectF src) {
    double ax = transform.getScaleX() * src.left, bx = transform.getScaleX() * src.right;
    double cx = transform.getShearX() * src.top, dx = transform.getShearX() * src.bottom;
    double ay = transform.getShearY() * src.left, by = transform.getShearY() * src.right;
    double cy = transform.getScaleY() * src.top, dy = transform.getScaleY() * src.bottom;
    double l = Math.min(ax, bx) + Math.min(cx, dx), r = Math.max(ax, bx) + Math.max(cx, dx);
    double t = Math.min(ay, by) + Math.min(cy, dy), b = Math.max(ay, by) + Math.max(cy, dy);
    double tx = transform.getTranslateX(), ty = transform.getTranslateY();
    if (!(canTranslate(l, tx) && canTranslate(t, ty) && canTranslate(r, tx) && canTranslate(b, ty))) return false;
    dst.set((float) (l + tx), (float) (t + ty), (float) (r + tx), (float) (b + ty));
    return true;
  }
  public boolean mapRect(RectF dst, RectF src) {
    if (dst == null || src == null) throw new NullPointerException();
    // Preserve mapPoints and rectStaysRect callbacks for subclasses.
    boolean scale = getClass() == Matrix.class && transform.getShearX() == 0 && transform.getShearY() == 0;
    if (scale) {
      if (tryMapAxes(dst, src, false)) return true;
    } else if (getClass() == Matrix.class) {
      if (transform.getScaleX() == 0 && transform.getScaleY() == 0) {
        if (tryMapAxes(dst, src, true)) return rectStaysRect();
      } else if (tryMapSkew(dst, src)) {
        return false;
      }
    }
    float[] corners = {src.left, src.top, src.right, src.top, src.right, src.bottom, src.left, src.bottom};
    mapPoints(corners);
    float l = corners[0], t = corners[1], r = corners[0], b = corners[1];
    for (int i = 2; i < 8; i += 2) {
      l = Math.min(l, corners[i]);
      r = Math.max(r, corners[i]);
      t = Math.min(t, corners[i + 1]);
      b = Math.max(b, corners[i + 1]);
    }
    dst.set(l, t, r, b);
    // SkMatrix::mapRect also accepts collapsed scale axes.
    return scale || rectStaysRect();
  }
  public boolean mapRect(RectF rect) {
    return mapRect(rect, rect);
  }
  public boolean rectStaysRect() {
    double a = transform.getScaleX(), b = transform.getShearX(), c = transform.getShearY(), d = transform.getScaleY();
    return (b == 0 && c == 0 && a != 0 && d != 0) || (a == 0 && d == 0 && b != 0 && c != 0);
  }
  public boolean invert(Matrix inverse) {
    try {
      AffineTransform inverted = transform.createInverse();
      if (inverse != null) inverse.transform.setTransform(inverted);
      return true;
    } catch (java.awt.geom.NoninvertibleTransformException e) {
      return false;
    }
  }
  @Override public boolean equals(Object o) {
    return o instanceof Matrix m && m.transform.equals(transform);
  }
  @Override public int hashCode() {
    return transform.hashCode();
  }
}
