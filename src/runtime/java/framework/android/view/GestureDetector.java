package android.view;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.Message;

/** Android's tap, long-press, double-tap, scroll and fling detection over one pointer's focus. */
public class GestureDetector {
  public interface OnGestureListener {
    boolean onDown(MotionEvent e);
    void onShowPress(MotionEvent e);
    boolean onSingleTapUp(MotionEvent e);
    boolean onScroll(MotionEvent e1, MotionEvent e2, float distanceX, float distanceY);
    void onLongPress(MotionEvent e);
    boolean onFling(MotionEvent e1, MotionEvent e2, float velocityX, float velocityY);
  }

  public interface OnDoubleTapListener {
    boolean onSingleTapConfirmed(MotionEvent e);
    boolean onDoubleTap(MotionEvent e);
    boolean onDoubleTapEvent(MotionEvent e);
  }

  public interface OnContextClickListener {
    boolean onContextClick(MotionEvent e);
  }

  public static class SimpleOnGestureListener implements OnGestureListener, OnDoubleTapListener, OnContextClickListener {
    public boolean onSingleTapUp(MotionEvent e) { return false; }
    public void onLongPress(MotionEvent e) {}
    public boolean onScroll(MotionEvent e1, MotionEvent e2, float distanceX, float distanceY) { return false; }
    public boolean onFling(MotionEvent e1, MotionEvent e2, float velocityX, float velocityY) { return false; }
    public void onShowPress(MotionEvent e) {}
    public boolean onDown(MotionEvent e) { return false; }
    public boolean onDoubleTap(MotionEvent e) { return false; }
    public boolean onDoubleTapEvent(MotionEvent e) { return false; }
    public boolean onSingleTapConfirmed(MotionEvent e) { return false; }
    public boolean onContextClick(MotionEvent e) { return false; }
  }

  private static final int SHOW_PRESS = 1, LONG_PRESS = 2, TAP = 3;
  private static final int TAP_TIMEOUT = ViewConfiguration.getTapTimeout();
  private static final int LONGPRESS_TIMEOUT = ViewConfiguration.getLongPressTimeout();
  private static final int DOUBLE_TAP_TIMEOUT = ViewConfiguration.getDoubleTapTimeout();
  private static final int DOUBLE_TAP_MIN_TIME = 40;

  private final Handler handler;
  private final OnGestureListener listener;
  private OnDoubleTapListener doubleTapListener;
  private OnContextClickListener contextClickListener;
  private final int touchSlopSquare, doubleTapTouchSlopSquare, doubleTapSlopSquare;
  private final int minimumFlingVelocity, maximumFlingVelocity;
  private boolean longpressEnabled = true;
  private boolean stillDown, deferConfirmSingleTap, inLongPress, alwaysInTapRegion, alwaysInBiggerTapRegion;
  private boolean isDoubleTapping, ignoreNextUpEvent;
  private MotionEvent currentDownEvent, previousUpEvent;
  private float lastFocusX, lastFocusY, downFocusX, downFocusY;
  // The pointer's recent focus samples, for the fling velocity.
  private final float[] sampleX = new float[20], sampleY = new float[20];
  private final long[] sampleTime = new long[20];
  private int samples, sampleHead;

  private final class GestureHandler extends Handler {
    GestureHandler(Looper looper) { super(looper); }
    @Override public void handleMessage(Message msg) {
      switch (msg.what) {
        case SHOW_PRESS:
          if (currentDownEvent != null) listener.onShowPress(currentDownEvent);
          break;
        case LONG_PRESS:
          dispatchLongPress();
          break;
        case TAP:
          if (doubleTapListener != null) {
            if (!stillDown) doubleTapListener.onSingleTapConfirmed(currentDownEvent);
            else deferConfirmSingleTap = true;
          }
          break;
        default:
          break;
      }
    }
  }

  @Deprecated public GestureDetector(OnGestureListener listener, Handler handler) { this(null, listener, handler); }
  @Deprecated public GestureDetector(OnGestureListener listener) { this(null, listener, null); }
  public GestureDetector(Context context, OnGestureListener listener) { this(context, listener, null); }
  public GestureDetector(Context context, OnGestureListener listener, Handler handler, boolean unused) { this(context, listener, handler); }

