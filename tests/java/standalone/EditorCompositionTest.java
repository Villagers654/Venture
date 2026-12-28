import android.content.ContextWrapper;
import android.content.res.Resources;
import android.os.Parcel;
import android.text.*;
import android.view.View;
import android.view.inputmethod.*;
import android.widget.EditText;
import static android.view.inputmethod.BaseInputConnection.*;
import static android.view.inputmethod.InputConnection.GET_TEXT_WITH_STYLES;

/** Android SDK client for composing ranges, cursor context and Unicode deletion. */
public final class EditorCompositionTest {
  private static int checks;
  private static final ContextWrapper context = new ContextWrapper(null) {
    public Resources getResources() { return Resources.getSystem(); }
  };
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("editing check " + checks);
    ++checks;
  }
  private static void same(CharSequence actual, String expected) {
    check(actual != null && expected.contentEquals(actual));
  }
  private static class Connection extends BaseInputConnection {
    int depth, batches;
    Connection() { super(new View(context), true); }
    @Override public boolean beginBatchEdit() { ++depth; ++batches; return true; }
    @Override public boolean endBatchEdit() { check(--depth >= 0); return depth > 0; }
  }
  private static void composing() {
    var c = new Connection();
    Editable e = c.getEditable();
    check(c.setComposingText("abc", 1));
    check(getComposingSpanStart(e) == 0 && getComposingSpanEnd(e) == 3);
    check(c.setComposingText("ab", 1));
    same(e, "ab");
    check(c.commitText("hello", 1));
    check(getComposingSpanStart(e) == -1 && getComposingSpanEnd(e) == -1);
    c.setSelection(4, 1);
    same(c.getTextBeforeCursor(100, 0), "h");
    same(c.getSelectedText(0), "ell");
    same(c.getTextAfterCursor(Integer.MAX_VALUE, 0), "o");
    c.commitText("x", 1);
    same(e, "hxo");
    check(c.getSelectedText(0) == null);
    c.setComposingRegion(10, -1);
    check(getComposingSpanStart(e) == 0 && getComposingSpanEnd(e) == 3);
    c.setComposingRegion(2, 2);
    check(getComposingSpanEnd(e) == -1);
    c.setComposingRegion(1, 2);
    e.setFilters(new InputFilter[]{new InputFilter.LengthFilter(4)});
    c.setComposingText("ABCDE", 1);
    same(e, "hABo");
    check(Selection.getSelectionEnd(e) == 3);
    check(getComposingSpanStart(e) == 1 && getComposingSpanEnd(e) == 3);
    c.setComposingText("K", 0);
    same(e, "hKo");
    check(Selection.getSelectionStart(e) == 1);
    c.finishComposingText();
    check(getComposingSpanStart(e) == -1);
    c.setSelection(1, 2);
    var styled = new SpannableString("a");
    Object mark = new Object();
    styled.setSpan(mark, 0, 1, Spanned.SPAN_INCLUSIVE_INCLUSIVE);
    c.setComposingText(styled, Integer.MAX_VALUE);
    same(e, "hao");
    check(Selection.getSelectionEnd(e) == 3);
    check((e.getSpanFlags(mark) & Spanned.SPAN_COMPOSING) != 0);
    check(styled.getSpanFlags(mark) == Spanned.SPAN_INCLUSIVE_INCLUSIVE);
    c.commitText("X", Integer.MIN_VALUE);
    same(e, "hXo");
    check(Selection.getSelectionStart(e) == 0 && e.getSpanStart(mark) == -1);
    check(c.setSelection(4, -1) && Selection.getSelectionStart(e) == 0);
    setComposingSpans(styled);
    check(getComposingSpanStart(styled) == 0 && getComposingSpanEnd(styled) == 1);
    check(styled.getSpanFlags(mark) == (Spanned.SPAN_COMPOSING | Spanned.SPAN_EXCLUSIVE_EXCLUSIVE));
    removeComposingSpans(styled);
    check(getComposingSpanStart(styled) == -1 && styled.getSpanStart(mark) == -1);
    c.setComposingRegion(1, 3);
    c.closeConnection();
    check(c.depth == 0 && c.batches >= 9 && getComposingSpanStart(e) == -1);
  }

  private static void unicode() {
    String text = "AB\ud83d\ude03\u2603\ud834\udd1eXYZ";
    for (int start = 0; start <= text.codePointCount(0, text.length()); ++start) {
      int a = text.offsetByCodePoints(0, start);
      for (int end = start; end <= text.codePointCount(0, text.length()); ++end) {
        int b = text.offsetByCodePoints(0, end);
        for (int reverse = 0; reverse < 2; ++reverse) {
          for (int n = 0; n <= 12; ++n) for (int m = 0; m <= 12; ++m) {
            if (n > 4 && m > 4) continue;
            var c = new Connection();
            Editable e = c.getEditable();
            e.append(text);
            c.setSelection(reverse == 0 ? a : b, reverse == 0 ? b : a);
            int lo = text.offsetByCodePoints(a, -Math.min(n, start));
            int hi = text.offsetByCodePoints(b, Math.min(m, text.codePointCount(b, text.length())));
            InputConnection wrapped = new InputConnectionWrapper(c, true);
            check(wrapped.deleteSurroundingTextInCodePoints(n, m));
            same(e, text.substring(0, lo) + text.substring(a, b) + text.substring(hi));
            check(Selection.getSelectionStart(e) == lo + (reverse == 0 ? 0 : b - a));
            check(Selection.getSelectionEnd(e) == lo + (reverse == 0 ? b - a : 0));
            check(c.depth == 0);
          }
        }
      }
    }
    for (String damaged : new String[]{"A\ud834X", "X\udd1eA", "A\ud834\ud834", "A\udd1e\udd1e"}) {
      for (int at = 0; at <= damaged.length(); ++at) {
        var c = new Connection();
        c.getEditable().append(damaged);
        c.setSelection(at, at);
        check(c.deleteSurroundingTextInCodePoints(Integer.MAX_VALUE, Integer.MAX_VALUE));
        same(c.getEditable(), damaged);
        check(c.depth == 0);
      }
    }
    var c = new Connection();
    c.commitText("0123456789", 1);
    c.setComposingRegion(3, 7);
    c.setSelection(4, 5);
    c.deleteSurroundingText(1, 2);
    same(c.getEditable(), "0134569");
    check(getComposingSpanStart(c.getEditable()) == 2 && getComposingSpanEnd(c.getEditable()) == 6);
    c.finishComposingText();
    c.deleteSurroundingText(Integer.MAX_VALUE, Integer.MAX_VALUE);
    same(c.getEditable(), "4");
  }

  private static void snapshots() {
    EditText view = new EditText(context);
    view.setText("abcdeXYZ");
    view.setSelection(2, 5);
    Object red = new Object();
    view.getText().setSpan(red, 1, 7, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
    NoCopySpan editorMark = new NoCopySpan.Concrete();
    view.getText().setSpan(editorMark, 1, 7, Spanned.SPAN_INCLUSIVE_INCLUSIVE);
    EditorInfo info = new EditorInfo();
    InputConnection conn = view.onCreateInputConnection(info);
    check(conn != null);
    var wrapped = new InputConnectionWrapper(conn, false);
    var got = wrapped.getSurroundingText(1, 2, GET_TEXT_WITH_STYLES);
    check(got.getOffset() == 1 && got.getSelectionStart() == 1 && got.getSelectionEnd() == 4);
    same(got.getText(), "bcdeXY");
    check(got.getText() instanceof Spanned s && s.getSpanStart(red) == 0 && s.getSpanEnd(red) == 6);
    check(Selection.getSelectionStart(got.getText()) == -1);
    check(got.getText() instanceof SpannedString copyText && copyText.getSpanStart(editorMark) == -1);
    check(info.getInitialSelectedText(GET_TEXT_WITH_STYLES) instanceof Spanned initialText
        && initialText.getSpanStart(editorMark) == -1 && initialText.getSpanStart(red) == 0);
    check(view.getText().getSpanStart(editorMark) == 1);
    view.getText().removeSpan(red);
    check(((Spanned) got.getText()).getSpanStart(red) == 0);
    view.getText().setSpan(red, 1, 7, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
    check(!(conn.getSelectedText(0) instanceof Spanned));
    check(conn.getSelectedText(GET_TEXT_WITH_STYLES) instanceof Spanned s && s.getSpanEnd(red) == 3);
    var request = new ExtractedTextRequest();
    request.flags = GET_TEXT_WITH_STYLES;
    var extracted = conn.getExtractedText(request, 0);
    check(extracted.text instanceof Spanned s && s.getSpanStart(red) == 1);
    Parcel p = Parcel.obtain();
    got.writeToParcel(p, 0);
    p.setDataPosition(0);
    var copy = SurroundingText.CREATOR.createFromParcel(p);
    check(p.dataAvail() == 0 && copy.getOffset() == 1 && copy.getSelectionEnd() == 4);
    p.recycle();
    same(copy.getText(), "bcdeXY");
    view.setText("different");
    same(got.getText(), "bcdeXY");
    same(extracted.text, "abcdeXYZ");
    same(info.getInitialTextBeforeCursor(3, 0), "ab");
    same(info.getInitialSelectedText(0), "cde");
    same(info.getInitialTextAfterCursor(Integer.MAX_VALUE, 0), "XYZ");
    check(info.getInitialSelectedText(GET_TEXT_WITH_STYLES) instanceof Spanned);
    var near = info.getInitialSurroundingText(1, 1, 0);
    check(near.getSelectionStart() == 1 && near.getSelectionEnd() == 4 && near.getOffset() == 1);
    same(near.getText(), "bcdeX");
    for (int bad = 0; bad < 3; ++bad) {
      boolean rejected = false;
      try {
        if (bad == 0) wrapped.getSurroundingText(-1, 0, 0);
        if (bad == 1) wrapped.getTextBeforeCursor(-2, 0);
        if (bad == 2) wrapped.getTextAfterCursor(-3, 0);
      } catch (IllegalArgumentException expected) { rejected = true; }
      check(rejected);
    }
    info.initialSelStart = 23;
    info.initialSelEnd = 21;
    info.setInitialSurroundingSubText("abcdef", 20);
    same(info.getInitialSelectedText(0), "bc");
    same(info.getInitialTextAfterCursor(1, 0), "d");
    check(info.getInitialSurroundingText(0, 0, 0).getOffset() == 21);
    info.setInitialSurroundingSubText("abcdef", 24);
    check(info.getInitialSurroundingText(0, 0, 0) == null);
    info.initialSelStart = info.initialSelEnd = 2;
    for (int type : new int[]{InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD,
        InputType.TYPE_CLASS_NUMBER | InputType.TYPE_NUMBER_VARIATION_PASSWORD,
        InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_WEB_PASSWORD}) {
      info.inputType = InputType.TYPE_CLASS_TEXT;
      info.setInitialSurroundingText("abcd");
      info.inputType = type;
      info.setInitialSurroundingText("abcd");
      check(info.getInitialSelectedText(0) == null && info.getInitialTextBeforeCursor(2, 0) == null);
      check(info.getInitialTextAfterCursor(2, 0) == null && info.getInitialSurroundingText(2, 2, 0) == null);
    }
  }

  private static void cleanUp() {
    for (int pass = 0; pass < 3; ++pass) {
      var b = pass == 2 ? new SpannableStringBuilder("abc") {} : new SpannableStringBuilder("abc");
      Object high = new Object(), low = new Object(), kept = new Object();
      var removed = new java.util.ArrayList<Object>();
      if (pass == 1) {
        b.setSpan(new SpanWatcher() {
          public void onSpanAdded(Spannable s, Object o, int start, int end) {}
          public void onSpanChanged(Spannable s, Object o, int a, int b, int c, int d) {}
          public void onSpanRemoved(Spannable s, Object o, int start, int end) { removed.add(o); }
        }, 0, 3, Spanned.SPAN_INCLUSIVE_INCLUSIVE);
      }
      int flags = Spanned.SPAN_EXCLUSIVE_EXCLUSIVE | Spanned.SPAN_COMPOSING;
      b.setSpan(high, 0, 2, flags | (2 << Spanned.SPAN_PRIORITY_SHIFT));
      b.setSpan(kept, 1, 2, Spanned.SPAN_INCLUSIVE_EXCLUSIVE);
      b.setSpan(low, 1, 3, flags);
      removeComposingSpans(b);
      check(b.getSpanStart(kept) == 1 && b.getSpanStart(high) < 0 && b.getSpanStart(low) < 0);
      if (pass == 1) check(removed.equals(java.util.List.of(low, high)));
      removeComposingSpans(b);
      check(b.getSpanStart(kept) == 1);
    }
    var c = new Connection();
    c.commitText("Upper. next", 1);
    for (int i = 0; i <= c.getEditable().length(); ++i) {
      c.setSelection(i, i);
      for (int mode : new int[]{TextUtils.CAP_MODE_CHARACTERS, TextUtils.CAP_MODE_WORDS, TextUtils.CAP_MODE_SENTENCES})
        check(c.getCursorCapsMode(mode) == TextUtils.getCapsMode(c.getEditable(), i, mode));
    }
    c.setSelection(11, 7);
    check((c.getCursorCapsMode(TextUtils.CAP_MODE_SENTENCES) & TextUtils.CAP_MODE_SENTENCES) != 0);
    c.setSelection(3, 7);
    check(c.getCursorCapsMode(TextUtils.CAP_MODE_WORDS | TextUtils.CAP_MODE_SENTENCES) == 0);
    check(c.getCursorCapsMode(TextUtils.CAP_MODE_CHARACTERS) == TextUtils.CAP_MODE_CHARACTERS);
    check(new BaseInputConnection(new View(context), false).getCursorCapsMode(TextUtils.CAP_MODE_WORDS) == 0);
  }

  private static void selectionMarkers() {
    var connection = new Connection();
    Editable text = connection.getEditable();
    text.append("First. Second");
    Selection.removeSelection(text);
    // A pair of ordinary spans is not necessarily the selection. The
    // lookup uses identity even when their contents compare equal.
    Object a = new String("same"), b = new String("same");
    text.setSpan(a, 1, 3, Spanned.SPAN_MARK_MARK);
    text.setSpan(b, 4, 6, Spanned.SPAN_MARK_MARK);
    check(text.getSpanStart(a) == 1 && text.getSpanStart(b) == 4);
    check(text.getSpanStart(new String("same")) == -1);
    check(Selection.getSelectionStart(text) == -1 && Selection.getSelectionEnd(text) == -1);
    same(connection.getTextBeforeCursor(3, 0), "");
    same(connection.getTextAfterCursor(3, 0), "Fir");
    text.removeSpan(a);
    check(text.getSpanStart(a) == -1 && text.getSpanStart(b) == 4);
    text.removeSpan(b);
    // Install markers in reverse order and revisit them after growing
    // the span index and removing every style.
    text.setSpan(Selection.SELECTION_END, 7, 7, Spanned.SPAN_POINT_POINT);
    check(Selection.getSelectionStart(text) == -1 && Selection.getSelectionEnd(text) == 7);
    same(connection.getTextBeforeCursor(3, 0), "");
    same(connection.getTextAfterCursor(3, 0), "Sec");
    text.setSpan(Selection.SELECTION_START, 10, 10, Spanned.SPAN_POINT_POINT);
    Object[] style = new Object[32];
    for (int pass = 0; pass < 3; ++pass) {
      check(Selection.getSelectionStart(text) == 10 && Selection.getSelectionEnd(text) == 7);
      same(connection.getTextBeforeCursor(3, 0), "t. ");
      same(connection.getSelectedText(0), "Sec");
      same(connection.getTextAfterCursor(3, 0), "ond");
      check(connection.getCursorCapsMode(TextUtils.CAP_MODE_SENTENCES) == TextUtils.CAP_MODE_SENTENCES);
      if (pass == 0) {
        for (int i = 0; i < style.length; ++i) {
          style[i] = new Object();
          text.setSpan(style[i], 0, 3, Spanned.SPAN_MARK_POINT);
        }
      } else if (pass == 1) {
        for (Object span : style) text.removeSpan(span);
      }
    }
    Selection.removeSelection(text);
    check(Selection.getSelectionStart(text) == -1 && Selection.getSelectionEnd(text) == -1);
    same(connection.getTextBeforeCursor(3, 0), "");
    same(connection.getTextAfterCursor(3, 0), "Fir");
    Selection.setSelection(text, 10, 7);
    same(connection.getTextBeforeCursor(3, 0), "t. ");
    same(connection.getTextAfterCursor(3, 0), "ond");

    // A subclass may present a different selection from its stored markers.
    var custom = new SpannableStringBuilder("First. Second") {
      @Override public int getSpanStart(Object what) {
        if (what == Selection.SELECTION_START) return 10;
        if (what == Selection.SELECTION_END) return 7;
        return super.getSpanStart(what);
      }
    };
    Selection.setSelection(custom, 1, 3);
    var alternate = new Connection() {
      @Override public Editable getEditable() { return custom; }
    };
    same(alternate.getTextBeforeCursor(3, 0), "t. ");
    same(alternate.getTextAfterCursor(3, 0), "ond");
    check(alternate.getCursorCapsMode(TextUtils.CAP_MODE_SENTENCES) == TextUtils.CAP_MODE_SENTENCES);
  }

  private static void styledSelection() {
    for (int count : new int[]{1, 12, 22, 50}) {
      for (int position : new int[]{0, count / 2, count}) {
        var connection = new Connection();
        Editable text = connection.getEditable();
        text.append("First. Second");
        Selection.removeSelection(text);
        for (int i = 0; i <= count; ++i) {
          if (i == position) Selection.setSelection(text, 10, 7);
          if (i < count) text.setSpan(new Object(), 0, 5, Spanned.SPAN_MARK_MARK);
        }
        check(connection.getCursorCapsMode(TextUtils.CAP_MODE_SENTENCES) == TextUtils.CAP_MODE_SENTENCES);
        same(connection.getTextBeforeCursor(3, 0), "t. ");
        same(connection.getTextAfterCursor(3, 0), "ond");
        Selection.setSelection(text, 10);
        check(connection.getCursorCapsMode(TextUtils.CAP_MODE_SENTENCES) == 0);
        text.removeSpan(Selection.SELECTION_END);
        check(connection.getCursorCapsMode(TextUtils.CAP_MODE_SENTENCES)
            == TextUtils.getCapsMode(text, 0, TextUtils.CAP_MODE_SENTENCES));
      }
    }
  }

  private static void cursorEdits() {
    // The plain built-in editor and a subclass must move the same selection.
    String text = "A\nBCde";
    for (int start = 0; start <= text.length(); ++start)
      for (int end = start; end <= text.length(); ++end)
        for (int a = 0; a <= text.length(); ++a)
          for (int b = 0; b <= text.length(); ++b)
            for (String value : new String[]{"", "X", "ab\ncd"}) {
              var plain = new SpannableStringBuilder(text);
              var custom = new SpannableStringBuilder(text) {};
              Selection.setSelection(plain, a, b);
              Selection.setSelection(custom, a, b);
              plain.replace(start, end, value);
              custom.replace(start, end, value);
              check(Selection.getSelectionStart(plain) == Selection.getSelectionStart(custom));
              check(Selection.getSelectionEnd(plain) == Selection.getSelectionEnd(custom));
              check(plain.toString().contentEquals(custom));
            }
  }

  private static void windows() {
    var info = new EditorInfo();
    String large = "A\ud83d\ude04z".repeat(2050);
    for (int i = 0; i <= large.length(); i += 4) {
      info.initialSelStart = info.initialSelEnd = i;
      info.setInitialSurroundingText(large);
      var context = info.getInitialSurroundingText(10000, 10000, 0);
      int offset = context.getOffset(), length = context.getText().length();
      check(context.getSelectionStart() + offset == i && length <= 2048 && length >= 2046);
      same(context.getText(), large.substring(offset, offset + length));
      check(!Character.isLowSurrogate(context.getText().charAt(0)));
      check(!Character.isHighSurrogate(context.getText().charAt(length - 1)));
    }
    info.initialSelStart = 3000;
    info.initialSelEnd = 4600;
    info.setInitialSurroundingText(large);
    check(info.getInitialSelectedText(0) == null);
    same(info.getInitialTextBeforeCursor(12, 0), large.substring(2988, 3000));
    same(info.getInitialTextAfterCursor(12, 0), large.substring(4600, 4612));
  }
  public static void main(String[] args) {
    composing();
    unicode();
    snapshots();
    cleanUp();
    selectionMarkers();
    styledSelection();
    cursorEdits();
    windows();
    System.out.println("CASES editor composition " + checks);
  }
}
