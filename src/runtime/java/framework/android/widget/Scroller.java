package android.widget;

import android.content.Context;
import android.view.ViewConfiguration;
import android.view.animation.Interpolator;
import android.widget.ScrollPhysics.Spline;

import static android.view.animation.AnimationUtils.currentAnimationTimeMillis;

/** Scroller follows one distance along the line between the endpoints.
 * OverScroller instead decelerates and handles bounds on each axis. */
public class Scroller {
  private final Interpolator interpolator;
  private final boolean flywheel;
  private final float gravity;
  private float deceleration, resistance;
  private boolean finished = true, flinging;
  private long started;
  private int duration, distance;
  private float inverseDuration, initialSpeed, speed;
  private int x, y, fromX, fromY, toX, toY, minX, maxX, minY, maxY;

  public Scroller(Context context) { this(context, null); }
  public Scroller(Context context, Interpolator interpolator) {
    this(context, interpolator, ScrollPhysics.target(context) >= 11);
  }
  public Scroller(Context context, Interpolator interpolator, boolean flywheel) {
    this.interpolator = interpolator == null ? ScrollPhysics.DEFAULT : interpolator;
    this.flywheel = flywheel;
    gravity = ScrollPhysics.gravity(context);
    setFriction(ViewConfiguration.getScrollFriction());
  }
  public final void setFriction(float friction) {
    deceleration = gravity * friction;
    resistance = (gravity * 0.84f) * friction;
  }
  public final boolean isFinished() { return finished; }
  public final void forceFinished(boolean value) { finished = value; }
  public final int getStartX() { return fromX; }
  public final int getStartY() { return fromY; }
  public final int getFinalX() { return toX; }
  public final int getFinalY() { return toY; }
  public final int getCurrX() { return x; }
  public final int getCurrY() { return y; }
  public final int getDuration() { return duration; }
  public int timePassed() { return (int) (currentAnimationTimeMillis() - started); }
  public float getCurrVelocity() {
    return flinging ? speed : initialSpeed - deceleration * timePassed() / 2000f;
  }
  public void setFinalX(int value) { toX = value; finished = false; }
  public void setFinalY(int value) { toY = value; finished = false; }
  public void extendDuration(int extend) {
    duration = timePassed() + extend;
    inverseDuration = 1f / duration;
    finished = false;
  }
  public void abortAnimation() {
    x = toX;
    y = toY;
    finished = true;
  }
  public void startScroll(int startX, int startY, int dx, int dy) {
    startScroll(startX, startY, dx, dy, ScrollPhysics.DEFAULT_DURATION);
  }
  public void startScroll(int startX, int startY, int dx, int dy, int duration) {
    // Unlike OverScroller, the old current position remains observable
    // until computeScrollOffset supplies the first frame.
    flinging = finished = false;
    started = currentAnimationTimeMillis();
    this.duration = duration;
    inverseDuration = 1f / duration;
    fromX = startX;
    fromY = startY;
    toX = startX + dx;
    toY = startY + dy;
  }
  public void fling(int startX, int startY, int velocityX, int velocityY,
      int minX, int maxX, int minY, int maxY) {
    if (flywheel && !finished) {
      float dx = toX - fromX, dy = toY - fromY;
      float total = ScrollPhysics.magnitude(dx, dy), current = getCurrVelocity();
      float vx = total == 0 ? 0 : dx / total * current;
      float vy = total == 0 ? 0 : dy / total * current;
      if (Math.signum(vx) == Math.signum(velocityX) && Math.signum(vy) == Math.signum(velocityY)) {
        velocityX += vx;
        velocityY += vy;
      }
    }
    flinging = true;
    finished = false;
    initialSpeed = ScrollPhysics.magnitude(velocityX, velocityY);
    started = currentAnimationTimeMillis();
    fromX = startX;
    fromY = startY;
    this.minX = minX;
    this.maxX = maxX;
    this.minY = minY;
    this.maxY = maxY;
    if (initialSpeed == 0) {
      duration = distance = 0;
      toX = limit(startX, minX, maxX);
      toY = limit(startY, minY, maxY);
      return;
    }
    double drag = ScrollPhysics.drag(initialSpeed, resistance);
    duration = ScrollPhysics.duration(drag);
    double travel = ScrollPhysics.distance(drag, resistance);
    distance = (int) travel;
    toX = limit(startX + (int) Math.round(travel * (velocityX / initialSpeed)), minX, maxX);
    toY = limit(startY + (int) Math.round(travel * (velocityY / initialSpeed)), minY, maxY);
  }
  private static int limit(int value, int min, int max) {
    return Math.max(min, Math.min(max, value));
  }
  public boolean computeScrollOffset() {
    if (finished) return false;
    int elapsed = (int) (currentAnimationTimeMillis() - started);
    if (elapsed >= duration) {
      x = toX;
      y = toY;
      finished = true;
    } else if (flinging) {
      float t = (float) elapsed / duration;
      int i = Spline.segment(t);
      speed = Spline.slope(i) * distance / duration * 1000;
      float progress = Spline.position(t, i);
      x = limit(fromX + Math.round(progress * (toX - fromX)), minX, maxX);
      y = limit(fromY + Math.round(progress * (toY - fromY)), minY, maxY);
      finished = x == toX && y == toY;
    } else {
      float progress = interpolator.getInterpolation(elapsed * inverseDuration);
      x = fromX + Math.round(progress * (toX - fromX));
      y = fromY + Math.round(progress * (toY - fromY));
    }
    return true;
  }
}
