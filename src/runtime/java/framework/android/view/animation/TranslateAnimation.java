package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

public class TranslateAnimation extends Animation {
  private final int x0Type, x1Type, y0Type, y1Type;
  private final float x0Value, x1Value, y0Value, y1Value;
  private float x0, x1, y0, y1;

  public TranslateAnimation(Context context, AttributeSet attrs) {
    super(context, attrs);
    var x0Spec = Size.parse(attrs.getAttributeValue(null, "fromXDelta"));
    x0Type = x0Spec.type();
    x0Value = x0 = x0Spec.value();
    var x1Spec = Size.parse(attrs.getAttributeValue(null, "toXDelta"));
    x1Type = x1Spec.type();
    x1Value = x1 = x1Spec.value();
    var y0Spec = Size.parse(attrs.getAttributeValue(null, "fromYDelta"));
    y0Type = y0Spec.type();
    y0Value = y0 = y0Spec.value();
    var y1Spec = Size.parse(attrs.getAttributeValue(null, "toYDelta"));
    y1Type = y1Spec.type();
    y1Value = y1 = y1Spec.value();
  }
  public TranslateAnimation(float x0, float x1, float y0, float y1) {
    this(ABSOLUTE, x0, ABSOLUTE, x1, ABSOLUTE, y0, ABSOLUTE, y1);
  }
  public TranslateAnimation(int x0Type, float x0, int x1Type, float x1,
      int y0Type, float y0, int y1Type, float y1) {
    this.x0Type = x0Type;
    x0Value = this.x0 = x0;
    this.x1Type = x1Type;
    x1Value = this.x1 = x1;
    this.y0Type = y0Type;
    y0Value = this.y0 = y0;
    this.y1Type = y1Type;
    y1Value = this.y1 = y1;
  }
  @Override public void initialize(int w, int h, int pw, int ph) {
    super.initialize(w, h, pw, ph);
    x0 = resolveSize(x0Type, x0Value, w, pw);
    x1 = resolveSize(x1Type, x1Value, w, pw);
    y0 = resolveSize(y0Type, y0Value, h, ph);
    y1 = resolveSize(y1Type, y1Value, h, ph);
  }
  @Override protected void applyTransformation(float t, Transformation out) {
    out.getMatrix().setTranslate(x0 + (x1 - x0) * t, y0 + (y1 - y0) * t);
  }
}
