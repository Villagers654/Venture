package android.view;
import android.R;
import android.animation.StateListAnimator;
import android.util.FloatProperty;
import android.util.Property;
import android.content.Context;
import android.graphics.Matrix;
import android.graphics.Point;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;
import android.os.Handler;
import android.os.Parcel;
import android.os.Parcelable;
import android.view.animation.Animation;
import android.view.animation.AnimationUtils;
import android.view.animation.Transformation;
import android.util.AttributeSet;
public class View implements ViewParent, Drawable.Callback {
  public static final int VISIBLE = 0, INVISIBLE = 4, GONE = 8, NO_ID = -1,
                          SYSTEM_UI_FLAG_FULLSCREEN = 4, SYSTEM_UI_FLAG_HIDE_NAVIGATION = 2,
                          SYSTEM_UI_FLAG_LOW_PROFILE = 1, SYSTEM_UI_FLAG_LAYOUT_STABLE = 256,
                          SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION = 512,
                          SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN = 1024, SYSTEM_UI_FLAG_IMMERSIVE = 2048,
                          SYSTEM_UI_FLAG_IMMERSIVE_STICKY = 4096;
  private final Context context;
  private int id = -1, visibility, systemUi, width = 1920, height = 1080;
  private int left, top;
  private float translationX, translationY;
  public float getX() { return left + translationX; }
  public float getY() { return top + translationY; }
  public void setX(float x) { translationX = x - left; }
  public void setY(float y) { translationY = y - top; }
  public float getTranslationX() { return translationX; }
  public float getTranslationY() { return translationY; }
  public void setTranslationX(float x) { translationX = x; }
  public void setTranslationY(float y) { translationY = y; }
  public static class BaseSavedState extends AbsSavedState {
    public BaseSavedState(Parcelable state) { super(state); }
    public BaseSavedState(Parcel source) { super(source); }
    public BaseSavedState(Parcel source, ClassLoader loader) { super(source, loader); }
    @Override public void writeToParcel(Parcel dest, int flags) { super.writeToParcel(dest, flags); }
    public static final Parcelable.Creator<BaseSavedState> CREATOR = new Parcelable.ClassLoaderCreator<>() {
      public BaseSavedState createFromParcel(Parcel source) { return new BaseSavedState(source); }
      public BaseSavedState createFromParcel(Parcel source, ClassLoader loader) { return new BaseSavedState(source, loader); }
      public BaseSavedState[] newArray(int size) { return new BaseSavedState[size]; }
    };
  }
  protected Parcelable onSaveInstanceState() { return AbsSavedState.EMPTY_STATE; }
  protected void onRestoreInstanceState(Parcelable state) {
    if (state != null && state != AbsSavedState.EMPTY_STATE)
      throw new IllegalArgumentException("Unexpected view state " + state.getClass());
  }

  public interface OnLayoutChangeListener {
    void onLayoutChange(View view, int left, int top, int right, int bottom, int oldLeft,
        int oldTop, int oldRight, int oldBottom);
  }
  public interface OnCapturedPointerListener {
    boolean onCapturedPointer(View view, MotionEvent event);
  }
  public interface OnGenericMotionListener {
    boolean onGenericMotion(View view, MotionEvent event);
  }
  private OnGenericMotionListener genericMotionListener;
  public void setOnGenericMotionListener(OnGenericMotionListener listener) {
    genericMotionListener = listener;
  }
  public boolean dispatchGenericMotionEvent(MotionEvent event) {
    return (genericMotionListener != null && genericMotionListener.onGenericMotion(this, event))
        || onGenericMotionEvent(event);
  }
  private OnCapturedPointerListener capturedPointerListener;
  public void setOnCapturedPointerListener(OnCapturedPointerListener listener) {
    capturedPointerListener = listener;
  }
  public boolean dispatchCapturedPointerEvent(MotionEvent event) {
    return capturedPointerListener != null
        && capturedPointerListener.onCapturedPointer(this, event);
  }
  private boolean captureUnavailableReported;
  public void requestPointerCapture() {
    // AOSP View.requestPointerCapture requests capture from ViewRootImpl; the
    // request does not itself grant capture. There is no host mouse adapter yet.
    if (attached && !captureUnavailableReported) {
      captureUnavailableReported = true;
      android.util.Log.w("View", "Pointer capture unavailable: no host mouse adapter");
    }
  }
  public boolean hasPointerCapture() {
    return false;
  }
  public void releasePointerCapture() {
    // No capture can be granted by this backend, so none needs releasing.
  }
  private PointerIcon pointerIcon;
  private boolean pointerIconUnavailableReported;
  public void setPointerIcon(PointerIcon icon) {
    pointerIcon = icon;
    if (attached && !pointerIconUnavailableReported) {
      pointerIconUnavailableReported = true;
      android.util.Log.w("View", "Pointer icon display unavailable: no host mouse adapter");
    }
  }
  public PointerIcon getPointerIcon() {
    return pointerIcon;
  }
  public PointerIcon onResolvePointerIcon(MotionEvent event, int pointerIndex) {
    return pointerIcon;
  }
  // Share empty arrays until the first registration. Each dispatch keeps
  // its own snapshot, so callbacks may add or remove listeners, even during
  // a nested layout. Never hold the mutation lock while dispatching.
  private static final OnLayoutChangeListener[] NO_LAYOUT = {};
  private static final OnAttachStateChangeListener[] NO_ATTACH = {};
  private static final OnUnhandledKeyEventListener[] NO_KEYS = {};
  private static <T> T[] appended(T[] old, T listener) {
    T[] result = java.util.Arrays.copyOf(old, old.length + 1);
    result[old.length] = listener;
    return result;
  }
  private static <T> T[] without(T[] old, T listener, T[] empty) {
    for (int i = 0; i < old.length; ++i) {
      if (!java.util.Objects.equals(listener, old[i])) continue;
      if (old.length == 1) return empty;
      T[] result = java.util.Arrays.copyOf(old, old.length - 1);
      if (i < result.length) System.arraycopy(old, i + 1, result, i, result.length - i);
      return result;
    }
    return old;
  }
  private volatile OnLayoutChangeListener[] layoutListeners = NO_LAYOUT;
  public void addOnLayoutChangeListener(OnLayoutChangeListener listener) {
    synchronized (this) {
      for (var current : layoutListeners) if (java.util.Objects.equals(listener, current)) return;
      layoutListeners = appended(layoutListeners, listener);
    }
  }
  public void removeOnLayoutChangeListener(OnLayoutChangeListener listener) {
    synchronized (this) {
      layoutListeners = without(layoutListeners, listener, NO_LAYOUT);
    }
  }
  private boolean focus, attached, enabled = true, focusable, focusableInTouchMode, keepScreenOn,
                                   willNotDraw;
  private CharSequence description, stateDescription;
  public CharSequence getAccessibilityClassName() { return View.class.getName(); }
  public void setStateDescription(CharSequence value) { stateDescription = value; }
  public CharSequence getStateDescription() { return stateDescription; }
  private java.util.List<android.graphics.Rect> gestureExclusions = java.util.List.of();
  public void setSystemGestureExclusionRects(java.util.List<android.graphics.Rect> rects) {
    gestureExclusions = java.util.List.copyOf(rects);
  }
  public java.util.List<android.graphics.Rect> getSystemGestureExclusionRects() {
    return gestureExclusions;
  }
  // AOSP View.java, IMPORTANT_FOR_AUTOFILL_* (API 26): this is a view policy,
  // independent of whether the device supplies an AutofillManager service.
  public static final int IMPORTANT_FOR_AUTOFILL_AUTO = 0, IMPORTANT_FOR_AUTOFILL_YES = 1,
      IMPORTANT_FOR_AUTOFILL_NO = 2, IMPORTANT_FOR_AUTOFILL_YES_EXCLUDE_DESCENDANTS = 4,
      IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS = 8;
  private int importantForAutofill;
  public int getImportantForAutofill() { return importantForAutofill; }
  public void setImportantForAutofill(int mode) {
    if (mode != 0 && mode != 1 && mode != 2 && mode != 4 && mode != 8)
      throw new IllegalArgumentException("Invalid autofill importance mode");
    importantForAutofill = mode;
  }
  private ViewGroup.LayoutParams params;
  ViewParent parent;
  private OnSystemUiVisibilityChangeListener systemListener;
  private OnFocusChangeListener focusListener;
  private volatile ViewTreeObserver observer;
  private Handler handler;
  public View(Context c) {
    context = c;
  }
  public View(Context c, AttributeSet a) {
    this(c);
  }
  public View(Context c, AttributeSet a, int style) {
    this(c);
  }
  public View(Context c, AttributeSet a, int style, int res) {
    this(c);
  }
  public Context getContext() {
    return context;
  }
  // AOSP View: the name that matches shared elements across activity and scene transitions.
  private String transitionName;
  public final void setTransitionName(String name) { transitionName = name; }
  public String getTransitionName() { return transitionName; }
  // AOSP View: IDE layout previews override this; an application view is not a preview.
  public boolean isInEditMode() { return false; }
  // AOSP android12-release View.java gates these inspection records on
  // sDebugViewAttributes. Venture's Settings.Global does not enable
  // debug_view_attributes or debug_view_attributes_application_package.
  // In that mode Android returns before even reading the supplied TypedArray.
  public final void saveAttributeDataForStyleable(Context context, int[] styleable,
      AttributeSet attrs, android.content.res.TypedArray values, int defStyleAttr, int defStyleRes) {
  }
  public java.util.Map<Integer, Integer> getAttributeSourceResourceMap() {
    return new java.util.HashMap<>();
  }
  public int[] getAttributeResolutionStack(int attribute) { return new int[0]; }
  public android.content.res.Resources getResources() {
    return context.getResources();
  }
  public ViewParent getParent() {
    return parent;
  }
  public View getRootView() {
    return parent instanceof View v ? v.getRootView() : this;
  }
  public void requestLayout() {
    layoutRequested = true;
    if (observer == null || dispatchingLayout) return;
    dispatchingLayout = true;
    try {
      observer.dispatchTraversal();
    } finally {
      dispatchingLayout = false;
    }
  }
  private boolean layoutRequested, dispatchingLayout;
  public void forceLayout() {
    layoutRequested = true;
  }
  public boolean isLayoutRequested() {
    return layoutRequested;
  }
  public void postInvalidate() {
    if (attached) post(this::invalidate);
  }
  public void invalidate() {
    if (!willNotDraw)
      com.venture.runtime.RuntimeEnvironment.trace(
          "View.invalidate: Java canvas drawing unavailable");
  }
  public int getWidth() {
    return width;
  }
  public int getLeft() {
    return left;
  }
  public int getTop() {
    return top;
  }
  public int getRight() {
    return left + width;
  }
  public int getBottom() {
    return top + height;
  }
  public void getHitRect(Rect out) {
    // Detached views use their layout frame. Attached views map the
    // local edges into their parent's coordinates using truncation.
    if (!attached || (translationX == 0 && translationY == 0)) {
      out.set(left, top, left + width, top + height);
    } else {
      out.set(left + (int) translationX, top + (int) translationY,
          left + (int) (width + translationX), top + (int) (height + translationY));
    }
  }

