package android.view;

import static android.view.MotionEvent.*;

/** Recent per-pointer motion, in the event's local coordinate space. */
public final class VelocityTracker {
  private static final int STOPPED_MS = 40;
  private static final int HORIZON_MS = 100;
  private static final int CAPACITY = 20;

  /** A bounded history for one axis. Times are in milliseconds, as in MotionEvent. */
  private static final class Trace {
    final long[] times = new long[CAPACITY];
    final float[] values = new float[CAPACITY];
    int first, size;
    float velocity;

    void clear() {
      first = size = 0;
      velocity = 0;
    }

    void add(long time, float position) {
      if (size > 0) {
        int last = (first + size - 1) % CAPACITY;
        // A pointer down can follow a move with the same timestamp.
        if (time == times[last]) {
          values[last] = position;
          return;
        }
        if (time < times[last]) clear();
      }
      while (size > 0 && (size == CAPACITY || time - times[first] > HORIZON_MS)) {
        first = (first + 1) % CAPACITY;
        --size;
      }
      int next = (first + size++) % CAPACITY;
      times[next] = time;
      values[next] = position;
    }

    // The slope of a least-squares quadratic at the newest sample (t = 0).
    // Subtract the newest value before fitting so large offsets do not dominate.
    double planar() {
      if (size < 2) return 0;
      int last = (first + size - 1) % CAPACITY;
      double linear = ((double) values[last] - values[first]) / (times[last] - times[first]);
      if (size == 2) return linear;
      double t1 = 0, t2 = 0, t3 = 0, t4 = 0, p0 = 0, p1 = 0, p2 = 0;
      for (int i = 0; i < size - 1; i++) {
        int at = (first + i) % CAPACITY;
        double t = times[at] - times[last];
        double p = (double) values[at] - values[last];
        double square = t * t;
        t1 += t;
        t2 += square;
        t3 += t * square;
        t4 += square * square;
        p0 += p;
        p1 += t * p;
        p2 += square * p;
      }
      double a = t2 - t1 * t1 / size;
      double b = t3 - t1 * t2 / size;
      double c = t4 - t2 * t2 / size;
      double determinant = a * c - b * b;
      if (determinant <= 0) return linear;
      return ((p1 - t1 * p0 / size) * c - (p2 - t2 * p0 / size) * b) / determinant;
    }

    // AXIS_SCROLL reports deltas. Integrate the work of successive impulses.
    double scroll() {
      double work = 0;
      for (int i = 1; i < size; ++i) {
        int at = (first + i) % CAPACITY;
        double previous = Math.copySign(Math.sqrt(2 * Math.abs(work)), work);
        double current = (double) values[at] / (times[at] - times[(at + CAPACITY - 1) % CAPACITY]);
        work += (current - previous) * Math.abs(current);
        if (i == 1) work *= .5;
      }
      return Math.copySign(Math.sqrt(2 * Math.abs(work)), work);
    }
  }

  private final Trace[] x = new Trace[32], y = new Trace[32], scroll = new Trace[32];
  private int ids, active = INVALID_POINTER_ID;
  private long lastTime;

  private VelocityTracker() {}
  public static VelocityTracker obtain() { return new VelocityTracker(); }
  public void recycle() { clear(); }

  private void resetTraces(int mask, boolean includeScroll) {
    for (; mask != 0; mask &= mask - 1) {
      int id = Integer.numberOfTrailingZeros(mask);
      if (x[id] != null) {
        x[id].clear();
        y[id].clear();
      }
      if (includeScroll && scroll[id] != null) scroll[id].clear();
    }
  }

  public void clear() {
    resetTraces(ids, true);
    active = INVALID_POINTER_ID;
    ids = 0;
    lastTime = 0;
  }

  private void clearPointer(int id) {
    if (id < 0 || id >= x.length) return;
    resetTraces(1 << id, true);
    ids &= ~(1 << id);
    if (id == active) active = ids == 0 ? INVALID_POINTER_ID : Integer.numberOfTrailingZeros(ids);
  }

