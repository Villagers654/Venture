package android.widget;

import android.R;
import android.content.Context;
import android.content.res.ColorStateList;
import android.content.res.TypedArray;
import android.graphics.BlendMode;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.PorterDuff;
import android.graphics.drawable.*;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.SystemClock;
import android.util.AttributeSet;
import android.view.View;
import android.view.animation.AnimationUtils;
import android.view.animation.Interpolator;
import java.util.ArrayList;

public class ProgressBar extends View {
  private static final int[] ATTRS = {
      R.attr.min, R.attr.max, R.attr.progress, R.attr.secondaryProgress, R.attr.indeterminate,
      R.attr.indeterminateOnly, R.attr.indeterminateDuration, R.attr.indeterminateBehavior,
      R.attr.interpolator, R.attr.mirrorForRtl, R.attr.minWidth, R.attr.maxWidth,
      R.attr.minHeight, R.attr.maxHeight, R.attr.progressDrawable, R.attr.indeterminateDrawable,
      R.attr.progressTint, R.attr.progressTintMode, R.attr.secondaryProgressTint,
      R.attr.secondaryProgressTintMode, R.attr.progressBackgroundTint, R.attr.progressBackgroundTintMode,
      R.attr.indeterminateTint, R.attr.indeterminateTintMode
  };
  private static final int MAX_LEVEL = 10000, TRANSITION_MS = 80;
  private int min, max = 100, progress, secondary;
  private int minWidth = 24, minHeight = 24, maxWidth = 48, maxHeight = 48;
  private int duration = 4000;
  int sampleWidth;
  private boolean indeterminate, onlyIndeterminate, reverse, visible, mirror = true;
  private Interpolator interpolator;
  private Drawable track, spinner;
  private boolean defaultTrack = true, defaultSpinner = true;
  private DrawableTint primaryTint = DrawableTint.NONE, secondaryTint = DrawableTint.NONE,
      backgroundTint = DrawableTint.NONE, spinnerTint = DrawableTint.NONE;

  public ProgressBar(Context context) { this(context, null); }
  public ProgressBar(Context context, AttributeSet attrs) { this(context, attrs, R.attr.progressBarStyle); }
  public ProgressBar(Context context, AttributeSet attrs, int style) { this(context, attrs, style, 0); }
  public ProgressBar(Context context, AttributeSet attrs, int style, int res) {
    super(context, attrs, style, res);
    if (context != null) {
      try (TypedArray a = context.obtainStyledAttributes(attrs, ATTRS, style, res)) {
        min = a.getInt(0, 0);
        max = Math.max(min, a.getInt(1, max));
        progress = limit(a.getInt(2, 0));
        secondary = limit(a.getInt(3, 0));
        onlyIndeterminate = a.getBoolean(5, false);
        indeterminate = onlyIndeterminate || a.getBoolean(4, false);
        duration = Math.max(1, a.getInt(6, duration));
        reverse = a.getInt(7, 1) == 2;
        int interpolation = a.getResourceId(8, 0);
        if (interpolation != 0) interpolator = AnimationUtils.loadInterpolator(context, interpolation);
        mirror = a.getBoolean(9, mirror);
        minWidth = a.getDimensionPixelSize(10, minWidth);
        maxWidth = a.getDimensionPixelSize(11, maxWidth);
        minHeight = a.getDimensionPixelSize(12, minHeight);
        maxHeight = a.getDimensionPixelSize(13, maxHeight);
        primaryTint = DrawableTint.read(a, 16, 17);
        secondaryTint = DrawableTint.read(a, 18, 19);
        backgroundTint = DrawableTint.read(a, 20, 21);
        spinnerTint = DrawableTint.read(a, 22, 23);
        Drawable line = a.getDrawable(14), ring = a.getDrawable(15);
        // Older resource packs can have XML whose drawable tag isn't implemented.
        if (line != null && line.getClass() != XmlDrawable.class) {
          defaultTrack = false;
          sampleWidth = ProgressDrawables.sampleWidth(line);
          track = sampleWidth > 0 ? ProgressDrawables.tiled(line, false) : line;
        }
        if (ring != null && ring.getClass() != XmlDrawable.class) {
          defaultSpinner = false;
          spinner = ProgressDrawables.tiledFrames(ring);
        }
      }
    }
    // Setting a tint materializes the default drawable. Once the track
    // escapes or is replaced, the caller owns its intrinsic dimensions.
    plainTrack = track == null && defaultTrack
        && primaryTint == DrawableTint.NONE && secondaryTint == DrawableTint.NONE && backgroundTint == DrawableTint.NONE
        && (getClass() == ProgressBar.class || getClass() == SeekBar.class);
    visual = fraction(progress);
    bind(track);
    bind(spinner);
    applyTrackTints();
    spinnerTint.apply(spinner, this);
    updateLevels();
  }

