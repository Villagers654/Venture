package android.graphics.drawable;

import android.content.res.ColorStateList;
import android.graphics.BlendMode;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Rect;

public class ColorStateListDrawable extends Drawable implements Drawable.Callback {
  private final ColorDrawable current = new ColorDrawable();
  private ColorStateList colors;
  private int alpha = -1;

  public ColorStateListDrawable() { current.setCallback(this); }
  public ColorStateListDrawable(ColorStateList colors) {
    this();
    setColorStateList(colors);
  }
  public ColorStateList getColorStateList() {
    return colors != null ? colors : ColorStateList.valueOf(current.getColor());
  }
  public void setColorStateList(ColorStateList value) {
    colors = value;
    onStateChange(getState());
  }
  @Override protected boolean onStateChange(int[] state) {
    boolean changed = super.onStateChange(state);
    if (colors != null) {
      int color = colors.getColorForState(state, colors.getDefaultColor());
      // A list drawable overrides the selected alpha. ColorDrawable's
      // setAlpha would instead modulate that color's own alpha.
      if (alpha >= 0) color = color & 0xffffff | alpha << 24;
      if (current.getColor() != color) {
        current.setColor(color);
        changed = true;
      }
    }
    return current.setState(state) || changed;
  }
  @Override public boolean isStateful() {
    return super.isStateful() || colors != null && colors.isStateful();
  }
  @Override public boolean hasFocusStateSpecified() {
    return super.hasFocusStateSpecified() || colors != null && colors.hasFocusStateSpecified();
  }
  @Override public void setAlpha(int value) {
    alpha = Math.clamp(value, 0, 255);
    onStateChange(getState());
  }
  public void clearAlpha() {
    alpha = -1;
    onStateChange(getState());
  }
  @Override public int getAlpha() { return current.getAlpha(); }
  @Override public void setTintList(ColorStateList tint) {
    super.setTintList(tint);
    current.setTintList(tint);
  }
  @Override public void setTintBlendMode(BlendMode mode) {
    super.setTintBlendMode(mode);
    current.setTintBlendMode(mode);
  }
  @Override public void setColorFilter(ColorFilter value) { current.setColorFilter(value); }
  @Override public ColorFilter getColorFilter() { return current.getColorFilter(); }
  @Override public int getOpacity() { return current.getOpacity(); }
  @Override public Drawable getCurrent() { return current; }
  @Override protected void onBoundsChange(Rect bounds) { current.setBounds(bounds); }
  @Override public void draw(Canvas canvas) { current.draw(canvas); }
  @Override public void invalidateDrawable(Drawable who) { invalidateSelf(); }
  @Override public void scheduleDrawable(Drawable who, Runnable what, long when) { scheduleSelf(what, when); }
  @Override public void unscheduleDrawable(Drawable who, Runnable what) { unscheduleSelf(what); }
  @Override public ConstantState getConstantState() {
    ColorStateList saved = colors;
    int opacity = alpha;
    return snapshot(() -> {
      var copy = new ColorStateListDrawable(saved);
      if (opacity >= 0) copy.setAlpha(opacity);
      return copy;
    });
  }
}
