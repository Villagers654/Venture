package android.graphics.drawable;

import android.os.SystemClock;
import java.util.Arrays;
import java.util.Objects;

public class AnimationDrawable extends DrawableContainer implements Animatable, Runnable {
  private int[] durations = new int[8];
  private int frame;
  // Hiding a drawable suspends a requested animation. Stopping it cancels
  // that request. At most one callback for the next frame may be pending.
  private boolean oneShot, requested, scheduled;

  public AnimationDrawable() {}
  public void addFrame(Drawable drawable, int duration) {
    int index = add(drawable);
    if (index >= durations.length) durations = Arrays.copyOf(durations, index + (index >> 1));
    durations[index] = duration;
    if (index == 0) selectDrawable(0);
    if (requested && !scheduled && isVisible()) advanceTo(frame);
  }
  public int getNumberOfFrames() { return childCount(); }
  public Drawable getFrame(int index) { return childAt(index); }
  public int getDuration(int index) { return durations[Objects.checkIndex(index, childCount())]; }
  public boolean isOneShot() { return oneShot; }
  public void setOneShot(boolean value) { oneShot = value; }

  private void advanceTo(int index) {
    if (childCount() == 0) return;
    frame = index;
    selectDrawable(index);
    if (oneShot && frame == childCount() - 1) requested = false;
    if (requested && !scheduled && isVisible() && childCount() > 1) {
      scheduled = true;
      scheduleSelf(this, SystemClock.uptimeMillis() + Math.max(1, durations[frame]));
    }
  }
  @Override public void run() {
    if (!scheduled) return;
    scheduled = false;
    if (requested && isVisible()) advanceTo((frame + 1) % childCount());
  }
  @Override public void unscheduleSelf(Runnable r) {
    if (r == this) scheduled = false;
    super.unscheduleSelf(r);
  }
  @Override public void start() {
    if (isRunning()) return;
    requested = true;
    if (isVisible()) advanceTo(0);
  }
  @Override public void stop() {
    requested = false;
    if (scheduled) unscheduleSelf(this);
  }
  @Override public boolean isRunning() {
    return requested && isVisible() && (scheduled || childCount() == 1 && !oneShot);
  }
  @Override public boolean setVisible(boolean visible, boolean restart) {
    boolean changed = super.setVisible(visible, restart);
    if (!visible || restart || changed) {
      if (scheduled) unscheduleSelf(this);
      if (visible) advanceTo(restart || !oneShot ? 0 : frame);
    }
    return changed;
  }
  @Override DrawableContainer copy() {
    AnimationDrawable copy = new AnimationDrawable();
    copy.reserve(childCount());
    copy.setOneShot(oneShot);
    copy.durations = durations.clone();
    for (int i = 0; i < childCount(); ++i) copy.add(copyChild(i));
    if (childCount() > 0) copy.selectDrawable(0);
    return copy;
  }
}
