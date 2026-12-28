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
import android.os.SystemClock;
import java.util.Arrays;
import java.util.Objects;

/** Shared selection, child lifecycle and cross-fades for frames and selectors. */
public class DrawableContainer extends Drawable implements Drawable.Callback {
  private DrawableContainerState state = new Children(this);
  private Drawable current, leaving;
  private int index = -1, alpha = 255;
  private boolean hasAlpha, mirrored, hasFilter, hasTint, hasMode, initializing;
  private ColorFilter filter;
  private ColorStateList tint;
  private BlendMode mode;
  private Rect hotspot;
  private long enterEnd, exitEnd;
  private Runnable fade;

  public DrawableContainer() {}
  void inflateItems(DrawableAttrs a, DrawableInflater inflater) {
    state.setVariablePadding(a.flag("variablePadding", state.variablePadding()));
    state.setConstantSize(a.flag("constantSize", state.isConstantSize()));
    setEnterFadeDuration(a.integer("enterFadeDuration", state.getEnterFadeDuration()));
    setExitFadeDuration(a.integer("exitFadeDuration", state.getExitFadeDuration()));
    if (this instanceof AnimationDrawable frames) frames.setOneShot(a.flag("oneshot", frames.isOneShot()));
    reserve(childCount() + a.node.children.size());
    for (var n : a.node.children) {
      if (this instanceof AnimatedStateListDrawable animated && n.name.equals("transition")) {
        animated.inflateTransition(a.child(n), inflater);
        continue;
      }
      if (!n.name.equals("item")) continue;
      var item = a.child(n);
      Drawable child = inflater.child(item);
      if (this instanceof AnimationDrawable frames) {
        int duration = item.integer("duration", -1);
        if (duration < 0) throw new IllegalArgumentException("Missing frame duration");
        frames.addFrame(child, duration);
      } else if (this instanceof AnimatedStateListDrawable animated) {
        animated.append(item.states(), child, item.id("id", 0));
      } else if (this instanceof StateListDrawable selector) {
        selector.append(item.states(), child);
      } else if (this instanceof LevelListDrawable levels) {
        int high = item.integer("maxLevel", -1);
        if (high < 0) throw new IllegalArgumentException("Missing item maxLevel");
        levels.append(item.integer("minLevel", 0), high, child);
      } else add(child);
    }
    // Choose once after reading the table. Selection scans in declaration order.
    if (this instanceof StateListDrawable) onStateChange(getState());
    if (this instanceof LevelListDrawable) onLevelChange(getLevel());
  }
  @Override public void draw(Canvas canvas) {
    if (current != null) current.draw(canvas);
    if (leaving != null) leaving.draw(canvas);
  }
  @Override public Drawable getCurrent() { return current; }
  final int selectedIndex() { return index; }
  final int childCount() { return state.getChildCount(); }
  final Drawable childAt(int i) { return state.getChild(i); }
  final void reserve(int n) { state.growArray(childCount(), n); }
  final int add(Drawable child) { return state.addChild(child); }

  public boolean selectDrawable(int nextIndex) {
    if (index == nextIndex) return false;
    long now = state.enter > 0 || state.exit > 0 ? SystemClock.uptimeMillis() : 0;
    if (fade != null) unscheduleSelf(fade);
    if (leaving != null) leaving.setVisible(false, false);
    leaving = null;
    enterEnd = exitEnd = 0;
    if (current != null) {
      if (state.exit > 0 && isVisible()) {
        leaving = current;
        exitEnd = now + state.exit;
      } else {
        current.setVisible(false, false);
      }
    }
    index = nextIndex >= 0 && nextIndex < childCount() ? nextIndex : -1;
    current = index < 0 ? null : childAt(index);
    if (current != null) {
      if (state.enter > 0 && isVisible()) enterEnd = now + state.enter;
      prepare(current);
    }
    if (enterEnd != 0 || exitEnd != 0) animate(now);
    invalidateSelf();
    return true;
  }

