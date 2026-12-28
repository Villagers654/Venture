package android.text;

import java.util.ArrayList;
import java.util.Objects;

public class SpannableStringBuilder implements Editable {
  private static final InputFilter[] EMPTY = {};
  private final StringBuilder text;
  private final SpanTable spans = new SpanTable();
  private InputFilter[] filters = EMPTY;
  private int watcherDepth;
  private int lineFeeds = -1;
  private long revision;

  public SpannableStringBuilder() { text = new StringBuilder(); }
  public SpannableStringBuilder(CharSequence source) { this(source, 0, source.length()); }
  public SpannableStringBuilder(CharSequence source, int start, int end) {
    Objects.checkFromToIndex(start, end, source.length());
    if (source instanceof String s && start == 0 && end == s.length()) text = new StringBuilder(s);
    else text = new StringBuilder(Math.max(16, end - start)).append(source, start, end);
    if (source instanceof Spanned rich) spans.copy(this, rich, start, end, 0, true);
  }
  public static SpannableStringBuilder valueOf(CharSequence source) {
    return source instanceof SpannableStringBuilder builder ? builder : new SpannableStringBuilder(source);
  }
  public int length() { return text.length(); }
  public char charAt(int index) { return text.charAt(index); }
  public void getChars(int start, int end, char[] dest, int offset) { text.getChars(start, end, dest, offset); }
  String substring(int start, int end) { return text.substring(start, end); }
  public CharSequence subSequence(int start, int end) { return new SpannableStringBuilder(this, start, end); }
  @Override public String toString() { return text.toString(); }
  @Override public boolean equals(Object other) { return SpannableStringInternal.same(this, other); }
  @Override public int hashCode() { return SpannableStringInternal.hash(this); }

  private static int countLineFeeds(CharSequence s, int start, int end) {
    int count = 0;
    for (int i = start; i < end; ++i) if (s.charAt(i) == '\n') ++count;
    return count;
  }
  /** @hide Read the earlier selection edge for the IME, including reversed selections. */
  public static int ventureSelectionMin(Editable text) {
    if (text.getClass() == SpannableStringBuilder.class) {
      return ((SpannableStringBuilder) text).spans.selectionMin();
    }
    return Math.min(text.getSpanStart(Selection.SELECTION_START), text.getSpanStart(Selection.SELECTION_END));
  }

