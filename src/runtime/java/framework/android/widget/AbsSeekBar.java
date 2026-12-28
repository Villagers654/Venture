package android.widget;

import android.R;
import android.content.Context;
import android.content.res.ColorStateList;
import android.content.res.TypedArray;
import android.graphics.BlendMode;
import android.graphics.Canvas;
import android.graphics.PorterDuff;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;
import android.util.AttributeSet;
import android.view.KeyEvent;
import android.view.MotionEvent;

public abstract class AbsSeekBar extends ProgressBar {
  private static final int[] ATTRS = {
      R.attr.thumb, R.attr.thumbOffset, R.attr.splitTrack, R.attr.tickMark,
      R.attr.thumbTint, R.attr.thumbTintMode, R.attr.tickMarkTint, R.attr.tickMarkTintMode
  };
  private int keyIncrement = 1, thumbOffset;
  private Drawable thumb, tick;
  private boolean split, dragging;
  private float touchOffset;
  private DrawableTint thumbTint = DrawableTint.NONE, tickTint = DrawableTint.NONE;

  public AbsSeekBar(Context c) { this(c, null); }
  public AbsSeekBar(Context c, AttributeSet attrs) { this(c, attrs, R.attr.seekBarStyle); }
  public AbsSeekBar(Context c, AttributeSet attrs, int style) { this(c, attrs, style, 0); }
  public AbsSeekBar(Context c, AttributeSet attrs, int style, int res) {
    super(c, attrs, style, res);
    boolean useDefault = this instanceof SeekBar;
    int offset = Integer.MIN_VALUE;
    if (c != null) {
      try (TypedArray a = c.obtainStyledAttributes(attrs, ATTRS, style, res)) {
        thumb = a.getDrawable(0);
        if (a.hasValue(0)) useDefault = false;
        offset = a.getDimensionPixelOffset(1, offset);
        split = a.getBoolean(2, false);
        tick = a.getDrawable(3);
        thumbTint = DrawableTint.read(a, 4, 5);
        tickTint = DrawableTint.read(a, 6, 7);
      }
    }
    if (useDefault) thumb = ProgressDrawables.thumb(dp(20));
    bind(thumb);
    bind(tick);
    thumbTint.apply(thumb, this);
    tickTint.apply(tick, this);
    thumbOffset = offset == Integer.MIN_VALUE ? thumbWidth() / 2 : offset;
    updateKeyIncrement();
  }
  public Drawable getThumb() { return thumb; }
  public void setThumb(Drawable value) {
    if (thumb == value) return;
    unbind(thumb);
    thumb = value;
    bind(thumb);
    if (thumb != null) thumb.setVisible(isShown() && getWindowVisibility() == VISIBLE, false);
    thumbOffset = thumbWidth() / 2;
    thumbTint.apply(thumb, this);
    positionThumb();
    requestLayout();
    invalidate();
  }
  public Drawable getTickMark() { return tick; }
  public void setTickMark(Drawable value) {
    if (tick == value) return;
    unbind(tick);
    tick = value;
    bind(tick);
    if (tick != null) tick.setVisible(isShown() && getWindowVisibility() == VISIBLE, false);
    tickTint.apply(tick, this);
    invalidate();
  }
  public int getThumbOffset() { return thumbOffset; }
  public void setThumbOffset(int value) { thumbOffset = value; positionThumb(); invalidate(); }
  public boolean getSplitTrack() { return split; }
  public void setSplitTrack(boolean value) { split = value; invalidate(); }

  public ColorStateList getThumbTintList() { return thumbTint.list; }
  public void setThumbTintList(ColorStateList value) {
    thumbTint = thumbTint.withList(value);
    thumbTint.apply(thumb, this);
  }
  public PorterDuff.Mode getThumbTintMode() { return thumbTint.legacy(); }
  public void setThumbTintMode(PorterDuff.Mode value) {
    thumbTint = thumbTint.withLegacy(value);
    thumbTint.apply(thumb, this);
  }
  public BlendMode getThumbTintBlendMode() { return thumbTint.mode; }
  public void setThumbTintBlendMode(BlendMode value) {
    thumbTint = thumbTint.withMode(value);
    thumbTint.apply(thumb, this);
  }
  public ColorStateList getTickMarkTintList() { return tickTint.list; }
  public void setTickMarkTintList(ColorStateList value) {
    tickTint = tickTint.withList(value);
    tickTint.apply(tick, this);
  }
  public PorterDuff.Mode getTickMarkTintMode() { return tickTint.legacy(); }
  public void setTickMarkTintMode(PorterDuff.Mode value) {
    tickTint = tickTint.withLegacy(value);
    tickTint.apply(tick, this);
  }
  public BlendMode getTickMarkTintBlendMode() { return tickTint.mode; }
  public void setTickMarkTintBlendMode(BlendMode value) {
    tickTint = tickTint.withMode(value);
    tickTint.apply(tick, this);
  }

