package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

public class RotateAnimation extends Animation {
  private final float fromDegrees, toDegrees;
  private final int xType, yType;
  private final float xValue, yValue;
  private float x, y;

  public RotateAnimation(Context context, AttributeSet attrs) {
    super(context, attrs);
    fromDegrees = attrs.getAttributeFloatValue(null, "fromDegrees", 0);
    toDegrees = attrs.getAttributeFloatValue(null, "toDegrees", 0);
    var xSpec = Size.parse(attrs.getAttributeValue(null, "pivotX"));
    xType = xSpec.type();
    xValue = x = xSpec.value();
    var ySpec = Size.parse(attrs.getAttributeValue(null, "pivotY"));
    yType = ySpec.type();
    yValue = y = ySpec.value();
  }
  public RotateAnimation(float fromDegrees, float toDegrees) {
    this(fromDegrees, toDegrees, 0, 0);
  }
  public RotateAnimation(float fromDegrees, float toDegrees, float x, float y) {
    this(fromDegrees, toDegrees, ABSOLUTE, x, ABSOLUTE, y);
  }
  public RotateAnimation(float fromDegrees, float toDegrees,
      int xType, float x, int yType, float y) {
    this.fromDegrees = fromDegrees;
    this.toDegrees = toDegrees;
    this.xType = xType;
    xValue = this.x = x;
    this.yType = yType;
    yValue = this.y = y;
  }
  @Override public void initialize(int w, int h, int pw, int ph) {
    super.initialize(w, h, pw, ph);
    x = resolveSize(xType, xValue, w, pw);
    y = resolveSize(yType, yValue, h, ph);
  }
  @Override protected void applyTransformation(float t, Transformation out) {
    out.getMatrix().setRotate(fromDegrees + (toDegrees - fromDegrees) * t,
        x * getScaleFactor(), y * getScaleFactor());
  }
}
