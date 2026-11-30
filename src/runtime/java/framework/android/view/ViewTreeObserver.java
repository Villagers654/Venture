package android.view;
public final class ViewTreeObserver {
  public interface OnGlobalLayoutListener {
    void onGlobalLayout();
  }
  public interface OnPreDrawListener {
    boolean onPreDraw();
  }
  public interface OnDrawListener {
    void onDraw();
  }
  public interface OnTouchModeChangeListener {
    void onTouchModeChanged(boolean isInTouchMode);
  }
  // AOSP's other listener kinds. Lumenoir's Compose views register scroll and
  // focus listeners at start (GitHub #196); Venture keeps them and never
  // scrolls or moves focus on its own.
  public interface OnScrollChangedListener {
    void onScrollChanged();
  }
  public interface OnGlobalFocusChangeListener {
    void onGlobalFocusChanged(View oldFocus, View newFocus);
  }
  public interface OnWindowFocusChangeListener {
    void onWindowFocusChanged(boolean hasFocus);
  }
  public interface OnWindowAttachListener {
    void onWindowAttached();
    void onWindowDetached();
  }
  private final java.util.List<Object> otherListeners = new java.util.concurrent.CopyOnWriteArrayList<>();
  public void addOnScrollChangedListener(OnScrollChangedListener l) { otherListeners.add(l); }
  public void removeOnScrollChangedListener(OnScrollChangedListener l) { otherListeners.remove(l); }
  public void addOnGlobalFocusChangeListener(OnGlobalFocusChangeListener l) { otherListeners.add(l); }
  public void removeOnGlobalFocusChangeListener(OnGlobalFocusChangeListener l) { otherListeners.remove(l); }
  public void addOnWindowFocusChangeListener(OnWindowFocusChangeListener l) { otherListeners.add(l); }
  public void removeOnWindowFocusChangeListener(OnWindowFocusChangeListener l) { otherListeners.remove(l); }
  public void addOnWindowAttachListener(OnWindowAttachListener l) { otherListeners.add(l); }
  public void removeOnWindowAttachListener(OnWindowAttachListener l) { otherListeners.remove(l); }
  public void addOnTouchModeChangeListener(OnTouchModeChangeListener l) { otherListeners.add(l); }
  public void removeOnTouchModeChangeListener(OnTouchModeChangeListener l) { otherListeners.remove(l); }
  public final void dispatchOnScrollChanged() {
    for (var l : otherListeners) if (l instanceof OnScrollChangedListener s) s.onScrollChanged();
  }
  private final java.util.List<OnGlobalLayoutListener> listeners =
      new java.util.concurrent.CopyOnWriteArrayList<>();
  public void addOnGlobalLayoutListener(OnGlobalLayoutListener l) {
    listeners.add(l);
  }
  public void removeOnGlobalLayoutListener(OnGlobalLayoutListener l) {
    listeners.remove(l);
  }
  public void removeGlobalOnLayoutListener(OnGlobalLayoutListener l) {
    listeners.remove(l);
  }
  private final java.util.List<OnPreDrawListener> preDrawListeners =
      new java.util.concurrent.CopyOnWriteArrayList<>();
  private final java.util.List<OnDrawListener> drawListeners =
      new java.util.concurrent.CopyOnWriteArrayList<>();
  public void addOnPreDrawListener(OnPreDrawListener l) { preDrawListeners.add(l); }
  public void removeOnPreDrawListener(OnPreDrawListener l) { preDrawListeners.remove(l); }
  public void addOnDrawListener(OnDrawListener l) { drawListeners.add(l); }
  public void removeOnDrawListener(OnDrawListener l) { drawListeners.remove(l); }
  // AOSP: every listener runs; any false return cancels this draw.
  public final boolean dispatchOnPreDraw() {
    boolean cancel = false;
    for (var l : preDrawListeners) cancel |= !l.onPreDraw();
    return cancel;
  }
  public final void dispatchOnDraw() {
    for (var l : drawListeners) l.onDraw();
  }
  // One traversal: layout, then the draw pass; there is no rendering, so a cancelled draw
  // is not retried.
  void dispatchTraversal() {
    dispatchOnGlobalLayout();
    if (!dispatchOnPreDraw()) dispatchOnDraw();
  }
  public boolean isAlive() {
    return true;
  }
  public void dispatchOnGlobalLayout() {
    for (var l : listeners) l.onGlobalLayout();
  }
}
