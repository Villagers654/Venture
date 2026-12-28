package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

public class ScaleAnimation extends Animation {
  private final float fromX, toX, fromY, toY;
  private final int xType, yType;
  private final float xValue, yValue;
  private float x, y;

  public ScaleAnimation(Context context, AttributeSet attrs) {
    super(context, attrs);
    fromX = attrs.getAttributeFloatValue(null, "fromXScale", 1);
    toX = attrs.getAttributeFloatValue(null, "toXScale", 1);
    fromY = attrs.getAttributeFloatValue(null, "fromYScale", 1);
    toY = attrs.getAttributeFloatValue(null, "toYScale", 1);
    var xSpec = Size.parse(attrs.getAttributeValue(null, "pivotX"));
    xType = xSpec.type();
    xValue = x = xSpec.value();
    var ySpec = Size.parse(attrs.getAttributeValue(null, "pivotY"));
    yType = ySpec.type();
    yValue = y = ySpec.value();
  }
  public ScaleAnimation(float fromX, float toX, float fromY, float toY) {
    this(fromX, toX, fromY, toY, 0, 0);
  }
  public ScaleAnimation(float fromX, float toX, float fromY, float toY, float x, float y) {
    this(fromX, toX, fromY, toY, ABSOLUTE, x, ABSOLUTE, y);
  }
  public ScaleAnimation(float fromX, float toX, float fromY, float toY,
      int xType, float x, int yType, float y) {
    this.fromX = fromX;
    this.toX = toX;
    this.fromY = fromY;
    this.toY = toY;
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
    out.getMatrix().setScale(fromX + (toX - fromX) * t, fromY + (toY - fromY) * t,
        x * getScaleFactor(), y * getScaleFactor());
  }
}
