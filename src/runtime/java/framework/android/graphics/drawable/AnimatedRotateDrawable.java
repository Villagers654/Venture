package android.graphics.drawable;

import android.graphics.Canvas;
import android.graphics.Rect;
import android.os.SystemClock;

/** Frame-based rotation used by animated-rotate resources. */
public class AnimatedRotateDrawable extends DrawableWrapper implements Animatable, Runnable {
  private int count = 12, frame, duration = 150;
  private boolean relativeX, relativeY, requested, scheduled;
  private float pivotX, pivotY;

  public AnimatedRotateDrawable() { super(null); }
  public void setFramesCount(int frames) {
    count = Math.max(1, frames);
    frame %= count;
    if (scheduled && count == 1) unscheduleSelf(this);
    scheduleFrame();
    invalidateSelf();
  }
  public void setFramesDuration(int ms) { duration = Math.max(1, ms); }
  void setPivot(float x, float y, boolean relativeX, boolean relativeY) {
    pivotX = x;
    pivotY = y;
    this.relativeX = relativeX;
    this.relativeY = relativeY;
  }
  @Override public void draw(Canvas canvas) {
    Drawable child = getDrawable();
    if (child == null) return;
    Rect b = child.getBounds();
    float x = b.left + (relativeX ? b.width() * pivotX : pivotX);
    float y = b.top + (relativeY ? b.height() * pivotY : pivotY);
    int save = canvas.save();
    try {
      canvas.rotate(360f * frame / count, x, y);
      child.draw(canvas);
    } finally {
      canvas.restoreToCount(save);
    }
  }

  private void scheduleFrame() {
    if (scheduled || !requested || !isVisible() || count == 1) return;
    scheduled = true;
    scheduleSelf(this, SystemClock.uptimeMillis() + duration);
  }
  @Override public void run() {
    if (!scheduled) return;
    scheduled = false;
    if (!requested || !isVisible()) return;
    frame = (frame + 1) % count;
    invalidateSelf();
    scheduleFrame();
  }
  @Override public boolean setVisible(boolean visible, boolean restart) {
    boolean changed = super.setVisible(visible, restart);
    if (!visible || restart || changed) {
      if (scheduled) unscheduleSelf(this);
      if (visible) {
        frame = 0;
        invalidateSelf();
        scheduleFrame();
      }
    }
    return changed;
  }
  @Override public void start() { requested = true; scheduleFrame(); }
  @Override public void stop() {
    requested = false;
    if (scheduled) unscheduleSelf(this);
  }
  @Override public boolean isRunning() { return requested && isVisible(); }
  @Override public void unscheduleSelf(Runnable task) {
    if (task == this) scheduled = false;
    super.unscheduleSelf(task);
  }
  @Override public ConstantState getConstantState() {
    ConstantState child = getDrawable() == null ? null : getDrawable().getConstantState();
    if (child == null) return null;
    int n = count, ms = duration;
    float x = pivotX, y = pivotY;
    boolean rx = relativeX, ry = relativeY;
    return snapshot(() -> {
      AnimatedRotateDrawable d = new AnimatedRotateDrawable();
      d.setDrawable(child.newDrawable());
      d.setFramesCount(n);
      d.setFramesDuration(ms);
      d.setPivot(x, y, rx, ry);
      return d;
    });
  }
}