  public final boolean getLocalVisibleRect(Rect out) {
    if (width <= 0 || height <= 0) return false;
    if (parent == null) {
      out.set(scrollX, scrollY, scrollX + width, scrollY + height);
      return true;
    }
    // Map the clipped edges back to this view's scrolled drawing origin.
    // A custom parent can reenter this method, so the offset belongs to this call.
    Point origin = new Point(-scrollX, -scrollY);
    out.set(0, 0, width, height);
    if (!parent.getChildVisibleRect(this, out, origin)) return false;
    out.offset(-origin.x, -origin.y);
    return true;
  }

  // Translation is the property transform supported by this renderer.
  // Returning a separate matrix keeps callers from mutating the view.
  public Matrix getMatrix() {
    Matrix result = new Matrix();
    result.setTranslate(translationX, translationY);
    return result;
  }
  public void transformMatrixToGlobal(Matrix matrix) {
    if (parent instanceof View p) {
      p.transformMatrixToGlobal(matrix);
      matrix.preTranslate(-(float) p.scrollX, -(float) p.scrollY);
    }
    matrix.preTranslate(getX(), getY());
  }
  public void transformMatrixToLocal(Matrix matrix) {
    if (parent instanceof View p) {
      p.transformMatrixToLocal(matrix);
      matrix.postTranslate(p.scrollX, p.scrollY);
    }
    matrix.postTranslate(-getX(), -getY());
  }

