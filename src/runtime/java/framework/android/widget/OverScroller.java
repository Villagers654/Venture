package android.widget;

import android.content.Context;
import android.view.ViewConfiguration;
import android.view.animation.Interpolator;
import android.widget.ScrollPhysics.Spline;

import static android.view.animation.AnimationUtils.currentAnimationTimeMillis;

/** Independent horizontal and vertical motion using Android's spline,
 * constant-deceleration overshoot and cubic springback phases. */
public class OverScroller {
  private final Interpolator interpolator;
  private final boolean flywheel;
  private final float physical;
  private float resistance;
  private final Axis x = new Axis(), y = new Axis();
  private boolean flinging;

  public OverScroller(Context context) { this(context, null); }
  public OverScroller(Context context, Interpolator interpolator) {
    this(context, interpolator, true);
  }
  public OverScroller(Context context, Interpolator interpolator, boolean flywheel) {
    this.interpolator = interpolator == null ? ScrollPhysics.DEFAULT : interpolator;
    this.flywheel = flywheel;
    physical = ScrollPhysics.gravity(context) * 0.84f;
    setFriction(ViewConfiguration.getScrollFriction());
  }
  @Deprecated
  public OverScroller(Context context, Interpolator interpolator, float bounceX, float bounceY) {
    this(context, interpolator);
  }
  @Deprecated
  public OverScroller(Context context, Interpolator interpolator, float bounceX, float bounceY,
      boolean flywheel) {
    this(context, interpolator, flywheel);
  }
  public final void setFriction(float friction) { resistance = physical * friction; }
  public final boolean isFinished() { return x.done && y.done; }
  public final void forceFinished(boolean finished) { x.done = y.done = finished; }
  public final int getStartX() { return x.from; }
  public final int getStartY() { return y.from; }
  public final int getFinalX() { return x.to; }
  public final int getFinalY() { return y.to; }
  public final int getCurrX() { return x.position; }
  public final int getCurrY() { return y.position; }
  public float getCurrVelocity() { return ScrollPhysics.magnitude(x.speed, y.speed); }
  public boolean isOverScrolled() { return x.beyondEdge() || y.beyondEdge(); }
  public void abortAnimation() {
    x.finish();
    y.finish();
  }
  public void startScroll(int startX, int startY, int dx, int dy) {
    startScroll(startX, startY, dx, dy, ScrollPhysics.DEFAULT_DURATION);
  }
  public void startScroll(int startX, int startY, int dx, int dy, int duration) {
    flinging = false;
    long now = currentAnimationTimeMillis();
    x.start(now, startX, dx, duration);
    y.start(now, startY, dy, duration);
  }
  public void fling(int startX, int startY, int velocityX, int velocityY,
      int minX, int maxX, int minY, int maxY) {
    fling(startX, startY, velocityX, velocityY, minX, maxX, minY, maxY, 0, 0);
  }
  public void fling(int startX, int startY, int velocityX, int velocityY,
      int minX, int maxX, int minY, int maxY, int overX, int overY) {
    if (flywheel && !isFinished() && Math.signum(velocityX) == Math.signum(x.speed)
        && Math.signum(velocityY) == Math.signum(y.speed)) {
      velocityX += x.speed;
      velocityY += y.speed;
    }
    flinging = true;
    long now = currentAnimationTimeMillis();
    x.fling(now, startX, velocityX, minX, maxX, overX, resistance);
    y.fling(now, startY, velocityY, minY, maxY, overY, resistance);
  }
  public boolean springBack(int startX, int startY, int minX, int maxX, int minY, int maxY) {
    flinging = true;
    long now = currentAnimationTimeMillis();
    x.spring(now, startX, minX, maxX);
    y.spring(now, startY, minY, maxY);
    return !isFinished();
  }
  public void notifyHorizontalEdgeReached(int startX, int finalX, int overX) {
    x.notifyEdge(startX, finalX, overX, resistance);
  }
  public void notifyVerticalEdgeReached(int startY, int finalY, int overY) {
    y.notifyEdge(startY, finalY, overY, resistance);
  }

  public boolean computeScrollOffset() {
    if (isFinished()) return false;
    // Use one clock reading for the whole frame, including phase changes.
    long now = currentAnimationTimeMillis();
    if (flinging) {
      if (!x.done) x.advance(now);
      if (!y.done) y.advance(now);
    } else {
      long elapsed = now - x.started;
      if (elapsed >= x.duration) {
        abortAnimation();
      } else {
        float progress = interpolator.getInterpolation((float) elapsed / x.duration);
        float previous = interpolator.getInterpolation((float) (elapsed - 1) / x.duration);
        float speed = (progress - previous) * 1000;
        x.scroll(progress, speed);
        y.scroll(progress, speed);
      }
    }
    return true;
  }

  private enum Phase { FLING, OVERSHOOT, RETURN }
  private static final class Axis {
    private Phase phase = Phase.FLING;
    private boolean done = true;
    private int from, position, to;
    private long started;
    private int duration, freeDuration, freeDistance;
    private int initialVelocity, over;
    private float speed, acceleration;

