package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

public class AccelerateInterpolator extends BaseInterpolator {
  private final float factor;
  public AccelerateInterpolator() { this(1); }
  public AccelerateInterpolator(float factor) {
    this.factor = factor;
  }
  public AccelerateInterpolator(Context context, AttributeSet attrs) {
    this(attrs == null ? 1 : attrs.getAttributeFloatValue(null, "factor", 1));
  }
  @Override public float getInterpolation(float t) {
    return (float) Math.pow(t, 2 * factor);
  }
}