  final int dp(int value) {
    return getContext() == null ? value : Math.max(1, Math.round(value * getResources().getDisplayMetrics().density));
  }
  private int limit(long value) { return Math.clamp(value, min, max); }
  final float fraction(int value) {
    return max <= min ? 0 : ((long) value - min) / (float) ((long) max - min);
  }
  final boolean mirrored() { return mirror && getLayoutDirection() == LAYOUT_DIRECTION_RTL; }
  final boolean usingDefaultTrack() { return defaultTrack; }
  private Paint plainPaint;
  private boolean plainTrack;
  private int trackThickness;
  private int thickness() {
    if (trackThickness == 0) trackThickness = dp(4);
    return trackThickness;
  }
  Drawable createTrack() { return ProgressDrawables.track(thickness()); }

  // Once the drawable escapes, its caller can change the layers at any time.
  // Custom subclasses can also override the drawable getters.
  private boolean usePlainTrack() {
    return plainTrack && !indeterminate;
  }

  public synchronized Drawable getProgressDrawable() {
    if (track == null && defaultTrack) {
      track = createTrack();
      plainTrack = false;
      plainPaint = null;
      track.setBounds(0, 0, contentWidth(), contentHeight());
      bind(track);
      applyTrackTints();
      updateLevels();
      track.setVisible(visible && !indeterminate, false);
    }
    return track;
  }
  public synchronized Drawable getIndeterminateDrawable() {
    if (spinner == null && defaultSpinner) {
      spinner = ProgressDrawables.ring(dp(48));
      updateBounds();
      bind(spinner);
      spinnerTint.apply(spinner, this);
      spinner.setVisible(visible && indeterminate, false);
    }
    return spinner;
  }
  public synchronized Drawable getCurrentDrawable() {
    if (indeterminate) return spinner != null ? spinner : getIndeterminateDrawable();
    return track != null ? track : getProgressDrawable();
  }