    boolean beyondEdge() { return !done && phase != Phase.FLING; }
    void finish() {
      position = to;
      done = true;
    }
    void start(long now, int origin, int distance, int duration) {
      done = false;
      started = now;
      this.duration = duration;
      position = from = origin;
      to = origin + distance;
      // The direction of a follow-up fling uses the last *sampled*
      // speed until scroll() advances the first frame.
      acceleration = initialVelocity = 0;
    }
    void scroll(float progress, float rate) {
      position = from + Math.round(progress * (to - from));
      speed = rate * (to - from);
    }
    void spring(long now, int at, int min, int max) {
      done = true;
      started = now;
      duration = initialVelocity = 0;
      position = from = to = at;
      if (at < min) rebound(at, min);
      else if (at > max) rebound(at, max);
    }
    private static float brake(int velocity) { return velocity > 0 ? -2000 : 2000; }
    private void rebound(int at, int edge) {
      phase = Phase.RETURN;
      done = false;
      from = position = at;
      to = edge;
      int offset = at - edge;
      initialVelocity = -offset;
      over = Math.abs(offset);
      acceleration = brake(offset);
      duration = (int) (1000 * Math.sqrt(-2.0 * offset / acceleration));
    }
    void fling(long now, int at, int velocity, int min, int max, int over, float resistance) {
      started = now;
      done = false;
      this.over = over;
      position = from = at;
      speed = initialVelocity = velocity;
      duration = freeDuration = 0;
      if (at < min || at > max) {
        afterEdge(at, velocity, min, max, resistance);
        return;
      }
      phase = Phase.FLING;
      freeDistance = 0;
      if (velocity != 0) {
        double drag = ScrollPhysics.drag(Math.abs(velocity), resistance);
        duration = freeDuration = ScrollPhysics.duration(drag);
        freeDistance = (int) (Math.signum(velocity) * ScrollPhysics.distance(drag, resistance));
      }
      to = at + freeDistance;
      if (to < min) stopAt(min);
      if (to > max) stopAt(max);
    }
    private void stopAt(int edge) {
      float part = Math.abs((float) (edge - from) / (to - from));
      duration = Spline.timeToEdge(duration, part);
      to = edge;
    }
    void notifyEdge(int at, int edge, int over, float resistance) {
      if (phase != Phase.FLING) return;
      this.over = over;
      started = currentAnimationTimeMillis();
      afterEdge(at, (int) speed, edge, edge, resistance);
    }
    private void afterEdge(int at, int velocity, int min, int max, float resistance) {
      int edge = at > max ? max : min;
      int offset = at - edge;
      if (offset * velocity >= 0) {
        // Already moving away. Fit the start time and launch velocity of
        // a ballistic arc through (at, velocity), rooted at the edge.
        acceleration = brake(velocity == 0 ? offset : velocity);
        float timeLeft = -velocity / acceleration;
        float height = (float) velocity * velocity / 2 / Math.abs(acceleration);
        float total = (float) Math.sqrt(2.0 * (height + Math.abs(offset)) / Math.abs(acceleration));
        started -= (int) ((total - timeLeft) * 1000);
        position = from = edge;
        initialVelocity = (int) (-acceleration * total);
        overshoot();
      } else {
        // An inward fling may travel far enough to cross back on its own.
        double drag = ScrollPhysics.drag(Math.abs(velocity), resistance);
        if (ScrollPhysics.distance(drag, resistance) > Math.abs(offset))
          fling(started, at, velocity, Math.min(at, min), Math.max(at, max), over, resistance);
        else rebound(at, edge);
      }
    }
    private void overshoot() {
      phase = Phase.OVERSHOOT;
      float square = (float) initialVelocity * initialVelocity;
      float travel = square / (2 * Math.abs(acceleration));
      if (travel > over) {
        acceleration = -Math.signum(initialVelocity) * square / (2f * over);
        travel = over;
      }
      over = (int) travel;
      to = from + (initialVelocity > 0 ? over : -over);
      duration = -(int) (1000f * initialVelocity / acceleration);
    }

    // Advance at most one phase per frame. Retain the unused time when
    // starting the next phase so delayed frames don't prolong a fling.
    void advance(long now) {
      if (sample(now - started)) return;
      if (phase == Phase.FLING && duration < freeDuration) {
        started += duration;
        from = position = to;
        initialVelocity = (int) speed;
        acceleration = brake(initialVelocity);
        overshoot();
      } else if (phase == Phase.OVERSHOOT) {
        started += duration;
        rebound(to, from);
      } else {
        finish();
        return;
      }
      sample(now - started);
    }
    private boolean sample(long elapsed) {
      if (elapsed == 0) return duration > 0;
      if (elapsed > duration) return false;
      float travel;
      switch (phase) {
        case FLING -> {
          float t = (float) elapsed / freeDuration;
          int i = Spline.segment(t);
          travel = Spline.position(t, i) * freeDistance;
          speed = Spline.slope(i) * freeDistance / freeDuration * 1000;
        }
        case OVERSHOOT -> {
          float t = elapsed / 1000f;
          speed = initialVelocity + acceleration * t;
          travel = initialVelocity * t + acceleration * t * t / 2;
        }
        case RETURN -> {
          float t = (float) elapsed / duration, square = t * t;
          float span = Math.signum(initialVelocity) * over;
          travel = span * (3 * square - 2 * t * square);
          speed = span * 6 * (square - t);
        }
        default -> throw new AssertionError(phase);
      }
      position = from + (int) Math.round((double) travel);
      return true;
    }
  }
}
