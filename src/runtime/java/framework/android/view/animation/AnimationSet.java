package android.view.animation;

import android.content.Context;
import android.util.AttributeSet;

import java.util.ArrayList;
import java.util.List;

public class AnimationSet extends Animation {
  private final List<Animation> children = new ArrayList<>();
  private final Transformation childFrame = new Transformation();
  private final boolean share;
  private boolean durationSet, beforeSet, afterSet, modeSet;

  public AnimationSet(Context context, AttributeSet attrs) {
    super(context, attrs);
    share = attrs.getAttributeBooleanValue(null, "shareInterpolator", true);
    durationSet = attrs.getAttributeValue(null, "duration") != null;
    beforeSet = attrs.getAttributeValue(null, "fillBefore") != null;
    afterSet = attrs.getAttributeValue(null, "fillAfter") != null;
    modeSet = attrs.getAttributeValue(null, "repeatMode") != null;
  }
  public AnimationSet(boolean shareInterpolator) { share = shareInterpolator; }
  public void addAnimation(Animation animation) { children.add(animation); }
  public List<Animation> getAnimations() { return children; }
  @Override public void setDuration(long ms) {
    super.setDuration(ms);
    durationSet = true;
  }
  @Override public long getDuration() {
    if (durationSet) return super.getDuration();
    long max = 0;
    for (Animation child : children) max = Math.max(max, child.getDuration());
    return max;
  }
  @Override public long computeDurationHint() {
    long max = 0;
    for (Animation child : children) max = Math.max(max, child.computeDurationHint());
    return getStartOffset() + max;
  }
  @Override public void setFillBefore(boolean fill) {
    super.setFillBefore(fill);
    beforeSet = true;
  }
  @Override public void setFillAfter(boolean fill) {
    super.setFillAfter(fill);
    afterSet = true;
  }
  @Override public void setRepeatMode(int mode) {
    super.setRepeatMode(mode);
    modeSet = true;
  }
  @Override public void setStartTime(long time) {
    super.setStartTime(time);
    for (Animation child : children) child.setStartTime(time);
  }
  @Override public void initialize(int w, int h, int pw, int ph) {
    super.initialize(w, h, pw, ph);
    for (Animation child : children) {
      if (durationSet) child.setDuration(getDuration());
      if (beforeSet) child.setFillBefore(getFillBefore());
      if (afterSet) child.setFillAfter(getFillAfter());
      if (modeSet) child.setRepeatMode(getRepeatMode());
      if (share) child.setInterpolator(getInterpolator());
      child.initialize(w, h, pw, ph);
    }
  }
  @Override public void cancel() {
    super.cancel();
    for (Animation child : children) child.cancel();
  }
  @Override public boolean getTransformation(long now, Transformation out) {
    if (isCanceled()) return false;
    if (getStartTime() == START_ON_FIRST_FRAME) setStartTime(now);
    out.clear();
    boolean more = false;
    // Apply the set offset once, without accumulating it on reused children.
    for (int i = children.size() - 1; i >= 0; i--) {
      Animation child = children.get(i);
      childFrame.clear();
      more |= child.getTransformation(now - getStartOffset(), childFrame, getScaleFactor());
      out.compose(childFrame);
      if (child.hasStarted()) begin();
      if (isCanceled()) return false;
    }
    if (!more) finish();
    return more;
  }
}