  public void getLocationInWindow(int[] location) {
    if (location == null || location.length < 2) throw new IllegalArgumentException("Location needs two coordinates");
    float x = 0, y = 0;
    for (View view = this; view != null; view = view.parent instanceof View p ? p : null) {
      x += view.getX(); y += view.getY();
    }
    location[0] = Math.round(x); location[1] = Math.round(y);
  }
  public void getLocationOnScreen(int[] location) {
    // Venture's logical Android display has one origin-aligned app window.
    getLocationInWindow(location);
  }
  public void getWindowVisibleDisplayFrame(android.graphics.Rect out) {
    // AOSP 12L View.java: this is the display frame, not this view's bounds.
    // Our logical app window fills the display; no system bars or rendered IME
    // reduce its visible area.
    Display display = getDisplay();
    out.set(0, 0, display.getWidth(), display.getHeight());
  }
  public void getDrawingRect(android.graphics.Rect out) {
    // AOSP 12L View.java: local drawing bounds exclude layout/translation and
    // are offset by the scroll position.
    out.set(scrollX, scrollY, scrollX + width, scrollY + height);
  }
  public int getHeight() {
    return height;
  }
  public int getMeasuredWidth() {
    return measuredWidth & MEASURED_SIZE_MASK;
  }
  public int getMeasuredHeight() {
    return measuredHeight & MEASURED_SIZE_MASK;
  }
  // AOSP 12L View.MeasureSpec: the high two bits carry mode, the low 30 size.
  public static final int MEASURED_SIZE_MASK = 0x00ffffff, MEASURED_STATE_MASK = 0xff000000,
      MEASURED_HEIGHT_STATE_SHIFT = 16, MEASURED_STATE_TOO_SMALL = 0x01000000;
  private int measuredWidth, measuredHeight;
  private boolean measuredOnce;
  public static class MeasureSpec {
    public static final int UNSPECIFIED = 0, EXACTLY = 0x40000000, AT_MOST = 0x80000000;
    public static int makeMeasureSpec(int size, int mode) { return (size & 0x3fffffff) | (mode & 0xc0000000); }
    public static int getMode(int spec) { return spec & 0xc0000000; }
    public static int getSize(int spec) { return spec & 0x3fffffff; }
    public static String toString(int spec) {
      return "MeasureSpec: " + switch (getMode(spec)) {
        case UNSPECIFIED -> "UNSPECIFIED "; case EXACTLY -> "EXACTLY "; case AT_MOST -> "AT_MOST ";
        default -> Integer.toString(getMode(spec)) + " ";
      } + getSize(spec);
    }
  }
  public final void measure(int widthSpec, int heightSpec) { onMeasure(widthSpec, heightSpec); }
  protected void onMeasure(int widthSpec, int heightSpec) {
    setMeasuredDimension(getDefaultSize(getSuggestedMinimumWidth(), widthSpec),
                         getDefaultSize(getSuggestedMinimumHeight(), heightSpec));
  }
  protected final void setMeasuredDimension(int width, int height) {
    measuredWidth = width; measuredHeight = height; measuredOnce = true;
  }
  public int getMeasuredWidthAndState() { return measuredWidth; }
  public int getMeasuredHeightAndState() { return measuredHeight; }
  public int getMeasuredState() { return (measuredWidth & MEASURED_STATE_MASK) | ((measuredHeight >> 16) & 0xff00); }
  protected int getSuggestedMinimumWidth() {
    return background == null ? minWidth : Math.max(minWidth, background.getMinimumWidth());
  }
  protected int getSuggestedMinimumHeight() {
    return background == null ? minHeight : Math.max(minHeight, background.getMinimumHeight());
  }
  public static int getDefaultSize(int size, int spec) { return MeasureSpec.getMode(spec) == 0 ? size : MeasureSpec.getSize(spec); }
  public static int resolveSize(int size, int spec) { return resolveSizeAndState(size, spec, 0) & MEASURED_SIZE_MASK; }
  public static int resolveSizeAndState(int size, int spec, int state) {
    int limit = MeasureSpec.getSize(spec), mode = MeasureSpec.getMode(spec);
    int result = mode == MeasureSpec.EXACTLY ? limit
        : mode == MeasureSpec.AT_MOST && limit < size ? limit | MEASURED_STATE_TOO_SMALL : size;
    return result | (state & MEASURED_STATE_MASK);
  }
  public static int combineMeasuredStates(int current, int next) { return current | next; }
  public void layout(int l, int t, int r, int b) {
    layoutRequested = false;
    int ow = width, oh = height;
    int ol = left, ot = top;
    left = l;
    top = t;
    width = r - l;
    height = b - t;
    onSizeChanged(width, height, ow, oh);
    if (ol != l || ot != t || ow != width || oh != height)
      for (var listener : layoutListeners)
        listener.onLayoutChange(this, l, t, r, b, ol, ot, ol + ow, ot + oh);
  }
  // Direct edge changes update the frame without starting a layout pass.
  public final void setLeftTopRightBottom(int l, int t, int r, int b) {
    int w = r - l, h = b - t;
    if (l == left && t == top && w == width && h == height) return;
    int oldWidth = width, oldHeight = height;
    left = l;
    top = t;
    width = w;
    height = h;
    if (w != oldWidth || h != oldHeight) onSizeChanged(w, h, oldWidth, oldHeight);
    invalidate();
  }
  public final void setLeft(int value) { setLeftTopRightBottom(value, top, left + width, top + height); }
  public final void setRight(int value) { setLeftTopRightBottom(left, top, value, top + height); }
  public final void setTop(int value) { setLeftTopRightBottom(left, value, left + width, top + height); }
  public final void setBottom(int value) { setLeftTopRightBottom(left, top, left + width, value); }
  protected void onSizeChanged(int w, int h, int oldw, int oldh) {}
  public void setId(int value) {
    id = value;
  }
  public int getId() {
    return id;
  }
  @SuppressWarnings("unchecked")
  public <T extends View> T findViewById(int id) {
    return this.id == id ? (T) this : null;
  }
  private int windowVisibility = GONE;
  private boolean aggregatedVisible;
  public void setVisibility(int v) {
    if (visibility == v) return;
    boolean layout = visibility == GONE || v == GONE;
    visibility = v;
    if (layout) requestLayout();
    dispatchVisibilityChanged(this, v);
    updateVisibility();
    invalidate();
  }
  public void setTransitionVisibility(int value) {
    // Transitions temporarily change drawing flags without another layout or
    // visibility callback. A normal visibility dispatch finishes the change.
    visibility = value & (INVISIBLE | GONE);
  }
  public int getVisibility() { return visibility; }
  public int getWindowVisibility() { return attached ? windowVisibility : GONE; }
  public boolean isShown() {
    if (!attached) return false;
    for (View v = this; v != null; v = v.parent instanceof View p ? p : null)
      if (v.visibility != VISIBLE) return false;
    return true;
  }
  protected void dispatchVisibilityChanged(View changedView, int visibility) {
    onVisibilityChanged(changedView, visibility);
  }
  protected void onVisibilityChanged(View changedView, int visibility) {}
  public void dispatchWindowVisibilityChanged(int visibility) {
    windowVisibility = visibility;
    updateAnimationFrame();
    onWindowVisibilityChanged(visibility);
    updateVisibility();
  }
  protected void onWindowVisibilityChanged(int visibility) {}

  // Reevaluate just this subtree. A hidden ancestor cannot be overridden
  // by showing one of its children, even if a callback changes the tree.
  void updateVisibility() {
    boolean visible = attached && windowVisibility == VISIBLE && visibility == VISIBLE
        && (!(parent instanceof View v) || v.aggregatedVisible);
    if (aggregatedVisible == visible) return;
    aggregatedVisible = visible;
    onVisibilityAggregated(visible);
    if (visible && aggregatedVisible) schedulePendingDrawables();
    updateChildVisibility();
  }
  void updateChildVisibility() {}
  public void onVisibilityAggregated(boolean isVisible) {
    setDrawableVisibility(background, isVisible);
    setDrawableVisibility(foreground, isVisible);
  }
  private void setDrawableVisibility(Drawable d, boolean visible) {
    if (d == null) return;
    d.setVisible(visible, false);
    if (!visible) unscheduleDrawable(d);
  }

  private boolean invalidatingDrawable;
  protected boolean verifyDrawable(Drawable who) { return who == background || who == foreground; }
  @Override public void invalidateDrawable(Drawable who) {
    if (who == null || invalidatingDrawable || !verifyDrawable(who)) return;
    // Some view overrides invalidate their own drawable during invalidate().
    invalidatingDrawable = true;
    try {
      invalidate();
    } finally {
      invalidatingDrawable = false;
    }
  }

  private record PendingDrawable(Drawable owner, Runnable task, long when) {}
  private java.util.ArrayList<PendingDrawable> pendingDrawables;
  @Override public void scheduleDrawable(Drawable who, Runnable task, long when) {
    if (who == null || task == null || !verifyDrawable(who)) return;
    if (aggregatedVisible) {
      getHandler().postAtTime(task, who, when);
    } else if (!attached) {
      if (pendingDrawables == null) pendingDrawables = new java.util.ArrayList<>();
      pendingDrawables.add(new PendingDrawable(who, task, when));
    }
  }
  private void schedulePendingDrawables() {
    if (pendingDrawables == null) return;
    var tasks = pendingDrawables;
    pendingDrawables = null;
    for (PendingDrawable task : tasks) scheduleDrawable(task.owner, task.task, task.when);
  }
  @Override public void unscheduleDrawable(Drawable who, Runnable task) {
    if (who == null || task == null) return;
    if (handler != null) handler.removeCallbacks(task, who);
    if (pendingDrawables != null)
      pendingDrawables.removeIf(entry -> entry.owner == who && entry.task == task);
  }
  public void unscheduleDrawable(Drawable who) {
    if (who == null) return;
    if (handler != null) handler.removeCallbacksAndMessages(who);
    if (pendingDrawables != null) pendingDrawables.removeIf(entry -> entry.owner == who);
  }
  private void detachDrawable(Drawable d) {
    if (d == null || d == background || d == foreground) return;
    if (d.getCallback() == this) {
      d.setVisible(false, false);
      d.setCallback(null);
    }
    unscheduleDrawable(d);
  }
  private void bindDrawable(Drawable d) {
    if (d == null) return;
    d.setCallback(this);
    d.setLayoutDirection(getLayoutDirection());
    if (d.isStateful()) d.setState(getDrawableState());
    d.setVisible(aggregatedVisible, true);
  }

