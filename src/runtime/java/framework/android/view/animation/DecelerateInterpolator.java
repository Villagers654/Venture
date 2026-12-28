package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

public class DecelerateInterpolator extends BaseInterpolator {
  private final float factor;
  public DecelerateInterpolator() { this(1); }
  public DecelerateInterpolator(float factor) {
    this.factor = factor;
  }
  public DecelerateInterpolator(Context context, AttributeSet attrs) {
    this(attrs == null ? 1 : attrs.getAttributeFloatValue(null, "factor", 1));
  }
  @Override public float getInterpolation(float t) {
    return 1 - (float) Math.pow(1 - t, 2 * factor);
  }
}
