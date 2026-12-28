package android.graphics;

import java.awt.geom.AffineTransform;
import java.awt.geom.NoninvertibleTransformException;

public class LinearGradient extends Shader {
  private final Gradient gradient;
  private final double x, y, dx, dy;

  public LinearGradient(float x0, float y0, float x1, float y1, int first, int last, TileMode tile) {
    this(x0, y0, x1, y1, new int[]{first, last}, null, tile);
  }
  public LinearGradient(float x0, float y0, float x1, float y1, long first, long last, TileMode tile) {
    this(x0, y0, x1, y1, new long[]{first, last}, null, tile);
  }
  public LinearGradient(float x0, float y0, float x1, float y1, int[] colors, float[] stops, TileMode tile) {
    this(x0, y0, x1, y1, Gradient.pack(colors), stops, tile);
  }
  public LinearGradient(float x0, float y0, float x1, float y1, long[] colors, float[] stops, TileMode tile) {
    gradient = new Gradient(colors, stops, tile);
    x = x0;
    y = y0;
    dx = x1 - x;
    dy = y1 - y;
  }
  @Override boolean opaque() { return gradient.opaque; }
  @Override boolean cacheable() { return true; }
  @Override Sampler sampler(AffineTransform device, boolean linear, int color) throws NoninvertibleTransformException {
    double length = dx * dx + dy * dy;
    if (length == 0) {
      int value = gradient.constant();
      return (a, b) -> value;
    }
    // Project the inverse matrix onto the gradient axis once per draw.
    var m = device.createInverse();
    double u = (m.getScaleX() * dx + m.getShearY() * dy) / length;
    double v = (m.getShearX() * dx + m.getScaleY() * dy) / length;
    double w = ((m.getTranslateX() - x) * dx + (m.getTranslateY() - y) * dy) / length;
    return new Sampler() {
      @Override public int color(double a, double b) {
        return gradient.color(a * u + b * v + w);
      }
      @Override public void shade(int[] out, int offset, int stride, int x, int y, int width, int height) {
        if (u == 0) {
          for (int i = 0; i < height; ++i, offset += stride)
            java.util.Arrays.fill(out, offset, offset + width, color(x + .5, y + i + .5));
        } else if (v == 0) {
          Sampler.super.shade(out, offset, stride, x, y, width, 1);
          for (int i = 1; i < height; ++i)
            System.arraycopy(out, offset, out, offset + i * stride, width);
        } else {
          Sampler.super.shade(out, offset, stride, x, y, width, height);
        }
      }
    };
  }
}
