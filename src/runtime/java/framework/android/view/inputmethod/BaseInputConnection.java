package android.view.inputmethod;

import android.text.Editable;
import android.text.NoCopySpan;
import android.text.Selection;
import android.text.Spannable;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.TextUtils;

public class BaseInputConnection implements InputConnection {
  private final android.view.View target;
  private final Editable text = new SpannableStringBuilder();
  private final boolean fullEditor;
  private static final Object COMPOSING = new NoCopySpan.Concrete();
  private static final int COMPOSING_FLAGS = Spanned.SPAN_COMPOSING | Spanned.SPAN_EXCLUSIVE_EXCLUSIVE;

  public BaseInputConnection(android.view.View v, boolean fullEditor) {
    target = v;
    this.fullEditor = fullEditor;
    Selection.setSelection(text, 0);
  }
  public Editable getEditable() {
    return target instanceof android.widget.EditText e ? e.getText() : text;
  }
  public CharSequence getTextBeforeCursor(int n, int flags) {
    SurroundingText.length(n);
    var e = getEditable();
    if (e == null) return null;
    int end = Math.min(Selection.getSelectionStart(e), Selection.getSelectionEnd(e));
    if (end <= 0) return "";
    return SurroundingText.slice(e, Math.max(0, end - n), end, flags);
  }
  public CharSequence getTextAfterCursor(int n, int flags) {
    SurroundingText.length(n);
    var e = getEditable();
    if (e == null) return null;
    int start = Math.max(0, Math.max(Selection.getSelectionStart(e), Selection.getSelectionEnd(e)));
    return SurroundingText.slice(e, start, start + Math.min(n, e.length() - start), flags);
  }
  public CharSequence getSelectedText(int flags) {
    var e = getEditable();
    if (e == null) return null;
    int a = Selection.getSelectionStart(e), b = Selection.getSelectionEnd(e);
    if (a == b || a < 0 || b < 0) return null;
    return SurroundingText.slice(e, Math.min(a, b), Math.max(a, b), flags);
  }
  @Override public SurroundingText getSurroundingText(int before, int after, int flags) {
    SurroundingText.length(before);
    SurroundingText.length(after);
    var e = getEditable();
    if (e == null) return null;
    int a = Selection.getSelectionStart(e), b = Selection.getSelectionEnd(e);
    if (a < 0 || b < 0) return null;
    return SurroundingText.around(e, Math.min(a, b), Math.max(a, b), 0, before, after, flags);
  }
  public int getCursorCapsMode(int modes) {
    if (!fullEditor) return 0;
    var e = getEditable();
    if (e == null) return 0;
    int at = SpannableStringBuilder.ventureSelectionMin(e);
    return TextUtils.getCapsMode(e, Math.max(0, at), modes);
  }

  public boolean deleteSurroundingText(int before, int after) {
    return delete(before, after, false);
  }
  public boolean deleteSurroundingTextInCodePoints(int before, int after) {
    return delete(before, after, true);
  }
  private boolean delete(int before, int after, boolean points) {
    var e = getEditable();
    if (e == null) return false;
    beginBatchEdit();
    try {
      int a = Selection.getSelectionStart(e), b = Selection.getSelectionEnd(e);
      if (a < 0 || b < 0) return false;
      int lo = Math.min(a, b), hi = Math.max(a, b);
      int composing = getComposingSpanStart(e);
      if (composing >= 0) {
        lo = Math.min(lo, composing);
        hi = Math.max(hi, getComposingSpanEnd(e));
      }
      // Check both sides before editing. A malformed surrogate in either
      // requested code point range makes the whole deletion a no-op.
      before = Math.max(0, before);
      after = Math.max(0, after);
      int first = points ? backward(e, lo, before) : Math.max(0, lo - before);
      int last = points ? forward(e, hi, after) : hi + Math.min(e.length() - hi, after);
      if (first < 0 || last < 0) return true;
      int length = e.length();
      if (first < lo) e.delete(first, lo);
      if (hi < last) {
        int removed = length - e.length();
        if (hi >= removed) e.delete(hi - removed, last - removed);
      }
      return true;
    } finally {
      endBatchEdit();
    }
  }
  private static int backward(CharSequence s, int at, int count) {
    while (at > 0 && count-- > 0) {
      char ch = s.charAt(--at);
      if (Character.isLowSurrogate(ch)) {
        if (at == 0 || !Character.isHighSurrogate(s.charAt(--at))) return -1;
      } else if (Character.isHighSurrogate(ch)) return -1;
    }
    return at;
  }
  private static int forward(CharSequence s, int at, int count) {
    while (at < s.length() && count-- > 0) {
      char ch = s.charAt(at++);
      if (Character.isHighSurrogate(ch)) {
        if (at == s.length() || !Character.isLowSurrogate(s.charAt(at++))) return -1;
      } else if (Character.isLowSurrogate(ch)) return -1;
    }
    return at;
  }

