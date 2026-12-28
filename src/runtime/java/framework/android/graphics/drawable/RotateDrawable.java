package android.graphics.drawable;

import android.graphics.Canvas;
import android.graphics.Rect;

public class RotateDrawable extends DrawableWrapper {
  private float from, to = 360, pivotX = .5f, pivotY = .5f;
  private boolean xRelative = true, yRelative = true;

  public RotateDrawable() { super(null); }
  public float getFromDegrees() { return from; }
  public float getToDegrees() { return to; }
  public float getPivotX() { return pivotX; }
  public float getPivotY() { return pivotY; }
  public boolean isPivotXRelative() { return xRelative; }
  public boolean isPivotYRelative() { return yRelative; }
  public void setFromDegrees(float value) { if (from != value) { from = value; invalidateSelf(); } }
  public void setToDegrees(float value) { if (to != value) { to = value; invalidateSelf(); } }
  public void setPivotX(float value) { if (pivotX != value) { pivotX = value; invalidateSelf(); } }
  public void setPivotY(float value) { if (pivotY != value) { pivotY = value; invalidateSelf(); } }
  public void setPivotXRelative(boolean value) { if (xRelative != value) { xRelative = value; invalidateSelf(); } }
  public void setPivotYRelative(boolean value) { if (yRelative != value) { yRelative = value; invalidateSelf(); } }

  @Override protected boolean onLevelChange(int level) {
    super.onLevelChange(level);
    invalidateSelf();
    return true;
  }
  @Override public void draw(Canvas canvas) {
    Drawable child = getDrawable();
    if (child == null) return;
    Rect box = child.getBounds();
    float x = box.left + (xRelative ? pivotX * box.width() : pivotX);
    float y = box.top + (yRelative ? pivotY * box.height() : pivotY);
    int save = canvas.save();
    try {
      canvas.rotate(from + (to - from) * (getLevel() / (float) MAX_LEVEL), x, y);
      child.draw(canvas);
    } finally {
      canvas.restoreToCount(save);
    }
  }
  @Override public ConstantState getConstantState() {
    ConstantState child = getDrawable() == null ? null : getDrawable().getConstantState();
    if (child == null) return null;
    float a = from, b = to, x = pivotX, y = pivotY;
    boolean relativeX = xRelative, relativeY = yRelative;
    return snapshot(() -> {
      RotateDrawable d = new RotateDrawable();
      d.setDrawable(child.newDrawable());
      d.from = a;
      d.to = b;
      d.pivotX = x;
      d.pivotY = y;
      d.xRelative = relativeX;
      d.yRelative = relativeY;
      return d;
    });
  }
}