  private void prepare(Drawable d) {
    initializing = true;
    try {
      if (hasAlpha && enterEnd == 0) d.setAlpha(alpha);
      if (hasTint) d.setTintList(tint);
      if (hasMode) d.setTintBlendMode(mode);
      if (hasFilter) d.setColorFilter(filter);
      d.setState(getState());
      d.setLevel(getLevel());
      d.setBounds(getBounds());
      d.setLayoutDirection(getLayoutDirection());
      d.setAutoMirrored(mirrored);
      if (hotspot != null) d.setHotspotBounds(hotspot.left, hotspot.top, hotspot.right, hotspot.bottom);
      d.setVisible(isVisible(), true);
    } finally {
      initializing = false;
    }
  }

  public void setEnterFadeDuration(int ms) { state.setEnterFadeDuration(ms); }
  public void setExitFadeDuration(int ms) { state.setExitFadeDuration(ms); }
  private void animate(long now) {
    hasAlpha = true;
    if (enterEnd != 0) {
      if (now >= enterEnd || state.enter <= 0) enterEnd = 0;
      int value = enterEnd == 0 ? alpha : (int) (alpha * (state.enter - (enterEnd - now)) / state.enter);
      current.setAlpha(Math.clamp(value, 0, alpha));
    }
    if (exitEnd != 0) {
      if (now >= exitEnd || state.exit <= 0) {
        leaving.setVisible(false, false);
        leaving = null;
        exitEnd = 0;
      } else {
        leaving.setAlpha((int) Math.min(alpha, alpha * (exitEnd - now) / state.exit));
      }
    }
    if (isVisible() && (enterEnd != 0 || exitEnd != 0)) {
      if (fade == null) fade = () -> {
        animate(SystemClock.uptimeMillis());
        invalidateSelf();
      };
      scheduleSelf(fade, now + 16);
    }
  }
  @Override public void jumpToCurrentState() {
    if (fade != null) unscheduleSelf(fade);
    boolean changed = enterEnd != 0 || exitEnd != 0;
    enterEnd = exitEnd = 0;
    if (leaving != null) {
      leaving.jumpToCurrentState();
      leaving.setVisible(false, false);
      leaving = null;
    }
    if (current != null) {
      current.jumpToCurrentState();
      if (hasAlpha) current.setAlpha(alpha);
    }
    if (changed) invalidateSelf();
  }
  @Override public boolean setVisible(boolean visible, boolean restart) {
    boolean changed = super.setVisible(visible, restart);
    if (!visible && (enterEnd != 0 || exitEnd != 0)) jumpToCurrentState();
    if (current != null) current.setVisible(visible, restart);
    if (leaving != null) leaving.setVisible(visible, restart);
    return changed;
  }
  @Override public void invalidateDrawable(Drawable who) {
    state.invalidateCache();
    if (who == current && !initializing) invalidateSelf();
  }
  @Override public void scheduleDrawable(Drawable who, Runnable r, long when) {
    if (who == current) scheduleSelf(r, when);
  }
  @Override public void unscheduleDrawable(Drawable who, Runnable r) {
    if (who == current || who == leaving) unscheduleSelf(r);
  }
  @Override protected void onBoundsChange(Rect bounds) {
    if (current != null) current.setBounds(bounds);
    if (leaving != null) leaving.setBounds(bounds);
  }
  @Override public boolean onLayoutDirectionChanged(int direction) {
    state.invalidateCache();
    boolean result = false;
    for (int i = 0; i < childCount(); ++i) {
      boolean changed = childAt(i).setLayoutDirection(direction);
      if (i == index) result = changed;
    }
    return result;
  }
  @Override public void setAlpha(int value) {
    if (hasAlpha && alpha == value) return;
    alpha = Math.clamp(value, 0, 255);
    hasAlpha = true;
    if (current != null && enterEnd == 0) current.setAlpha(alpha);
    if (enterEnd != 0 || exitEnd != 0) {
      if (fade != null) unscheduleSelf(fade);
      animate(SystemClock.uptimeMillis());
    }
  }
  @Override public int getAlpha() { return alpha; }
  @Override public void setDither(boolean value) {
    for (int i = 0; i < childCount(); ++i) childAt(i).setDither(value);
  }
  @Override public void setAutoMirrored(boolean value) {
    mirrored = value;
    if (current != null) current.setAutoMirrored(value);
  }
  @Override public boolean isAutoMirrored() { return mirrored; }
  @Override public void setColorFilter(ColorFilter value) {
    filter = value;
    hasFilter = true;
    if (current != null) current.setColorFilter(value);
  }
  @Override public ColorFilter getColorFilter() { return filter; }
  @Override public void setTintList(ColorStateList value) {
    tint = value;
    hasTint = true;
    if (current != null) current.setTintList(value);
  }
  @Override public void setTintBlendMode(BlendMode value) {
    mode = value;
    hasMode = true;
    if (current != null) current.setTintBlendMode(value);
  }
  @Override public void setHotspot(float x, float y) { if (current != null) current.setHotspot(x, y); }
  @Override public void setHotspotBounds(int left, int top, int right, int bottom) {
    if (hotspot == null) hotspot = new Rect();
    hotspot.set(left, top, right, bottom);
    if (current != null) current.setHotspotBounds(left, top, right, bottom);
  }
  @Override public void getHotspotBounds(Rect out) { out.set(hotspot == null ? getBounds() : hotspot); }
  @Override public boolean isStateful() { return state.isStateful(); }
  @Override public boolean hasFocusStateSpecified() {
    return current != null && current.hasFocusStateSpecified();
  }
  @Override protected boolean onStateChange(int[] value) { return current != null && current.setState(value); }
  @Override protected boolean onLevelChange(int value) { return current != null && current.setLevel(value); }
  @Override public int getIntrinsicWidth() {
    return state.constant ? state.getConstantWidth() : current == null ? -1 : current.getIntrinsicWidth();
  }
  @Override public int getIntrinsicHeight() {
    return state.constant ? state.getConstantHeight() : current == null ? -1 : current.getIntrinsicHeight();
  }
  @Override public int getMinimumWidth() {
    return state.constant ? state.getConstantMinimumWidth() : current == null ? 0 : current.getMinimumWidth();
  }
  @Override public int getMinimumHeight() {
    return state.constant ? state.getConstantMinimumHeight() : current == null ? 0 : current.getMinimumHeight();
  }
  @Override public Insets getOpticalInsets() {
    return current == null ? Insets.NONE : current.getOpticalInsets();
  }
  @Override public boolean getPadding(Rect out) {
    Rect padding = state.getConstantPadding();
    boolean result;
    if (padding == null) result = current != null ? current.getPadding(out) : super.getPadding(out);
    else {
      out.set(padding);
      result = true;
    }
    if (mirrored && getLayoutDirection() == 1) {
      int left = out.left;
      out.left = out.right;
      out.right = left;
    }
    return result;
  }
  @Override public int getOpacity() {
    return current == null || !current.isVisible() ? PixelFormat.TRANSPARENT : state.getOpacity();
  }
  @Override public void getOutline(Outline outline) { if (current != null) current.getOutline(outline); }
  @Override public void applyTheme(Resources.Theme theme) {
    state.invalidateCache();
    for (int i = 0; i < childCount(); ++i) childAt(i).applyTheme(theme);
  }
  @Override public boolean canApplyTheme() { return state.canApplyTheme(); }
  @Override public int getChangingConfigurations() {
    return super.getChangingConfigurations() | state.getChangingConfigurations();
  }
  @Override public Drawable mutate() {
    for (int i = 0; i < childCount(); ++i) childAt(i).mutate();
    return this;
  }
  @Override public ConstantState getConstantState() {
    return state.canConstantState() ? state : null;
  }
  protected void setConstantState(DrawableContainerState value) {
    state = Objects.requireNonNull(value);
    if (index >= childCount()) index = -1;
    current = index < 0 ? null : childAt(index);
    if (current != null) prepare(current);
  }