  private int thumbWidth() {
    if (thumb == null) return 0;
    int size = thumb.getIntrinsicWidth();
    return size < 0 ? dp(20) : size;
  }
  private int thumbHeight() {
    if (thumb == null) return 0;
    int size = thumb.getIntrinsicHeight();
    return size < 0 ? dp(20) : size;
  }
  private void positionThumb() {
    if (thumb == null) return;
    int width = thumbWidth(), height = thumbHeight();
    int available = contentWidth() - width + 2 * thumbOffset;
    int x = Math.round(visualProgress() * available);
    if (mirrored()) x = available - x;
    int y = (contentHeight() - height) / 2;
    thumb.setBounds(x, y, x + width, y + height);
    Drawable bg = getBackground();
    if (bg != null) {
      x += getPaddingLeft() - thumbOffset;
      y += getPaddingTop();
      bg.setHotspotBounds(x, y, x + width, y + height);
    }
  }
  @Override void onVisualProgressChanged(float fraction) { positionThumb(); }
  @Override protected void onSizeChanged(int w, int h, int oldW, int oldH) {
    super.onSizeChanged(w, h, oldW, oldH);
    positionThumb();
  }
  @Override protected synchronized void onMeasure(int w, int h) {
    measureTrackAndThumb(w, h);
  }
  final int measureTrackAndThumb(int w, int h) {
    int naturalWidth = measureTrack(w, h);
    if (MeasureSpec.getMode(h) == MeasureSpec.EXACTLY) return naturalWidth;
    int height = thumbHeight() + getPaddingTop() + getPaddingBottom();
    if (height > getMeasuredHeight())
      setMeasuredDimension(getMeasuredWidthAndState(), resolveSizeAndState(height, h, 0));
    return naturalWidth;
  }
  @Override public void onRtlPropertiesChanged(int direction) {
    super.onRtlPropertiesChanged(direction);
    if (thumb != null) thumb.setLayoutDirection(direction);
    if (tick != null) tick.setLayoutDirection(direction);
    positionThumb();
  }
  @Override protected boolean verifyDrawable(Drawable who) {
    return who == thumb || who == tick || super.verifyDrawable(who);
  }
  @Override protected void drawableStateChanged() {
    super.drawableStateChanged();
    boolean changed = thumb != null && thumb.isStateful() && thumb.setState(getDrawableState());
    if (tick != null && tick.isStateful()) changed |= tick.setState(getDrawableState());
    if (changed) invalidate();
  }
  @Override public void onVisibilityAggregated(boolean visible) {
    super.onVisibilityAggregated(visible);
    if (thumb != null) thumb.setVisible(visible, false);
    if (tick != null) tick.setVisible(visible, false);
    if (!visible) {
      unscheduleDrawable(thumb);
      unscheduleDrawable(tick);
      finishDrag();
    }
  }
  @Override public void jumpDrawablesToCurrentState() {
    super.jumpDrawablesToCurrentState();
    if (thumb != null) thumb.jumpToCurrentState();
    if (tick != null) tick.jumpToCurrentState();
  }
  @Override public void drawableHotspotChanged(float x, float y) {
    super.drawableHotspotChanged(x, y);
    if (thumb != null) thumb.setHotspot(x, y);
    if (tick != null) tick.setHotspot(x, y);
  }
  @Override public void setSystemGestureExclusionRects(java.util.List<Rect> rects) {
    super.setSystemGestureExclusionRects(rects);
  }

  @Override protected synchronized void onDraw(Canvas canvas) {
    positionThumb();
    int left = getPaddingLeft() - thumbOffset, top = getPaddingTop();
    int saved = 0;
    if (split && thumb != null) {
      saved = canvas.save();
      Rect b = thumb.getBounds();
      canvas.clipOutRect(left + b.left, top + b.top, left + b.right, top + b.bottom);
    }
    try {
      super.onDraw(canvas);
      if (tick != null) drawTicks(canvas);
    } finally {
      if (saved != 0) canvas.restoreToCount(saved);
    }
    if (thumb != null) {
      int save = canvas.save();
      try {
        canvas.translate(left, top);
        thumb.draw(canvas);
      } finally {
        canvas.restoreToCount(save);
      }
    }
  }