  final void bind(Drawable d) {
    if (d == null) return;
    if (d != (indeterminate ? spinner : track) || !visible) d.setVisible(false, false);
    d.setCallback(this);
    d.setLayoutDirection(getLayoutDirection());
    if (d.isStateful()) d.setState(getDrawableState());
  }
  final void unbind(Drawable d) {
    if (d == null || d.getCallback() != this) return;
    d.setVisible(false, false);
    unscheduleDrawable(d);
    d.setCallback(null);
  }
  public synchronized void setProgressDrawable(Drawable d) {
    if (track == d && !defaultTrack) return;
    defaultTrack = false;
    sampleWidth = 0;
    replaceTrack(d);
  }
  final void replaceTrack(Drawable d) {
    if (track != spinner) unbind(track);
    track = d;
    plainTrack = false;
    plainPaint = null;
    bind(track);
    if (track != null) maxHeight = Math.max(maxHeight, track.getMinimumHeight());
    applyTrackTints();
    updateLevels();
    if (track != null && track != spinner) track.setVisible(visible && !indeterminate, false);
    changedDrawable();
  }
  public synchronized void setIndeterminateDrawable(Drawable d) {
    if (spinner == d && !defaultSpinner) return;
    if (indeterminate) stopMotion();
    if (spinner != track) unbind(spinner);
    defaultSpinner = false;
    spinner = d;
    bind(spinner);
    spinnerTint.apply(spinner, this);
    if (indeterminate) updateMotion();
    changedDrawable();
  }
  public synchronized void setProgressDrawableTiled(Drawable d) {
    defaultTrack = false;
    plainTrack = false;
    sampleWidth = ProgressDrawables.sampleWidth(d);
    replaceTrack(ProgressDrawables.tiled(d, false));
  }
  public void setIndeterminateDrawableTiled(Drawable d) {
    setIndeterminateDrawable(ProgressDrawables.tiledFrames(d));
  }
  private void changedDrawable() {
    updateBounds();
    requestLayout();
    invalidate();
  }
  private Drawable target(int id) {
    Drawable d = track instanceof LayerDrawable layers ? layers.findDrawableByLayerId(id) : null;
    return d == null && id == R.id.progress ? track : d;
  }
  private void applyTrackTints() {
    if (track == null) return;
    backgroundTint.apply(target(R.id.background), this);
    secondaryTint.apply(target(R.id.secondaryProgress), this);
    primaryTint.apply(target(R.id.progress), this);
  }
  private void updateLevels() {
    if (track == null) return;
    setLevel(R.id.progress, visual);
    setLevel(R.id.secondaryProgress, fraction(secondary));
  }
  private void setLevel(int id, float value) {
    Drawable d = target(id);
    if (d != null) d.setLevel((int) (MAX_LEVEL * value));
  }

  private void tintTrack(DrawableTint tint, int id) {
    if (track == null && defaultTrack) {
      // Replacing the plain track installs all pending tints.
      getProgressDrawable();
      invalidate();
    } else tint.apply(target(id), this);
  }

  public ColorStateList getProgressTintList() { return primaryTint.list; }
  public void setProgressTintList(ColorStateList value) {
    primaryTint = primaryTint.withList(value);
    tintTrack(primaryTint, R.id.progress);
  }
  public PorterDuff.Mode getProgressTintMode() { return primaryTint.legacy(); }
  public void setProgressTintMode(PorterDuff.Mode value) {
    primaryTint = primaryTint.withLegacy(value);
    tintTrack(primaryTint, R.id.progress);
  }
  public BlendMode getProgressTintBlendMode() { return primaryTint.mode; }
  public void setProgressTintBlendMode(BlendMode value) {
    primaryTint = primaryTint.withMode(value);
    tintTrack(primaryTint, R.id.progress);
  }
  public ColorStateList getSecondaryProgressTintList() { return secondaryTint.list; }
  public void setSecondaryProgressTintList(ColorStateList value) {
    secondaryTint = secondaryTint.withList(value);
    tintTrack(secondaryTint, R.id.secondaryProgress);
  }
  public PorterDuff.Mode getSecondaryProgressTintMode() { return secondaryTint.legacy(); }
  public void setSecondaryProgressTintMode(PorterDuff.Mode value) {
    secondaryTint = secondaryTint.withLegacy(value);
    tintTrack(secondaryTint, R.id.secondaryProgress);
  }
  public BlendMode getSecondaryProgressTintBlendMode() { return secondaryTint.mode; }
  public void setSecondaryProgressTintBlendMode(BlendMode value) {
    secondaryTint = secondaryTint.withMode(value);
    tintTrack(secondaryTint, R.id.secondaryProgress);
  }
  public ColorStateList getProgressBackgroundTintList() { return backgroundTint.list; }
  public void setProgressBackgroundTintList(ColorStateList value) {
    backgroundTint = backgroundTint.withList(value);
    tintTrack(backgroundTint, R.id.background);
  }
  public PorterDuff.Mode getProgressBackgroundTintMode() { return backgroundTint.legacy(); }
  public void setProgressBackgroundTintMode(PorterDuff.Mode value) {
    backgroundTint = backgroundTint.withLegacy(value);
    tintTrack(backgroundTint, R.id.background);
  }
  public BlendMode getProgressBackgroundTintBlendMode() { return backgroundTint.mode; }
  public void setProgressBackgroundTintBlendMode(BlendMode value) {
    backgroundTint = backgroundTint.withMode(value);
    tintTrack(backgroundTint, R.id.background);
  }
  public ColorStateList getIndeterminateTintList() { return spinnerTint.list; }
  public void setIndeterminateTintList(ColorStateList value) {
    spinnerTint = spinnerTint.withList(value);
    spinnerTint.apply(spinner, this);
  }
  public PorterDuff.Mode getIndeterminateTintMode() { return spinnerTint.legacy(); }
  public void setIndeterminateTintMode(PorterDuff.Mode value) {
    spinnerTint = spinnerTint.withLegacy(value);
    spinnerTint.apply(spinner, this);
  }
  public BlendMode getIndeterminateTintBlendMode() { return spinnerTint.mode; }
  public void setIndeterminateTintBlendMode(BlendMode value) {
    spinnerTint = spinnerTint.withMode(value);
    spinnerTint.apply(spinner, this);
  }