  public void addMovement(MotionEvent event) {
    if (event == null) throw new IllegalArgumentException("MotionEvent is null");
    int action = event.getActionMasked();
    switch (action) {
      case ACTION_DOWN, ACTION_HOVER_ENTER -> clear();
      case ACTION_POINTER_DOWN -> clearPointer(event.getPointerId(event.getActionIndex()));
      case ACTION_MOVE, ACTION_HOVER_MOVE, ACTION_SCROLL -> {}
      case ACTION_POINTER_UP, ACTION_UP -> {
        // A lift repeats the final coordinate. Including it artificially slows flings.
        if (action == ACTION_POINTER_UP && (event.getFlags() & FLAG_CANCELED) != 0)
          clearPointer(event.getPointerId(event.getActionIndex()));
        else if (event.getEventTime() - lastTime > STOPPED_MS) resetTraces(ids, false);
        return;
      }
      case ACTION_CANCEL -> { clear(); return; }
      default -> { return; }
    }

    int count = event.getPointerCount(), history = event.getHistorySize();
    for (int h = 0; h <= history; ++h) {
      boolean current = h == history;
      long time = current ? event.getEventTime() : event.getHistoricalEventTime(h);
      for (int i = 0; i < count; ++i) {
        int id = event.getPointerId(i);
        if (id < 0 || id >= x.length) continue;
        if ((ids & (1 << id)) != 0 && time - lastTime > STOPPED_MS) resetTraces(ids, true);
        lastTime = time;
        ids |= 1 << id;
        if (active == INVALID_POINTER_ID) active = id;
        if (action == ACTION_SCROLL) {
          if (scroll[id] == null) scroll[id] = new Trace();
          scroll[id].add(time, current ? event.getAxisValue(AXIS_SCROLL, i)
              : event.getHistoricalAxisValue(AXIS_SCROLL, i, h));
        } else {
          if (x[id] == null) {
            x[id] = new Trace();
            y[id] = new Trace();
          }
          x[id].add(time, current ? event.getX(i) : event.getHistoricalX(i, h));
          y[id].add(time, current ? event.getY(i) : event.getHistoricalY(i, h));
        }
      }
    }
  }

  public void computeCurrentVelocity(int units) { computeCurrentVelocity(units, Float.MAX_VALUE); }
  public void computeCurrentVelocity(int units, float maxVelocity) {
    for (int remaining = ids; remaining != 0; remaining &= remaining - 1) {
      int id = Integer.numberOfTrailingZeros(remaining);
      if (x[id] != null) {
        x[id].velocity = clamp(x[id].planar() * units, maxVelocity);
        y[id].velocity = clamp(y[id].planar() * units, maxVelocity);
      }
      if (scroll[id] != null) scroll[id].velocity = clamp(scroll[id].scroll() * units, maxVelocity);
    }
  }
  private static float clamp(double value, float max) {
    return (float) Math.max(-max, Math.min(value, max));
  }

  public boolean isAxisSupported(int axis) { return axis == AXIS_X || axis == AXIS_Y || axis == AXIS_SCROLL; }
  public float getXVelocity() { return getXVelocity(active); }
  public float getYVelocity() { return getYVelocity(active); }
  public float getXVelocity(int id) { return getAxisVelocity(AXIS_X, id); }
  public float getYVelocity(int id) { return getAxisVelocity(AXIS_Y, id); }
  public float getAxisVelocity(int axis) { return getAxisVelocity(axis, active); }
  public float getAxisVelocity(int axis, int id) {
    if (id == INVALID_POINTER_ID) id = active;
    if (id < 0 || id >= x.length) return 0;
    Trace trace = switch (axis) {
      case AXIS_X -> x[id];
      case AXIS_Y -> y[id];
      case AXIS_SCROLL -> scroll[id];
      default -> null;
    };
    return trace == null ? 0 : trace.velocity;
  }
}
