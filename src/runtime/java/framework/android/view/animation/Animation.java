package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

/** Frame times use the same uptime clock as View.postOnAnimation. */
public abstract class Animation implements Cloneable {
  public static final int ABSOLUTE = 0, RELATIVE_TO_SELF = 1, RELATIVE_TO_PARENT = 2;
  public static final int INFINITE = -1, RESTART = 1, REVERSE = 2, START_ON_FIRST_FRAME = -1;
  public static final int ZORDER_NORMAL = 0, ZORDER_TOP = 1, ZORDER_BOTTOM = -1;
  public interface AnimationListener {
    void onAnimationStart(Animation animation);
    void onAnimationEnd(Animation animation);
    void onAnimationRepeat(Animation animation);
  }
  private AnimationListener listener;
  private Interpolator interpolator = new AccelerateDecelerateInterpolator();
  private long start = START_ON_FIRST_FRAME, duration, offset;
  private int repeatCount, repeated, repeatMode = RESTART, z;
  private boolean started, ended, initialized, reversed, canceled;
  private boolean fillBefore = true, fillAfter, fillEnabled;
  private float scale = 1;

  public Animation() {}
  public Animation(Context context, AttributeSet attrs) {
    if (attrs != null) {
      setDuration(attrs.getAttributeIntValue(null, "duration", 0));
      setStartOffset(attrs.getAttributeIntValue(null, "startOffset", 0));
      setRepeatCount(attrs.getAttributeIntValue(null, "repeatCount", 0));
      setRepeatMode(attrs.getAttributeIntValue(null, "repeatMode", RESTART));
      setFillBefore(attrs.getAttributeBooleanValue(null, "fillBefore", true));
      setFillAfter(attrs.getAttributeBooleanValue(null, "fillAfter", false));
      setFillEnabled(attrs.getAttributeBooleanValue(null, "fillEnabled", false));
      int id = attrs.getAttributeResourceValue(null, "interpolator", 0);
      if (id != 0) setInterpolator(context, id);
    }
  }
  public void setAnimationListener(AnimationListener l) { listener = l; }
  public void setDuration(long ms) {
    if (ms < 0) throw new IllegalArgumentException("Negative duration");
    duration = ms;
  }
  public long getDuration() { return duration; }
  public void setStartOffset(long ms) { offset = ms; }
  public long getStartOffset() { return offset; }
  public void setRepeatCount(int count) { repeatCount = Math.max(INFINITE, count); }
  public int getRepeatCount() { return repeatCount; }
  public void setRepeatMode(int mode) { repeatMode = mode; }
  public int getRepeatMode() { return repeatMode; }
  public void setFillBefore(boolean fill) { fillBefore = fill; }
  public boolean getFillBefore() { return fillBefore; }
  public void setFillAfter(boolean fill) { fillAfter = fill; }
  public boolean getFillAfter() { return fillAfter; }
  public void setFillEnabled(boolean enabled) { fillEnabled = enabled; }
  public boolean isFillEnabled() { return fillEnabled; }
  public void setZAdjustment(int adjustment) { z = adjustment; }
  public int getZAdjustment() { return z; }
  public void setInterpolator(Interpolator i) {
    interpolator = i == null ? new LinearInterpolator() : i;
  }
  public void setInterpolator(Context c, int id) {
    setInterpolator(AnimationUtils.loadInterpolator(c, id));
  }
  public Interpolator getInterpolator() { return interpolator; }
  public boolean willChangeBounds() { return true; }
  public boolean willChangeTransformationMatrix() { return true; }
  public boolean hasStarted() { return started; }
  public boolean hasEnded() { return ended; }
  public boolean isInitialized() { return initialized; }
  public void reset() {
    initialized = canceled = reversed = false;
    repeated = 0;
    scale = 1;
  }
  public void initialize(int width, int height, int parentWidth, int parentHeight) {
    reset();
    initialized = true;
  }
  record Size(int type, float value) {
    static Size parse(String text) {
      if (text == null) return new Size(ABSOLUTE, 0);
      if (text.endsWith("%p") || text.endsWith("%"))
        return new Size(text.endsWith("%p") ? RELATIVE_TO_PARENT : RELATIVE_TO_SELF,
            Float.parseFloat(text.substring(0, text.indexOf('%'))) / 100);
      return new Size(ABSOLUTE, Float.parseFloat(text));
    }
  }
  protected float resolveSize(int type, float value, int size, int parentSize) {
    return switch (type) {
      case RELATIVE_TO_SELF -> value * size;
      case RELATIVE_TO_PARENT -> value * parentSize;
      default -> value;
    };
  }
  public void start() { setStartTime(START_ON_FIRST_FRAME); }
  public void startNow() { setStartTime(AnimationUtils.currentAnimationTimeMillis()); }
  public void setStartTime(long time) {
    start = time;
    started = ended = reversed = canceled = false;
    repeated = 0;
  }
  public long getStartTime() { return start; }
  public long computeDurationHint() { return (offset + duration) * (repeatCount + 1L); }
  public void scaleCurrentDuration(float factor) {
    duration = (long) (duration * factor);
    offset = (long) (offset * factor);
  }
  void begin() {
    if (!started) {
      started = true;
      if (listener != null) listener.onAnimationStart(this);
    }
  }
  void finish() {
    if (!ended) {
      ended = true;
      if (started && listener != null) listener.onAnimationEnd(this);
    }
  }
  public void cancel() {
    canceled = true;
    finish();
  }
  boolean isCanceled() { return canceled; }
  protected float getScaleFactor() { return scale; }
  protected void applyTransformation(float time, Transformation out) {}
  public boolean getTransformation(long now, Transformation out, float scale) {
    this.scale = scale;
    return getTransformation(now, out);
  }
  public boolean getTransformation(long now, Transformation out) {
    if (canceled) return false;
    if (start == START_ON_FIRST_FRAME) start = now;
    long elapsed = now - start - offset;
    boolean expired = elapsed >= duration;
    if (!fillEnabled || ((elapsed >= 0 || fillBefore) && (elapsed <= duration || fillAfter))) {
      begin();
      if (canceled) return false;
      float t = duration == 0 ? (expired ? 1 : 0) : Math.clamp((float) elapsed / duration, 0, 1);
      applyTransformation(interpolator.getInterpolation(reversed ? 1 - t : t), out);
    }
    if (!expired) return true;
    if (repeatCount == INFINITE || repeated < repeatCount) {
      repeated++;
      if (repeatMode == REVERSE) reversed = !reversed;
      start = START_ON_FIRST_FRAME;
      if (listener != null) listener.onAnimationRepeat(this);
      return !canceled;
    }
    finish();
    return false;
  }
}
