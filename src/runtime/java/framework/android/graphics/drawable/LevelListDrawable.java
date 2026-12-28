package android.graphics.drawable;

import java.util.Arrays;

public class LevelListDrawable extends DrawableContainer {
  // Closed intervals, in declaration order. Overlaps select the first match.
  private int[] limits = new int[16];

  public LevelListDrawable() {}
  public void addLevel(int low, int high, Drawable drawable) {
    if (drawable == null) return;
    append(low, high, drawable);
    onLevelChange(getLevel());
  }
  void append(int low, int high, Drawable drawable) {
    int offset = 2 * add(drawable);
    if (offset >= limits.length) limits = Arrays.copyOf(limits, offset * 2);
    limits[offset] = low;
    limits[offset + 1] = high;
  }
  @Override protected boolean onLevelChange(int level) {
    int selected = -1;
    int end = childCount() * 2;
    for (int i = 0; i < end; i += 2) {
      if (level >= limits[i] && level <= limits[i + 1]) {
        selected = i / 2;
        break;
      }
    }
    return selectDrawable(selected) || super.onLevelChange(level);
  }
  @Override DrawableContainer copy() {
    LevelListDrawable copy = new LevelListDrawable();
    copy.reserve(childCount());
    copy.limits = limits.clone();
    for (int i = 0; i < childCount(); ++i) copy.add(copyChild(i));
    copy.onLevelChange(copy.getLevel());
    return copy;
  }
}
