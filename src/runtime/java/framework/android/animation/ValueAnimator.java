package android.animation;

import android.view.animation.AccelerateDecelerateInterpolator;
import android.view.animation.LinearInterpolator;
import java.util.Arrays;
import java.util.Objects;
import java.util.WeakHashMap;

/** AOSP Android 16 ValueAnimator timing on the starting Looper's frame clock. */
public class ValueAnimator extends Animator {
  public static final int RESTART = 1, REVERSE = 2, INFINITE = -1;
  private static long frameDelay = 10;
  private static final TimeInterpolator DEFAULT = new AccelerateDecelerateInterpolator();
  private static final TimeInterpolator LINEAR = new LinearInterpolator();
  private static final WeakHashMap<DurationScaleChangeListener, Boolean> SCALE_LISTENERS = new WeakHashMap<>();

  public interface AnimatorUpdateListener { void onAnimationUpdate(ValueAnimator animation); }
  public interface DurationScaleChangeListener { void onChanged(float scale); }

  private static final AnimatorUpdateListener[] NO_LISTENERS = {};
  private static final PropertyValuesHolder[] NO_VALUES = {};
  private AnimatorUpdateListener[] updates = NO_LISTENERS;
  private PropertyValuesHolder[] values = NO_VALUES;
  // Plain numeric animators neither bind a property nor expose keyframes
  // until the caller asks for them. These private arrays never change.
  private float[] floats;
  private int[] ints;
  private Object number;
  private boolean sampled;
  private float sampleAt;
  private long duration = 300, startDelay;
  private int repeatCount, repeatMode = RESTART;
  private TimeInterpolator interpolator = DEFAULT;
  private float fraction, overall;
  private long playTime, lastTime = -1, delayLeft;
  private boolean started, running, seek, backwards, ending;
  private int run;

  public ValueAnimator() {}
  public static ValueAnimator ofFloat(float... values) {
    var a = new ValueAnimator();
    a.setFloatValues(values);
    return a;
  }
  public static ValueAnimator ofInt(int... values) {
    var a = new ValueAnimator();
    a.setIntValues(values);
    return a;
  }
  public static ValueAnimator ofArgb(int... values) {
    var a = ofInt(values);
    a.setEvaluator(ArgbEvaluator.INSTANCE);
    return a;
  }
  public static ValueAnimator ofObject(TypeEvaluator evaluator, Object... values) {
    var a = new ValueAnimator();
    a.setObjectValues(values);
    a.setEvaluator(evaluator);
    return a;
  }
  public static ValueAnimator ofPropertyValuesHolder(PropertyValuesHolder... values) {
    var a = new ValueAnimator();
    a.setValues(values);
    return a;
  }
  public void setFloatValues(float... data) {
    if (data == null || data.length == 0) return;
    if (values.length != 0) {
      values[0].setFloatValues(data);
      return;
    }
    floats = data.clone();
    ints = null;
    number = null;
    sampled = false;
  }
  public void setIntValues(int... data) {
    if (data == null || data.length == 0) return;
    if (values.length != 0) {
      values[0].setIntValues(data);
      return;
    }
    ints = data.clone();
    floats = null;
    number = null;
    sampled = false;
  }
  public void setObjectValues(Object... data) {
    if (data == null || data.length == 0) return;
    if (values.length == 0) setValues(PropertyValuesHolder.ofObject("", null, data));
    else values[0].setObjectValues(data);
  }
  public void setEvaluator(TypeEvaluator evaluator) {
    if (evaluator != null && getValues().length != 0) values[0].setEvaluator(evaluator);
  }
  public void setValues(PropertyValuesHolder... values) {
    this.values = values;
    floats = null;
    ints = null;
    number = null;
    sampled = false;
    for (var holder : values) holder.unbind();
  }
  public PropertyValuesHolder[] getValues() {
    if (floats != null || ints != null) {
      PropertyValuesHolder holder = floats != null
          ? PropertyValuesHolder.ofFloat("", floats) : PropertyValuesHolder.ofInt("", ints);
      if (sampled) holder.calculate(sampleAt, null);
      setValues(holder);
    }
    return values;
  }

  // Venture runs at the platform's default duration scale. Keep registration
  // weak so a listener cannot keep its activity alive.
  public static boolean areAnimatorsEnabled() { return true; }
  public static float getDurationScale() { return 1; }
  public static synchronized boolean registerDurationScaleChangeListener(DurationScaleChangeListener l) {
    return SCALE_LISTENERS.put(Objects.requireNonNull(l), Boolean.TRUE) == null;
  }
  public static synchronized boolean unregisterDurationScaleChangeListener(DurationScaleChangeListener l) {
    return SCALE_LISTENERS.remove(l) != null;
  }
  public static long getFrameDelay() { return frameDelay; }
  public static void setFrameDelay(long delay) { frameDelay = delay; }

