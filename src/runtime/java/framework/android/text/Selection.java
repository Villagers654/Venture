package android.text;

public final class Selection {
  public static final Object SELECTION_START = new NoCopySpan.Concrete();
  public static final Object SELECTION_END = new NoCopySpan.Concrete();

  public static void setSelection(Spannable s, int start, int end) {
    if (start != getSelectionStart(s) || end != getSelectionEnd(s)) {
      s.setSpan(SELECTION_START, start, start, Spanned.SPAN_POINT_POINT | Spanned.SPAN_INTERMEDIATE);
      s.setSpan(SELECTION_END, end, end, Spanned.SPAN_POINT_POINT);
    }
  }
  public static void setSelection(Spannable s, int pos) { setSelection(s, pos, pos); }
  public static void extendSelection(Spannable s, int index) {
    if (index != getSelectionEnd(s)) s.setSpan(SELECTION_END, index, index, Spanned.SPAN_POINT_POINT);
  }
  public static void selectAll(Spannable s) { setSelection(s, 0, s.length()); }
  public static void removeSelection(Spannable s) {
    s.removeSpan(SELECTION_START);
    s.removeSpan(SELECTION_END);
  }
  public static int getSelectionStart(CharSequence s) {
    return s instanceof Spanned p ? p.getSpanStart(SELECTION_START) : -1;
  }
  public static int getSelectionEnd(CharSequence s) {
    return s instanceof Spanned p ? p.getSpanStart(SELECTION_END) : -1;
  }
}
