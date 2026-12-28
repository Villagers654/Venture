package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

public class CycleInterpolator extends BaseInterpolator {
  private final float cycles;
  public CycleInterpolator() { this(1); }
  public CycleInterpolator(float cycles) {
    this.cycles = cycles;
  }
  public CycleInterpolator(Context context, AttributeSet attrs) {
    this(attrs == null ? 1 : attrs.getAttributeFloatValue(null, "cycles", 1));
  }
  @Override public float getInterpolation(float t) {
    return (float) Math.sin(2 * Math.PI * cycles * t);
  }
}
