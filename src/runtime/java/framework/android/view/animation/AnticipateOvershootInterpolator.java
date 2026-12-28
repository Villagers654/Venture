package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

public class AnticipateOvershootInterpolator extends BaseInterpolator {
  private final float tension;
  public AnticipateOvershootInterpolator() { this(2); }
  public AnticipateOvershootInterpolator(float tension) {
    this(tension, 1.5f);
  }
  public AnticipateOvershootInterpolator(float tension, float extraTension) {
    this.tension = tension * extraTension;
  }
  private float anticipate(float t) {
    return t * t * ((tension + 1) * t - tension);
  }
  public AnticipateOvershootInterpolator(Context context, AttributeSet attrs) {
    this(attrs == null ? 2 : attrs.getAttributeFloatValue(null, "tension", 2),
        attrs == null ? 1.5f : attrs.getAttributeFloatValue(null, "extraTension", 1.5f));
  }
  @Override public float getInterpolation(float t) {
    return t < 0.5f ? anticipate(2 * t) / 2 : 1 - anticipate(2 - 2 * t) / 2;
  }
}