  public GestureDetector(Context context, OnGestureListener listener, Handler handler) {
    if (listener == null) throw new NullPointerException("OnGestureListener must not be null");
    Looper looper = handler != null ? handler.getLooper() : Looper.myLooper();
    if (looper == null) looper = Looper.getMainLooper();
    this.handler = new GestureHandler(looper);
    this.listener = listener;
    if (listener instanceof OnDoubleTapListener) doubleTapListener = (OnDoubleTapListener) listener;
    if (listener instanceof OnContextClickListener) contextClickListener = (OnContextClickListener) listener;
    ViewConfiguration configuration = context == null ? new ViewConfiguration() : ViewConfiguration.get(context);
    int touchSlop = configuration.getScaledTouchSlop();
    int doubleTapSlop = configuration.getScaledDoubleTapSlop();
    touchSlopSquare = touchSlop * touchSlop;
    doubleTapTouchSlopSquare = touchSlopSquare;
    doubleTapSlopSquare = doubleTapSlop * doubleTapSlop;
    minimumFlingVelocity = configuration.getScaledMinimumFlingVelocity();
    maximumFlingVelocity = configuration.getScaledMaximumFlingVelocity();
  }

  public void setOnDoubleTapListener(OnDoubleTapListener listener) { doubleTapListener = listener; }
  public void setContextClickListener(OnContextClickListener listener) { contextClickListener = listener; }
  public void setIsLongpressEnabled(boolean enabled) { longpressEnabled = enabled; }
  public boolean isLongpressEnabled() { return longpressEnabled; }

  public boolean onGenericMotionEvent(MotionEvent ev) {
    if (contextClickListener == null) return false;
    int action = ev.getActionMasked();
    if (action == MotionEvent.ACTION_BUTTON_PRESS && !stillDown && (ev.getActionButton()
        & (MotionEvent.BUTTON_STYLUS_PRIMARY | MotionEvent.BUTTON_SECONDARY)) != 0) {
      if (contextClickListener.onContextClick(ev)) {
        ignoreNextUpEvent = true;
        handler.removeMessages(LONG_PRESS);
        handler.removeMessages(TAP);
        return true;
      }
    } else if (action == MotionEvent.ACTION_BUTTON_RELEASE && ignoreNextUpEvent) {
      ignoreNextUpEvent = false;
    }
    return false;
  }

  public boolean onTouchEvent(MotionEvent ev) {
    final int action = ev.getActionMasked();
    final boolean pointerUp = action == MotionEvent.ACTION_POINTER_UP;
    final int skipIndex = pointerUp ? ev.getActionIndex() : -1;
    float sumX = 0, sumY = 0;
    int count = ev.getPointerCount();
    for (int i = 0; i < count; i++) {
      if (i == skipIndex) continue;
      sumX += ev.getX(i);
      sumY += ev.getY(i);
    }
    final int div = pointerUp ? count - 1 : count;
    final float focusX = div > 0 ? sumX / div : ev.getX();
    final float focusY = div > 0 ? sumY / div : ev.getY();
    if (action == MotionEvent.ACTION_DOWN) samples = 0;
    addSample(focusX, focusY, ev.getEventTime());

    boolean handled = false;
    switch (action) {
      case MotionEvent.ACTION_POINTER_DOWN:
      case MotionEvent.ACTION_POINTER_UP:
        downFocusX = lastFocusX = focusX;
        downFocusY = lastFocusY = focusY;
        samples = 0;
        break;

      case MotionEvent.ACTION_DOWN:
        if (doubleTapListener != null) {
          boolean hadTapMessage = handler.hasMessages(TAP);
          if (hadTapMessage) handler.removeMessages(TAP);
          if (currentDownEvent != null && previousUpEvent != null && hadTapMessage
              && isConsideredDoubleTap(currentDownEvent, previousUpEvent, ev)) {
            isDoubleTapping = true;
            handled |= doubleTapListener.onDoubleTap(currentDownEvent);
            handled |= doubleTapListener.onDoubleTapEvent(ev);
          } else {
            handler.sendEmptyMessageDelayed(TAP, DOUBLE_TAP_TIMEOUT);
          }
        }
        downFocusX = lastFocusX = focusX;
        downFocusY = lastFocusY = focusY;
        if (currentDownEvent != null) currentDownEvent.recycle();
        currentDownEvent = MotionEvent.obtain(ev);
        alwaysInTapRegion = true;
        alwaysInBiggerTapRegion = true;
        stillDown = true;
        inLongPress = false;
        deferConfirmSingleTap = false;
        if (longpressEnabled) {
          handler.removeMessages(LONG_PRESS);
          handler.sendEmptyMessageAtTime(LONG_PRESS, currentDownEvent.getDownTime() + LONGPRESS_TIMEOUT);
        }
        handler.sendEmptyMessageAtTime(SHOW_PRESS, currentDownEvent.getDownTime() + TAP_TIMEOUT);
        handled |= listener.onDown(ev);
        break;

      case MotionEvent.ACTION_MOVE:
        if (inLongPress) break;
        final float scrollX = lastFocusX - focusX;
        final float scrollY = lastFocusY - focusY;
        if (isDoubleTapping) {
          handled |= doubleTapListener.onDoubleTapEvent(ev);
        } else if (alwaysInTapRegion) {
          final int deltaX = (int) (focusX - downFocusX);
          final int deltaY = (int) (focusY - downFocusY);
          int distance = deltaX * deltaX + deltaY * deltaY;
          if (distance > touchSlopSquare) {
            handled = listener.onScroll(currentDownEvent, ev, scrollX, scrollY);
            lastFocusX = focusX;
            lastFocusY = focusY;
            alwaysInTapRegion = false;
            handler.removeMessages(TAP);
            handler.removeMessages(SHOW_PRESS);
            handler.removeMessages(LONG_PRESS);
          }
          if (distance > doubleTapTouchSlopSquare) alwaysInBiggerTapRegion = false;
        } else if (Math.abs(scrollX) >= 1 || Math.abs(scrollY) >= 1) {
          handled = listener.onScroll(currentDownEvent, ev, scrollX, scrollY);
          lastFocusX = focusX;
          lastFocusY = focusY;
        }
        break;

      case MotionEvent.ACTION_UP:
        stillDown = false;
        MotionEvent currentUpEvent = MotionEvent.obtain(ev);
        if (isDoubleTapping) {
          handled |= doubleTapListener.onDoubleTapEvent(ev);
        } else if (inLongPress) {
          handler.removeMessages(TAP);
          inLongPress = false;
        } else if (alwaysInTapRegion && !ignoreNextUpEvent) {
          handled = listener.onSingleTapUp(ev);
          if (deferConfirmSingleTap && doubleTapListener != null) doubleTapListener.onSingleTapConfirmed(ev);
        } else if (!ignoreNextUpEvent) {
          float[] velocity = velocity();
          if (Math.abs(velocity[0]) > minimumFlingVelocity || Math.abs(velocity[1]) > minimumFlingVelocity)
            handled = listener.onFling(currentDownEvent, ev, velocity[0], velocity[1]);
        }
        if (previousUpEvent != null) previousUpEvent.recycle();
        previousUpEvent = currentUpEvent;
        isDoubleTapping = false;
        deferConfirmSingleTap = false;
        ignoreNextUpEvent = false;
        handler.removeMessages(SHOW_PRESS);
        handler.removeMessages(LONG_PRESS);
        break;

      case MotionEvent.ACTION_CANCEL:
        handler.removeMessages(SHOW_PRESS);
        handler.removeMessages(LONG_PRESS);
        handler.removeMessages(TAP);
        samples = 0;
        isDoubleTapping = false;
        stillDown = false;
        alwaysInTapRegion = false;
        alwaysInBiggerTapRegion = false;
        deferConfirmSingleTap = false;
        inLongPress = false;
        ignoreNextUpEvent = false;
        break;

      default:
        break;
    }
    return handled;
  }