  public synchronized int getMin() { return min; }
  public synchronized int getMax() { return max; }
  public synchronized int getProgress() { return indeterminate ? 0 : progress; }
  public synchronized int getSecondaryProgress() { return indeterminate ? 0 : secondary; }
  public synchronized void setMin(int value) { setRange(Math.min(value, max), max); }
  public synchronized void setMax(int value) { setRange(min, Math.max(min, value)); }
  private void setRange(int low, int high) {
    if (low == min && high == max) return;
    min = low;
    max = high;
    int old = progress;
    progress = limit(progress);
    secondary = limit(secondary);
    refresh(PRIMARY | SECONDARY, old != progress, false, false);
  }
  public void setProgress(int value) { setProgressInternal(value, false, false); }
  public void setProgress(int value, boolean animate) { setProgressInternal(value, false, animate); }
  final synchronized boolean setProgressInternal(int value, boolean user, boolean animate) {
    int next = limit(value);
    if (indeterminate || progress == next) return false;
    progress = next;
    refresh(PRIMARY, true, user, animate);
    return true;
  }
  public synchronized void setSecondaryProgress(int value) {
    int next = limit(value);
    if (indeterminate || secondary == next) return;
    secondary = next;
    // A single drawable only represents primary progress. Keep the number
    // for getters and replacement layers without scheduling a redundant draw.
    if (getClass() == ProgressBar.class && track != null && !(track instanceof LayerDrawable)) return;
    refresh(SECONDARY, false, false, false);
  }
  public final synchronized void incrementProgressBy(int amount) { setProgress(limit((long) progress + amount)); }
  public final synchronized void incrementSecondaryProgressBy(int amount) {
    setSecondaryProgress(limit((long) secondary + amount));
  }

  // Attached views only touch their artwork on the UI thread. Coalesce
  // repeated levels, while preserving every requested listener notification.
  private static final int PRIMARY = 1, SECONDARY = 2;
  private int pending;
  private boolean pendingAnimate;
  private Runnable flush;
  private record Change(int value, boolean user) {}
  private ArrayList<Change> changes;

  boolean needsProgressCallbacks() { return false; }
  void onProgressChanged(int value, boolean user) {}
  void onVisualProgressChanged(float fraction) {}