  // The mask indexes Android's protected state sets. Resource ID order
  // inside each set also matters to callers that add custom states.
  private static final int WINDOW = 1, SELECTED = 2, FOCUSED = 4, ENABLED = 8,
      PRESSED = 16, ACTIVATED = 32, HOVERED = 64;
  private static final int[][] STATES = new int[128][];
  static {
    int[] flags = {FOCUSED, WINDOW, ENABLED, SELECTED, PRESSED, ACTIVATED, HOVERED};
    int[] ids = {R.attr.state_focused, R.attr.state_window_focused, R.attr.state_enabled,
        R.attr.state_selected, R.attr.state_pressed, R.attr.state_activated, R.attr.state_hovered};
    for (int i = 0; i < STATES.length; ++i) {
      int[] state = new int[Integer.bitCount(i)];
      for (int j = 0, n = 0; j < flags.length; ++j)
        if ((i & flags[j]) != 0) state[n++] = ids[j];
      STATES[i] = state;
    }
  }
  protected static final int[] EMPTY_STATE_SET = STATES[0];
  protected static final int[] WINDOW_FOCUSED_STATE_SET = STATES[1];
  protected static final int[] SELECTED_STATE_SET = STATES[2];
  protected static final int[] SELECTED_WINDOW_FOCUSED_STATE_SET = STATES[3];
  protected static final int[] FOCUSED_STATE_SET = STATES[4];
  protected static final int[] FOCUSED_WINDOW_FOCUSED_STATE_SET = STATES[5];
  protected static final int[] FOCUSED_SELECTED_STATE_SET = STATES[6];
  protected static final int[] FOCUSED_SELECTED_WINDOW_FOCUSED_STATE_SET = STATES[7];
  protected static final int[] ENABLED_STATE_SET = STATES[8];
  protected static final int[] ENABLED_WINDOW_FOCUSED_STATE_SET = STATES[9];
  protected static final int[] ENABLED_SELECTED_STATE_SET = STATES[10];
  protected static final int[] ENABLED_SELECTED_WINDOW_FOCUSED_STATE_SET = STATES[11];
  protected static final int[] ENABLED_FOCUSED_STATE_SET = STATES[12];
  protected static final int[] ENABLED_FOCUSED_WINDOW_FOCUSED_STATE_SET = STATES[13];
  protected static final int[] ENABLED_FOCUSED_SELECTED_STATE_SET = STATES[14];
  protected static final int[] ENABLED_FOCUSED_SELECTED_WINDOW_FOCUSED_STATE_SET = STATES[15];
  protected static final int[] PRESSED_STATE_SET = STATES[16];
  protected static final int[] PRESSED_WINDOW_FOCUSED_STATE_SET = STATES[17];
  protected static final int[] PRESSED_SELECTED_STATE_SET = STATES[18];
  protected static final int[] PRESSED_SELECTED_WINDOW_FOCUSED_STATE_SET = STATES[19];
  protected static final int[] PRESSED_FOCUSED_STATE_SET = STATES[20];
  protected static final int[] PRESSED_FOCUSED_WINDOW_FOCUSED_STATE_SET = STATES[21];
  protected static final int[] PRESSED_FOCUSED_SELECTED_STATE_SET = STATES[22];
  protected static final int[] PRESSED_FOCUSED_SELECTED_WINDOW_FOCUSED_STATE_SET = STATES[23];
  protected static final int[] PRESSED_ENABLED_STATE_SET = STATES[24];
  protected static final int[] PRESSED_ENABLED_WINDOW_FOCUSED_STATE_SET = STATES[25];
  protected static final int[] PRESSED_ENABLED_SELECTED_STATE_SET = STATES[26];
  protected static final int[] PRESSED_ENABLED_SELECTED_WINDOW_FOCUSED_STATE_SET = STATES[27];
  protected static final int[] PRESSED_ENABLED_FOCUSED_STATE_SET = STATES[28];
  protected static final int[] PRESSED_ENABLED_FOCUSED_WINDOW_FOCUSED_STATE_SET = STATES[29];
  protected static final int[] PRESSED_ENABLED_FOCUSED_SELECTED_STATE_SET = STATES[30];
  protected static final int[] PRESSED_ENABLED_FOCUSED_SELECTED_WINDOW_FOCUSED_STATE_SET = STATES[31];

