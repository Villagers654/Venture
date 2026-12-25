package android.text;
import java.util.*;

public class SpannableStringBuilder implements Editable {
  private static final TextWatcher[] NO_WATCHERS = new TextWatcher[0];
  private final StringBuilder text = new StringBuilder();
  // Start tracking only if a view actually asks for a line count.
  private int lineFeeds = -1;
  private final List<Span> spans = new ArrayList<>();
  private InputFilter[] filters = {};
  private static class Span {
    Object value;
    int start, end, flags;
    Span(Object v, int s, int e, int f) {
      value = v;
      start = s;
      end = e;
      flags = f;
    }
    boolean matches(int from, int to, Class<?> type) {
      return start <= to && end >= from && type.isInstance(value);
    }
  }
  public SpannableStringBuilder() {}
  public SpannableStringBuilder(CharSequence source) {
    text.append(source);
  }
  public int length() {
    return text.length();
  }
  public char charAt(int i) {
    return text.charAt(i);
  }
  public CharSequence subSequence(int start, int end) {
    return text.substring(start, end);
  }
  public String toString() {
    return text.toString();
  }
  private static int countLineFeeds(CharSequence s, int start, int end) {
    int count = 0;
    for (int i = start; i < end; ++i) if (s.charAt(i) == '\n') ++count;
    return count;
  }
  /** Venture counts explicit lines only, including a trailing empty line. */
  public static int ventureLineCount(Editable value) {
    if (value.length() == 0) return 0;
    // A custom Editable can change its displayed text independently of replace().
    if (value.getClass() != SpannableStringBuilder.class) return value.toString().split("\n", -1).length;
    var buffer = (SpannableStringBuilder) value;
    if (buffer.lineFeeds < 0) {
      int count = 0;
      for (int at = buffer.text.indexOf("\n"); at >= 0; at = buffer.text.indexOf("\n", at + 1)) ++count;
      buffer.lineFeeds = count;
    }
    return buffer.lineFeeds + 1;
  }
  public Editable replace(int start, int end, CharSequence source, int from, int to) {
    Objects.checkFromToIndex(start, end, length());
    Objects.checkFromToIndex(from, to, source.length());
    CharSequence input = source.subSequence(from, to);
    for (InputFilter filter : filters) {
      CharSequence result = filter.filter(input, 0, input.length(), this, start, end);
      if (result != null)
        input = result;
    }
    int delta = input.length() - (end - start);
    // AOSP SpannableStringBuilder: watcher spans observe the old text first,
    // then the updated text and adjusted spans; afterTextChanged may edit again.
    TextWatcher[] watchers = getSpans(start, end, TextWatcher.class);
    int added = input.length(), removed = end - start;
    for (TextWatcher watcher : watchers) watcher.beforeTextChanged(this, start, removed, added);
    String replacement = input.toString();
    if (lineFeeds < 0) text.replace(start, end, replacement);
    else replaceCounted(start, end, replacement);
    for (Span s : spans) {
      s.start = adjust(s.start, start, end, delta, (s.flags >> 4) & 0xf);
      s.end = adjust(s.end, start, end, delta, s.flags & 0xf);
    }
    for (TextWatcher watcher : watchers) watcher.onTextChanged(this, start, removed, added);
    for (TextWatcher watcher : watchers) watcher.afterTextChanged(this);
    return this;
  }
  private void replaceCounted(int start, int end, String replacement) {
    // Read after filters and beforeTextChanged. A nested edit can change the length.
    int next = -1;
    if (start != 0 || end < text.length()) {
      next = lineFeeds + countLineFeeds(replacement, 0, replacement.length())
          - countLineFeeds(text, start, Math.min(end, text.length()));
    }
    text.replace(start, end, replacement);
    lineFeeds = next;
  }
  private static int adjust(int p, int start, int end, int delta, int kind) {
    if (p < start) return p;
    if (p > end) return p + delta;
    if (start != end && p == end) return p + delta;
    return kind == 2 ? end + delta : start;
  }
  public Editable replace(int start, int end, CharSequence s) {
    return replace(start, end, s, 0, s.length());
  }
  public Editable insert(int where, CharSequence s) {
    return replace(where, where, s);
  }
  public Editable delete(int start, int end) {
    return replace(start, end, "");
  }
  public Editable append(CharSequence s) {
    return replace(length(), length(), String.valueOf(s));
  }
  public Editable append(CharSequence s, int start, int end) {
    return replace(length(), length(), s, start, end);
  }
  public Editable append(char c) {
    return append(String.valueOf(c));
  }
  public void clear() {
    replace(0, length(), "");
  }
  public void clearSpans() {
    spans.clear();
  }
  public void setFilters(InputFilter[] f) {
    filters = f.clone();
  }
  public InputFilter[] getFilters() {
    return filters.clone();
  }
  public void setSpan(Object what, int start, int end, int flags) {
    Objects.checkFromToIndex(start, end, length());
    removeSpan(what);
    spans.add(new Span(what, start, end, flags));
  }
  public void removeSpan(Object what) {
    spans.removeIf(s -> s.value == what);
  }
  @SuppressWarnings("unchecked")
  public <T> T[] getSpans(int start, int end, Class<T> type) {
    // Every edit snapshots the matching watchers before invoking any of them.
    // Avoid a stream and its intermediate storage for this small, frequent query.
    int count = 0;
    for (Span span : spans) if (span.matches(start, end, type)) ++count;
    if (count == 0 && type == TextWatcher.class) return (T[]) NO_WATCHERS;
    T[] result = (T[]) java.lang.reflect.Array.newInstance(type, count);
    int index = 0;
    if (count != 0)
      for (Span span : spans)
        if (span.matches(start, end, type)) result[index++] = type.cast(span.value);
    return result;
  }
  private Span span(Object value) {
    return spans.stream().filter(s -> s.value == value).findFirst().orElse(null);
  }
  public int getSpanStart(Object value) {
    Span s = span(value);
    return s == null ? -1 : s.start;
  }
  public int getSpanEnd(Object value) {
    Span s = span(value);
    return s == null ? -1 : s.end;
  }
  public int getSpanFlags(Object value) {
    Span s = span(value);
    return s == null ? 0 : s.flags;
  }
  public int nextSpanTransition(int start, int limit, Class type) {
    for (Span s : spans)
      if (type == null || type.isInstance(s.value)) {
        if (s.start > start)
          limit = Math.min(limit, s.start);
        if (s.end > start)
          limit = Math.min(limit, s.end);
      }
    return limit;
  }
}
