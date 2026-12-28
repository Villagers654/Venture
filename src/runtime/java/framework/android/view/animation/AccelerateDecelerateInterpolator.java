package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

public class AccelerateDecelerateInterpolator extends BaseInterpolator {
  public AccelerateDecelerateInterpolator() {}
  public AccelerateDecelerateInterpolator(Context context, AttributeSet attrs) {}
  @Override public float getInterpolation(float t) {
    return (float) (0.5 - 0.5 * Math.cos(Math.PI * t));
  }
}
