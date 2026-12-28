package android.view.inputmethod;
public interface InputConnection {
  int GET_TEXT_WITH_STYLES = 1;
  CharSequence getTextBeforeCursor(int length, int flags);
  CharSequence getTextAfterCursor(int length, int flags);
  CharSequence getSelectedText(int flags);
  int getCursorCapsMode(int modes);
  boolean deleteSurroundingText(int before, int after);
  default boolean deleteSurroundingTextInCodePoints(int before, int after) { return false; }
  default SurroundingText getSurroundingText(int before, int after, int flags) {
    CharSequence left = getTextBeforeCursor(SurroundingText.length(before), flags);
    CharSequence right = getTextAfterCursor(SurroundingText.length(after), flags);
    if (left == null || right == null) return null;
    CharSequence selected = getSelectedText(flags);
    if (selected == null) selected = "";
    return new SurroundingText(android.text.TextUtils.concat(left, selected, right),
        left.length(), left.length() + selected.length(), -1);
  }
  boolean setComposingText(CharSequence text, int newCursorPosition);
  boolean setComposingRegion(int start, int end);
  boolean finishComposingText();
  boolean commitText(CharSequence text, int newCursorPosition);
  boolean setSelection(int start, int end);
  boolean sendKeyEvent(android.view.KeyEvent event);
  boolean performEditorAction(int action);
  boolean beginBatchEdit();
  boolean endBatchEdit();
  boolean performPrivateCommand(String action, android.os.Bundle data);
  boolean requestCursorUpdates(int mode);
  android.os.Handler getHandler();
  void closeConnection();
  // AOSP declares it abstract; a default keeps connections written against older levels loading.
  default ExtractedText getExtractedText(ExtractedTextRequest request, int flags) { return null; }
}