  private boolean pressed, selected, activated, hovered, duplicateParentState;
  private int[] drawableState;
  public final int[] getDrawableState() {
    if (drawableState == null) drawableState = onCreateDrawableState(0);
    return drawableState;
  }
  protected int[] onCreateDrawableState(int extraSpace) {
    if (duplicateParentState && parent instanceof View view)
      return view.onCreateDrawableState(extraSpace);
    int mask = (pressed ? PRESSED : 0) | (enabled ? ENABLED : 0) | (isFocused() ? FOCUSED : 0)
        | (selected ? SELECTED : 0) | (activated ? ACTIVATED : 0) | (hovered ? HOVERED : 0)
        | (hasWindowFocus() ? WINDOW : 0);
    int[] result = STATES[mask];
    return extraSpace == 0 ? result : java.util.Arrays.copyOf(result, result.length + extraSpace);
  }
  protected static int[] mergeDrawableStates(int[] base, int[] additional) {
    int end = base.length;
    while (end > 0 && base[end - 1] == 0) --end;
    System.arraycopy(additional, 0, base, end, additional.length);
    return base;
  }
  public void refreshDrawableState() {
    drawableState = null;
    drawableStateChanged();
    if (parent != null) parent.childDrawableStateChanged(this);
  }
  protected void drawableStateChanged() {
    boolean changed = background != null && background.isStateful() && background.setState(getDrawableState());
    if (foreground != null && foreground.isStateful()) changed |= foreground.setState(getDrawableState());
    if (attached && stateListAnimator != null) stateListAnimator.setState(getDrawableState());
    if (changed) invalidate();
  }
  public boolean isDuplicateParentStateEnabled() { return duplicateParentState; }
  public void setDuplicateParentStateEnabled(boolean value) {
    if (value == duplicateParentState) return;
    if (value && parent instanceof ViewGroup group && group.addStatesFromChildren())
      throw new IllegalStateException("Cannot both collect child states and duplicate the parent state");
    duplicateParentState = value;
    refreshDrawableState();
  }
  public void setPressed(boolean value) {
    if (pressed != value) {
      pressed = value;
      refreshDrawableState();
    }
    dispatchSetPressed(value);
  }
  public boolean isPressed() { return pressed; }
  protected void dispatchSetPressed(boolean pressed) {}
  public void setSelected(boolean value) {
    if (selected == value) return;
    selected = value;
    refreshDrawableState();
    dispatchSetSelected(value);
  }
  public boolean isSelected() { return selected; }
  protected void dispatchSetSelected(boolean selected) {}
  public void setActivated(boolean value) {
    if (activated == value) return;
    activated = value;
    refreshDrawableState();
    dispatchSetActivated(value);
  }
  public boolean isActivated() { return activated; }
  protected void dispatchSetActivated(boolean activated) {}
  public void setHovered(boolean value) {
    if (hovered == value) return;
    hovered = value;
    refreshDrawableState();
    onHoverChanged(value);
  }
  public boolean isHovered() { return hovered; }
  public void onHoverChanged(boolean hovered) {}
  public void jumpDrawablesToCurrentState() {
    if (stateListAnimator != null) stateListAnimator.jumpToCurrentState();
    if (background != null) background.jumpToCurrentState();
    if (foreground != null) foreground.jumpToCurrentState();
  }
  public void drawableHotspotChanged(float x, float y) {
    if (background != null) background.setHotspot(x, y);
    if (foreground != null) foreground.setHotspot(x, y);
    dispatchDrawableHotspotChanged(x, y);
  }
  public void dispatchDrawableHotspotChanged(float x, float y) {}
  public void setEnabled(boolean e) {
    if (e == enabled) return;
    enabled = e;
    refreshDrawableState();
    invalidate();
  }
  public boolean isEnabled() {
    return enabled;
  }
  public void setContentDescription(CharSequence d) {
    description = d;
  }
  public CharSequence getContentDescription() {
    return description;
  }
  public boolean requestFocus() {
    focus = true;
    refreshDrawableState();
    if (focusListener != null)
      focusListener.onFocusChange(this, true);
    return true;
  }
  public void clearFocus() {
    focus = false;
    refreshDrawableState();
    if (focusListener != null)
      focusListener.onFocusChange(this, false);
  }
  public boolean hasFocus() {
    return focus;
  }
  public boolean isFocused() {
    return focus;
  }
  public void setFocusable(boolean b) {
    focusable = b;
  }
  public boolean isFocusable() { return focusable; }
  public void setFocusableInTouchMode(boolean b) {
    focusableInTouchMode = b;
  }
  public void setKeepScreenOn(boolean b) {
    keepScreenOn = b;
  }
  public void setWillNotDraw(boolean b) {
    willNotDraw = b;
  }
  public void setLayoutParams(ViewGroup.LayoutParams p) {
    params = p;
  }
  public ViewGroup.LayoutParams getLayoutParams() {
    return params;
  }
  public Handler getHandler() {
    if (handler == null)
      handler = new Handler(context.getMainLooper());
    return handler;
  }
  public boolean post(Runnable r) {
    return getHandler().post(r);
  }
  public boolean postDelayed(Runnable r, long d) {
    return getHandler().postDelayed(r, d);
  }
  public boolean removeCallbacks(Runnable r) {
    getHandler().removeCallbacks(r);
    return true;
  }
  public void setSystemUiVisibility(int v) {
    // AOSP 12L View.java: this records requested flags. The listener observes
    // system visibility changes, not this setter (UE4 reapplies flags there).
    systemUi = v;
  }
  public int getSystemUiVisibility() {
    return systemUi;
  }
  public void setOnSystemUiVisibilityChangeListener(OnSystemUiVisibilityChangeListener l) {
    systemListener = l;
  }
  public void setOnFocusChangeListener(OnFocusChangeListener l) {
    focusListener = l;
  }
  public ViewTreeObserver getViewTreeObserver() {
    ViewTreeObserver result = observer;
    if (result == null) {
      synchronized (this) {
        if (observer == null) observer = new ViewTreeObserver();
        result = observer;
      }
    }
    return result;
  }
  public Display getDisplay() {
    return new Display();
  }
  public boolean isAttachedToWindow() {
    return attached;
  }
  // The hierarchy shares the root's identity across detach and reattach.
  private volatile android.os.IBinder windowToken;
  private android.os.IBinder rootToken() {
    android.os.IBinder token = windowToken;
    if (token == null) {
      synchronized (this) {
        if (windowToken == null) windowToken = new android.os.Binder();
        token = windowToken;
      }
    }
    return token;
  }
  public android.os.IBinder getWindowToken() {
    return attached ? getRootView().rootToken() : null;
  }
  public android.os.IBinder getApplicationWindowToken() {
    return getWindowToken();
  }
  public void attach() {
    if (attached)
      return;
    attached = true;
    windowVisibility = parent instanceof View v ? v.getWindowVisibility() : VISIBLE;
    updateAnimationFrame();
    onAttachedToWindow();
    if (attached && stateListAnimator != null) attachStateListAnimator();
    if (windowVisibility != GONE) onWindowVisibilityChanged(windowVisibility);
    updateVisibility();
    for (var l : attachListeners) l.onViewAttachedToWindow(this);
    // ViewRootImpl.performTraversals measures and dispatches global layout on
    // the traversal after attachment and surface creation, so measured sizes
    // are still zero in onAttachedToWindow and right after addView. Defer until
    // the whole hosted hierarchy is attached; AGDK uses this callback to publish
    // its initial native content rectangle.
    post(() -> {
      if (!attached)
        return;
      seedMeasurement();
      if (observer != null) observer.dispatchTraversal();
    });
  }
  // Stand in for the traversal's measure pass over this attached subtree.
  // Explicit guest measurement wins; exact LayoutParams sizes are what an
  // EXACTLY child spec yields, otherwise the hosted bounds are the result.
  void seedMeasurement() {
    if (measuredOnce)
      return;
    measuredWidth = params != null && params.width >= 0 ? params.width : width;
    measuredHeight = params != null && params.height >= 0 ? params.height : height;
  }
  public void detach() {
    if (!attached)
      return;
    if (windowVisibility != GONE) {
      windowVisibility = GONE;
      onWindowVisibilityChanged(GONE);
    }
    updateVisibility();
    clearAnimation();
    onDetachedFromWindow();
    attached = false;
    StateListAnimator animator = stateListAnimator;
    if (animator != null) {
      animator.jumpToCurrentState();
      if (!attached && stateListAnimator == animator) animator.setTarget(null);
    }
    for (var l : attachListeners) l.onViewDetachedFromWindow(this);
  }
  protected void onFinishInflate() {}
  protected void onAttachedToWindow() {}
  protected void onDetachedFromWindow() {}
  public void onWindowFocusChanged(boolean focus) { refreshDrawableState(); }
  public boolean dispatchKeyEvent(KeyEvent e) {
    if (keyListener != null && keyListener.onKey(this, e.getKeyCode(), e)) return true;
    // AOSP View.dispatchKeyEvent: an unconsumed listener event reaches the
    // view's key callbacks (TextView delegates those to its editing listener).
    return switch (e.getAction()) {
      case KeyEvent.ACTION_DOWN -> onKeyDown(e.getKeyCode(), e);
      case KeyEvent.ACTION_UP -> onKeyUp(e.getKeyCode(), e);
      default -> false;
    };
  }
  public boolean onKeyDown(int code, KeyEvent event) {
    return false;
  }
  public boolean onKeyUp(int code, KeyEvent event) {
    return false;
  }
  // AOSP: keys reach the focused view before a shown input method takes them
  // (Unity's text field finishes its edit on Back there).
  public boolean dispatchKeyEventPreIme(KeyEvent event) {
    return onKeyPreIme(event.getKeyCode(), event);
  }
  public boolean onKeyPreIme(int code, KeyEvent event) {
    return false;
  }
  // A text editor overrides these (TextView, GameActivity's InputEnabledSurfaceView):
  // the input method asks the view it serves for its connection.
  public boolean onCheckIsTextEditor() {
    return false;
  }
  public android.view.inputmethod.InputConnection onCreateInputConnection(android.view.inputmethod.EditorInfo info) {
    return null;
  }
  public boolean checkInputConnectionProxy(View view) {
    return false;
  }
  public boolean onTouchEvent(MotionEvent e) {
    return false;
  }
  public interface OnDragListener {
    boolean onDrag(View v, DragEvent event);
  }
  private OnDragListener dragListener;
  public void setOnDragListener(OnDragListener listener) {
    dragListener = listener;
  }
  public boolean dispatchDragEvent(DragEvent event) {
    return (enabled && dragListener != null && dragListener.onDrag(this, event))
        || onDragEvent(event);
  }
  public boolean onDragEvent(DragEvent event) {
    return false;
  }
  private OnTouchListener touchListener;
  public void setOnTouchListener(OnTouchListener listener) {
    touchListener = listener;
  }
  public boolean dispatchTouchEvent(MotionEvent event) {
    return (enabled && touchListener != null && touchListener.onTouch(this, event))
        || onTouchEvent(event);
  }
  public boolean onGenericMotionEvent(MotionEvent e) {
    return false;
  }
  // No trackball input reaches a game; AOSP's defaults for apps that forward one.
  public boolean dispatchTrackballEvent(MotionEvent event) {
    return onTrackballEvent(event);
  }
  public boolean onTrackballEvent(MotionEvent event) {
    return false;
  }
  private OnApplyWindowInsetsListener insetsListener;
  public void setOnApplyWindowInsetsListener(OnApplyWindowInsetsListener l) {
    insetsListener = l;
  }
  public WindowInsets getRootWindowInsets() {
    return new WindowInsets(new android.graphics.Rect());
  }
  public WindowInsets onApplyWindowInsets(WindowInsets i) {
    return i;
  }
  public WindowInsets dispatchApplyWindowInsets(WindowInsets i) {
    return insetsListener == null ? onApplyWindowInsets(i)
                                  : insetsListener.onApplyWindowInsets(this, i);
  }
  private Drawable background;
  public void setBackgroundColor(int color) {
    setBackground(new android.graphics.drawable.ColorDrawable(color));
  }
  public void setBackground(Drawable d) {
    if (background == d) return;
    Drawable old = background;
    background = d;
    backgroundResource = 0;
    detachDrawable(old);
    bindDrawable(d);
    requestLayout();
    invalidate();
  }
  public void setBackgroundDrawable(Drawable d) {
    setBackground(d);
  }
  private int backgroundResource;
  public void setBackgroundResource(int resid) {
    if (resid != 0 && resid == backgroundResource) return;
    setBackground(resid == 0 ? null : getContext().getDrawable(resid));
    backgroundResource = resid;
  }
  public Drawable getBackground() {
    return background;
  }
  private volatile WindowInsetsController insetsController;
  public WindowInsetsController getWindowInsetsController() {
    WindowInsetsController result = insetsController;
    if (result == null) {
      synchronized (this) {
        if (insetsController == null) insetsController = new QuestWindowInsetsController();
        result = insetsController;
      }
    }
    return result;
  }
  private OnKeyListener keyListener;
  public void setOnKeyListener(OnKeyListener l) {
    keyListener = l;
  }
  public interface OnKeyListener {
    boolean onKey(View v, int keyCode, KeyEvent event);
  }
  private volatile OnAttachStateChangeListener[] attachListeners = NO_ATTACH;
  public void addOnAttachStateChangeListener(OnAttachStateChangeListener listener) {
    synchronized (this) {
      attachListeners = appended(attachListeners, listener);
    }
  }
  public void removeOnAttachStateChangeListener(OnAttachStateChangeListener listener) {
    synchronized (this) {
      attachListeners = without(attachListeners, listener, NO_ATTACH);
    }
  }
  public interface OnAttachStateChangeListener {
    void onViewAttachedToWindow(View v);
    void onViewDetachedFromWindow(View v);
  }
  // API 28. AndroidX ViewCompat registers one for AppCompat's key handling; a
  // Quest has no soft keyboard events to route, so the listeners only register.
  private volatile OnUnhandledKeyEventListener[] unhandledKeyListeners = NO_KEYS;
  public void addOnUnhandledKeyEventListener(OnUnhandledKeyEventListener listener) {
    synchronized (this) {
      unhandledKeyListeners = appended(unhandledKeyListeners, listener);
    }
  }
  public void removeOnUnhandledKeyEventListener(OnUnhandledKeyEventListener listener) {
    synchronized (this) {
      unhandledKeyListeners = without(unhandledKeyListeners, listener, NO_KEYS);
    }
  }
  public interface OnUnhandledKeyEventListener {
    boolean onUnhandledKeyEvent(View v, KeyEvent event);
  }
  private static final java.util.concurrent.atomic.AtomicInteger nextId =
      new java.util.concurrent.atomic.AtomicInteger(1);
  public static int generateViewId() {
    for (;;) {
      int id = nextId.get();
      if (nextId.compareAndSet(id, id == 0xffffff ? 1 : id + 1))
        return id;
    }
  }
  private Object tag;
  private java.util.Map<Integer, Object> tags;
  public void setTag(Object value) {
    tag = value;
  }
  public Object getTag() {
    return tag;
  }
  public void setTag(int key, Object value) {
    if (value == null) {
      if (tags != null) tags.remove(key);
    } else {
      if (tags == null) tags = new java.util.HashMap<>();
      tags.put(key, value);
    }
  }
  public Object getTag(int key) {
    return tags == null ? null : tags.get(key);
  }
  private Drawable foreground;
  private int paddingLeft, paddingTop, paddingRight, paddingBottom, minWidth, minHeight;
  private boolean fitsSystemWindows;
  public void setForeground(Drawable d) {
    if (foreground == d) return;
    Drawable old = foreground;
    foreground = d;
    detachDrawable(old);
    bindDrawable(d);
    invalidate();
  }
  public Drawable getForeground() {
    return foreground;
  }
  public static final int LAYOUT_DIRECTION_LTR = 0, LAYOUT_DIRECTION_RTL = 1,
      LAYOUT_DIRECTION_INHERIT = 2, LAYOUT_DIRECTION_LOCALE = 3;
  private int direction = LAYOUT_DIRECTION_INHERIT, resolvedDirection;
  private boolean relativePadding;