  private void refresh(int mask, boolean notify, boolean user, boolean animate) {
    if (isAttachedToWindow() && !getHandler().getLooper().isCurrentThread()) {
      if (notify && needsProgressCallbacks()) {
        if (changes == null) changes = new ArrayList<>();
        changes.add(new Change(progress, user));
      }
      if ((mask & PRIMARY) != 0) pendingAnimate = animate;
      boolean enqueue = pending == 0;
      pending |= mask;
      if (enqueue) {
        if (flush == null) flush = this::flushProgress;
        if (!post(flush)) flushProgress();
      }
      return;
    }
    if (pending != 0) {
      removeCallbacks(flush);
      flushProgress();
    }
    applyProgress(mask, animate);
    if (notify) onProgressChanged(progress, user);
  }
  private synchronized void flushProgress() {
    int mask = pending;
    if (mask == 0) return;
    pending = 0;
    ArrayList<Change> events = changes;
    changes = null;
    applyProgress(mask, pendingAnimate);
    if (events != null) for (Change change : events) onProgressChanged(change.value, change.user);
  }
  private boolean updatingLevels;
  private void applyProgress(int mask, boolean animate) {
    // A change can invalidate both layers, the thumb and their parent.
    // Submit one invalidation after positioning the whole widget.
    updatingLevels = true;
    try {
      applyLevels(mask, animate);
    } finally {
      updatingLevels = false;
    }
    invalidate();
  }
  private void applyLevels(int mask, boolean animate) {
    if ((mask & PRIMARY) != 0) {
      if (animate && !indeterminate && visible) {
        transition = true;
        from = visual;
        started = SystemClock.uptimeMillis();
        scheduleFrame();
      } else {
        if (transition) cancelFrame();
        transition = false;
        setVisual(fraction(progress));
      }
    }
    if ((mask & SECONDARY) != 0 && track != null) setLevel(R.id.secondaryProgress, fraction(secondary));
  }
  final float visualProgress() { return visual; }
  private void setVisual(float value) {
    visual = value;
    if (track != null) setLevel(R.id.progress, value);
    onVisualProgressChanged(value);
  }

  private boolean framePosted, transition;
  private float visual, from;
  private long started;
  private Runnable frame;
  private void scheduleFrame() {
    if (!framePosted && visible) {
      if (frame == null) frame = this::advance;
      framePosted = postDelayed(frame, 16);
    }
  }
  private void cancelFrame() {
    if (framePosted) removeCallbacks(frame);
    framePosted = false;
  }
  private synchronized void advance() {
    framePosted = false;
    if (!visible) return;
    long elapsed = Math.max(0, SystemClock.uptimeMillis() - started);
    if (indeterminate && spinner != null && !(spinner instanceof Animatable)) {
      float phase = (elapsed % duration) / (float) duration;
      if (reverse && (elapsed / duration & 1L) != 0) phase = 1 - phase;
      if (interpolator != null) phase = interpolator.getInterpolation(phase);
      spinner.setLevel((int) (MAX_LEVEL * phase));
      scheduleFrame();
    } else if (transition) {
      float t = Math.min(1f, elapsed / (float) TRANSITION_MS);
      float target = fraction(progress);
      transition = t < 1;
      setVisual(transition ? target + (from - target) * (1 - t) * (1 - t) : target);
      if (transition) scheduleFrame();
    } else return;
    invalidate();
  }
  private void stopMotion() {
    cancelFrame();
    if (transition) {
      transition = false;
      setVisual(fraction(progress));
    }
    if (indeterminate && spinner instanceof Animatable animation) animation.stop();
    Drawable active = indeterminate ? spinner : track;
    if (active != null) {
      active.setVisible(false, false);
      unscheduleDrawable(active);
    }
  }
  private void updateMotion() {
    if (!visible || usePlainTrack()) return;
    Drawable active = getCurrentDrawable();
    if (active == null) return;
    active.setVisible(true, false);
    if (indeterminate) {
      if (active instanceof Animatable animation) animation.start();
      else {
        started = SystemClock.uptimeMillis();
        active.setLevel(0);
        scheduleFrame();
      }
    }
  }
  public synchronized boolean isIndeterminate() { return indeterminate; }
  public synchronized void setIndeterminate(boolean value) {
    if (indeterminate == value || onlyIndeterminate && indeterminate) return;
    stopMotion();
    indeterminate = value;
    if (!value) updateLevels();
    updateMotion();
    changedDrawable();
  }
  public boolean isAnimating() { return isIndeterminate() && getWindowVisibility() == VISIBLE && isShown(); }
  public void setInterpolator(Context c, int resource) { setInterpolator(AnimationUtils.loadInterpolator(c, resource)); }
  public void setInterpolator(Interpolator value) { interpolator = value; }
  public Interpolator getInterpolator() { return interpolator; }

