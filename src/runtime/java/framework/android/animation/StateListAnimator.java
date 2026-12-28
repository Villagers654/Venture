package android.animation;

import android.util.StateSet;
import android.view.View;
import java.lang.ref.WeakReference;
import java.util.ArrayList;

/** The first matching item owns the animation until the view's state changes. */
public class StateListAnimator implements Cloneable {
  private record Item(int[] spec, Animator animator) {}
  private ArrayList<Item> items = new ArrayList<>();
  private WeakReference<View> target;
  private Item selected;
  private Animator running;
  private int change;
  private AnimatorListenerAdapter listener = new EndListener();

  private final class EndListener extends AnimatorListenerAdapter {
    @Override public void onAnimationEnd(Animator animation) {
      if (animation.isStarted()) return;
      if (running == animation) running = null;
      animation.setTarget(null);
    }
  }

  public StateListAnimator() {}
  public void addState(int[] specs, Animator animator) {
    items.add(new Item(specs, animator));
    animator.addListener(listener);
  }
  /** @hide View attaches the selector when it becomes the animation target. */
  public void setTarget(View view) {
    if (target != null && view == target.get() && view != null) return;
    Animator old = running;
    ++change;
    running = null;
    selected = null;
    target = view == null ? null : new WeakReference<>(view);
    if (old != null) old.cancel();
  }
  /** @hide Called from View.drawableStateChanged(). */
  public void setState(int[] state) {
    Item match = null;
    for (Item item : items) {
      if (StateSet.stateSetMatches(item.spec, state)) {
        match = item;
        break;
      }
    }
    if (match == selected) return;
    // Publish the transition before notifying listeners. A listener can
    // immediately change the view state, replace its selector or detach it.
    int current = ++change;
    Animator old = running;
    running = null;
    selected = match;
    if (old != null) old.cancel();
    if (current != change || match == null) return;
    View view = target == null ? null : target.get();
    if (view == null) return;
    Animator next = match.animator;
    next.setTarget(view);
    if (current != change) return;
    running = next;
    next.start();
  }
  public void jumpToCurrentState() {
    if (running != null) running.end();
  }
  @Override public StateListAnimator clone() {
    try {
      var copy = (StateListAnimator) super.clone();
      copy.items = new ArrayList<>(items.size());
      copy.listener = copy.new EndListener();
      copy.target = null;
      copy.selected = null;
      copy.running = null;
      for (Item item : items) {
        Animator child = item.animator.clone();
        child.removeListener(listener);
        child.setTarget(null);
        copy.addState(item.spec, child);
      }
      return copy;
    } catch (CloneNotSupportedException e) { throw new AssertionError(e); }
  }
}