  public void setLayoutDirection(int value) {
    value &= 3;
    if (value == direction) return;
    direction = value;
    updateLayoutDirection();
  }
  public boolean canResolveLayoutDirection() {
    return direction != LAYOUT_DIRECTION_INHERIT || parent != null && parent.canResolveLayoutDirection();
  }
  public boolean isLayoutDirectionResolved() { return canResolveLayoutDirection(); }
  public int getLayoutDirection() { return resolvedDirection; }
  void updateLayoutDirection() {
    int value = switch (direction) {
      case LAYOUT_DIRECTION_INHERIT -> parent != null ? parent.getLayoutDirection() : LAYOUT_DIRECTION_LTR;
      case LAYOUT_DIRECTION_LOCALE -> android.text.TextUtils.getLayoutDirectionFromLocale(java.util.Locale.getDefault());
      default -> direction;
    };
    if (value == resolvedDirection) return;
    resolvedDirection = value;
    if (relativePadding) {
      int left = paddingLeft;
      paddingLeft = paddingRight;
      paddingRight = left;
    }
    if (background != null) background.setLayoutDirection(value);
    if (foreground != null) foreground.setLayoutDirection(value);
    onRtlPropertiesChanged(value);
    updateChildDirections();
    requestLayout();
    invalidate();
  }
  void updateChildDirections() {}
  public void onRtlPropertiesChanged(int direction) {}
  public boolean isPaddingRelative() { return relativePadding; }
  public int getPaddingStart() { return resolvedDirection == LAYOUT_DIRECTION_RTL ? paddingRight : paddingLeft; }
  public int getPaddingEnd() { return resolvedDirection == LAYOUT_DIRECTION_RTL ? paddingLeft : paddingRight; }
  public void setPaddingRelative(int start, int top, int end, int bottom) {
    relativePadding = true;
    if (resolvedDirection == LAYOUT_DIRECTION_RTL) applyPadding(end, top, start, bottom);
    else applyPadding(start, top, end, bottom);
  }
  public void setPadding(int l, int t, int r, int b) {
    relativePadding = false;
    applyPadding(l, t, r, b);
  }
  private void applyPadding(int l, int t, int r, int b) {
    if (paddingLeft == l && paddingTop == t && paddingRight == r && paddingBottom == b) return;
    paddingLeft = l;
    paddingTop = t;
    paddingRight = r;
    paddingBottom = b;
    requestLayout();
    invalidate();
  }
  public int getPaddingLeft() {
    return paddingLeft;
  }
  public int getPaddingTop() {
    return paddingTop;
  }
  public int getPaddingRight() {
    return paddingRight;
  }
  public int getPaddingBottom() {
    return paddingBottom;
  }
  public void setMinimumWidth(int w) {
    minWidth = w;
  }
  public int getMinimumWidth() {
    return minWidth;
  }
  public void setMinimumHeight(int h) {
    minHeight = h;
  }
  public int getMinimumHeight() {
    return minHeight;
  }
  public boolean isLaidOut() {
    return isAttachedToWindow() && width > 0 && height > 0;
  }
  public void setFitsSystemWindows(boolean f) {
    fitsSystemWindows = f;
  }
  public boolean getFitsSystemWindows() {
    return fitsSystemWindows;
  }
  public int getWindowSystemUiVisibility() {
    return getRootView().getSystemUiVisibility();
  }
  public void requestApplyInsets() {
    if (attached)
      post(() -> dispatchApplyWindowInsets(getRootWindowInsets()));
  }
  public void requestFitSystemWindows() {
    requestApplyInsets();
  }
  // Venture has no ViewRoot drawing traversal. Drive legacy animation callbacks
  // on the view's Looper, without overwriting its persistent property transforms.
  public static final Property<View, Float> ALPHA =
      new FloatProperty<>("alpha") {
        @Override public Float get(View view) { return view.getAlpha(); }
        @Override public void setValue(View view, float value) { view.setAlpha(value); }
      };
  public static final Property<View, Float> X =
      new FloatProperty<>("x") {
        @Override public Float get(View view) { return view.getX(); }
        @Override public void setValue(View view, float value) { view.setX(value); }
      };
  public static final Property<View, Float> Y =
      new FloatProperty<>("y") {
        @Override public Float get(View view) { return view.getY(); }
        @Override public void setValue(View view, float value) { view.setY(value); }
      };
  public static final Property<View, Float> TRANSLATION_X =
      new FloatProperty<>("translationX") {
        @Override public Float get(View view) { return view.getTranslationX(); }
        @Override public void setValue(View view, float value) { view.setTranslationX(value); }
      };
  public static final Property<View, Float> TRANSLATION_Y =
      new FloatProperty<>("translationY") {
        @Override public Float get(View view) { return view.getTranslationY(); }
        @Override public void setValue(View view, float value) { view.setTranslationY(value); }
      };

