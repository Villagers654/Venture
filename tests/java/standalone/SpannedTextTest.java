import android.content.ContextWrapper;
import android.content.res.Resources;
import android.text.*;
import android.widget.EditText;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Random;
import static android.text.Spanned.*;

/** Exercise the Android descriptors and span semantics from an SDK client. */
public final class SpannedTextTest {
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("spanned text " + checks);
    ++checks;
  }
  private static void range(Spanned text, Object value, int start, int end) {
    check(text.getSpanStart(value) == start && text.getSpanEnd(value) == end);
  }
  private static void copies() {
    var source = new SpannableString("abc\ud83d\ude03def");
    check(SpannableString.valueOf(source) == source);
    Object red = new Object(), hidden = new NoCopySpan.Concrete();
    source.setSpan(red, 1, 6, SPAN_EXCLUSIVE_EXCLUSIVE);
    source.setSpan(hidden, 0, 8, SPAN_INCLUSIVE_INCLUSIVE);
    Selection.setSelection(source, 1, 5);
    var fixed = new SpannedString(source);
    var copy = Spannable.Factory.getInstance().newSpannable(fixed);
    check(SpannedString.valueOf(fixed) == fixed);
    check(Spannable.Factory.getInstance() == Spannable.Factory.getInstance());
    check(fixed.equals(copy) && copy.equals(fixed) && fixed.hashCode() == copy.hashCode());
    range(fixed, hidden, 0, 8);
    range(copy, hidden, 0, 8);
    var edit = new SpannableStringBuilder(fixed, 2, 7);
    check(SpannableStringBuilder.valueOf(edit) == edit);
    check(edit.toString().equals("c\ud83d\ude03de"));
    range(edit, hidden, -1, -1);
    range(edit, red, 0, 4);
    check(Selection.getSelectionStart(edit) == -1 && Selection.getSelectionEnd(edit) == -1);
    source.removeSpan(red);
    range(fixed, red, 1, 6);
    range(copy, red, 1, 6);
    check(!source.equals(copy));
    check(TextUtils.stringOrSpannedString(null) == null);
    check(TextUtils.stringOrSpannedString(fixed) == fixed);
    check(TextUtils.stringOrSpannedString(edit) instanceof SpannedString);
    check(TextUtils.concat(edit) == edit && TextUtils.concat().length() == 0);
    check(TextUtils.concat("A", "B", "c").equals("ABc"));
    Spanned joined = (Spanned) TextUtils.concat("xy", edit, "!");
    range(joined, red, 2, 6);
    check(joined.toString().equals("xyc\ud83d\ude03de!"));
    char[] dest = new char[13];
    for (Spanned s : List.of(fixed, copy, edit, joined)) {
      for (int lo = 0; lo <= s.length(); ++lo) for (int hi = lo; hi <= s.length(); ++hi) {
        var sub = (Spanned) s.subSequence(lo, hi);
        String part = s.toString().substring(lo, hi);
        check(part.contentEquals(sub));
        ((GetChars) s).getChars(lo, hi, dest, 1);
        check(new String(dest, 1, hi - lo).equals(part));
        TextUtils.getChars(s, lo, hi, dest, 3);
        check(new String(dest, 3, hi - lo).equals(part));
        check(TextUtils.substring(s, lo, hi).equals(part));
      }
    }
    var shortCopy = (Spanned) fixed.subSequence(2, 5);
    range(shortCopy, red, 0, 3);
    check(shortCopy instanceof SpannedString);
    check(source.subSequence(0, 1) instanceof SpannableString);
    check(edit.subSequence(0, 1) instanceof SpannableStringBuilder);
    var mutable = new SpannableStringBuilder("a");
    editableCalls(mutable);
    check(mutable.toString().equals("acdb"));
    mutable.append("xy", red, SPAN_EXCLUSIVE_EXCLUSIVE);
    range(mutable, red, 4, 6);
    check(mutable.insert(0, "12345", 2, 4).delete(0, 1).replace(0, 1, "a", 0, 1) == mutable);
    var self = new SpannableString("A");
    self.setSpan(self, 0, 1, SPAN_INCLUSIVE_INCLUSIVE);
    var self2 = new SpannableStringBuilder("A");
    self2.setSpan(self2, 0, 1, SPAN_INCLUSIVE_INCLUSIVE);
    check(self.equals(self2) && self2.equals(self) && self.hashCode() == self2.hashCode());
  }
  private static void editableCalls(Editable edit) {
    edit.append('b').insert(1, "xcde", 1, 3);
    char[] chars = new char[4];
    edit.getChars(0, 4, chars, 0);
    check("acdb".equals(new String(chars)));
  }

  private static void queries(Spannable text) {
    var low = new String("same");
    var high = new String("same");
    Integer marker = 18;
    var mid = "different";
    text.setSpan(low, 0, 2, SPAN_EXCLUSIVE_EXCLUSIVE);
    text.setSpan(high, 2, 5, SPAN_EXCLUSIVE_EXCLUSIVE | 9 << SPAN_PRIORITY_SHIFT);
    text.setSpan(mid, 1, 2, SPAN_INCLUSIVE_INCLUSIVE | 9 << SPAN_PRIORITY_SHIFT);
    text.setSpan(marker, 2, 2, SPAN_MARK_MARK);
    range(text, high, 2, 5);
    range(text, low, 0, 2);
    String[] names = text.getSpans(2, 2, String.class);
    check(names.length == 3 && names[0] == high && names[1] == mid && names[2] == low);
    names[0] = "";
    check(text.getSpans(2, 2, String.class)[0] == high);
    check(text.getSpans(0, 2, String.class).length == 2);
    check(text.getSpans(2, 4, String.class).length == 1);
    check(text.getSpans(1, 2, Number.class)[0] == marker);
    check(text.getSpans(2, 3, Number.class)[0] == marker);
    check(text.getSpans(3, 5, Number.class).length == 0);
    check(text.nextSpanTransition(-1, 5, String.class) == 0);
    check(text.nextSpanTransition(0, 5, null) == 1);
    check(text.nextSpanTransition(0, 5, Integer.class) == 2);
    text.setSpan(low, 0, 1, SPAN_EXCLUSIVE_EXCLUSIVE | 9 << SPAN_PRIORITY_SHIFT);
    check(text.getSpans(0, 5, Object.class)[0] == low);
    text.removeSpan(high);
    range(text, low, 0, 1);
    range(text, high, -1, -1);
    check(text.getSpanFlags(high) == 0);
    boolean failed = false;
    try { text.setSpan(low, 0, 6, 0); } catch (IndexOutOfBoundsException e) { failed = true; }
    check(failed);
    failed = false;
    try { text.setSpan(low, 0, 2, SPAN_PARAGRAPH); } catch (RuntimeException e) { failed = true; }
    check(failed);
    range(text, low, 0, 1);
  }

  private static void edits() {
    for (int flags : new int[]{SPAN_MARK_MARK, SPAN_MARK_POINT, SPAN_POINT_POINT, SPAN_POINT_MARK}) {
      for (int pos = 0; pos <= 6; ++pos) {
        var b = new SpannableStringBuilder("abcdef");
        Object mark = new Object();
        b.setSpan(mark, 1, 5, flags);
        b.insert(pos, "ZZ");
        int a = pos < 1 || (pos == 1 && (flags & 0xf0) == 0x20) ? 3 : 1;
        int z = pos < 5 || (pos == 5 && (flags & 0xf) == 2) ? 7 : 5;
        range(b, mark, a, z);
        b.delete(pos, pos + 2);
        range(b, mark, 1, 5);
        b.replace(1, 5, "abc");
        range(b, mark, 1, 4);
        b.delete(1, 4);
        int p = flags == SPAN_EXCLUSIVE_EXCLUSIVE ? -1 : 1;
        range(b, mark, p, p);
      }
    }
    var b = new SpannableStringBuilder("one\ntwo\nthree");
    Object p = new Object();
    b.setSpan(p, 0, 4, SPAN_PARAGRAPH);
    b.delete(3, 4);
    range(b, p, 0, 7);
    b.setSpan(p, 7, b.length(), SPAN_PARAGRAPH);
    b.append("!");
    range(b, p, 7, b.length());
    b.clearSpans();
    check(b.getSpans(0, b.length(), Object.class).length == 0);
    Selection.selectAll(b);
    check(Selection.getSelectionStart(b) == 0 && Selection.getSelectionEnd(b) == b.length());
    Selection.extendSelection(b, 5);
    range(b, Selection.SELECTION_END, 5, 5);
    Selection.setSelection(b, 3, 6);
    b.replace(1, 9, "xyzw");
    check(Selection.getSelectionStart(b) == 2 && Selection.getSelectionEnd(b) == 3);
    Selection.removeSelection(b);
    check(Selection.getSelectionStart(b) == -1 && Selection.getSelectionEnd(b) == -1);
    b.clear();
    b.append("abcd").insert(2, b, 1, 3);
    check("abbccd".contentEquals(b));
    b.clear();
    var mark = new Object();
    var styled = new SpannableString("1234");
    styled.setSpan(mark, 1, 4, SPAN_MARK_POINT);
    b.setFilters(new InputFilter[]{new InputFilter.LengthFilter(3)});
    b.append(styled);
    check("123".contentEquals(b));
    range(b, mark, 1, 3);
    var e = new EditText(new ContextWrapper(null) {
      public Resources getResources() { return Resources.getSystem(); }
    });
    e.setText(styled);
    range(e.getText(), mark, 1, 4);
    e.setSelection(2);
    e.append("!");
    range(e.getText(), mark, 1, 5);
    check(e.getSelectionEnd() == 2);
  }
  private static void watchers() {
    var events = new ArrayList<String>();
    var text = new SpannableStringBuilder("x");
    var w = new TextWatcher() {
      public void beforeTextChanged(CharSequence s, int at, int before, int after) {
        events.add("b" + text.getTextWatcherDepth() + s);
      }
      public void onTextChanged(CharSequence s, int at, int before, int after) {
        events.add("o" + text.getTextWatcherDepth() + s);
      }
      public void afterTextChanged(Editable s) {
        events.add("a" + text.getTextWatcherDepth() + s);
        if (s.length() == 2) s.append('k');
      }
    };
    text.setSpan(w, 0, 1, SPAN_INCLUSIVE_INCLUSIVE);
    text.append("y");
    check(events.equals(List.of("b1x","o1xy","a1xy","b2xy","o2xyk","a2xyk")));
    check(text.getTextWatcherDepth() == 0);
    range(new SpannableStringBuilder(text), w, -1, -1);
    text.clearSpans();
    events.clear();
    Object subject = new Object();
    SpanWatcher watcher = new SpanWatcher() {
      public void onSpanAdded(Spannable s, Object what, int start, int end) {
        if (what == subject) events.add("+" + start + end);
      }
      public void onSpanChanged(Spannable s, Object what, int start, int end, int to, int limit) {
        if (what == subject) events.add("=" + start + end + to + limit);
      }
      public void onSpanRemoved(Spannable s, Object what, int start, int end) {
        if (what == subject) events.add("-" + start + end);
      }
    };
    for (Spannable s : List.of(text, new SpannableString("xyk"))) {
      s.setSpan(watcher, 0, 3, SPAN_MARK_POINT);
      s.setSpan(subject, 1, 3, SPAN_POINT_MARK);
      s.setSpan(subject, 1, 2, SPAN_POINT_MARK);
      s.removeSpan(subject);
      check(events.equals(List.of("+13","=1312","-12")));
      events.clear();
    }
    text.setSpan(subject, 1, 2, SPAN_POINT_MARK);
    text.insert(0, "A");
    text.delete(2, 3);
    check(events.equals(List.of("+12","=1223","-23")));
    // A watcher can remove a moved span before its deferred notification.
    // Deliver that removal once and discard the superseded move.
    events.clear();
    text.setSpan(subject, 1, 2, SPAN_POINT_MARK);
    TextWatcher remover = new TextWatcher() {
      public void beforeTextChanged(CharSequence s, int at, int before, int after) {}
      public void onTextChanged(CharSequence s, int at, int before, int after) {}
      public void afterTextChanged(Editable s) { s.removeSpan(subject); }
    };
    text.setSpan(remover, 0, text.length(), SPAN_MARK_POINT);
    text.insert(0, "x");
    check(events.equals(List.of("+12","-23")));
  }

  private static void many(Spannable s) {
    Random rng = new Random(31892);
    var data = new ArrayList<Object>();
    int[] from = new int[123], to = new int[123], flags = new int[123];
    for (int i = 0; i < from.length; ++i) {
      Object obj = new Object();
      data.add(obj);
      from[i] = rng.nextInt(s.length());
      to[i] = from[i] + rng.nextInt(s.length() - from[i] + 1);
      flags[i] = SPAN_MARK_POINT | rng.nextInt(10) << SPAN_PRIORITY_SHIFT;
      s.setSpan(obj, from[i], to[i], flags[i]);
    }
    for (int loop = 0; loop < 250; ++loop) {
      int at = rng.nextInt(data.size());
      flags[at] = SPAN_MARK_POINT | rng.nextInt(10) << SPAN_PRIORITY_SHIFT;
      s.setSpan(data.get(at), from[at], to[at], flags[at]);
      int start = loop % 4 == 0 ? 0 : rng.nextInt(s.length() + 1);
      int end = loop % 4 == 0 ? s.length() : start + rng.nextInt(s.length() + 1 - start);
      var matched = new ArrayList<Integer>();
      for (int i = 0; i < data.size(); ++i) {
        boolean point = start == end || from[i] == to[i];
        if (point ? from[i] <= end && to[i] >= start : from[i] < end && to[i] > start) matched.add(i);
      }
      matched.sort((i, j) -> Integer.compare(flags[j], flags[i]));
      Object[] values = s.getSpans(start, end, Object.class);
      check(values.length == matched.size());
      for (int i = 0; i < values.length; ++i) {
        int k = matched.get(i);
        check(values[i] == data.get(k));
        range(s, values[i], from[k], to[k]);
        check(s.getSpanFlags(values[i]) == flags[k]);
      }
    }
    for (Object obj : data) {
      s.removeSpan(obj);
      range(s, obj, -1, -1);
    }
    check(s.getSpans(0, s.length(), Object.class).length == 0);
  }
  public static void main(String[] args) {
    copies();
    queries(new SpannableString("ABCDE"));
    queries(new SpannableStringBuilder("ABCDE"));
    edits();
    watchers();
    many(new SpannableString("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"));
    many(new SpannableStringBuilder("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"));
    System.out.println("CASES spanned text " + checks);
  }
}
