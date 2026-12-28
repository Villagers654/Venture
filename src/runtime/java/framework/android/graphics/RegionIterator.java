package android.graphics;

import java.util.Objects;

// Snapshot the run list so editing the source cannot invalidate an iterator.
public class RegionIterator {
  private final int[] spans;
  private int index;

  public RegionIterator(Region region) {
    spans = region.rectangles();
  }
  public final boolean next(Rect out) {
    Objects.requireNonNull(out);
    if (index == spans.length) return false;
    out.set(spans[index], spans[index + 1], spans[index + 2], spans[index + 3]);
    index += 4;
    return true;
  }
}
