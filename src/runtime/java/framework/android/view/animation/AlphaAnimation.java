package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

public class AlphaAnimation extends Animation {
  private final float from, to;
  public AlphaAnimation(Context context, AttributeSet attrs) {
    super(context, attrs);
    from = attrs.getAttributeFloatValue(null, "fromAlpha", 0);
    to = attrs.getAttributeFloatValue(null, "toAlpha", 0);
  }
  public AlphaAnimation(float fromAlpha, float toAlpha) {
    from = fromAlpha;
    to = toAlpha;
  }
  public boolean willChangeBounds() { return false; }
  public boolean willChangeTransformationMatrix() { return false; }
  protected void applyTransformation(float t, Transformation out) {
    out.setAlpha(from + t * (to - from));
  }
}
