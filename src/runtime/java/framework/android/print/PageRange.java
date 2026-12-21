package android.print;

/** AOSP android.print.PageRange: an inclusive range of zero-based page indices. */
public final class PageRange {
  public static final PageRange ALL_PAGES = new PageRange(0, Integer.MAX_VALUE);
  private final int start, end;
  public PageRange(int start, int end) {
    if (start < 0) throw new IllegalArgumentException("start cannot be less than zero.");
    if (end < 0) throw new IllegalArgumentException("end cannot be less than zero.");
    if (start > end) throw new IllegalArgumentException("start must be lesser than end.");
    this.start = start;
    this.end = end;
  }
  public int getStart() { return start; }
  public int getEnd() { return end; }
  @Override public boolean equals(Object o) {
    return o instanceof PageRange other && other.start == start && other.end == end;
  }
  @Override public int hashCode() { return 31 * (31 + end) + start; }
  @Override public String toString() {
    return start == 0 && end == Integer.MAX_VALUE ? "PageRange[<all pages>]" : "PageRange[" + start + " - " + end + "]";
  }
}
