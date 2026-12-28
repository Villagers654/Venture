package android.animation;

import java.util.ArrayList;

/** Listener and timing contract for animators. Concrete frame producers supply execution. */
public abstract class Animator implements Cloneable {
  public static final long DURATION_INFINITE = -1;
  // AOSP 14 Animator.sBackgroundPauseDelay (AnimationHandler background pausing).
  private static long backgroundPauseDelay = 1000;
  public static long getBackgroundPauseDelay() { return backgroundPauseDelay; }
  public static void setBackgroundPauseDelay(long value) { backgroundPauseDelay = value; }
  private ArrayList<AnimatorListener> listeners;
  private ArrayList<AnimatorPauseListener> pauseListeners;
  private boolean paused;
  public interface AnimatorListener {
    void onAnimationStart(Animator animation);
    void onAnimationEnd(Animator animation);
    void onAnimationCancel(Animator animation);
    void onAnimationRepeat(Animator animation);
    default void onAnimationStart(Animator animation, boolean reverse) { onAnimationStart(animation); }
    default void onAnimationEnd(Animator animation, boolean reverse) { onAnimationEnd(animation); }
  }
  public interface AnimatorPauseListener {
    void onAnimationPause(Animator animation);
    void onAnimationResume(Animator animation);
  }
  public void addListener(AnimatorListener listener) {
    if (listeners == null) listeners = new ArrayList<>(1);
    listeners.add(listener);
  }
  public void removeListener(AnimatorListener listener) { if (listeners != null) listeners.remove(listener); }
  public ArrayList<AnimatorListener> getListeners() { return listeners == null || listeners.isEmpty() ? null : listeners; }
  public void removeAllListeners() {
    if (listeners != null) listeners.clear();
    if (pauseListeners != null) pauseListeners.clear();
  }
  public void addPauseListener(AnimatorPauseListener listener) {
    if (pauseListeners == null) pauseListeners = new ArrayList<>(1);
    pauseListeners.add(listener);
  }
  public void removePauseListener(AnimatorPauseListener listener) { if (pauseListeners != null) pauseListeners.remove(listener); }
  public void start() {}
  public void cancel() {}
  public void end() {}
  public void setTarget(Object target) {}
  public void setupStartValues() {}
  public void setupEndValues() {}
  public abstract long getStartDelay();
  public abstract void setStartDelay(long delay);
  public abstract Animator setDuration(long duration);
  public abstract long getDuration();
  public long getTotalDuration() {
    long duration = getDuration();
    return duration == DURATION_INFINITE ? DURATION_INFINITE : getStartDelay() + duration;
  }
  public abstract void setInterpolator(TimeInterpolator value);
  public TimeInterpolator getInterpolator() { return null; }
  public abstract boolean isRunning();
  public boolean isStarted() { return isRunning(); }
  public boolean isPaused() { return paused; }
  public void pause() {
    if (!isStarted() || paused) return;
    paused = true;
    if (pauseListeners != null) for (var listener : new ArrayList<>(pauseListeners)) listener.onAnimationPause(this);
  }
  public void resume() {
    if (!paused) return;
    paused = false;
    if (pauseListeners != null) for (var listener : new ArrayList<>(pauseListeners)) listener.onAnimationResume(this);
  }
  final void clearPause() { paused = false; }
  final void notifyStart(boolean reversing) {
    if (listeners != null && !listeners.isEmpty())
      for (var l : new ArrayList<>(listeners)) l.onAnimationStart(this, reversing);
  }
  final void notifyEnd(boolean reversing) {
    if (listeners != null && !listeners.isEmpty())
      for (var l : new ArrayList<>(listeners)) l.onAnimationEnd(this, reversing);
  }
  final void notifyCancel() {
    if (listeners != null && !listeners.isEmpty())
      for (var l : new ArrayList<>(listeners)) l.onAnimationCancel(this);
  }
  final void notifyRepeat() {
    if (listeners != null && !listeners.isEmpty())
      for (var l : new ArrayList<>(listeners)) l.onAnimationRepeat(this);
  }

  // Only independently running animations own a frame slot. An AnimatorSet
  // advances its children on its own clock, including when a frame is late.
  int frameSlot = -1;
  AnimationHandler handler;
  void doFrame(long time) {}
  // Custom animators own their own timelines. Platform animators override
  // these hooks so a set can seek, reverse and finish them on one clock.
  void drive(long time, boolean reverse, boolean done) {
    if (!isStarted()) start();
    if (done) end();
  }
  void seekTo(long time) {}
  // Even an instantaneous step has a distinct value before its start time.
  void resetBeforeStart() {}
  final void requestFrames() {
    if (handler != null) handler.remove(this);
    handler = AnimationHandler.getInstance();
    handler.add(this);
  }
  final void stopFrames() {
    if (handler != null) {
      handler.remove(this);
      handler = null;
    }
  }
  static void requireLooper() {
    if (android.os.Looper.myLooper() == null)
      throw new android.util.AndroidRuntimeException("Animators may only be run on Looper threads");
  }

  public Animator clone() {
    try {
      Animator copy = (Animator)super.clone();
      if (listeners != null) copy.listeners = new ArrayList<>(listeners);
      if (pauseListeners != null) copy.pauseListeners = new ArrayList<>(pauseListeners);
      copy.paused = false;
      copy.frameSlot = -1;
      copy.handler = null;
      return copy;
    } catch (CloneNotSupportedException e) { throw new AssertionError(e); }
  }
}
