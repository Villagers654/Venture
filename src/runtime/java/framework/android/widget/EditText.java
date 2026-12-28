package android.widget;

import android.view.KeyEvent;

public class EditText extends TextView {
  // AOSP: an editable TextView defaults to multi-line text input.
  private static final int DEFAULT_INPUT = android.text.InputType.TYPE_CLASS_TEXT
      | android.text.InputType.TYPE_TEXT_FLAG_MULTI_LINE;
  public EditText(android.content.Context c) {
    super(c);
    setRawInputType(DEFAULT_INPUT);
  }
  public EditText(android.content.Context c, android.util.AttributeSet a) {
    super(c, a);
    setRawInputType(DEFAULT_INPUT);
  }
  public EditText(android.content.Context c, android.util.AttributeSet a, int style) {
    super(c, a, style);
    setRawInputType(DEFAULT_INPUT);
  }
  public android.text.Editable getText() {
    return (android.text.Editable) super.getText();
  }
  public void setSelection(int start, int end) {
    if (keyLines != null) keyLines.column = Float.NaN;
    int oldStart = getSelectionStart(), oldEnd = getSelectionEnd();
    android.text.Selection.setSelection(getText(), start, end);
    if (oldStart != start || oldEnd != end) onSelectionChanged(start, end);
  }
  public void setSelection(int index) {
    setSelection(index, index);
  }

  @Override public boolean onKeyDown(int code, KeyEvent event) {
    if (super.onKeyDown(code, event)) return true;
    boolean page = code == KeyEvent.KEYCODE_PAGE_UP || code == KeyEvent.KEYCODE_PAGE_DOWN;
    if (!page && code != KeyEvent.KEYCODE_MOVE_HOME && code != KeyEvent.KEYCODE_MOVE_END) return false;
    if (!isEnabled() || getMovementMethod() != null) return false;

    // AOSP BaseMovementMethod consumes Shift separately from navigation modifiers.
    int modifiers = event.getModifiers() & ~KeyEvent.META_SHIFT_MASK;
    if ((modifiers & ~(page ? KeyEvent.META_ALT_MASK : KeyEvent.META_CTRL_MASK)) != 0) return false;
    boolean forward = code == KeyEvent.KEYCODE_MOVE_END || code == KeyEvent.KEYCODE_PAGE_DOWN;
    boolean selecting = event.isShiftPressed();
    int start = Math.max(0, getSelectionStart()), end = Math.max(0, getSelectionEnd());
    int target;
    EditTextLines vertical = null;
    if (modifiers != 0 || isSingleLine()) {
      target = forward ? getText().length() : 0;
    } else if (page && !selecting && start != end) {
      target = forward ? Math.max(start, end) : Math.min(start, end);
    } else {
      var lines = EditTextLines.at(this, end);
      target = page ? lines.page(this, forward) : lines.edge(forward);
      if (page) vertical = lines;
    }
    float column = vertical == null ? Float.NaN : vertical.column;
    setSelection(selecting ? start : target, target);
    if (vertical != null && vertical == keyLines && getSelectionEnd() == target) {
      vertical.column = column;
      vertical.columnAt = target;
    }
    return !page || modifiers != 0 || end != target || (start != end && !selecting);
  }
}
