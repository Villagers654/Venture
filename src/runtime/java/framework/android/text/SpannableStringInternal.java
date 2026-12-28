package android.text;

import java.util.Objects;

/** Immutable UTF-16 storage shared by the fixed-length span containers. */
abstract class SpannableStringInternal implements Spanned, GetChars {
  private final String text;
  final SpanTable spans = new SpanTable();

  SpannableStringInternal(CharSequence source, int start, int end) {
    this(source, start, end, false);
  }
  SpannableStringInternal(CharSequence source, int start, int end, boolean omitEditorSpans) {
    Objects.checkFromToIndex(start, end, source.length());
    text = start == 0 && end == source.length() ? source.toString() : TextUtils.substring(source, start, end);
    if (source instanceof Spanned rich) spans.copy(this, rich, start, end, 0, omitEditorSpans);
  }
  public final int length() { return text.length(); }
  public final char charAt(int index) { return text.charAt(index); }
  public final void getChars(int start, int end, char[] dest, int offset) { text.getChars(start, end, dest, offset); }
  public final String toString() { return text; }

  public int getSpanStart(Object what) { return spans.start(what); }
  public int getSpanEnd(Object what) { return spans.end(what); }
  public int getSpanFlags(Object what) { return spans.flags(what); }
  public <T> T[] getSpans(int start, int end, Class<T> type) { return spans.get(this, start, end, type); }
  public int nextSpanTransition(int start, int limit, Class type) { return spans.next(start, limit, type); }

  @Override public boolean equals(Object other) { return same(this, other); }
  @Override public int hashCode() { return hash(this); }

  // Include the annotations as well as the text. Editors can mark
  // themselves, so a self-reference must never recurse.
  static boolean same(Spanned left, Object right) {
    if (left == right) return true;
    if (!(right instanceof Spanned other) || !TextUtils.equals(left, other)) return false;
    Object[] first = left.getSpans(0, left.length(), Object.class);
    Object[] second = other.getSpans(0, other.length(), Object.class);
    if (first.length != second.length) return false;
    for (int i = 0; i < first.length; i++) {
      Object a = first[i], b = second[i];
      if (a == left || b == right ? a != left || b != right : !Objects.equals(a, b)) return false;
      if (left.getSpanStart(a) != other.getSpanStart(b) || left.getSpanEnd(a) != other.getSpanEnd(b)
          || left.getSpanFlags(a) != other.getSpanFlags(b)) return false;
    }
    return true;
  }
  static int hash(Spanned text) {
    Object[] data = text.getSpans(0, text.length(), Object.class);
    int hash = 31 * text.toString().hashCode() + data.length;
    for (Object span : data) {
      if (span != text) hash = 31 * hash + Objects.hashCode(span);
      hash = 31 * hash + text.getSpanStart(span);
      hash = 31 * hash + text.getSpanEnd(span);
      hash = 31 * hash + text.getSpanFlags(span);
    }
    return hash;
  }
}
