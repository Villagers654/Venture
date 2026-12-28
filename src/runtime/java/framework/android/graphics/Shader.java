package android.graphics;

import java.awt.geom.AffineTransform;
import java.awt.geom.NoninvertibleTransformException;

public class Shader {
  public enum TileMode { CLAMP, REPEAT, MIRROR, DECAL }
  private volatile Matrix localMatrix;
  public Shader() {}
  public boolean getLocalMatrix(Matrix out) {
    Matrix local = localMatrix;
    if (local == null) return false;
    out.set(local);
    return true;
  }
  public void setLocalMatrix(Matrix matrix) {
    Matrix local = localMatrix;
    if (matrix == null || matrix.isIdentity()) localMatrix = null;
    else if (local == null || !local.transform().equals(matrix.transform())) localMatrix = new Matrix(matrix);
  }

  interface Sampler {
    int color(double x, double y);
    default void begin(int width, int height) {}

    default void shade(int[] out, int offset, int stride, int x, int y, int width, int height) {
      for (int row = 0; row < height; ++row, offset += stride) {
        for (int i = 0; i < width; ++i)
          out[offset + i] = color(x + i + .5, y + row + .5);
      }
    }
  }
  static final Sampler EMPTY = (x, y) -> 0;

  // A draw owns its transformation snapshot. A ComposeShader passes that
  // snapshot down to each child before applying the child's own matrix.
  final Matrix local() { return localMatrix; }
  final Sampler prepare(AffineTransform canvas, boolean linear, int color, Matrix local) {
    var device = new AffineTransform(canvas);
    if (local != null) device.concatenate(local.transform());
    try {
      return sampler(device, linear, color);
    } catch (NoninvertibleTransformException ignored) {
      return EMPTY;
    }
  }
  Sampler sampler(AffineTransform device, boolean linear, int color) throws NoninvertibleTransformException {
    return (x, y) -> color | 0xff000000;
  }
  boolean opaque() { return false; }
  boolean cacheable() { return false; }
}
