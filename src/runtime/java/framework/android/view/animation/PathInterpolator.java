package android.view.animation;

import android.content.Context;
import android.graphics.Path;
import android.util.AttributeSet;
import android.util.PathParser;
import android.view.InflateException;

public class PathInterpolator extends BaseInterpolator {
  private final float[] points;
  private final int[] bins;
  private static final String ANDROID = "http://schemas.android.com/apk/res/android";

  public PathInterpolator(Context context, AttributeSet attrs) {
    this(inflate(attrs));
  }

  private static String value(AttributeSet attrs, String name) {
    String s = attrs.getAttributeValue(ANDROID, name);
    return s != null ? s : attrs.getAttributeValue("", name);
  }

  private static Path inflate(AttributeSet attrs) {
    String data = value(attrs, "pathData");
    if (data != null) return PathParser.createPathFromPathData(data);
    String x = value(attrs, "controlX1"), y = value(attrs, "controlY1");
    if (x == null || y == null)
      throw new InflateException("pathInterpolator requires the control" + (x == null ? "X" : "Y") + "1 attribute");
    String u = value(attrs, "controlX2"), v = value(attrs, "controlY2");
    if ((u == null) != (v == null))
      throw new InflateException("pathInterpolator requires both controlX2 and controlY2 for cubic Beziers.");
    try {
      float x1 = Float.parseFloat(x), y1 = Float.parseFloat(y);
      return u == null ? quad(x1, y1) : cubic(x1, y1, Float.parseFloat(u), Float.parseFloat(v));
    } catch (NumberFormatException e) {
      throw new InflateException("Invalid control point", e);
    }
  }

  public PathInterpolator(float x, float y) {
    this(quad(x, y));
  }
  public PathInterpolator(float x1, float y1, float x2, float y2) {
    this(cubic(x1, y1, x2, y2));
  }
  private static Path quad(float x, float y) {
    Path path = new Path();
    path.quadTo(x, y, 1, 1);
    return path;
  }
  private static Path cubic(float x1, float y1, float x2, float y2) {
    Path path = new Path();
    path.cubicTo(x1, y1, x2, y2, 1, 1);
    return path;
  }

  public PathInterpolator(Path path) {
    float[] samples = path.approximate(0.002f);
    int n = samples.length;
    if (samples[1] != 0 || samples[2] != 0 || samples[n - 2] != 1 || samples[n - 1] != 1)
      throw new IllegalArgumentException("The Path must start at (0,0) and end at (1,1)");
    for (int i = 3; i < n; i += 3) {
      if (samples[i] == samples[i - 3] && samples[i + 1] != samples[i - 2])
        throw new IllegalArgumentException("The Path cannot have discontinuity in the X axis.");
      if (samples[i + 1] < samples[i - 2])
        throw new IllegalArgumentException("The Path cannot loop back on itself.");
    }
    points = samples;
    int last = n / 3 - 1;
    if (last < 5) {
      bins = null;
    } else {
      // A frame needs the segment containing t. Restrict binary search
      // to a power-of-two interval, with exact float boundaries. Keep
      // the last sample at each repeated X so steps stay right-continuous.
      int count = Math.min(64, 2 * Integer.highestOneBit(last));
      bins = new int[count + 1];
      int segment = 0;
      for (int i = 0; i <= count; i++) {
        float start = i / (float) count;
        while (segment < last - 1 && samples[3 * segment + 4] <= start) segment++;
        bins[i] = segment;
      }
    }
  }

  @Override public float getInterpolation(float t) {
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    if (points.length == 6) return t;
    int lo = 0, hi = points.length / 3 - 1;
    if (bins != null) {
      int bucket = (int) (t * (bins.length - 1));
      lo = bins[bucket];
      hi = bins[bucket + 1] + 1;
    }
    while (hi - lo > 1) {
      int mid = (lo + hi) >>> 1;
      if (t < points[3 * mid + 1]) hi = mid;
      else lo = mid;
    }
    int i = 3 * lo;
    float width = points[i + 4] - points[i + 1];
    if (width == 0) return points[i + 2];
    float fraction = (t - points[i + 1]) / width;
    return points[i + 2] + fraction * (points[i + 5] - points[i + 2]);
  }
}