  /** A custom editable can change its contents without using replace(). */
  public static long ventureTextRevision(Editable value) {
    return value.getClass() == SpannableStringBuilder.class ? ((SpannableStringBuilder) value).revision : -1;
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

  private void changeText(int start, int end, String replacement) {
    if (lineFeeds < 0) text.replace(start, end, replacement);
    else replaceCounted(start, end, replacement);
    ++revision;
  }

  /** @hide Avoid a full span snapshot for plain IME composition. */
  public static boolean ventureClearComposingSpans(Spannable value, Object marker) {
    if (value.getClass() != SpannableStringBuilder.class) return false;
    SpanTable table = ((SpannableStringBuilder) value).spans;
    // The public callbacks can modify the table, and their order matters.
    if (table.observed()) return false;
    for (int i = table.size() - 1; i >= 0; --i) {
      SpanTable.Entry entry = table.at(i);
      if (entry.value == marker || (entry.flags & Spanned.SPAN_COMPOSING) != 0) table.removeAt(i);
    }
    return true;
  }

  public int getTextWatcherDepth() { return watcherDepth; }

  public SpannableStringBuilder replace(int start, int end, CharSequence source, int from, int to) {
    Objects.checkFromToIndex(start, end, length());
    Objects.checkFromToIndex(from, to, source.length());
    for (InputFilter filter : filters) {
      CharSequence result = filter.filter(source, from, to, this, start, end);
      if (result != null) {
        source = result;
        from = 0;
        to = result.length();
      }
    }
    if (source == this) {
      source = subSequence(from, to);
      from = 0;
      to = source.length();
    }
    int added = to - from, removed = end - start;
    if (added == 0 && removed == 0 && !(source instanceof Spanned)) return this;
    String replacement = from == 0 && to == source.length() ? source.toString() : TextUtils.substring(source, from, to);
    // Editing plain text can still move the selection or composing spans.
    // Skip the notification machinery when there is no one to notify.
    if (getClass() == SpannableStringBuilder.class && !(source instanceof Spanned) && !spans.hasWatchers()) {
      int oldLength = text.length();
      changeText(start, end, replacement);
      if (spans.size() != 0 && !moveCursor(end, start + replacement.length()))
        moveSpans(start, Math.min(end, oldLength), replacement.length(), oldLength, null);
      return this;
    }
    // Keep one snapshot for all three notifications. A callback can add or
    // remove watchers and afterTextChanged can start another edit.
    TextWatcher[] watchers = getSpans(start, end, TextWatcher.class);
    if (watchers.length > 0) {
      ++watcherDepth;
      try {
        for (TextWatcher watcher : watchers) watcher.beforeTextChanged(this, start, removed, added);
      } finally {
        --watcherDepth;
      }
    }
    int oldLength = text.length();
    int limit = Math.min(end, oldLength);
    changeText(start, end, replacement);
    var changes = spans.observed() ? new ArrayList<Change>() : null;
    if (spans.size() != 0) moveSpans(start, limit, replacement.length(), oldLength, changes);
    if (source instanceof Spanned rich) {
      int count = spans.size();
      spans.copy(this, rich, from, to, start, true);
      if (changes != null)
        for (int i = count; i < spans.size(); ++i) changes.add(new Change(spans.at(i), -1, -1));
    }
    if (watchers.length > 0) {
      ++watcherDepth;
      try {
        for (TextWatcher watcher : watchers) watcher.onTextChanged(this, start, removed, added);
        for (TextWatcher watcher : watchers) watcher.afterTextChanged(this);
      } finally {
        --watcherDepth;
      }
    }
    if (changes != null) for (Change change : changes) notifyChange(change);
    return this;
  }

  // Ordinary typing, composing and backspace move both point markers
  // from the old end of the replacement to its new end.
  private boolean moveCursor(int end, int next) {
    if (spans.size() != 2) return false;
    var a = spans.at(0);
    var b = spans.at(1);
    if (a.value != Selection.SELECTION_START || b.value != Selection.SELECTION_END
        || a.start != end || b.start != end || a.end != end || b.end != end
        || (a.flags & Spanned.SPAN_POINT_MARK_MASK) != Spanned.SPAN_POINT_POINT
        || (b.flags & Spanned.SPAN_POINT_MARK_MASK) != Spanned.SPAN_POINT_POINT) return false;
    a.start = a.end = b.start = b.end = next;
    return true;
  }

  private record Change(SpanTable.Entry entry, int start, int end, int nextStart, int nextEnd) {
    Change(SpanTable.Entry entry, int start, int end) {
      this(entry, start, end, entry.start, entry.end);
    }
  }
  private void notifyChange(Change change) {
    SpanTable.Entry entry = change.entry;
    Object value = entry.value;
    var current = spans.find(value);
    if (change.nextStart < 0) {
      if (current == null) spans.removed(this, value, change.start, change.end);
      return;
    }
    // A nested edit may already have removed, replaced or moved the
    // entry and delivered its own notification.
    if (current != entry || entry.start != change.nextStart || entry.end != change.nextEnd) return;
    if (change.start < 0) spans.added(this, value, entry.start, entry.end);
    else spans.changed(this, value, change.start, change.end, entry.start, entry.end);
  }
  private void moveSpans(int start, int end, int added, int oldLength, ArrayList<Change> changes) {
    for (int i = spans.size() - 1; i >= 0; --i) {
      SpanTable.Entry e = spans.at(i);
      if (e.end < start) continue;
      int a = e.start, b = e.end;
      // Exclusive endpoints cannot retain a span consumed by a deletion.
      // An exact nonempty replacement keeps the span over its new text.
      if ((e.flags & Spanned.SPAN_POINT_MARK_MASK) == Spanned.SPAN_EXCLUSIVE_EXCLUSIVE
          && a >= start && b <= end && (added == 0 || a > start || b < end)) {
        spans.removeAt(i);
        if (changes != null) changes.add(new Change(e, a, b, -1, -1));
        continue;
      } else {
        if (e.value == Selection.SELECTION_START || e.value == Selection.SELECTION_END) {
          // Keep a cursor inside a replacement at its proportional offset.
          if (a > start && a < end) {
            e.start = e.end = start + (int) ((long) (a - start) * added / (end - start));
          } else e.start = e.end = adjust(a, start, end, added, oldLength, 2);
        } else {
          e.start = adjust(a, start, end, added, oldLength, e.flags >> 4 & 15);
          e.end = adjust(b, start, end, added, oldLength, e.flags & 15);
        }
        if (e.start == a && e.end == b) continue;
      }
      if (changes != null) changes.add(new Change(e, a, b));
    }
  }
  private int adjust(int p, int start, int end, int added, int oldLength, int kind) {
    if (p < start) return p;
    int after = start + added;
    if (p > end) return p - end + after;
    if (kind == 3) {
      if (p == oldLength) return text.length();
      if (p == start) return start;
      int boundary = text.indexOf("\n", after);
      return boundary < 0 ? text.length() : boundary + 1;
    }
    if (start != end) {
      if (p == start) return start;
      if (p == end) return after;
    }
    return kind == 2 ? after : start;
  }

  public SpannableStringBuilder replace(int start, int end, CharSequence s) {
    return replace(start, end, s, 0, s.length());
  }
  public SpannableStringBuilder insert(int where, CharSequence s) { return replace(where, where, s); }
  public SpannableStringBuilder insert(int where, CharSequence s, int start, int end) {
    return replace(where, where, s, start, end);
  }
  public SpannableStringBuilder delete(int start, int end) { return replace(start, end, ""); }
  public SpannableStringBuilder append(CharSequence s) {
    return replace(length(), length(), s == null ? "null" : s);
  }
  public SpannableStringBuilder append(CharSequence s, int start, int end) {
    return replace(length(), length(), s == null ? "null" : s, start, end);
  }
  public SpannableStringBuilder append(CharSequence s, Object what, int flags) {
    int start = length();
    append(s);
    setSpan(what, start, length(), flags);
    return this;
  }
  public SpannableStringBuilder append(char c) {
    if (getClass() != SpannableStringBuilder.class || filters.length != 0 || spans.size() != 0)
      return append(String.valueOf(c));
    text.append(c);
    if (c == '\n' && lineFeeds >= 0) ++lineFeeds;
    ++revision;
    return this;
  }
  public void clear() { replace(0, length(), ""); }
  public void clearSpans() { spans.clear(this); }
  public void setFilters(InputFilter[] f) { filters = f.length == 0 ? EMPTY : f.clone(); }
  public InputFilter[] getFilters() { return filters.clone(); }
  public void setSpan(Object what, int start, int end, int flags) {
    spans.set(this, what, start, end, flags, true);
  }
  public void removeSpan(Object what) { spans.remove(this, what); }
  public int getSpanStart(Object value) { return spans.start(value); }
  public int getSpanEnd(Object value) { return spans.end(value); }
  public int getSpanFlags(Object value) { return spans.flags(value); }
  public <T> T[] getSpans(int start, int end, Class<T> type) { return spans.get(this, start, end, type); }
  public int nextSpanTransition(int start, int limit, Class type) { return spans.next(start, limit, type); }
}
