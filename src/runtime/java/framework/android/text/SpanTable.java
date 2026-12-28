package android.text;

import java.util.Arrays;
import java.util.Comparator;
import java.util.IdentityHashMap;
import java.util.Objects;
import static android.text.Spanned.*;

/** Spans are keyed by object identity. Keep the original insertion order
 * for ties, including when a span is moved or its priority changes. */
final class SpanTable {
  static final class Entry {
    final Object value;
    int start, end, flags;

    Entry(Object value, int start, int end, int flags) {
      this.value = value;
      this.start = start;
      this.end = end;
      this.flags = flags;
    }
    boolean matches(int lo, int hi, Class<?> type) {
      // Cursor queries and empty markers include the endpoints.
      return start <= hi && end >= lo && (start == end || lo == hi || start < hi && end > lo)
          && type.isInstance(value);
    }
  }

  private static final Entry[] NONE = {};
  private static final Object[] NO_SPANS = {};
  private static final TextWatcher[] NO_TEXT_WATCHERS = {};
  private static final SpanWatcher[] NO_SPAN_WATCHERS = {};
  private static final Comparator<Entry> PRIORITY =
      (a, b) -> (b.flags & SPAN_PRIORITY) - (a.flags & SPAN_PRIORITY);
  private Entry[] entries = NONE;
  private int count, spanWatchers, textWatchers;
  // A typical edit field has two selection markers. Reserve a map for
  // documents with enough annotations to make repeated scans expensive.
  private IdentityHashMap<Object, Entry> index;

  int size() { return count; }
  Entry at(int pos) { return entries[pos]; }
  boolean hasWatchers() { return (spanWatchers | textWatchers) != 0; }
  boolean observed() { return spanWatchers != 0; }
  Entry find(Object value) {
    if (index != null) return index.get(value);
    for (int i = 0; i < count; ++i) if (entries[i].value == value) return entries[i];
    return null;
  }

  // Either marker can come first in span order or text order.
  int selectionMin() {
    Object start = Selection.SELECTION_START, end = Selection.SELECTION_END;
    if (index != null) {
      Entry a = index.get(start), b = index.get(end);
      return a == null || b == null ? -1 : Math.min(a.start, b.start);
    }
    if (count < 2) return -1;
    // A plain editor installs its selection before any other spans.
    if (entries[0].value == start && entries[1].value == end)
      return Math.min(entries[0].start, entries[1].start);
    // Walk a short table once. Stop as soon as we have both markers.
    int first = -1;
    for (int i = 0; i < count; ++i) {
      Entry e = entries[i];
      if (e.value != start && e.value != end) continue;
      // Each of the two selection spans can occur at most once.
      if (first >= 0) return Math.min(first, e.start);
      first = e.start;
    }
    return -1;
  }

  int start(Object value) { Entry e = find(value); return e == null ? -1 : e.start; }
  int end(Object value) { Entry e = find(value); return e == null ? -1 : e.end; }
  int flags(Object value) { Entry e = find(value); return e == null ? 0 : e.flags; }

  private void add(Object what, int start, int end, int flags) {
    if (count == entries.length) entries = Arrays.copyOf(entries, Math.max(4, count * 2));
    var entry = new Entry(what, start, end, flags);
    entries[count++] = entry;
    if (index != null) index.put(what, entry);
    else if (count == 24) {
      index = new IdentityHashMap<>(count * 2);
      for (int i = 0; i < count; ++i) index.put(entries[i].value, entries[i]);
    }
    if (what instanceof SpanWatcher) ++spanWatchers;
    if (what instanceof TextWatcher) ++textWatchers;
  }
  void removeAt(int i) {
    Object what = entries[i].value;
    if (index != null) index.remove(what);
    if (what instanceof SpanWatcher) --spanWatchers;
    if (what instanceof TextWatcher) --textWatchers;
    if (--count != i) System.arraycopy(entries, i + 1, entries, i, count - i);
    entries[count] = null;
    if (count == 0) index = null;
  }
  void clear(Spannable owner) {
    if (observed()) {
      Entry[] old = Arrays.copyOf(entries, count);
      for (int i = old.length - 1; i >= 0; --i) {
        Entry entry = old[i];
        if (find(entry.value) == entry) remove(owner, entry.value);
      }
    } else {
      entries = NONE;
      count = textWatchers = 0;
      index = null;
    }
  }
  void remove(Spannable owner, Object what) {
    for (int i = count - 1; i >= 0; --i) {
      Entry e = entries[i];
      if (e.value != what) continue;
      removeAt(i);
      if (observed()) removed(owner, what, e.start, e.end);
      return;
    }
  }

