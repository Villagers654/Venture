package android.graphics.drawable;

import android.content.res.Resources;
import android.os.Looper;
import android.os.SystemClock;
import android.util.StateSet;
import java.util.ArrayList;

/** State list with transition drawables keyed by the IDs of two states. */
public class AnimatedStateListDrawable extends StateListDrawable {
  private record Link(int from, int to, int index, boolean reversible) {}
  private final ArrayList<Integer> ids = new ArrayList<>();
  private final ArrayList<Link> links = new ArrayList<>();
  private Link playing;
  private int from, to, changes, selecting;
  private boolean backwards;
  private Frames sequence;

  public AnimatedStateListDrawable() {}

  public void addState(int[] states, Drawable drawable, int id) {
    if (drawable == null) throw new IllegalArgumentException("Missing state drawable");
    append(states, drawable, id);
    onStateChange(getState());
  }
  @Override void append(int[] states, Drawable d) { append(states, d, 0); }
  void append(int[] states, Drawable drawable, int id) {
    super.append(states, drawable);
    ids.add(id);
  }
  public <T extends Drawable & Animatable> void addTransition(int fromId, int toId, T transition, boolean reversible) {
    if (transition == null) throw new IllegalArgumentException("Missing transition drawable");
    link(fromId, toId, transition, reversible);
  }
  private void link(int fromId, int toId, Drawable d, boolean reversible) {
    int index = childCount();
    append(null, d, 0);
    links.add(new Link(fromId, toId, index, reversible));
  }
  void inflateTransition(DrawableAttrs item, DrawableInflater inflater) {
    int source = item.id("fromId", -1), target = item.id("toId", -1);
    if (source == -1 || target == -1)
      throw new IllegalArgumentException("A transition requires fromId and toId");
    link(source, target, inflater.child(item), item.flag("reversible", false));
  }
  @Override void inflateItems(DrawableAttrs a, DrawableInflater inflater) {
    super.inflateItems(a, inflater);
    jumpToCurrentState();
  }

  private int id(int index) { return index >= 0 && index < ids.size() ? ids.get(index) : 0; }
  private Link find(int a, int b) {
    if (a == 0 || b == 0) return null;
    // Later definitions replace earlier ones, including a reverse mapping.
    for (int i = links.size() - 1; i >= 0; --i) {
      Link l = links.get(i);
      if (l.from == a && l.to == b || l.reversible && l.to == a && l.from == b) return l;
    }
    return null;
  }

