package android.graphics;

import java.awt.geom.AffineTransform;
import java.awt.geom.NoninvertibleTransformException;

public class SweepGradient extends Shader {
  private final Gradient gradient;
  private final float centerX, centerY;

  public SweepGradient(float cx, float cy, int first, int last) {
    this(cx, cy, new int[]{first, last}, null);
  }
  public SweepGradient(float cx, float cy, long first, long last) {
    this(cx, cy, new long[]{first, last}, null);
  }
  public SweepGradient(float cx, float cy, int[] colors, float[] stops) {
    this(cx, cy, Gradient.pack(colors), stops);
  }
  public SweepGradient(float cx, float cy, long[] colors, float[] stops) {
    gradient = new Gradient(colors, stops, TileMode.CLAMP);
    centerX = cx;
    centerY = cy;
  }
  @Override boolean opaque() { return gradient.opaque; }
  @Override boolean cacheable() { return true; }
  @Override Sampler sampler(AffineTransform device, boolean linear, int color) throws NoninvertibleTransformException {
    device.translate(centerX, centerY);
    var m = device.createInverse();
    return new Sampler() {
      private int[] table;
      private boolean attempted;

      @Override public void begin(int width, int height) {
        long size = (long) width * height;
        if (!attempted && size >= 32768) {
          attempted = true;
          table = palette(size);
        }
      }
      @Override public int color(double x, double y) {
        double u = x * m.getScaleX() + y * m.getShearX() + m.getTranslateX();
        double v = x * m.getShearY() + y * m.getScaleY() + m.getTranslateY();
        return gradient.color(turns(u, v));
      }
      @Override public void shade(int[] out, int offset, int stride, int x, int y, int width, int height) {
        if (table == null) {
          Sampler.super.shade(out, offset, stride, x, y, width, height);
          return;
        }
        for (int row = 0; row < height; ++row, offset += stride) {
          double a = (y + row + .5) * m.getShearX(), b = (y + row + .5) * m.getScaleY();
          for (int i = 0; i < width; ++i) {
            double u = (x + i + .5) * m.getScaleX() + a + m.getTranslateX();
            double v = (x + i + .5) * m.getShearY() + b + m.getTranslateY();
            double h = Math.abs(v);
            int bin = (int) (h * BINS / (Math.abs(u) + h));
            int q = (u < 0 ? BINS : 0) + (v < 0 ? BINS * 2 : 0);
            int pixel = bin < BINS ? table[q + bin] : 0;
            out[offset + i] = pixel != 0 ? pixel : gradient.color(turns(u, v));
          }
        }
      }
    };
  }

  // For large or repeatedly animated sweeps, index by the direction
  // |y| / (|x| + |y|). The 64 KiB table depends only on the stops, so
  // it survives rotation. A bin touching a color change takes the exact
  // path. Expand each angular interval by the error bound of turns().
  private static final int BINS = 4096;
  private static final int[] PENDING = new int[0];
  private int[] palette;

  private int[] palette(long size) {
    synchronized (gradient) {
      if (palette == null && size < 262144) {
        palette = PENDING;
        return null;
      }
      if (palette == null || palette == PENDING) {
        int[] colors = new int[4 * BINS];
        double start = 0;
        for (int i = 0; i < BINS; ++i) {
          double end = Math.atan2(i + 1, BINS - i - 1) / (2 * Math.PI);
          double a = Math.max(0, start - 3e-8), b = Math.min(.25, end + 3e-8);
          colors[i] = gradient.flatColor(a, b);
          colors[BINS + i] = gradient.flatColor(.5 - b, .5 - a);
          colors[2 * BINS + i] = gradient.flatColor(1 - b, 1 - a);
          colors[3 * BINS + i] = gradient.flatColor(.5 + a, .5 + b);
          start = end;
        }
        palette = colors;
      }
      return palette;
    }
  }

  // Measure clockwise turns from the positive x axis. Reducing atan to
  // [-tan(pi/8), tan(pi/8)] bounds the Taylor remainder by |t|^15 / 15.
  private static double turns(double x, double y) {
    double a = Math.abs(x), b = Math.abs(y);
    if (a == 0 && b == 0) return 0;
    double t = Math.min(a, b) / Math.max(a, b);
    boolean diagonal = t > .414213562373095;
    if (diagonal) t = (t - 1) / (t + 1);
    double q = t * t;
    double angle = t * (1 - q * (1.0/3 - q * (1.0/5 - q * (1.0/7
        - q * (1.0/9 - q * (1.0/11 - q/13)))))) / (2 * Math.PI);
    if (diagonal) angle += .125;
    if (b > a) angle = .25 - angle;
    if (x < 0) angle = .5 - angle;
    return y < 0 ? 1 - angle : angle;
  }
}