  private void drawTicks(Canvas c) {
    long steps = (long) getMax() - getMin();
    int width = contentWidth();
    if (steps < 2 || width == 0) return;
    int w = tick.getIntrinsicWidth(), h = tick.getIntrinsicHeight();
    int x = w < 0 ? 1 : w / 2, y = h < 0 ? 1 : h / 2;
    tick.setBounds(-x, -y, x, y);
    // Once the spacing is below one pixel, sample one mark per pixel.
    int count = (int) Math.min(steps, width);
    float spacing = (float) width / count;
    int save = c.save();
    try {
      c.translate(getPaddingLeft(), getPaddingTop() + contentHeight() / 2f);
      for (int i = 0; i < count; ++i) {
        tick.draw(c);
        c.translate(spacing, 0);
      }
      tick.draw(c);
    } finally {
      c.restoreToCount(save);
    }
  }

  public int getKeyProgressIncrement() { return keyIncrement; }
  public void setKeyProgressIncrement(int increment) {
    keyIncrement = (int) Math.min(Integer.MAX_VALUE, Math.abs((long) increment));
  }
  @Override public synchronized void setMin(int value) { super.setMin(value); updateKeyIncrement(); }
  @Override public synchronized void setMax(int value) { super.setMax(value); updateKeyIncrement(); }
  private void updateKeyIncrement() {
    long range = (long) getMax() - getMin();
    if (keyIncrement == 0 || range > 20L * keyIncrement)
      keyIncrement = Math.max(1, Math.round(range / 20f));
  }
  boolean userAdjustable() { return true; }
  float touchProgressOffset() { return 0; }
  void onStartTrackingTouch() {}
  void onStopTrackingTouch() {}
  void onKeyChange() {}

  @Override public boolean onKeyDown(int code, KeyEvent event) {
    if (isEnabled() && !isIndeterminate() && userAdjustable()) {
      int delta = switch (code) {
        case KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_MINUS -> -keyIncrement;
        case KeyEvent.KEYCODE_DPAD_RIGHT, KeyEvent.KEYCODE_PLUS, KeyEvent.KEYCODE_EQUALS -> keyIncrement;
        default -> 0;
      };
      if (getLayoutDirection() == LAYOUT_DIRECTION_RTL) delta = -delta;
      int next = Math.clamp((long) getProgress() + delta, getMin(), getMax());
      if (delta != 0 && setProgressInternal(next, true, true)) {
        onKeyChange();
        return true;
      }
    }
    return super.onKeyDown(code, event);
  }

  private float touchScale(float x) {
    int width = contentWidth();
    if (width == 0) return 0;
    float fraction = (x - getPaddingLeft()) / width;
    return mirrored() ? 1 - fraction : fraction;
  }
  private void trackTouch(MotionEvent event) {
    float x = event.getX(), scale = touchScale(x);
    drawableHotspotChanged(x, event.getY());
    double value = getMin() + (scale + touchOffset) * ((double) getMax() - getMin()) + touchProgressOffset();
    int next = scale < 0 ? getMin() : scale > 1 ? getMax()
        : Math.clamp(Math.round(value), getMin(), getMax());
    setProgressInternal(next, true, false);
  }
  private void finishDrag() {
    if (!dragging) return;
    dragging = false;
    onStopTrackingTouch();
    setPressed(false);
  }
  @Override public void setEnabled(boolean enabled) {
    if (!enabled) finishDrag();
    super.setEnabled(enabled);
  }
  @Override public boolean onTouchEvent(MotionEvent event) {
    if (!userAdjustable() || !isEnabled() || isIndeterminate()) {
      finishDrag();
      return false;
    }
    switch (event.getActionMasked()) {
      case MotionEvent.ACTION_DOWN -> {
        touchOffset = thumb == null ? 0 : fraction(getProgress()) - touchScale(event.getX());
        if (Math.abs(touchOffset * contentWidth()) > thumbOffset) touchOffset = 0;
        dragging = true;
        setPressed(true);
        onStartTrackingTouch();
        trackTouch(event);
      }
      case MotionEvent.ACTION_MOVE -> { if (dragging) trackTouch(event); }
      case MotionEvent.ACTION_UP -> {
        if (dragging) trackTouch(event);
        finishDrag();
      }
      case MotionEvent.ACTION_CANCEL -> finishDrag();
    }
    return true;
  }
  @Override public CharSequence getAccessibilityClassName() { return AbsSeekBar.class.getName(); }
}