  @Override protected boolean onStateChange(int[] state) {
    int target = findStateDrawableIndex(state);
    if (target < 0) target = findStateDrawableIndex(StateSet.WILD_CARD);
    int generation = ++changes;
    boolean changed = move(target, generation);
    if (changes != generation) return true;
    Drawable current = getCurrent();
    return current != null && current.setState(state) || changed;
  }
  private boolean move(int target, int generation) {
    int source = selectedIndex();
    if (playing != null) {
      if (target == to) return false;
      if (target == from && playing.reversible && canReverse()) {
        from = to;
        to = target;
        backwards = !backwards;
        if (sequence != null) playFrames(sequence.drawable, true);
        else {
          var vector = (AnimatedVectorDrawable) getCurrent();
          if (vector.isRunning() || backwards) vector.reverse();
          else vector.start();
        }
        return true;
      }
      // An interrupted transition departs from its intended destination.
      source = to;
      stopTransition();
      // Stopping an Animatable can synchronously change the selector again.
      if (generation != changes) return true;
    }
    if (target == source) return super.selectDrawable(target);
    Link edge = isVisible() ? find(id(source), id(target)) : null;
    if (edge == null) return super.selectDrawable(target);
    Drawable d = childAt(edge.index);
    boolean reverse = edge.from != id(source);
    if (!(d instanceof Animatable) || d instanceof AnimationDrawable f && f.getNumberOfFrames() == 0
        || d instanceof AnimatedVectorDrawable && Looper.myLooper() == null
        || reverse && !(d instanceof AnimationDrawable)
            && !(d instanceof AnimatedVectorDrawable v && v.canReverse()))
      return super.selectDrawable(target);

    // Hiding the old child and preparing the new one both invalidate.
    // A callback may jump or change state, so notify it once the transition
    // is installed and can be stopped, including its first scheduled frame.
    ++selecting;
    try {
      super.selectDrawable(edge.index);
      if (generation != changes || getCurrent() != d) return true;
      playing = edge;
      from = source;
      to = target;
      backwards = reverse;
      if (isVisible()) startTransition();
      else jumpToCurrentState();
      return true;
    } finally {
      if (--selecting == 0) invalidateSelf();
    }
  }
  @Override public void invalidateSelf() {
    if (selecting == 0) super.invalidateSelf();
  }
  private boolean canReverse() {
    return sequence != null || getCurrent() instanceof AnimatedVectorDrawable v && v.canReverse();
  }
  private void startTransition() {
    if (getCurrent() instanceof AnimationDrawable frames) playFrames(frames, false);
    else if (backwards) ((AnimatedVectorDrawable) getCurrent()).reverse();
    else ((Animatable) getCurrent()).start();
  }
  private void playFrames(AnimationDrawable frames, boolean reverse) {
    // Unscheduling cannot recall a callback that was already dequeued.
    // Give each direction and restart its own callback identity.
    Frames previous = sequence;
    Frames next = new Frames(frames);
    sequence = next;
    if (previous != null) previous.stop();
    else frames.stop();
    if (sequence != next) return;
    if (reverse) next.reverse(previous);
    else next.start();
  }
  private void stopTransition() {
    playing = null;
    Frames previous = sequence;
    sequence = null;
    if (previous != null) previous.stop();
    else ((Animatable) getCurrent()).stop();
  }
  @Override public boolean selectDrawable(int index) {
    if (index == selectedIndex()) return false;
    int generation = ++changes;
    if (playing != null) stopTransition();
    return generation != changes || super.selectDrawable(index);
  }
  @Override public void jumpToCurrentState() {
    if (playing != null) {
      int target = to, generation = ++changes;
      stopTransition();
      if (generation == changes) super.selectDrawable(target);
    }
    super.jumpToCurrentState();
  }
  @Override public boolean setVisible(boolean visible, boolean restart) {
    boolean changed = super.setVisible(visible, restart);
    if (playing != null) {
      if (!visible) jumpToCurrentState();
      else if (changed || restart) {
        int generation = changes;
        if (getCurrent() instanceof AnimatedVectorDrawable vector) vector.reset();
        if (changes == generation && playing != null) startTransition();
      }
    }
    return changed;
  }
  @Override public void applyTheme(Resources.Theme theme) {
    jumpToCurrentState();
    super.applyTheme(theme);
    onStateChange(getState());
  }

  // Drive frame lists once in the selected direction, even if the nested
  // animation normally loops. Reversal keeps the elapsed part of this frame.
  private final class Frames implements Runnable {
    final AnimationDrawable drawable;
    int index;
    long began;
    boolean pending;
    Frames(AnimationDrawable drawable) { this.drawable = drawable; }
    void start() {
      index = backwards ? drawable.getNumberOfFrames() - 1 : 0;
      show(0);
    }
    private void show(long elapsed) {
      began = SystemClock.uptimeMillis() - elapsed;
      drawable.selectDrawable(index);
      if (sequence != this) return;
      if (index == (backwards ? 0 : drawable.getNumberOfFrames() - 1)) return;
      pending = true;
      scheduleSelf(this, began + Math.max(1, drawable.getDuration(index)));
    }
    void reverse(Frames previous) {
      index = previous.index;
      long duration = Math.max(1, drawable.getDuration(index));
      long held = Math.min(Math.max(0, SystemClock.uptimeMillis() - previous.began), duration);
      show(duration - held);
    }
    @Override public void run() {
      if (!pending || sequence != this) return;
      pending = false;
      index += backwards ? -1 : 1;
      show(0);
    }
    void stop() {
      if (pending) {
        pending = false;
        unscheduleSelf(this);
      }
    }
  }

  @Override DrawableContainer copy() {
    var result = new AnimatedStateListDrawable();
    result.reserve(childCount());
    for (int i = 0; i < childCount(); ++i) {
      int[] spec = getStateSet(i);
      result.append(spec == null ? null : spec.clone(), copyChild(i), id(i));
    }
    result.links.addAll(links);
    result.onStateChange(result.getState());
    result.jumpToCurrentState();
    return result;
  }
}