  @Override public synchronized void onVisibilityAggregated(boolean value) {
    super.onVisibilityAggregated(value);
    if (visible == value) return;
    visible = value;
    if (visible) updateMotion();
    else stopMotion();
  }
  @Override protected void onAttachedToWindow() {
    super.onAttachedToWindow();
    updateBounds();
  }
  @Override protected synchronized void onDetachedFromWindow() {
    visible = false;
    stopMotion();
    if (pending != 0) {
      removeCallbacks(flush);
      flushProgress();
    }
    super.onDetachedFromWindow();
  }

  public int getMinWidth() { return minWidth; }
  public void setMinWidth(int value) {
    if (minWidth == value) return;
    minWidth = value;
    requestLayout();
  }
  public int getMaxWidth() { return maxWidth; }
  public void setMaxWidth(int value) {
    if (maxWidth == value) return;
    maxWidth = value;
    requestLayout();
  }
  public int getMinHeight() { return minHeight; }
  public void setMinHeight(int value) {
    if (minHeight == value) return;
    minHeight = value;
    requestLayout();
  }
  public int getMaxHeight() { return maxHeight; }
  public void setMaxHeight(int value) {
    if (maxHeight == value) return;
    maxHeight = value;
    requestLayout();
  }

  @Override protected boolean verifyDrawable(Drawable who) {
    return who == track || who == spinner || super.verifyDrawable(who);
  }
  @Override public void invalidateDrawable(Drawable who) {
    if (updatingLevels) return;
    if (who != (indeterminate ? spinner : track) && (who == track || who == spinner)) return;
    super.invalidateDrawable(who);
  }
  @Override public void postInvalidate() { super.postInvalidate(); }
  @Override public void setStateDescription(CharSequence value) { super.setStateDescription(value); }
  @Override public CharSequence getAccessibilityClassName() { return ProgressBar.class.getName(); }
  @Override public void jumpDrawablesToCurrentState() {
    super.jumpDrawablesToCurrentState();
    if (transition) {
      cancelFrame();
      transition = false;
      setVisual(fraction(progress));
    }
    if (track != null) track.jumpToCurrentState();
    if (spinner != null) spinner.jumpToCurrentState();
  }
  @Override protected void drawableStateChanged() {
    super.drawableStateChanged();
    boolean changed = track != null && track.isStateful() && track.setState(getDrawableState());
    if (spinner != null && spinner.isStateful()) changed |= spinner.setState(getDrawableState());
    if (changed) invalidate();
  }
  @Override public void drawableHotspotChanged(float x, float y) {
    super.drawableHotspotChanged(x, y);
    if (track != null) track.setHotspot(x, y);
    if (spinner != null) spinner.setHotspot(x, y);
  }
  @Override public void onRtlPropertiesChanged(int direction) {
    super.onRtlPropertiesChanged(direction);
    if (track != null) track.setLayoutDirection(direction);
    if (spinner != null) spinner.setLayoutDirection(direction);
  }
  @Override protected synchronized void onMeasure(int w, int h) {
    measureTrack(w, h);
  }
  // Each widget holds its monitor for the entire measurement, including
  // the thumb and stars. Do the shared work under that same acquisition.
  // Return the natural width of the progress track for RatingBar. An
  // indeterminate spinner can have completely different dimensions.
  final int measureTrack(int w, int h) {
    // Neither intrinsic dimensions nor padding can affect two exact specs.
    // Subclasses may implement their own drawable accessors.
    boolean exactWidth = MeasureSpec.getMode(w) == MeasureSpec.EXACTLY
        && (getClass() == ProgressBar.class || getClass() == SeekBar.class || getClass() == RatingBar.class);
    if (exactWidth && MeasureSpec.getMode(h) == MeasureSpec.EXACTLY) {
      setMeasuredDimension(MeasureSpec.getSize(w), MeasureSpec.getSize(h));
      return -1;
    }
    boolean plain = usePlainTrack();
    Drawable d = plain ? null : getCurrentDrawable();
    int width = 0, height = 0;
    int naturalWidth = d == null || exactWidth ? -1 : d.getIntrinsicWidth();
    if (plain || d != null) {
      width = Math.max(minWidth, Math.min(maxWidth, naturalWidth));
      height = Math.max(minHeight, Math.min(maxHeight, plain ? thickness() : d.getIntrinsicHeight()));
    }
    setMeasuredDimension(resolveSizeAndState(width + getPaddingLeft() + getPaddingRight(), w, 0),
        resolveSizeAndState(height + getPaddingTop() + getPaddingBottom(), h, 0));
    return d == track ? naturalWidth : -1;
  }
  @Override protected void onSizeChanged(int w, int h, int oldW, int oldH) {
    super.onSizeChanged(w, h, oldW, oldH);
    if (!usePlainTrack()) getCurrentDrawable();
    updateBounds();
  }
  final int contentWidth() { return Math.max(0, getWidth() - getPaddingLeft() - getPaddingRight()); }
  final int contentHeight() { return Math.max(0, getHeight() - getPaddingTop() - getPaddingBottom()); }
  void updateBounds() {
    int w = contentWidth(), h = contentHeight();
    if (track != null) track.setBounds(0, 0, w, h);
    if (spinner != null) {
      int width = w, height = h;
      if (onlyIndeterminate && !(spinner instanceof AnimationDrawable)) {
        int iw = spinner.getIntrinsicWidth(), ih = spinner.getIntrinsicHeight();
        if (iw > 0 && ih > 0) {
          if ((long) w * ih > (long) h * iw) width = (int) ((long) h * iw / ih);
          else height = (int) ((long) w * ih / iw);
        }
      }
      int x = (w - width) / 2, y = (h - height) / 2;
      spinner.setBounds(x, y, x + width, y + height);
    }
  }
  @Override protected synchronized void onDraw(Canvas canvas) {
    super.onDraw(canvas);
    drawTrack(canvas);
  }
  void drawTrack(Canvas canvas) {
    if (usePlainTrack() && canvas.ventureIsPixelAligned()) {
      if (plainPaint == null) plainPaint = new Paint();
      int height = thickness();
      ProgressDrawables.drawTrack(canvas, plainPaint, getPaddingLeft(),
          getPaddingTop() + (contentHeight() - height) / 2, contentWidth(), height,
          (int) (MAX_LEVEL * visual), (int) (MAX_LEVEL * fraction(secondary)), mirrored());
      return;
    }
    Drawable d = getCurrentDrawable();
    if (d == null) return;
    updateBounds();
    boolean flip = mirrored();
    int left = getPaddingLeft(), top = getPaddingTop();
    int save = flip || left != 0 || top != 0 ? canvas.save() : 0;
    try {
      if (flip) {
        canvas.translate(getWidth() - getPaddingRight(), top);
        canvas.scale(-1, 1);
      } else if (save != 0) canvas.translate(left, top);
      d.draw(canvas);
    } finally {
      if (save != 0) canvas.restoreToCount(save);
    }
  }

  @Override public synchronized Parcelable onSaveInstanceState() {
    return new SavedState(super.onSaveInstanceState(), progress, secondary);
  }
  @Override public synchronized void onRestoreInstanceState(Parcelable state) {
    if (!(state instanceof SavedState saved)) {
      super.onRestoreInstanceState(state);
      return;
    }
    super.onRestoreInstanceState(saved.getSuperState());
    setProgress(saved.progress);
    setSecondaryProgress(saved.secondary);
  }
  public static final class SavedState extends BaseSavedState {
    final int progress, secondary;
    SavedState(Parcelable parent, int progress, int secondary) {
      super(parent);
      this.progress = progress;
      this.secondary = secondary;
    }
    private SavedState(Parcel source) {
      super(source);
      progress = source.readInt();
      secondary = source.readInt();
    }
    @Override public void writeToParcel(Parcel dest, int flags) {
      super.writeToParcel(dest, flags);
      dest.writeInt(progress);
      dest.writeInt(secondary);
    }
    public static final Parcelable.Creator<SavedState> CREATOR = new Parcelable.Creator<>() {
      public SavedState createFromParcel(Parcel source) { return new SavedState(source); }
      public SavedState[] newArray(int size) { return new SavedState[size]; }
    };
  }
}
