package android.graphics.drawable;

import android.util.StateSet;
import java.util.ArrayList;

public class StateListDrawable extends DrawableContainer {
  private final ArrayList<int[]> specs = new ArrayList<>();

  public StateListDrawable() {}
  public void addState(int[] spec, Drawable drawable) {
    if (drawable == null) return;
    append(spec, drawable);
    onStateChange(getState());
  }
  void append(int[] spec, Drawable d) {
    add(d);
    specs.add(spec);
  }
  public int getStateCount() { return specs.size(); }
  public int[] getStateSet(int index) { return specs.get(index); }
  public Drawable getStateDrawable(int index) { return childAt(index); }
  public int findStateDrawableIndex(int[] state) {
    for (int i = 0; i < specs.size(); ++i) {
      // Transitions share the child table but have no selectable state.
      int[] spec = specs.get(i);
      if (spec != null && StateSet.stateSetMatches(spec, state)) return i;
    }
    return -1;
  }
  @Override public boolean hasFocusStateSpecified() {
    for (int[] spec : specs) {
      if (spec == null) continue;
      for (int entry : spec) {
        if (entry == 0) break;
        if (Math.abs(entry) == android.R.attr.state_focused) return true;
      }
    }
    return false;
  }
  @Override public boolean isStateful() { return true; }
  @Override protected boolean onStateChange(int[] state) {
    boolean changed = super.onStateChange(state);
    int index = findStateDrawableIndex(state);
    if (index < 0) index = findStateDrawableIndex(StateSet.WILD_CARD);
    return selectDrawable(index) || changed;
  }
  @Override DrawableContainer copy() {
    StateListDrawable copy = new StateListDrawable();
    copy.reserve(specs.size());
    copy.specs.ensureCapacity(specs.size());
    for (int i = 0; i < specs.size(); ++i) {
      int[] spec = specs.get(i);
      copy.append(spec == null ? null : spec.clone(), copyChild(i));
    }
    copy.onStateChange(copy.getState());
    return copy;
  }
}
