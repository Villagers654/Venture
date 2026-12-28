package android.animation;

import android.graphics.Rect;

public class RectEvaluator implements TypeEvaluator<Rect> {
  private final Rect reuse;
  public RectEvaluator() { this(null); }
  public RectEvaluator(Rect reuse) { this.reuse = reuse; }

  @Override public Rect evaluate(float fraction, Rect start, Rect end) {
    Rect result = reuse == null ? new Rect() : reuse;
    result.set(start.left + (int) ((end.left - start.left) * fraction),
        start.top + (int) ((end.top - start.top) * fraction),
        start.right + (int) ((end.right - start.right) * fraction),
        start.bottom + (int) ((end.bottom - start.bottom) * fraction));
    return result;
  }
}
