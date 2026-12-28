package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

public class AnticipateInterpolator extends BaseInterpolator {
  private final float tension;
  public AnticipateInterpolator() { this(2); }
  public AnticipateInterpolator(float tension) {
    this.tension = tension;
  }
  public AnticipateInterpolator(Context context, AttributeSet attrs) {
    this(attrs == null ? 2 : attrs.getAttributeFloatValue(null, "tension", 2));
  }
  @Override public float getInterpolation(float t) {
    return t * t * ((tension + 1) * t - tension);
  }
}