  public static int getComposingSpanStart(Spannable text) { return text.getSpanStart(COMPOSING); }
  public static int getComposingSpanEnd(Spannable text) { return text.getSpanEnd(COMPOSING); }
  public static final void removeComposingSpans(Spannable text) {
    if (SpannableStringBuilder.ventureClearComposingSpans(text, COMPOSING)) return;
    text.removeSpan(COMPOSING);
    Object[] styles = text.getSpans(0, text.length(), Object.class);
    for (int i = styles.length - 1; i >= 0; --i)
      if ((text.getSpanFlags(styles[i]) & Spanned.SPAN_COMPOSING) != 0) text.removeSpan(styles[i]);
  }
  public static void setComposingSpans(Spannable text) {
    Object[] styles = text.getSpans(0, text.length(), Object.class);
    for (int i = styles.length - 1; i >= 0; --i) {
      Object style = styles[i];
      if (style == COMPOSING) {
        text.removeSpan(style);
        continue;
      }
      int flags = text.getSpanFlags(style);
      int marked = (flags & ~Spanned.SPAN_POINT_MARK_MASK) | COMPOSING_FLAGS;
      if (flags != marked) text.setSpan(style, text.getSpanStart(style), text.getSpanEnd(style), marked);
    }
    if (text.length() > 0) text.setSpan(COMPOSING, 0, text.length(), COMPOSING_FLAGS);
  }
  public boolean commitText(CharSequence value, int newCursor) {
    return replaceText(value, newCursor, false);
  }
  public boolean setComposingText(CharSequence text, int pos) {
    return replaceText(text, pos, true);
  }
  private boolean replaceText(CharSequence value, int newCursor, boolean composing) {
    var e = getEditable();
    if (e == null) return false;
    beginBatchEdit();
    try {
      int start = getComposingSpanStart(e), end = start < 0 ? -1 : getComposingSpanEnd(e);
      if (start >= 0 && end >= 0) {
        removeComposingSpans(e);
      } else {
        int a = Math.max(0, Selection.getSelectionStart(e)), b = Math.max(0, Selection.getSelectionEnd(e));
        start = Math.min(a, b);
        end = Math.max(a, b);
      }
      if (composing && value instanceof Spanned) {
        var copy = new SpannableStringBuilder(value);
        setComposingSpans(copy);
        value = copy;
      }
      // Filters can truncate or expand the replacement. Compute the new
      // range from the actual edit before placing the cursor or underline.
      int tail = e.length() - end;
      e.replace(start, end, value);
      int limit = Math.max(start, e.length() - tail);
      if (composing && limit > start) e.setSpan(COMPOSING, start, limit, COMPOSING_FLAGS);
      long cursor = newCursor > 0 ? (long) limit + newCursor - 1 : (long) start + newCursor;
      int next = Math.clamp(cursor, 0, e.length());
      return setSelection(next, next);
    } finally {
      endBatchEdit();
    }
  }
  public boolean setComposingRegion(int s, int e) {
    var editable = getEditable();
    if (editable == null) return false;
    beginBatchEdit();
    try {
      removeComposingSpans(editable);
      int start = Math.clamp(Math.min(s, e), 0, editable.length());
      int end = Math.clamp(Math.max(s, e), 0, editable.length());
      if (start != end) editable.setSpan(COMPOSING, start, end, COMPOSING_FLAGS);
      return true;
    } finally {
      endBatchEdit();
    }
  }
  public boolean finishComposingText() {
    var e = getEditable();
    if (e != null) {
      beginBatchEdit();
      try {
        removeComposingSpans(e);
      } finally {
        endBatchEdit();
      }
    }
    return true;
  }
  public boolean setSelection(int s, int e) {
    var editable = getEditable();
    if (editable == null) return false;
    if (s >= 0 && s <= editable.length() && e >= 0 && e <= editable.length()) Selection.setSelection(editable, s, e);
    return true;
  }
  public boolean sendKeyEvent(android.view.KeyEvent e) {
    return target.dispatchKeyEvent(e);
  }
  // AOSP: an editor action the view does not handle itself arrives as Enter.
  public boolean performEditorAction(int action) {
    long now = android.os.SystemClock.uptimeMillis();
    int flags = android.view.KeyEvent.FLAG_SOFT_KEYBOARD | android.view.KeyEvent.FLAG_KEEP_TOUCH_MODE
        | android.view.KeyEvent.FLAG_EDITOR_ACTION;
    for (int keyAction : new int[] {android.view.KeyEvent.ACTION_DOWN, android.view.KeyEvent.ACTION_UP})
      sendKeyEvent(new android.view.KeyEvent(now, now, keyAction, android.view.KeyEvent.KEYCODE_ENTER, 0, 0,
          android.view.KeyCharacterMap.VIRTUAL_KEYBOARD, 0, flags, 0x101));
    return true;
  }
  public boolean beginBatchEdit() {
    return false;
  }
  public boolean endBatchEdit() {
    return false;
  }
  public boolean performPrivateCommand(String action, android.os.Bundle data) {
    return false;
  }
  public boolean requestCursorUpdates(int mode) {
    return false;
  }
  public android.os.Handler getHandler() {
    return target.getHandler();
  }
  public void closeConnection() {
    finishComposingText();
  }
  public boolean commitCompletion(CompletionInfo text) { return false; }
  public boolean commitCorrection(CorrectionInfo correctionInfo) { return false; }
  public ExtractedText getExtractedText(ExtractedTextRequest request, int flags) { return null; }
  public boolean setImeConsumesInput(boolean imeConsumesInput) { return false; }
}
