package android.text;

public class SpannableString extends SpannableStringInternal implements Spannable {
  public SpannableString(CharSequence source) { this(source, 0, source.length()); }
  private SpannableString(CharSequence source, int start, int end) { super(source, start, end); }
  public static SpannableString valueOf(CharSequence source) {
    return source instanceof SpannableString text ? text : new SpannableString(source);
  }
  @Override public final CharSequence subSequence(int start, int end) {
    return new SpannableString(this, start, end);
  }
  public void setSpan(Object what, int start, int end, int flags) {
    spans.set(this, what, start, end, flags, false);
  }
  public void removeSpan(Object what) { spans.remove(this, what); }
}
