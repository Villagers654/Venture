package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

public class BounceInterpolator extends BaseInterpolator {
  public BounceInterpolator() {}
  public BounceInterpolator(Context context, AttributeSet attrs) {}
  @Override public float getInterpolation(float t) {
    t *= 1.1226f;
    float offset = 0;
    if (t >= 0.9644f) { t -= 1.0435f; offset = 0.95f; }
    else if (t >= 0.7408f) { t -= 0.8526f; offset = 0.9f; }
    else if (t >= 0.3535f) { t -= 0.54719f; offset = 0.7f; }
    return 8 * t * t + offset;
  }
}
