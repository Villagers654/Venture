package android.text;

public final class SpannedString extends SpannableStringInternal implements Spanned {
  public SpannedString(CharSequence source) { this(source, 0, source.length(), false); }
  private SpannedString(CharSequence source, int start, int end, boolean omitEditorSpans) {
    super(source, start, end, omitEditorSpans);
  }
  /** @hide A single immutable IME slice without selection markers or watchers. */
  public static SpannedString ventureSnapshot(Spanned source, int start, int end) {
    return new SpannedString(source, start, end, true);
  }
  public static SpannedString valueOf(CharSequence source) {
    return source instanceof SpannedString text ? text : new SpannedString(source);
  }
  @Override public final CharSequence subSequence(int start, int end) {
    return new SpannedString(this, start, end, false);
  }
}