  private static boolean boundary(CharSequence text, int offset) {
    return offset == 0 || offset == text.length() || text.charAt(offset - 1) == '\n';
  }
  private static boolean valid(CharSequence text, int start, int end, int flags) {
    return ((flags & 0xf0) != 0x30 || boundary(text, start))
        && ((flags & 0x0f) != 0x03 || boundary(text, end));
  }
  void set(Spannable owner, Object what, int start, int end, int flags, boolean editable) {
    Objects.checkFromToIndex(start, end, owner.length());
    if (!valid(owner, start, end, flags))
      throw new RuntimeException("Paragraph span must start and end at paragraph boundaries");
    if (editable && start == end && (flags & SPAN_POINT_MARK_MASK) == SPAN_EXCLUSIVE_EXCLUSIVE) return;
    Entry e = find(what);
    if (e == null) {
      add(what, start, end, flags);
      if (observed()) added(owner, what, start, end);
    } else {
      int a = e.start, b = e.end;
      e.start = start;
      e.end = end;
      e.flags = flags;
      if (observed()) changed(owner, what, a, b, start, end);
    }
  }

  // Fixed strings retain even NoCopySpan for Android compatibility. A
  // new editable must not inherit another editor's selection or watchers.
  void copy(CharSequence owner, Spanned source, int from, int to, int offset, boolean editable) {
    for (Object what : source.getSpans(from, to, Object.class)) {
      if (editable && what instanceof NoCopySpan || find(what) != null) continue;
      int start = Math.max(source.getSpanStart(what), from) - from + offset;
      int end = Math.min(source.getSpanEnd(what), to) - from + offset;
      int flags = source.getSpanFlags(what);
      if (end < start || !valid(owner, start, end, flags)) continue;
      if (editable && start == end && (flags & SPAN_POINT_MARK_MASK) == SPAN_EXCLUSIVE_EXCLUSIVE) continue;
      add(what, start, end, flags);
    }
  }

  private Object[] all() {
    if (count == 0) return NO_SPANS;
    Object[] result = new Object[count];
    int n = 0, priority = SPAN_PRIORITY;
    for (int i = 0; i < count; ++i) {
      Entry e = entries[i];
      int next = e.flags & SPAN_PRIORITY;
      if (next > priority) {
        Entry[] sorted = Arrays.copyOf(entries, count);
        Arrays.sort(sorted, PRIORITY);
        n = 0;
        for (Entry entry : sorted) if (entry.value != null) result[n++] = entry.value;
        break;
      }
      if (e.value != null) result[n++] = e.value;
      priority = next;
    }
    return n == count ? result : Arrays.copyOf(result, n);
  }

  @SuppressWarnings("unchecked")
  <T> T[] get(Spanned owner, int lo, int hi, Class<T> type) {
    if (type == TextWatcher.class && textWatchers == 0) return (T[]) NO_TEXT_WATCHERS;
    if (type == SpanWatcher.class && spanWatchers == 0) return (T[]) NO_SPAN_WATCHERS;
    if (type == null) type = (Class<T>) Object.class;
    // Snapshotting an entire document needs no per-entry range or type tests.
    if (type == Object.class && lo == 0 && hi == owner.length()) return (T[]) all();
    int n = 0, priority = SPAN_PRIORITY;
    boolean unsorted = false;
    for (int i = 0; i < count; ++i) {
      Entry e = entries[i];
      if (!e.matches(lo, hi, type)) continue;
      ++n;
      int next = e.flags & SPAN_PRIORITY;
      if (next > priority) unsorted = true;
      priority = next;
    }
    if (n == 0 && type == Object.class) return (T[]) NO_SPANS;
    var result = (T[]) java.lang.reflect.Array.newInstance(type, n);
    if (n == 0) return result;
    var ordered = unsorted ? new Entry[n] : null;
    int pos = 0;
    for (int i = 0; i < count; ++i) {
      Entry e = entries[i];
      if (!e.matches(lo, hi, type)) continue;
      if (ordered == null) result[pos++] = (T) e.value;
      else ordered[pos++] = e;
    }
    if (ordered != null) {
      Arrays.sort(ordered, PRIORITY);
      for (int i = 0; i < n; ++i) result[i] = (T) ordered[i].value;
    }
    return result;
  }
  int next(int start, int limit, Class<?> type) {
    for (int i = 0; i < count; ++i) {
      Entry e = entries[i];
      if (type != null && !type.isInstance(e.value)) continue;
      if (e.start > start && e.start < limit) limit = e.start;
      if (e.end > start && e.end < limit) limit = e.end;
    }
    return limit;
  }

  void added(Spannable owner, Object what, int start, int end) {
    for (SpanWatcher watcher : owner.getSpans(start, end, SpanWatcher.class))
      watcher.onSpanAdded(owner, what, start, end);
  }
  void removed(Spannable owner, Object what, int start, int end) {
    for (SpanWatcher watcher : owner.getSpans(start, end, SpanWatcher.class))
      watcher.onSpanRemoved(owner, what, start, end);
  }
  void changed(Spannable owner, Object what, int a, int b, int start, int end) {
    int lo = Math.min(a, start), hi = Math.min(owner.length(), Math.max(b, end));
    for (SpanWatcher watcher : owner.getSpans(lo, hi, SpanWatcher.class))
      watcher.onSpanChanged(owner, what, a, b, start, end);
  }
}