  @Override public ValueAnimator setDuration(long value) {
    if (value < 0) throw new IllegalArgumentException("Animators cannot have negative duration: " + value);
    duration = value;
    return this;
  }
  @Override public long getDuration() { return duration; }
  @Override public long getTotalDuration() {
    if (repeatCount == INFINITE) return DURATION_INFINITE;
    long count = repeatCount + 1L;
    if (duration > (Long.MAX_VALUE - startDelay) / count) return Long.MAX_VALUE;
    return startDelay + duration * count;
  }
  @Override public long getStartDelay() { return startDelay; }
  @Override public void setStartDelay(long value) { startDelay = Math.max(0, value); }
  public void setRepeatCount(int value) { repeatCount = Math.max(INFINITE, value); }
  public int getRepeatCount() { return repeatCount; }
  public void setRepeatMode(int value) { repeatMode = value; }
  public int getRepeatMode() { return repeatMode; }
  @Override public void setInterpolator(TimeInterpolator value) { interpolator = value == null ? LINEAR : value; }
  @Override public TimeInterpolator getInterpolator() { return interpolator; }
  public Object getAnimatedValue() {
    if (values.length != 0) return values[0].animatedValue();
    if (number == null && (floats != null || ints != null)) number = numericValue();
    return number;
  }
  private Object numericValue() {
    int count = floats != null ? floats.length : ints.length;
    float t = sampleAt;
    int i = 0;
    if (count > 2) {
      // Use the same rounded fractions as explicit, evenly spaced keyframes.
      int last = count - 1;
      float scaled = t * last;
      i = Math.max(0, Math.min(last - 1, (int) scaled));
      if ((last & (last - 1)) == 0) {
        // A power-of-two interval has an exact binary representation.
        t = scaled - i;
      } else {
        while (i > 0 && t < (float) i / last) --i;
        while (i + 1 < last && t >= (float) (i + 1) / last) ++i;
        float start = (float) i / last, end = (float) (i + 1) / last;
        t = end == start ? 1 : (t - start) / (end - start);
      }
    }
    if (floats != null) {
      if (!sampled) return 0f;
      if (count == 1) return 0f + t * floats[0];
      return floats[i] + t * (floats[i + 1] - floats[i]);
    }
    if (!sampled) return 0;
    if (count == 1) return (int) (t * ints[0]);
    return ints[i] + (int) (t * (ints[i + 1] - ints[i]));
  }
  public Object getAnimatedValue(String propertyName) {
    if (values.length == 0) return "".equals(propertyName) ? getAnimatedValue() : null;
    for (int i = values.length - 1; i >= 0; --i) {
      if (Objects.equals(values[i].getPropertyName(), propertyName)) return values[i].animatedValue();
    }
    return null;
  }
  public float getAnimatedFraction() { return fraction; }
  public long getCurrentPlayTime() { return playTime; }
  public void setCurrentPlayTime(long time) { setCurrentFraction(duration == 0 ? 1 : (float) time / duration); }
  public void setCurrentFraction(float value) {
    overall = clampFraction(value);
    playTime = (long) (duration * overall);
    seek = !started;
    lastTime = -1;
    animateValue(iterationFraction(overall, backwards));
  }

  // Publish a new snapshot when listeners change.
  public void addUpdateListener(AnimatorUpdateListener listener) {
    int n = updates.length;
    updates = Arrays.copyOf(updates, n + 1);
    updates[n] = listener;
  }
  public void removeUpdateListener(AnimatorUpdateListener listener) {
    for (int i = 0; i < updates.length; ++i) {
      if (!Objects.equals(updates[i], listener)) continue;
      var next = Arrays.copyOf(updates, updates.length - 1);
      System.arraycopy(updates, i + 1, next, i, next.length - i);
      updates = next;
      break;
    }
  }
  public void removeAllUpdateListeners() { updates = NO_LISTENERS; }
  @Override public boolean isRunning() { return running; }
  @Override public boolean isStarted() { return started; }
  @Override public void start() { start(false); }
  private void start(boolean reverse) {
    requireLooper();
    int current = ++run;
    clearPause();
    backwards = reverse;
    started = true;
    running = ending = false;
    lastTime = -1;
    if (!seek) overall = 0;
    else if (reverse && overall != 0)
      overall = repeatCount == INFINITE ? 1 - overall % 1 : repeatCount + 1f - overall;
    playTime = (long) (duration * overall);
    delayLeft = seek || reverse ? 0 : startDelay;
    seek = false;
    requestFrames();
    if (delayLeft == 0) {
      beginRunning();
      if (started && current == run) animateValue(iterationFraction(overall, backwards));
    }
  }
  private void beginRunning() {
    if (running) return;
    running = true;
    Object target = target();
    if (target != null) for (var holder : values) holder.prepare(target);
    notifyStart(backwards);
  }
  @Override public void end() {
    requireLooper();
    if (ending) return;
    int current = run;
    ending = started = true;
    beginRunning();
    if (run != current) return;
    boolean reverseEnd = repeatMode == REVERSE && repeatCount > 0 && (repeatCount & 1) != 0;
    animateValue(reverseEnd != backwards ? 0 : 1);
    if (run == current) finish();
  }
  @Override public void cancel() {
    requireLooper();
    if (!started || ending) return;
    int current = run;
    ending = true;
    beginRunning();
    if (run != current) return;
    notifyCancel();
    if (run == current) finish();
  }
  public void reverse() {
    if (!started) start(true);
    else if (!running) {
      backwards = !backwards;
      end();
    } else {
      // Mirror the position within this iteration, retaining the current value.
      int iteration = iteration(overall);
      overall = iteration + 1 - (overall - iteration);
      playTime = (long) (duration * overall);
      lastTime = -1;
      backwards = !backwards;
    }
  }
  @Override public void pause() {
    super.pause();
    if (isPaused()) lastTime = -1;
  }
  @Override public void resume() {
    boolean wasPaused = isPaused();
    super.resume();
    if (wasPaused && !isPaused() && handler != null) handler.requestFrame();
  }
  private void finish() {
    stopFrames();
    boolean reverse = backwards;
    started = running = ending = backwards = seek = false;
    clearPause();
    ++run;
    notifyEnd(reverse);
  }