  // Subclasses retain only their selection data (durations, levels or
  // state specs). Each new container owns its child drawables and timers.
  DrawableContainer copy() {
    DrawableContainer d = new DrawableContainer();
    d.reserve(childCount());
    for (int i = 0; i < childCount(); ++i) d.add(copyChild(i));
    return d;
  }
  final Drawable copyChild(int i) { return childAt(i).getConstantState().newDrawable(); }

  private static final class Children extends DrawableContainerState {
    Children(DrawableContainer owner) { super(owner); }
    @Override public Drawable newDrawable() {
      DrawableContainer result = owner.copy();
      result.state.constant = isConstantSize();
      result.state.variable = variablePadding();
      result.state.enter = getEnterFadeDuration();
      result.state.exit = getExitFadeDuration();
      result.setAutoMirrored(owner.mirrored);
      if (owner.hasTint) result.setTintList(owner.tint);
      if (owner.hasMode) result.setTintBlendMode(owner.mode);
      return result;
    }
  }

  public abstract static class DrawableContainerState extends ConstantState {
    final DrawableContainer owner;
    private Drawable[] children = new Drawable[8];
    private int size, enter, exit;
    private boolean constant, variable;
    private final Rect padding = new Rect(), scratch = new Rect();
    private int width, height, minWidth, minHeight;
    private boolean measured, checkedPadding, hasPadding, canCopy;

