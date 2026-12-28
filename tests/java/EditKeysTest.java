import android.app.Application;
import android.graphics.Paint;
import android.text.Editable;
import android.text.method.KeyListener;
import android.view.KeyEvent;
import android.view.View;
import android.widget.EditText;
import android.widget.TextView;

import static android.view.KeyEvent.*;

public final class EditKeysTest {
  private static final class Editor extends EditText {
    int changes;
    Editor() { super(new Application()); }
    @Override protected void onSelectionChanged(int start, int end) { ++changes; }
  }

  private static void check(boolean value, String what) {
    if (!value) throw new AssertionError(what);
  }

  private static KeyEvent key(int code, int meta) {
    return new KeyEvent(10, 20, ACTION_DOWN, code, 0, meta);
  }

  private static void press(Editor view, int code, int meta, int start, int end) {
    int oldStart = view.getSelectionStart(), oldEnd = view.getSelectionEnd(), before = view.changes;
    check(view.dispatchKeyEvent(key(code, meta)), "unhandled key " + code + " meta " + meta);
    check(view.getSelectionStart() == start && view.getSelectionEnd() == end,
        "key " + code + " expected " + start + "," + end + " got "
        + view.getSelectionStart() + "," + view.getSelectionEnd());
    check(view.changes == before + (oldStart == start && oldEnd == end ? 0 : 1), "selection callback count");
  }

  private static void edges(Editor view) {
    view.setText("abc\n\nqrst\n\ud83d\udc69\u200d\ud83d\udcbb");
    view.setSelection(1);
    press(view, KEYCODE_MOVE_END, 0, 3, 3);
    press(view, KEYCODE_MOVE_HOME, META_SHIFT_LEFT_ON, 3, 0);
    press(view, KEYCODE_MOVE_END, META_SHIFT_RIGHT_ON, 3, 3);
    view.setSelection(4);
    press(view, KEYCODE_MOVE_END, 0, 4, 4);
    view.setSelection(7, 5);
    press(view, KEYCODE_MOVE_END, META_SHIFT_ON, 7, 9);
    press(view, KEYCODE_MOVE_HOME, 0, 5, 5);
    press(view, KEYCODE_MOVE_END, META_CTRL_RIGHT_ON | META_SHIFT_ON, 5, 15);
    press(view, KEYCODE_MOVE_HOME, META_CAPS_LOCK_ON, 10, 10);
    press(view, KEYCODE_MOVE_END, 0, 15, 15);
    press(view, KEYCODE_MOVE_HOME, META_CTRL_ON, 0, 0);
    view.setText("ab\r\ncd\n");
    view.setSelection(3);
    press(view, KEYCODE_MOVE_END, 0, 2, 2);
    view.setSelection(7);
    press(view, KEYCODE_MOVE_HOME, 0, 7, 7);
    view.setText("אבג\nabc");
    view.setSelection(1);
    press(view, KEYCODE_MOVE_HOME, 0, 3, 3);
    press(view, KEYCODE_MOVE_END, META_SHIFT_ON, 3, 0);
    view.setText("");
    press(view, KEYCODE_MOVE_END, 0, 0, 0);
    check(!view.dispatchKeyEvent(key(KEYCODE_PAGE_UP, 0)), "empty page");
  }

  private static void pages(Editor view) {
    view.setText("MMMM\nM\nMMMM\nMMMM\nMMMM");
    int height = view.getLineHeight();
    check(height > 0, "line height");
    view.setLineSpacing(3, 2);
    check(view.getLineHeight() == height * 2 + 3, "line spacing");
    height = view.getLineHeight();
    view.layout(0, 0, 600, 2 * height);
    view.setSelection(3);
    press(view, KEYCODE_PAGE_DOWN, 0, 10, 10);
    press(view, KEYCODE_PAGE_DOWN, META_SHIFT_ON, 10, 20);
    press(view, KEYCODE_PAGE_UP, META_SHIFT_ON, 10, 10);
    press(view, KEYCODE_PAGE_DOWN, META_ALT_LEFT_ON | META_SHIFT_ON, 10, 21);
    press(view, KEYCODE_PAGE_UP, META_ALT_ON, 0, 0);
    view.setSelection(2);
    press(view, KEYCODE_PAGE_UP, 0, 0, 0);
    view.setSelection(17);
    press(view, KEYCODE_PAGE_DOWN, 0, 21, 21);
    check(!view.dispatchKeyEvent(key(KEYCODE_PAGE_DOWN, 0)), "at bottom");
    view.layout(0, 0, 600, height + 1);
    view.setSelection(1);
    press(view, KEYCODE_PAGE_DOWN, 0, 8, 8);
    view.layout(0, 0, 600, height);
    view.setSelection(3);
    press(view, KEYCODE_PAGE_DOWN, 0, 6, 6);
    press(view, KEYCODE_PAGE_DOWN, 0, 10, 10);
    press(view, KEYCODE_PAGE_UP, META_SHIFT_ON, 10, 6);
    press(view, KEYCODE_PAGE_UP, META_SHIFT_ON, 10, 3);
    view.setSelection(10, 8);
    press(view, KEYCODE_PAGE_DOWN, 0, 10, 10);
    view.setSelection(6, 8);
    press(view, KEYCODE_PAGE_UP, 0, 6, 6);
    view.setText("MM\n\ud83d\ude00a\ne\u0301b");
    view.setSelection(1);
    view.dispatchKeyEvent(key(KEYCODE_PAGE_DOWN, 0));
    int offset = view.getSelectionEnd();
    check(offset == 3 || offset == 5 || offset == 6, "surrogate pair on target line");
    view.dispatchKeyEvent(key(KEYCODE_PAGE_DOWN, 0));
    offset = view.getSelectionEnd();
    check(offset == 7 || offset == 9 || offset == 10, "combining mark on target line");
  }

