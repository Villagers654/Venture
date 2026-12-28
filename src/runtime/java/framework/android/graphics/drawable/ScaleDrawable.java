package android.graphics.drawable;

import android.graphics.Canvas;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.view.Gravity;

public class ScaleDrawable extends DrawableWrapper {
  private final Rect target = new Rect();
  private int gravity;
  private float scaleWidth, scaleHeight;
  private boolean intrinsicMinimum;

  public ScaleDrawable(Drawable child, int gravity, float width, float height) {
    this(child, gravity, width, height, false);
  }
  ScaleDrawable(Drawable child, int gravity, float width, float height, boolean minimum) {
    super(null);
    this.gravity = gravity;
    scaleWidth = width;
    scaleHeight = height;
    intrinsicMinimum = minimum;
    setDrawable(child);
  }
  void inflateScale(DrawableAttrs a) {
    gravity = a.gravity("scaleGravity", gravity);
    scaleWidth = a.number("scaleWidth", scaleWidth);
    scaleHeight = a.number("scaleHeight", scaleHeight);
    intrinsicMinimum = a.flag("useIntrinsicSizeAsMinimum", intrinsicMinimum);
  }
  @Override public void setDrawable(Drawable child) {
    super.setDrawable(child);
    if (child != null) onBoundsChange(getBounds());
  }
  @Override public void draw(Canvas canvas) {
    Drawable child = getDrawable();
    if (child != null && child.getLevel() != 0) child.draw(canvas);
  }
  @Override protected void onBoundsChange(Rect bounds) {
    Drawable child = getDrawable();
    if (child == null) return;
    int w = bounds.width(), h = bounds.height();
    float remaining = MAX_LEVEL - (float) getLevel();
    if (scaleWidth > 0) {
      int min = intrinsicMinimum ? child.getIntrinsicWidth() : 0;
      w -= (int) ((w - min) * remaining * scaleWidth / MAX_LEVEL);
    }
    if (scaleHeight > 0) {
      int min = intrinsicMinimum ? child.getIntrinsicHeight() : 0;
      h -= (int) ((h - min) * remaining * scaleHeight / MAX_LEVEL);
    }
    if (w <= 0 || h <= 0) return;
    Gravity.apply(gravity, w, h, bounds, target, getLayoutDirection());
    child.setBounds(target);
  }
  @Override protected boolean onLevelChange(int level) {
    super.onLevelChange(level);
    onBoundsChange(getBounds());
    invalidateSelf();
    return true;
  }
  @Override public boolean onLayoutDirectionChanged(int direction) {
    super.onLayoutDirectionChanged(direction);
    onBoundsChange(getBounds());
    return true;
  }
  @Override public int getOpacity() {
    if (getDrawable() == null || getDrawable().getLevel() == 0) return PixelFormat.TRANSPARENT;
    int opacity = super.getOpacity();
    return opacity == PixelFormat.OPAQUE && getLevel() < MAX_LEVEL ? PixelFormat.TRANSLUCENT : opacity;
  }
  @Override public ConstantState getConstantState() {
    ConstantState child = getDrawable() == null ? null : getDrawable().getConstantState();
    int g = gravity;
    float w = scaleWidth, h = scaleHeight;
    boolean min = intrinsicMinimum;
    return child == null ? null : snapshot(() -> new ScaleDrawable(child.newDrawable(), g, w, h, min));
  }
}