  @Override void doFrame(long now) {
    if (!started || isPaused()) return;
    long elapsed = lastTime < 0 ? 0 : Math.max(0, now - lastTime);
    lastTime = now;
    if (!running) {
      if (elapsed < delayLeft) {
        delayLeft -= elapsed;
        return;
      }
      elapsed -= delayLeft;
      int current = run;
      beginRunning();
      if (!started || run != current) return;
    }
    long at = playTime > Long.MAX_VALUE - elapsed ? Long.MAX_VALUE : playTime + elapsed;
    advance(at, duration == 0 || repeatCount != INFINITE && (float) at / duration >= repeatCount + 1f, backwards);
  }

  @Override void seekTo(long time) {
    overall = clampFraction(duration == 0 ? 1 : (float) time / duration);
    playTime = time;
    animateValue(iterationFraction(overall, false));
  }

  @Override void resetBeforeStart() {
    overall = 0;
    playTime = 0;
    animateValue(0);
  }

  // A set supplies an absolute position, negative during the start delay.
  // The direction affects callbacks, not interpolation of this position.
  @Override void drive(long at, boolean reverse, boolean done) {
    int current = run;
    backwards = reverse;
    if (!started) {
      started = true;
      clearPause();
      seek = false;
    }
    if (at < 0 || isPaused()) return;
    if (!running) {
      overall = duration == 0 ? 0 : (float) at / duration;
      playTime = at;
      beginRunning();
    }
    if (started && run == current) advance(at, done, false);
  }
  private void advance(long time, boolean done, boolean mirror) {
    int current = run;
    playTime = time;
    float next = duration == 0 ? (backwards && !mirror ? 0 : 1) : (float) time / duration;
    if (!done && (int) next != (int) overall) {
      notifyRepeat();
      if (run != current) return;
    }
    overall = clampFraction(next);
    animateValue(iterationFraction(overall, mirror));
    if (done && started && current == run) finish();
  }
  private float clampFraction(float f) {
    f = Math.max(0, f);
    return repeatCount == INFINITE ? f : Math.min(f, repeatCount + 1f);
  }
  private int iteration(float f) {
    int i = (int) f;
    return f == i && i > 0 ? i - 1 : i;
  }
  private float iterationFraction(float f, boolean reverse) {
    // A positive whole fraction is the end of the iteration just completed.
    int index = iteration(f);
    float local = f - index;
    boolean odd = repeatMode == REVERSE && (index & 1) != 0;
    return odd != reverse ? 1 - local : local;
  }
  Object target() { return null; }
  void animateValue(float linear) {
    fraction = interpolator.getInterpolation(linear);
    if (floats != null || ints != null) {
      sampled = true;
      sampleAt = fraction;
      number = null;
      for (var listener : updates) listener.onAnimationUpdate(this);
      return;
    }
    int current = run;
    var holders = values;
    Object target = target();
    PropertyValuesHolder previous = null;
    for (var holder : holders) {
      if (target != null) holder.prepare(target);
      holder.calculate(fraction, previous);
      previous = holder;
    }
    for (var listener : updates) listener.onAnimationUpdate(this);
    if (target != null) {
      for (var holder : holders) {
        // A callback or a setter may have ended, restarted or retargeted
        // this animation. Don't apply the rest of a superseded frame.
        if (run != current || target != target() || holders != values) break;
        holder.apply(target);
      }
    }
  }
  @Override public ValueAnimator clone() {
    var copy = (ValueAnimator) super.clone();
    if (values.length != 0) copy.values = values.clone();
    for (int i = 0; i < values.length; ++i) copy.values[i] = values[i].clone();
    copy.started = copy.running = copy.ending = copy.backwards = copy.seek = false;
    copy.lastTime = -1;
    copy.playTime = copy.run = 0;
    copy.fraction = copy.overall = 0;
    return copy;
  }
  @Override public String toString() {
    return getClass().getSimpleName() + "@" + Integer.toHexString(System.identityHashCode(this))
        + " " + (floats != null ? Arrays.toString(floats) : ints != null ? Arrays.toString(ints) : Arrays.toString(values));
  }
}
