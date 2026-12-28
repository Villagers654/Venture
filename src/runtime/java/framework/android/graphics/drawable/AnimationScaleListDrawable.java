package android.graphics.drawable;

import android.animation.ValueAnimator;

/** Framework progress artwork pairs a still image with an animatable one. */
final class AnimationScaleListDrawable extends DrawableContainer implements Animatable {
  private int still = -1, moving = -1;

  @Override void inflateItems(DrawableAttrs a, DrawableInflater inflater) {
    super.inflateItems(a, inflater);
    selectArtwork();
  }

  private void selectArtwork() {
    for (int i = 0; i < childCount(); ++i) {
      if (childAt(i) instanceof Animatable) moving = i;
      else still = i;
    }
    choose();
  }

  private boolean choose() {
    int index = ValueAnimator.areAnimatorsEnabled() ? moving : still;
    if (index == -1) index = still;
    if (index == selectedIndex()) return false;
    stop();
    return selectDrawable(index);
  }

  @Override protected boolean onStateChange(int[] value) {
    boolean changed = choose();
    return super.onStateChange(value) || changed;
  }
  @Override public void start() {
    choose();
    if (getCurrent() instanceof Animatable animation && !animation.isRunning()) animation.start();
  }
  @Override public void stop() {
    if (getCurrent() instanceof Animatable animation) animation.stop();
  }
  @Override public boolean isRunning() {
    return getCurrent() instanceof Animatable animation && animation.isRunning();
  }
  @Override DrawableContainer copy() {
    var d = new AnimationScaleListDrawable();
    d.reserve(childCount());
    for (int i = 0; i < childCount(); ++i) d.add(copyChild(i));
    d.selectArtwork();
    return d;
  }
}