  private boolean isConsideredDoubleTap(MotionEvent firstDown, MotionEvent firstUp, MotionEvent secondDown) {
    if (!alwaysInBiggerTapRegion) return false;
    final long deltaTime = secondDown.getEventTime() - firstUp.getEventTime();
    if (deltaTime > DOUBLE_TAP_TIMEOUT || deltaTime < DOUBLE_TAP_MIN_TIME) return false;
    int deltaX = (int) firstDown.getX() - (int) secondDown.getX();
    int deltaY = (int) firstDown.getY() - (int) secondDown.getY();
    return deltaX * deltaX + deltaY * deltaY < doubleTapSlopSquare;
  }

  private void dispatchLongPress() {
    handler.removeMessages(TAP);
    deferConfirmSingleTap = false;
    inLongPress = true;
    if (currentDownEvent != null) listener.onLongPress(currentDownEvent);
  }

  private void addSample(float x, float y, long time) {
    sampleX[sampleHead] = x;
    sampleY[sampleHead] = y;
    sampleTime[sampleHead] = time;
    sampleHead = (sampleHead + 1) % sampleTime.length;
    if (samples < sampleTime.length) samples++;
  }

  /** Pixels per second over the last 100 ms of samples, clamped to the maximum fling velocity. */
  private float[] velocity() {
    if (samples < 2) return new float[] {0, 0};
    int last = (sampleHead - 1 + sampleTime.length) % sampleTime.length;
    int first = last;
    for (int i = 1; i < samples; i++) {
      int index = (last - i + sampleTime.length) % sampleTime.length;
      if (sampleTime[last] - sampleTime[index] > 100) break;
      first = index;
    }
    long dt = sampleTime[last] - sampleTime[first];
    if (dt <= 0) return new float[] {0, 0};
    float vx = (sampleX[last] - sampleX[first]) * 1000f / dt;
    float vy = (sampleY[last] - sampleY[first]) * 1000f / dt;
    float max = maximumFlingVelocity;
    return new float[] {Math.max(-max, Math.min(max, vx)), Math.max(-max, Math.min(max, vy))};
  }
}