  private StateListAnimator stateListAnimator;
  public StateListAnimator getStateListAnimator() { return stateListAnimator; }
  public void setStateListAnimator(StateListAnimator animator) {
    if (animator == stateListAnimator) return;
    StateListAnimator old = stateListAnimator;
    stateListAnimator = animator;
    if (old != null) old.setTarget(null);
    // A cancellation listener may have installed another selector.
    if (attached && animator != null && stateListAnimator == animator) attachStateListAnimator();
  }
  private void attachStateListAnimator() {
    StateListAnimator animator = stateListAnimator;
    animator.setTarget(this);
    if (stateListAnimator == animator && attached) animator.setState(getDrawableState());
  }

  private Animation animation;
  private Runnable animationFrame;
  private boolean animationPosted;

  private void updateAnimationFrame() {
    if (animationFrame == null) return;
    if (attached && windowVisibility == VISIBLE) {
      if (animationPosted) return;
      animationPosted = true;
      postOnAnimation(animationFrame);
    } else if (animationPosted) {
      removeCallbacks(animationFrame);
      animationPosted = false;
    }
  }

  protected void onAnimationStart() {}
  protected void onAnimationEnd() {}
  public void postInvalidateOnAnimation() { postOnAnimation(this::invalidate); }
  public void postInvalidateOnAnimation(int left, int top, int right, int bottom) {
    postInvalidateOnAnimation();
  }
  public Animation getAnimation() { return animation; }
  public void startAnimation(Animation next) {
    next.start();
    setAnimation(next);
  }
  public void setAnimation(Animation next) {
    if (animationPosted) removeCallbacks(animationFrame);
    animationPosted = false;
    animation = next;
    animationFrame = null;
    if (next == null) return;
    next.reset();
    animationFrame = new Runnable() {
      final Transformation frame = new Transformation();
      public void run() {
        if (this != animationFrame) return;
        animationPosted = false;
        if (!attached || windowVisibility != VISIBLE) return;
        if (!next.isInitialized()) {
          View container = parent instanceof View v ? v : View.this;
          next.initialize(getWidth(), getHeight(), container.getWidth(), container.getHeight());
          onAnimationStart();
          if (this != animationFrame) return;
        }
        frame.clear();
        boolean more = next.getTransformation(AnimationUtils.currentAnimationTimeMillis(), frame);
        // A listener can replace or clear this animation during the frame.
        if (this != animationFrame) return;
        if (more) updateAnimationFrame();
        else {
          if (animationPosted) removeCallbacks(this);
          animationPosted = false;
          animationFrame = null;
          if (!next.getFillAfter()) animation = null;
          onAnimationEnd();
        }
      }
    };
    updateAnimationFrame();
  }
  public void clearAnimation() {
    Animation previous = animation;
    setAnimation(null);
    if (previous != null && previous.hasStarted() && !previous.hasEnded()) previous.cancel();
  }
  public void postOnAnimation(Runnable r) {
    postOnAnimationDelayed(r, 0);
  }
  public void postOnAnimationDelayed(Runnable r, long delay) {
    long period =
        Math.max(1, Math.round(1000f / com.venture.runtime.RuntimeEnvironment.get().refreshRate));
    long now = android.os.SystemClock.uptimeMillis();
    getHandler().postAtTime(r, ((now + Math.max(0, delay)) / period + 1) * period);
  }
  public interface OnApplyWindowInsetsListener {
    WindowInsets onApplyWindowInsets(View v, WindowInsets i);
  }
  public interface OnSystemUiVisibilityChangeListener {
    void onSystemUiVisibilityChange(int visibility);
  }
  public interface OnFocusChangeListener {
    void onFocusChange(View v, boolean focus);
  }
  public interface OnClickListener {
    void onClick(View v);
  }
  public interface OnCreateContextMenuListener {
    void onCreateContextMenu(ContextMenu menu, View view, ContextMenu.ContextMenuInfo info);
  }
  private OnCreateContextMenuListener contextMenuListener;
  public void setOnCreateContextMenuListener(OnCreateContextMenuListener listener) {
    contextMenuListener = listener;
  }
  public void createContextMenu(ContextMenu menu) {
    if (contextMenuListener != null)
      contextMenuListener.onCreateContextMenu(menu, this, null);
  }
  public static class AccessibilityDelegate {
    public boolean dispatchPopulateAccessibilityEvent(
        View host, android.view.accessibility.AccessibilityEvent event) {
      return false;
    }
    public void onInitializeAccessibilityEvent(
        View host, android.view.accessibility.AccessibilityEvent event) {
      event.setClassName(host.getClass().getName());
      event.setContentDescription(host.getContentDescription());
    }
    public void onPopulateAccessibilityEvent(
        View host, android.view.accessibility.AccessibilityEvent event) {}
    public boolean onRequestSendAccessibilityEvent(
        ViewGroup host, View child, android.view.accessibility.AccessibilityEvent event) {
      return true;
    }
    public void sendAccessibilityEvent(View host, int type) {
      sendAccessibilityEventUnchecked(
          host, android.view.accessibility.AccessibilityEvent.obtain(type));
    }
    public void sendAccessibilityEventUnchecked(
        View host, android.view.accessibility.AccessibilityEvent event) {
      // AccessibilityManager reports disabled until a host accessibility
      // service exists.
      com.venture.runtime.RuntimeEnvironment.trace(
          "Accessibility event: no enabled host service");
    }
    public boolean performAccessibilityAction(View host, int action, android.os.Bundle arguments) {
      return false;
    }
  }
  private AccessibilityDelegate accessibilityDelegate;
  public void setAccessibilityDelegate(AccessibilityDelegate delegate) {
    accessibilityDelegate = delegate;
  }
  public AccessibilityDelegate getAccessibilityDelegate() {
    return accessibilityDelegate;
  }
  private OnClickListener clickListener;
  private boolean clickable, longClickable;
  public void setOnClickListener(OnClickListener listener) {
    clickListener = listener;
    if (!clickable) setClickable(true);
  }
  public void setClickable(boolean clickable) { this.clickable = clickable; }
  public boolean isClickable() { return clickable; }
  public void setLongClickable(boolean longClickable) { this.longClickable = longClickable; }
  public boolean isLongClickable() { return longClickable; }
  public void bringToFront() { if (parent instanceof ViewGroup group) group.bringChildToFront(this); }
  public boolean hasOnClickListeners() {
    return clickListener != null;
  }
  public boolean performClick() {
    if (clickListener == null)
      return false;
    clickListener.onClick(this);
    return true;
  }
  public interface OnTouchListener {
    boolean onTouch(View v, MotionEvent event);
  }
  public final void cancelPendingInputEvents() {
    dispatchCancelPendingInputEvents();
  }
  void dispatchCancelPendingInputEvents() {
    onCancelPendingInputEvents();
  }
  protected void onCancelPendingInputEvents() {
    // Base View dispatches input/clicks synchronously. Subclasses with queued
    // input work override this callback; arbitrary posted tasks are not input.
    com.venture.runtime.RuntimeEnvironment.trace("View.cancelPendingInputEvents");
  }
  public View findFocus() { return focus ? this : null; }
  // AOSP View scroll state: scrollTo records the content offset and reports it
  // through onScrollChanged; views with scrollable content override these.
  private int scrollX, scrollY;
  public int getScrollX() { return scrollX; }
  public int getScrollY() { return scrollY; }
  public void setScrollX(int value) { scrollTo(value, scrollY); }
  public void setScrollY(int value) { scrollTo(scrollX, value); }
  public void scrollTo(int x, int y) {
    if (scrollX == x && scrollY == y) return;
    int oldX = scrollX, oldY = scrollY;
    scrollX = x; scrollY = y;
    onScrollChanged(x, y, oldX, oldY);
  }
  public void scrollBy(int x, int y) { scrollTo(scrollX + x, scrollY + y); }
  protected void onScrollChanged(int l, int t, int oldl, int oldt) {}
  private boolean horizontalScrollBar, verticalScrollBar, hapticFeedback = true,
      filterTouchesWhenObscured;
  private int scrollBarSize = 10;
  public void setHorizontalScrollBarEnabled(boolean enabled) { horizontalScrollBar = enabled; }
  public boolean isHorizontalScrollBarEnabled() { return horizontalScrollBar; }
  public void setVerticalScrollBarEnabled(boolean enabled) { verticalScrollBar = enabled; }
  public boolean isVerticalScrollBarEnabled() { return verticalScrollBar; }
  public void setScrollBarSize(int size) { scrollBarSize = size; }
  public int getScrollBarSize() { return scrollBarSize; }
  public void setHapticFeedbackEnabled(boolean enabled) { hapticFeedback = enabled; }
  public boolean isHapticFeedbackEnabled() { return hapticFeedback; }
  public void setFilterTouchesWhenObscured(boolean enabled) { filterTouchesWhenObscured = enabled; }
  public boolean getFilterTouchesWhenObscured() { return filterTouchesWhenObscured; }
  // AOSP View: an event is dropped only when filtering is on and the window was
  // obscured; Venture's single app window is never covered by another window.
  public boolean onFilterTouchEventForSecurity(MotionEvent event) { return true; }
  public boolean onHoverEvent(MotionEvent event) { return false; }
  public boolean dispatchHoverEvent(MotionEvent event) {
    return (hoverListener != null && enabled && hoverListener.onHover(this, event))
        || onHoverEvent(event);
  }
  public boolean hasWindowFocus() {
    var context = getContext();
    return context instanceof android.app.Activity a && a.hasWindowFocus();
  }
  public boolean getGlobalVisibleRect(android.graphics.Rect r) {
    int[] at = new int[2];
    getLocationInWindow(at);
    r.set(at[0], at[1], at[0] + getWidth(), at[1] + getHeight());
    return getWidth() > 0 && getHeight() > 0;
  }
  protected void onLayout(boolean changed, int left, int top, int right, int bottom) {}
  private boolean clipToOutline;
  private android.graphics.Rect clipBounds;
  final boolean intersectClip(Rect bounds) { return clipBounds == null || bounds.intersect(clipBounds); }