  private static void wrap(Editor view) {
    Paint paint = new Paint();
    paint.setTypeface(view.getTypeface());
    paint.setTextSize(view.getTextSize());
    int width = (int) Math.ceil(3 * paint.measureText("M"));
    int pad = 12;
    view.setPadding(pad, 0, pad, 0);
    view.layout(0, 0, width + 2 * pad, view.getLineHeight());
    view.setText("MMMMMMM");
    view.setSelection(1);
    press(view, KEYCODE_MOVE_END, 0, 2, 2);
    press(view, KEYCODE_MOVE_END, 0, 2, 2);
    view.getText().replace(1, 2, "\n");
    view.setSelection(0);
    press(view, KEYCODE_MOVE_END, 0, 1, 1);
    view.getText().replace(1, 2, "M");
    press(view, KEYCODE_MOVE_END, 0, 2, 2);
    view.layout(0, 0, width * 4 + 2 * pad, view.getLineHeight());
    press(view, KEYCODE_MOVE_END, 0, 7, 7);
    view.setSelection(0);
    view.layout(0, 0, width + 2 * pad, view.getLineHeight());
    float size = view.getTextSize();
    view.setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX, size * 3);
    press(view, KEYCODE_MOVE_END, 0, 0, 0);
    view.setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX, size);
    press(view, KEYCODE_MOVE_END, 0, 2, 2);
    press(view, KEYCODE_PAGE_DOWN, META_SHIFT_ON, 2, 5);
    press(view, KEYCODE_MOVE_HOME, 0, 3, 3);
    view.setText("MMM MM");
    view.setSelection(1);
    press(view, KEYCODE_MOVE_END, META_SHIFT_ON, 1, 3);
    view.setSelection(5);
    press(view, KEYCODE_MOVE_HOME, 0, 4, 4);
    view.setHorizontallyScrolling(true);
    check(view.isHorizontallyScrollable(), "horizontal scrolling flag");
    press(view, KEYCODE_MOVE_HOME, 0, 0, 0);
    press(view, KEYCODE_MOVE_END, 0, 6, 6);
    view.setHorizontallyScrolling(false);
    view.setSingleLine(true);
    press(view, KEYCODE_MOVE_HOME, 0, 0, 0);
    press(view, KEYCODE_MOVE_END, 0, 6, 6);
    view.setSingleLine(false);
    view.layout(0, 0, 2 * pad + 1, view.getLineHeight());
    view.setText("\ud83d\udc69\u200d\ud83d\udcbbX");
    view.setSelection(0);
    press(view, KEYCODE_MOVE_END, 0, 0, 0);
    press(view, KEYCODE_PAGE_DOWN, 0, 5, 5);
  }

  private static void passThrough(Editor view) {
    var meta = key(KEYCODE_MOVE_END, META_SHIFT_RIGHT_ON | META_ALT_LEFT_ON | META_CTRL_LEFT_ON | META_META_RIGHT_ON);
    check(meta.isShiftPressed() && meta.isAltPressed() && meta.isCtrlPressed() && meta.isMetaPressed()
        && !meta.isSymPressed() && !meta.isFunctionPressed(), "directional modifiers");
    view.setText("abc");
    view.setSelection(1);
    check(!view.dispatchKeyEvent(key(KEYCODE_PAGE_DOWN, META_CTRL_ON)), "Ctrl+Page");
    check(!view.dispatchKeyEvent(key(KEYCODE_MOVE_END, META_ALT_ON)), "Alt+End");
    check(!view.dispatchKeyEvent(key(KEYCODE_MOVE_END, META_META_RIGHT_ON)), "Meta+End");
    check(!view.dispatchKeyEvent(key(KEYCODE_MOVE_END, META_SYM_ON)), "Sym+End");
    check(!view.dispatchKeyEvent(key(KEYCODE_MOVE_END, META_CTRL_ON | META_ALT_ON)), "mixed modifiers");
    check(!view.dispatchKeyEvent(key(KEYCODE_A, 0)), "ordinary key");
    check(!view.dispatchKeyEvent(new KeyEvent(10, 20, ACTION_UP, KEYCODE_MOVE_HOME, 0)), "key up");
    view.setEnabled(false);
    check(!view.dispatchKeyEvent(key(KEYCODE_MOVE_HOME, 0)), "disabled");
    view.setEnabled(true);
    view.setOnKeyListener((v, code, e) -> true);
    press(view, KEYCODE_MOVE_HOME, 0, 1, 1);
    view.setOnKeyListener(null);
    view.setKeyListener(new KeyListener() {
      @Override public int getInputType() { return android.text.InputType.TYPE_CLASS_TEXT; }
      @Override public boolean onKeyDown(View v, Editable t, int code, KeyEvent e) { return code == KEYCODE_MOVE_HOME; }
      @Override public boolean onKeyUp(View v, Editable t, int code, KeyEvent e) { return false; }
      @Override public boolean onKeyOther(View v, Editable t, KeyEvent e) { return false; }
      @Override public void clearMetaKeyState(View v, Editable t, int states) {}
    });
    press(view, KEYCODE_MOVE_HOME, 0, 1, 1);
    press(view, KEYCODE_MOVE_END, META_CTRL_ON, 3, 3);
    var plain = new TextView(new Application());
    check(!plain.dispatchKeyEvent(key(KEYCODE_MOVE_HOME, 0)), "plain TextView");
  }

  public static void main(String[] args) {
    var view = new Editor();
    edges(view);
    pages(view);
    wrap(view);
    passThrough(view);
  }
}
