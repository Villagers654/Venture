package android.graphics.drawable;

import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.graphics.BlendMode;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Insets;
import android.graphics.Outline;
import android.graphics.PixelFormat;
import android.graphics.Rect;

/** A single child with the wrapper as its sole outward callback. */
public abstract class DrawableWrapper extends Drawable implements Drawable.Callback {
  private Drawable child;

  public DrawableWrapper(Drawable drawable) {
    assign(drawable);
  }
  public Drawable getDrawable() { return child; }
  public void setDrawable(Drawable value) { assign(value); }
  private void assign(Drawable value) {
    if (child == value) return;
    if (child != null && child.getCallback() == this) {
      child.setVisible(false, false);
      child.setCallback(null);
    }
    child = value;
    if (child != null) {
      child.setState(getState());
      child.setLevel(getLevel());
      child.setLayoutDirection(getLayoutDirection());
      child.setBounds(getBounds());
      child.setCallback(this);
      child.setVisible(isVisible(), true);
    }
    invalidateSelf();
  }

  @Override public void draw(Canvas canvas) { if (child != null) child.draw(canvas); }
  @Override public void invalidateDrawable(Drawable who) { if (who == child) invalidateSelf(); }
  @Override public void scheduleDrawable(Drawable who, Runnable task, long when) {
    if (who == child) scheduleSelf(task, when);
  }
  @Override public void unscheduleDrawable(Drawable who, Runnable task) {
    if (who == child) unscheduleSelf(task);
  }
  @Override public boolean setVisible(boolean visible, boolean restart) {
    boolean changed = super.setVisible(visible, restart);
    if (child != null) changed |= child.setVisible(visible, restart);
    return changed;
  }
  @Override protected void onBoundsChange(Rect bounds) { if (child != null) child.setBounds(bounds); }
  @Override protected boolean onLevelChange(int level) { return child != null && child.setLevel(level); }
  @Override public boolean onLayoutDirectionChanged(int direction) {
    return child != null && child.setLayoutDirection(direction);
  }
  @Override public boolean isStateful() { return child != null && child.isStateful(); }
  @Override public boolean hasFocusStateSpecified() { return child != null && child.hasFocusStateSpecified(); }
  @Override protected boolean onStateChange(int[] state) {
    if (child == null || !child.isStateful() || !child.setState(state)) return false;
    onBoundsChange(getBounds());
    return true;
  }
  @Override public void jumpToCurrentState() { if (child != null) child.jumpToCurrentState(); }
  @Override public void setAlpha(int alpha) { if (child != null) child.setAlpha(alpha); }
  @Override public int getAlpha() { return child == null ? 255 : child.getAlpha(); }
  @Override public void setColorFilter(ColorFilter filter) { if (child != null) child.setColorFilter(filter); }
  @Override public ColorFilter getColorFilter() { return child == null ? null : child.getColorFilter(); }
  @Override public void setTintList(ColorStateList tint) { if (child != null) child.setTintList(tint); }
  @Override public void setTintBlendMode(BlendMode mode) { if (child != null) child.setTintBlendMode(mode); }
  @Override public void setHotspot(float x, float y) { if (child != null) child.setHotspot(x, y); }
  @Override public void setHotspotBounds(int l, int t, int r, int b) {
    if (child != null) child.setHotspotBounds(l, t, r, b);
  }
  @Override public void getHotspotBounds(Rect out) {
    if (child != null) child.getHotspotBounds(out);
    else super.getHotspotBounds(out);
  }
  @Override public void setAutoMirrored(boolean mirrored) { if (child != null) child.setAutoMirrored(mirrored); }
  @Override public boolean isAutoMirrored() { return child != null && child.isAutoMirrored(); }
  @Override public int getIntrinsicWidth() { return child == null ? -1 : child.getIntrinsicWidth(); }
  @Override public int getIntrinsicHeight() { return child == null ? -1 : child.getIntrinsicHeight(); }
  @Override public boolean getPadding(Rect out) {
    return child != null ? child.getPadding(out) : super.getPadding(out);
  }
  @Override public int getOpacity() { return child == null ? PixelFormat.TRANSPARENT : child.getOpacity(); }
  @Override public Insets getOpticalInsets() { return child == null ? Insets.NONE : child.getOpticalInsets(); }
  @Override public void getOutline(Outline outline) {
    if (child != null) child.getOutline(outline);
    else super.getOutline(outline);
  }
  @Override public int getChangingConfigurations() {
    return super.getChangingConfigurations() | (child == null ? 0 : child.getChangingConfigurations());
  }
  @Override public Drawable mutate() {
    if (child != null) child.mutate();
    return this;
  }
  @Override public void applyTheme(Resources.Theme theme) { if (child != null) child.applyTheme(theme); }
  @Override public boolean canApplyTheme() { return child != null && child.canApplyTheme(); }
}