  public final boolean getClipToOutline() { return clipToOutline; }
  public void setClipToOutline(boolean clip) { clipToOutline = clip; }
  public void invalidateOutline() {
    // Bitmap-backed views ask their provider again on the next draw.
  }
  public void setClipBounds(android.graphics.Rect bounds) {
    clipBounds = bounds == null ? null : new android.graphics.Rect(bounds);
  }
  public android.graphics.Rect getClipBounds() {
    return clipBounds == null ? null : new android.graphics.Rect(clipBounds);
  }
  public boolean getClipBounds(android.graphics.Rect out) {
    if (clipBounds == null) return false;
    out.set(clipBounds);
    return true;
  }
  public void draw(android.graphics.Canvas canvas) {
    if (background != null) background.setBounds(0, 0, width, height);
    boolean outline = clipToOutline && outlineProvider != null;
    int saved = outline || clipBounds != null ? canvas.save() : 0;
    try {
      if (clipBounds != null) canvas.clipRect(clipBounds);
      if (outline) {
        var shape = new android.graphics.Outline();
        shape.setAlpha(1);
        outlineProvider.getOutline(this, shape);
        shape.ventureClip(canvas);
      }
      if (background != null) background.draw(canvas);
      if (!willNotDraw) onDraw(canvas);
      dispatchDraw(canvas);
      onDrawForeground(canvas);
    } finally {
      if (saved != 0) canvas.restoreToCount(saved);
    }
  }
  protected void dispatchDraw(android.graphics.Canvas canvas) {}
  public void onDrawForeground(android.graphics.Canvas canvas) {
    if (foreground == null) return;
    foreground.setBounds(0, 0, width, height);
    foreground.draw(canvas);
  }
  protected void onDraw(android.graphics.Canvas canvas) {}
  // Layer paint and opacity are applied by the parent to the entire child draw.
  public static final int LAYER_TYPE_NONE = 0, LAYER_TYPE_SOFTWARE = 1, LAYER_TYPE_HARDWARE = 2;
  public static final int SCROLLBARS_INSIDE_OVERLAY = 0, SCROLLBARS_INSIDE_INSET = 0x01000000,
      SCROLLBARS_OUTSIDE_OVERLAY = 0x02000000, SCROLLBARS_OUTSIDE_INSET = 0x03000000;
  public static final int OVER_SCROLL_ALWAYS = 0, OVER_SCROLL_IF_CONTENT_SCROLLS = 1, OVER_SCROLL_NEVER = 2;
  private int layerType = LAYER_TYPE_NONE, scrollBarStyle = SCROLLBARS_INSIDE_OVERLAY,
      overScrollMode = OVER_SCROLL_IF_CONTENT_SCROLLS;
  private android.graphics.Paint layerPaint;
  private float alpha = 1f, transitionAlpha = 1f;
  private boolean alphaHandled;
  private Boolean overlapping;

  public boolean hasOverlappingRendering() { return true; }
  public void forceHasOverlappingRendering(boolean value) { overlapping = value; }
  public final boolean getHasOverlappingRendering() {
    return overlapping != null ? overlapping : hasOverlappingRendering();
  }

  // drawChild restores its save count even if an app overrides draw or throws.
  // A single temporary surface prevents overlapping children from fading twice.
  final void drawFromParent(android.graphics.Canvas canvas) {
    float opacity = (alphaHandled ? 1 : alpha) * transitionAlpha;
    if (!(opacity > 0)) return;
    int a = Math.round(255 * Math.min(1, opacity));
    if (layerPaint != null) {
      android.graphics.Paint paint = layerPaint;
      if (a != 255) {
        paint = new android.graphics.Paint(paint);
        paint.setAlpha((paint.getAlpha() * a + 127) / 255);
      }
      canvas.clipRect(0, 0, width, height);
      canvas.saveLayer(null, paint);
    } else if (a < 255 || layerType != LAYER_TYPE_NONE) {
      canvas.saveLayerAlpha(0, 0, width, height, a);
    }
    draw(canvas);
  }
  public void setLayerType(int type, android.graphics.Paint paint) {
    if (type < LAYER_TYPE_NONE || type > LAYER_TYPE_HARDWARE)
      throw new IllegalArgumentException("Layer type can only be one of: LAYER_TYPE_NONE, LAYER_TYPE_SOFTWARE or LAYER_TYPE_HARDWARE");
    layerType = type;
    layerPaint = type == LAYER_TYPE_NONE ? null : paint;
  }
  public void setLayerPaint(android.graphics.Paint paint) {
    if (layerType != LAYER_TYPE_NONE) layerPaint = paint;
  }
  public int getLayerType() { return layerType; }
  public void setScrollBarStyle(int style) { scrollBarStyle = style & SCROLLBARS_OUTSIDE_INSET; }
  public int getScrollBarStyle() { return scrollBarStyle; }
  public void setOverScrollMode(int mode) {
    if (mode < OVER_SCROLL_ALWAYS || mode > OVER_SCROLL_NEVER)
      throw new IllegalArgumentException("Invalid overscroll mode " + mode);
    overScrollMode = mode;
  }
  public int getOverScrollMode() { return overScrollMode; }
  public float getAlpha() { return alpha; }
  public void setAlpha(float alpha) {
    if (this.alpha == alpha) return;
    this.alpha = alpha;
    alphaHandled = onSetAlpha((int) (alpha * 255));
    invalidate();
  }
  protected boolean onSetAlpha(int alpha) { return false; }
  public float getTransitionAlpha() { return transitionAlpha; }
  public void setTransitionAlpha(float value) {
    if (transitionAlpha == value) return;
    transitionAlpha = value;
    invalidate();
  }
  public void offsetLeftAndRight(int offset) {
    left += offset; // AOSP moves mLeft and mRight together, with no layout pass
  }
  public void offsetTopAndBottom(int offset) {
    top += offset;
  }
  private OnHoverListener hoverListener;
  public void setOnHoverListener(OnHoverListener l) { hoverListener = l; }
  public interface OnHoverListener { boolean onHover(View v, MotionEvent event); }
  private ViewOutlineProvider outlineProvider = ViewOutlineProvider.BACKGROUND;
  public void setOutlineProvider(ViewOutlineProvider provider) { outlineProvider = provider; }
  public ViewOutlineProvider getOutlineProvider() { return outlineProvider; }
}