    private void invalidateCache() {
      measured = checkedPadding = canCopy = false;
    }

    DrawableContainerState(DrawableContainer container) { owner = container; }
    public final int addChild(Drawable child) {
      Objects.requireNonNull(child);
      if (size == children.length) growArray(size, size + (size >> 1));
      invalidateCache();
      child = child.mutate();
      child.setVisible(false, true);
      child.setLayoutDirection(owner.getLayoutDirection());
      child.setCallback(owner);
      children[size] = child;
      return size++;
    }
    public void growArray(int oldSize, int newSize) {
      if (newSize > children.length) children = Arrays.copyOf(children, newSize);
    }
    public final Drawable getChild(int index) { return children[Objects.checkIndex(index, size)]; }
    public final int getChildCount() { return size; }
    public final Drawable[] getChildren() { return children; }
    public final void setConstantSize(boolean value) { constant = value; }
    public final boolean isConstantSize() { return constant; }
    public final void setVariablePadding(boolean value) { variable = value; }
    final boolean variablePadding() { return variable; }

    public final Rect getConstantPadding() {
      if (variable) return null;
      if (checkedPadding) return hasPadding ? padding : null;
      padding.setEmpty();
      boolean found = false;
      for (int i = 0; i < size; ++i) {
        if (!children[i].getPadding(scratch)) continue;
        padding.left = Math.max(padding.left, scratch.left);
        padding.top = Math.max(padding.top, scratch.top);
        padding.right = Math.max(padding.right, scratch.right);
        padding.bottom = Math.max(padding.bottom, scratch.bottom);
        found = true;
      }
      hasPadding = found;
      checkedPadding = true;
      return found ? padding : null;
    }
    protected void computeConstantSize() {
      width = height = -1;
      minWidth = minHeight = 0;
      for (int i = 0; i < size; ++i) {
        Drawable d = children[i];
        width = Math.max(width, d.getIntrinsicWidth());
        height = Math.max(height, d.getIntrinsicHeight());
        minWidth = Math.max(minWidth, d.getMinimumWidth());
        minHeight = Math.max(minHeight, d.getMinimumHeight());
      }
      measured = true;
    }
    public final int getConstantWidth() { if (!measured) computeConstantSize(); return width; }
    public final int getConstantHeight() { if (!measured) computeConstantSize(); return height; }
    public final int getConstantMinimumWidth() { if (!measured) computeConstantSize(); return minWidth; }
    public final int getConstantMinimumHeight() { if (!measured) computeConstantSize(); return minHeight; }
    public final int getEnterFadeDuration() { return enter; }
    public final int getExitFadeDuration() { return exit; }
    public final void setEnterFadeDuration(int duration) { enter = duration; }
    public final void setExitFadeDuration(int duration) { exit = duration; }
    public final int getOpacity() {
      if (size == 0) return PixelFormat.TRANSPARENT;
      int opacity = children[0].getOpacity();
      for (int i = 1; i < size; ++i) opacity = resolveOpacity(opacity, children[i].getOpacity());
      return opacity;
    }
    public final boolean isStateful() {
      for (int i = 0; i < size; ++i) if (children[i].isStateful()) return true;
      return false;
    }
    @Override public int getChangingConfigurations() {
      int flags = 0;
      for (int i = 0; i < size; ++i) flags |= children[i].getChangingConfigurations();
      return flags;
    }
    @Override public boolean canApplyTheme() {
      for (int i = 0; i < size; ++i) if (children[i].canApplyTheme()) return true;
      return false;
    }
    public synchronized boolean canConstantState() {
      if (!canCopy) {
        for (int i = 0; i < size; ++i) if (children[i].getConstantState() == null) return false;
        canCopy = true;
      }
      return true;
    }
  }
}
