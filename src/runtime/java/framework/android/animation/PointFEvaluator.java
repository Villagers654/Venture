package android.animation;

import android.graphics.PointF;

public class PointFEvaluator implements TypeEvaluator<PointF> {
  private final PointF reuse;
  public PointFEvaluator() { this(null); }
  public PointFEvaluator(PointF reuse) { this.reuse = reuse; }

  @Override public PointF evaluate(float fraction, PointF start, PointF end) {
    PointF result = reuse == null ? new PointF() : reuse;
    result.set(start.x + (end.x - start.x) * fraction, start.y + (end.y - start.y) * fraction);
    return result;
  }
}
