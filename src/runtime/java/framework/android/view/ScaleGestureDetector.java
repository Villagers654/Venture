package android.view;

import android.content.Context;
import android.os.Handler;

/** Android's pinch detection: the average distance of the pointers from their focus. */
public class ScaleGestureDetector {
  public interface OnScaleGestureListener {
    boolean onScale(ScaleGestureDetector detector);
    boolean onScaleBegin(ScaleGestureDetector detector);
    void onScaleEnd(ScaleGestureDetector detector);
  }

  public static class SimpleOnScaleGestureListener implements OnScaleGestureListener {
    public boolean onScale(ScaleGestureDetector detector) { return false; }
    public boolean onScaleBegin(ScaleGestureDetector detector) { return true; }
    public void onScaleEnd(ScaleGestureDetector detector) {}
  }

  private final OnScaleGestureListener listener;
  private final int spanSlop, minimumSpan;
  // shortcut: the settings are stored but one-finger (double-tap or stylus button) scaling never starts, add it when a
  // game needs it.
  private boolean quickScaleEnabled = true, stylusScaleEnabled = true;
  private boolean inProgress;
  private float focusX, focusY, initialSpan;
  private float currentSpan, currentSpanX, currentSpanY, previousSpan, previousSpanX, previousSpanY;
  private long currentTime, previousTime;

  public ScaleGestureDetector(Context context, OnScaleGestureListener listener) { this(context, listener, null); }

  public ScaleGestureDetector(Context context, OnScaleGestureListener listener, Handler handler) {
    this.listener = listener;
    ViewConfiguration configuration = context == null ? new ViewConfiguration() : ViewConfiguration.get(context);
    spanSlop = configuration.getScaledTouchSlop() * 2;
    minimumSpan = configuration.getScaledMinimumScalingSpan();
  }

  public boolean onTouchEvent(MotionEvent event) {
    currentTime = event.getEventTime();
    final int action = event.getActionMasked();
    final boolean ended = action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL;
    if (ended || action == MotionEvent.ACTION_DOWN) {
      end();
      initialSpan = 0;
      if (ended) return true;
    }

    final boolean pointerUp = action == MotionEvent.ACTION_POINTER_UP;
    final boolean pointersChanged =
        pointerUp || action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN;
    final int skipIndex = pointerUp ? event.getActionIndex() : -1;
    final int count = event.getPointerCount();
    final int div = pointerUp ? count - 1 : count;
    float sumX = 0, sumY = 0;
    for (int i = 0; i < count; i++) {
      if (i == skipIndex) continue;
      sumX += event.getX(i);
      sumY += event.getY(i);
    }
    focusX = sumX / div;
    focusY = sumY / div;
    float deviationX = 0, deviationY = 0;
    for (int i = 0; i < count; i++) {
      if (i == skipIndex) continue;
      deviationX += Math.abs(event.getX(i) - focusX);
      deviationY += Math.abs(event.getY(i) - focusY);
    }
    final float spanX = deviationX / div * 2, spanY = deviationY / div * 2;
    final float span = (float) Math.hypot(spanX, spanY);

    final boolean wasInProgress = inProgress;
    if (inProgress && (pointersChanged || span < minimumSpan)) {
      end();
      initialSpan = span;
    }
    currentSpan = span;
    currentSpanX = spanX;
    currentSpanY = spanY;
    if (pointersChanged) {
      initialSpan = span;
      savePrevious();
    }
    if (!inProgress && span >= minimumSpan && (wasInProgress || Math.abs(span - initialSpan) > spanSlop)) {
      savePrevious();
      inProgress = listener.onScaleBegin(this);
    }
    // A listener that returns false keeps accumulating against the last span it accepted.
    if (action == MotionEvent.ACTION_MOVE && (!inProgress || listener.onScale(this))) savePrevious();
    return true;
  }

  private void end() {
    if (!inProgress) return;
    listener.onScaleEnd(this);
    inProgress = false;
  }

  private void savePrevious() {
    previousSpan = currentSpan;
    previousSpanX = currentSpanX;
    previousSpanY = currentSpanY;
    previousTime = currentTime;
  }

  public void setQuickScaleEnabled(boolean enabled) { quickScaleEnabled = enabled; }
  public boolean isQuickScaleEnabled() { return quickScaleEnabled; }
  public void setStylusScaleEnabled(boolean enabled) { stylusScaleEnabled = enabled; }
  public boolean isStylusScaleEnabled() { return stylusScaleEnabled; }
  public boolean isInProgress() { return inProgress; }
  public float getFocusX() { return focusX; }
  public float getFocusY() { return focusY; }
  public float getCurrentSpan() { return currentSpan; }
  public float getCurrentSpanX() { return currentSpanX; }
  public float getCurrentSpanY() { return currentSpanY; }
  public float getPreviousSpan() { return previousSpan; }
  public float getPreviousSpanX() { return previousSpanX; }
  public float getPreviousSpanY() { return previousSpanY; }
  public float getScaleFactor() { return previousSpan > 0 ? currentSpan / previousSpan : 1; }
  public long getTimeDelta() { return currentTime - previousTime; }
  public long getEventTime() { return currentTime; }
}
