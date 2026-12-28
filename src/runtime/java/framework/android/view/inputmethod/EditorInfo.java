package android.view.inputmethod;
public class EditorInfo implements android.text.InputType {
  public static final int IME_MASK_ACTION = 0xff, IME_ACTION_UNSPECIFIED = 0, IME_ACTION_NONE = 1,
      IME_ACTION_GO = 2, IME_ACTION_SEARCH = 3, IME_ACTION_SEND = 4, IME_ACTION_NEXT = 5, IME_ACTION_DONE = 6,
      IME_ACTION_PREVIOUS = 7, IME_FLAG_NO_PERSONALIZED_LEARNING = 0x1000000, IME_FLAG_NO_FULLSCREEN = 0x2000000,
      IME_FLAG_NAVIGATE_PREVIOUS = 0x4000000, IME_FLAG_NAVIGATE_NEXT = 0x8000000, IME_FLAG_NO_EXTRACT_UI = 0x10000000,
      IME_FLAG_NO_ACCESSORY_ACTION = 0x20000000, IME_FLAG_NO_ENTER_ACTION = 0x40000000,
      IME_FLAG_FORCE_ASCII = 0x80000000, IME_NULL = 0;
  public int inputType, imeOptions, initialSelStart = -1, initialSelEnd = -1, actionId;
  public CharSequence actionLabel, hintText, label;
  public String privateImeOptions, packageName;
  public android.os.Bundle extras;
  public int initialCapsMode, fieldId;
  public String fieldName;

  // Android retains a bounded context, favoring text before the cursor.
  private static final int MAX_CONTEXT = 2048, MAX_SELECTION = MAX_CONTEXT / 2;
  private SurroundingText initial;

  public void setInitialSurroundingText(CharSequence source) {
    setInitialSurroundingSubText(source, 0);
  }
  public void setInitialSurroundingSubText(CharSequence source, int offset) {
    java.util.Objects.requireNonNull(source);
    initial = null;
    int kind = inputType & (TYPE_MASK_CLASS | TYPE_MASK_VARIATION);
    if (kind == (TYPE_CLASS_TEXT | TYPE_TEXT_VARIATION_PASSWORD)
        || kind == (TYPE_CLASS_TEXT | TYPE_TEXT_VARIATION_WEB_PASSWORD)
        || kind == (TYPE_CLASS_NUMBER | TYPE_NUMBER_VARIATION_PASSWORD)) return;
    int lo = Math.min(initialSelStart, initialSelEnd), hi = Math.max(initialSelStart, initialSelEnd);
    if (offset < 0 || lo < offset || hi - offset > source.length()) return;
    lo -= offset;
    hi -= offset;
    if (source.length() <= MAX_CONTEXT) {
      initial = new SurroundingText(SurroundingText.slice(source, 0, source.length(), InputConnection.GET_TEXT_WITH_STYLES), lo, hi, offset);
      return;
    }
    int selected = hi - lo <= MAX_SELECTION ? hi - lo : 0;
    int room = MAX_CONTEXT - selected;
    int after = Math.min(source.length() - hi, room - Math.min(lo, room * 4 / 5));
    int before = Math.min(lo, room - after);
    if (before > 0 && Character.isLowSurrogate(source.charAt(lo - before))) --before;
    if (after > 0 && Character.isHighSurrogate(source.charAt(hi + after - 1))) --after;
    int start = lo - before;
    CharSequence snapshot;
    if (selected == hi - lo) {
      snapshot = SurroundingText.slice(source, start, hi + after, InputConnection.GET_TEXT_WITH_STYLES);
    } else {
      // A very long selection is omitted, preserving the neighboring runs.
      snapshot = android.text.TextUtils.concat(
          SurroundingText.slice(source, start, lo, InputConnection.GET_TEXT_WITH_STYLES),
          SurroundingText.slice(source, hi, hi + after, InputConnection.GET_TEXT_WITH_STYLES));
    }
    initial = new SurroundingText(snapshot, before, before + selected, start + offset);
  }

  public CharSequence getInitialTextBeforeCursor(int length, int flags) {
    if (initial == null) return null;
    int end = initial.getSelectionStart();
    return SurroundingText.slice(initial.getText(), end - Math.min(end, SurroundingText.length(length)), end, flags);
  }
  public CharSequence getInitialTextAfterCursor(int length, int flags) {
    if (initial == null) return null;
    int start = initial.getSelectionEnd();
    return SurroundingText.slice(initial.getText(), start,
        start + Math.min(initial.getText().length() - start, SurroundingText.length(length)), flags);
  }
  public CharSequence getInitialSelectedText(int flags) {
    if (initial == null || initialSelStart < 0 || initialSelEnd < 0) return null;
    int start = initial.getSelectionStart(), end = initial.getSelectionEnd();
    if (end - start != Math.abs(initialSelStart - initialSelEnd)) return null;
    return SurroundingText.slice(initial.getText(), start, end, flags);
  }
  public SurroundingText getInitialSurroundingText(int before, int after, int flags) {
    if (initial == null) return null;
    return SurroundingText.around(initial.getText(), initial.getSelectionStart(), initial.getSelectionEnd(),
        initial.getOffset(), before, after, flags);
  }
}
