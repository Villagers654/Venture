package android.graphics;

import java.awt.geom.AffineTransform;
import java.awt.geom.NoninvertibleTransformException;

public class RadialGradient extends Shader {
  private final Gradient gradient;
  private final double x, y, radius, dx, dy, dr;

  public RadialGradient(float cx, float cy, float radius, int first, int last, TileMode tile) {
    this(cx, cy, radius, new int[]{first, last}, null, tile);
  }
  public RadialGradient(float cx, float cy, float radius, long first, long last, TileMode tile) {
    this(cx, cy, radius, new long[]{first, last}, null, tile);
  }
  public RadialGradient(float cx, float cy, float radius, int[] colors, float[] stops, TileMode tile) {
    this(cx, cy, radius, Gradient.pack(colors), stops, tile);
  }
  public RadialGradient(float cx, float cy, float radius, long[] colors, float[] stops, TileMode tile) {
    this(cx, cy, 0, cx, cy, radius, colors, stops, tile);
  }
  public RadialGradient(float x0, float y0, float r0, float x1, float y1, float r1,
                        long[] colors, float[] stops, TileMode tile) {
    if (r0 < 0 || r1 <= 0) throw new IllegalArgumentException("Invalid radial gradient radii");
    gradient = new Gradient(colors, stops, tile);
    x = x0;
    y = y0;
    radius = r0;
    dx = x1 - x;
    dy = y1 - y;
    dr = r1 - radius;
  }
  @Override boolean opaque() { return gradient.opaque && dx == 0 && dy == 0; }
  @Override boolean cacheable() { return true; }
  @Override Sampler sampler(AffineTransform device, boolean linear, int color) throws NoninvertibleTransformException {
    device.translate(x, y);
    var m = device.createInverse();
    if (dx == 0 && dy == 0) {
      int inner = dr == 0 ? gradient.insideCircle() : 0;
      int outer = dr == 0 ? gradient.constant() : 0;
      return (u, v) -> {
        double x = u * m.getScaleX() + v * m.getShearX() + m.getTranslateX();
        double y = u * m.getShearY() + v * m.getScaleY() + m.getTranslateY();
        double distance = Math.sqrt(x * x + y * y);
        return dr == 0 ? (distance < radius ? inner : outer) : gradient.color((distance - radius) / dr);
      };
    }
    double a = dx * dx + dy * dy - dr * dr;
    return (u, v) -> {
      double x = u * m.getScaleX() + v * m.getShearX() + m.getTranslateX();
      double y = u * m.getShearY() + v * m.getScaleY() + m.getTranslateY();
      // Intersect the sample point with the moving circle. A negative
      // radius is the opposite cone and cannot contribute a color.
      double b = dx * x + dy * y + radius * dr;
      double c = x * x + y * y - radius * radius;
      double d = b * b - a * c;
      if (d < 0) return 0;
      double t;
      if (a == 0) {
        if (b == 0) return 0;
        t = c / (2 * b);
      } else {
        double root = Math.copySign(Math.sqrt(d), a);
        t = (b + root) / a;
        if (radius + dr * t < 0) t = (b - root) / a;
      }
      return radius + dr * t >= 0 ? gradient.color(t) : 0;
    };
  }
}
