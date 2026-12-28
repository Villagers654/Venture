package android.view;
import android.content.Context;
import android.graphics.Point;
import android.graphics.Rect;
import android.util.AttributeSet;
import java.util.*;
public class ViewGroup extends View implements ViewManager {
  @Override
  void dispatchCancelPendingInputEvents() {
    super.dispatchCancelPendingInputEvents();
    for (View child : childList.snapshot()) child.dispatchCancelPendingInputEvents();
  }
  public void updateViewLayout(View v, LayoutParams p) {
    if (v.getParent() != this)
      throw new IllegalArgumentException("Not a child");
    v.setLayoutParams(p);
    v.requestLayout();
  }
  public interface OnHierarchyChangeListener {
    void onChildViewAdded(View parent, View child);
    void onChildViewRemoved(View parent, View child);
  }
  private OnHierarchyChangeListener hierarchyChangeListener;
  public void setOnHierarchyChangeListener(OnHierarchyChangeListener listener) {
    hierarchyChangeListener = listener;
  }
  // Drawing and dispatch may call app code that modifies the hierarchy. Keep
  // a stable snapshot for the current traversal and reuse it until a mutation.
  private static final class Children extends AbstractList<View> implements RandomAccess {
    private static final View[] EMPTY = new View[0];
    private View[] values = EMPTY, snapshot;
    private int first, count, recent;
    View[] snapshot() {
      if (count == 0) return EMPTY;
      if (snapshot == null) snapshot = Arrays.copyOfRange(values, first, first + count);
      return snapshot;
    }
    @Override public View get(int index) { return values[first + Objects.checkIndex(index, count)]; }
    @Override public int size() { return count; }
    @Override public void add(int index, View view) {
      if (count == 0 && index == 0) {
        if (values == EMPTY) values = new View[4];
        values[0] = view;
      } else {
        Objects.checkIndex(index, count + 1);
        insert(index, view);
      }
      recent = index;
      ++count;
      snapshot = null;
      ++modCount;
    }
    private void insert(int index, View view) {
      if (index == 0 && first != 0) {
        // Reuse a slot left by a leading removal without moving the rest.
        values[--first] = view;
      } else {
        if (first + count == values.length) makeRoom();
        int slot = first + index;
        if (index != count) System.arraycopy(values, slot, values, slot + 1, count - index);
        values[slot] = view;
      }
    }
    private void makeRoom() {
      // Keep the active range contiguous and amortize alternating removals
      // at the front and appends at the back.
      if (first == 0 || first < count / 4) {
        View[] next = new View[count + Math.max(4, count >> 1)];
        System.arraycopy(values, first, next, 0, count);
        values = next;
      } else {
        System.arraycopy(values, first, values, 0, count);
        Arrays.fill(values, count, values.length, null);
      }
      first = 0;
    }
    int indexOfChild(View view) {
      // Each child belongs to a group at most once. Check the most recent
      // insertion first, validating the hint after any other mutations.
      if (recent < count && values[first + recent] == view) return recent;
      for (int i = 0; i < count; ++i) if (values[first + i] == view) return i;
      return -1;
    }
    boolean unlink(View v) {
      if (count == 1 && values[first] == v) {
        values[first] = null;
        first = count = 0;
        snapshot = null;
        ++modCount;
        return true;
      }
      int index = indexOfChild(v);
      if (index < 0) return false;
      remove(index);
      return true;
    }
    @Override public void removeRange(int from, int to) {
      Objects.checkFromToIndex(from, to, count);
      if (from == to) return;
      int newCount = count - (to - from);
      if (from == 0) {
        Arrays.fill(values, first, first + to, null);
        first = newCount == 0 ? 0 : first + to;
      } else {
        if (to != count) System.arraycopy(values, first + to, values, first + from, count - to);
        Arrays.fill(values, first + newCount, first + count, null);
      }
      count = newCount;
      snapshot = null;
      ++modCount;
    }
    @Override public View remove(int index) {
      View result = get(index);
      --count;
      if (index == 0 && count != 0) {
        values[first++] = null;
      } else {
        int slot = first + index;
        if (index < count) System.arraycopy(values, slot + 1, values, slot, count - index);
        values[first + count] = null;
        if (count == 0) first = 0;
      }
      snapshot = null;
      ++modCount;
      return result;
    }
    @Override public View set(int index, View view) {
      View result = get(index);
      values[first + index] = view;
      snapshot = null;
      return result;
    }
  }
  private final Children childList = new Children();
  protected final List<View> children = childList;
  public ViewGroup(Context c) {
    super(c);
  }
  public ViewGroup(Context c, AttributeSet a) {
    super(c, a);
  }
  public ViewGroup(Context c, AttributeSet a, int s) {
    super(c, a, s);
  }
  public ViewGroup(Context c, AttributeSet attrs, int style, int res) {
    super(c, attrs, style, res);
  }
  public static class LayoutParams {
    public static final int MATCH_PARENT = -1, FILL_PARENT = -1, WRAP_CONTENT = -2;
    public int width, height;
    public LayoutParams(int w, int h) {
      width = w;
      height = h;
    }
    public LayoutParams(LayoutParams p) {
      this(p.width, p.height);
    }
  }
  public static class MarginLayoutParams extends LayoutParams {
    public int leftMargin, topMargin, rightMargin, bottomMargin;
    public MarginLayoutParams(int w, int h) {
      super(w, h);
    }
    public void setMargins(int l, int t, int r, int b) {
      leftMargin = l;
      topMargin = t;
      rightMargin = r;
      bottomMargin = b;
    }
  }
  public void addView(View v) {
    addView(v, -1);
  }
  public void addView(View v, LayoutParams p) {
    addView(v, children.size(), p);
  }
  public void addView(View v, int index) {
    LayoutParams params = v.getLayoutParams();
    addView(v, index, params == null ? generateDefaultLayoutParams() : params);
  }
  protected LayoutParams generateDefaultLayoutParams() {
    return new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT);
  }
  public void addView(View v, int w, int h) {
    addView(v, new LayoutParams(w, h));
  }
  public void addView(View v, int index, LayoutParams p) {
    if (v.parent != null)
      throw new IllegalStateException("View already has parent");
    if (collectChildStates && v.isDuplicateParentStateEnabled())
      throw new IllegalStateException("Cannot both collect child states and duplicate the parent state");
    childList.add(index < 0 ? childList.size() : index, v);
    v.parent = this;
    v.setLayoutParams(p);
    if (getLayoutDirection() != LAYOUT_DIRECTION_LTR) v.updateLayoutDirection();
    if (v.isDuplicateParentStateEnabled()) v.refreshDrawableState();
    else if (collectChildStates) refreshDrawableState();
    if (isAttachedToWindow())
      v.attach();
    if (hierarchyChangeListener != null)
      hierarchyChangeListener.onChildViewAdded(this, v);
  }
  public int indexOfChild(View v) { return childList.indexOfChild(v); }
  public void removeView(View v) {
    if (childList.unlink(v)) removeChild(v);
  }
  public void removeViewAt(int index) { removeChild(childList.remove(index)); }
  private void removeChild(View v) {
    if (v.isAttachedToWindow()) v.detach();
    v.parent = null;
    if (getLayoutDirection() != LAYOUT_DIRECTION_LTR) v.updateLayoutDirection();
    if (v.isDuplicateParentStateEnabled()) v.refreshDrawableState();
    if (collectChildStates) refreshDrawableState();
    if (hierarchyChangeListener != null) hierarchyChangeListener.onChildViewRemoved(this, v);
  }
  public void removeViews(int start, int count) {
    Objects.checkFromIndexSize(start, count, childList.size());
    if (count == 0) return;
    if (count == 1) {
      removeChild(childList.remove(start));
      return;
    }
    View[] before = childList.snapshot();
    childList.removeRange(start, start + count);
    for (int i = start; i < start + count; ++i) removeChild(before[i]);
  }
  public void removeAllViews() { removeViews(0, childList.size()); }
  public void removeAllViewsInLayout() { removeAllViews(); }
  public void removeViewInLayout(View view) { removeView(view); }
  public void removeViewsInLayout(int start, int count) { removeViews(start, count); }
  public boolean shouldDelayChildPressedState() { return true; }
  private boolean clipChildren = true, clipToPadding = true;
  public boolean getClipChildren() { return clipChildren; }
  public void setClipChildren(boolean clip) { clipChildren = clip; }
  public boolean getClipToPadding() { return clipToPadding; }
  public void setClipToPadding(boolean clip) { clipToPadding = clip; }

  @Override public boolean getChildVisibleRect(View child, Rect r, Point offset) {
    int dx = child.getLeft() - getScrollX(), dy = child.getTop() - getScrollY();
    float tx = child.getTranslationX(), ty = child.getTranslationY();
    if (tx == (int) tx && ty == (int) ty) {
      dx += (int) tx;
      dy += (int) ty;
      r.offset(dx, dy);
    } else {
      // Round outward at every level. Each parent clips to integral edges.
      r.set((int) Math.floor(r.left + tx + dx), (int) Math.floor(r.top + ty + dy),
          (int) Math.ceil(r.right + tx + dx), (int) Math.ceil(r.bottom + ty + dy));
      if (offset != null) offset.set(Math.round(offset.x + tx), Math.round(offset.y + ty));
    }
    if (offset != null) offset.offset(dx, dy);

    // Our parent decides whether we can paint outside our frame. Padding
    // and explicit clip bounds still constrain our own descendants.
    if ((parent == null || parent instanceof ViewGroup p && p.getClipChildren())
        && !r.intersect(0, 0, getWidth(), getHeight())) return false;
    if (clipToPadding && (getPaddingLeft() | getPaddingTop() | getPaddingRight() | getPaddingBottom()) != 0
        && !r.intersect(getPaddingLeft(), getPaddingTop(), getWidth() - getPaddingRight(),
            getHeight() - getPaddingBottom())) return false;
    if (!intersectClip(r)) return false;
    return parent == null || parent.getChildVisibleRect(this, r, offset);
  }

  public final void offsetDescendantRectToMyCoords(View descendant, Rect r) {
    offsetDescendant(descendant, r, 1);
  }
  public final void offsetRectIntoDescendantCoords(View descendant, Rect r) {
    offsetDescendant(descendant, r, -1);
  }
  // Android's layout helpers use the scrolled drawing origin, independent
  // of any property translation.
  private void offsetDescendant(View child, Rect r, int direction) {
    while (child != this) {
      if (!(child.parent instanceof View next)) throw new IllegalArgumentException("View is not a descendant");
      r.offset(direction * (child.getLeft() - child.getScrollX()), direction * (child.getTop() - child.getScrollY()));
      child = next;
    }
  }

  @Override
  protected void dispatchDraw(android.graphics.Canvas canvas) {
    if (children.isEmpty()) return;
    int saved = 0;
    if (clipToPadding && (getPaddingLeft() | getPaddingTop() | getPaddingRight() | getPaddingBottom()) != 0) {
      saved = canvas.save();
      canvas.clipRect(getPaddingLeft(), getPaddingTop(),
          getWidth() - getPaddingRight(), getHeight() - getPaddingBottom());
    }
    try {
      for (View child : childList.snapshot()) {
        if (child.getVisibility() == VISIBLE && child.getAlpha() > 0)
          drawChild(canvas, child, 0);
      }
    } finally {
      if (saved != 0) canvas.restoreToCount(saved);
    }
  }
  protected boolean drawChild(android.graphics.Canvas canvas, View child, long drawingTime) {
    int saved = canvas.save();
    try {
      canvas.translate(child.getX() - getScrollX(), child.getY() - getScrollY());
      if (!clipChildren || canvas.clipRect(0, 0, child.getWidth(), child.getHeight()))
        child.drawFromParent(canvas);
    } finally {
      canvas.restoreToCount(saved);
    }
    return false;
  }

  public int getChildCount() {
    return children.size();
  }
  public View getChildAt(int i) {
    return i < 0 || i >= childList.size() ? null : childList.get(i);
  }
  public void bringChildToFront(View v) {
    int index = childList.indexOfChild(v);
    if (index >= 0 && index + 1 != childList.size()) {
      childList.remove(index);
      childList.add(v);
    }
  }
  public <T extends View> T findViewById(int id) {
    T self = super.findViewById(id);
    if (self != null)
      return self;
    for (View v : children) {
      T found = v.findViewById(id);
      if (found != null)
        return found;
    }
    return null;
  }
  @Override protected void dispatchVisibilityChanged(View view, int visibility) {
    super.dispatchVisibilityChanged(view, visibility);
    for (View v : childList.snapshot()) if (v.parent == this) v.dispatchVisibilityChanged(view, visibility);
  }
  @Override public void dispatchWindowVisibilityChanged(int visibility) {
    super.dispatchWindowVisibilityChanged(visibility);
    for (View v : childList.snapshot()) if (v.parent == this) v.dispatchWindowVisibilityChanged(visibility);
  }
  @Override void updateChildVisibility() {
    for (View v : childList.snapshot()) if (v.parent == this) v.updateVisibility();
  }
  @Override void updateChildDirections() {
    for (View v : childList.snapshot()) if (v.parent == this) v.updateLayoutDirection();
  }
  @Override public void jumpDrawablesToCurrentState() {
    super.jumpDrawablesToCurrentState();
    for (View child : childList.snapshot()) child.jumpDrawablesToCurrentState();
  }
  @Override protected void dispatchSetPressed(boolean pressed) {
    for (View child : childList.snapshot())
      if (!pressed || (!child.isClickable() && !child.isLongClickable())) child.setPressed(pressed);
  }
  @Override public void dispatchSetSelected(boolean selected) {
    for (View child : childList.snapshot()) child.setSelected(selected);
  }
  @Override public void dispatchSetActivated(boolean activated) {
    for (View child : childList.snapshot()) child.setActivated(activated);
  }
  @Override public void dispatchDrawableHotspotChanged(float x, float y) {
    for (View child : childList.snapshot()) {
      if (child.isDuplicateParentStateEnabled() || (!child.isClickable() && !child.isLongClickable()))
        child.drawableHotspotChanged(x + getScrollX() - child.getX(), y + getScrollY() - child.getY());
    }
  }

  private boolean collectChildStates;
  public boolean addStatesFromChildren() { return collectChildStates; }
  public void setAddStatesFromChildren(boolean value) {
    if (value == collectChildStates) return;
    if (value) {
      for (View child : childList.snapshot())
        if (child.isDuplicateParentStateEnabled())
          throw new IllegalStateException("Cannot both collect child states and duplicate the parent state");
    }
    collectChildStates = value;
    refreshDrawableState();
  }
  @Override public void childDrawableStateChanged(View child) {
    if (collectChildStates) refreshDrawableState();
  }
  @Override protected int[] onCreateDrawableState(int extraSpace) {
    if (!collectChildStates) return super.onCreateDrawableState(extraSpace);
    View[] views = childList.snapshot();
    for (View v : views) extraSpace += v.getDrawableState().length;
    int[] result = super.onCreateDrawableState(extraSpace);
    for (View v : views) mergeDrawableStates(result, v.getDrawableState());
    return result;
  }
  @Override protected void drawableStateChanged() {
    super.drawableStateChanged();
    if (!collectChildStates)
      for (View v : childList.snapshot()) if (v.isDuplicateParentStateEnabled()) v.refreshDrawableState();
  }

  public void attach() {
    super.attach();
    for (View v : childList.snapshot()) if (v.parent == this) v.attach();
  }
  void seedMeasurement() {
    super.seedMeasurement();
    for (View v : childList.snapshot()) v.seedMeasurement();
  }
  public void detach() {
    for (View v : childList.snapshot()) v.detach();
    super.detach();
  }
  public void onWindowFocusChanged(boolean focused) {
    super.onWindowFocusChanged(focused);
    for (View v : childList.snapshot()) v.onWindowFocusChanged(focused);
  }
  // No accessibility service is connected; AOSP returns false without a parent to send through.
  public boolean requestSendAccessibilityEvent(View child, android.view.accessibility.AccessibilityEvent event) { return false; }
  @Override public PointerIcon onResolvePointerIcon(MotionEvent event, int pointerIndex) {
    float x = event.getX(pointerIndex), y = event.getY(pointerIndex);
    View[] children = childList.snapshot();
    // Only the frontmost hit can contribute an icon. Resolve against
    // the parent if that child has no preference.
    for (int i = children.length - 1; i >= 0; --i) {
      View child = children[i];
      if (child.parent != this || child.getVisibility() != VISIBLE) continue;
      float dx = getScrollX() - child.getX(), dy = getScrollY() - child.getY();
      float localX = x + dx, localY = y + dy;
      if (!(localX >= 0 && localY >= 0 && localX < child.getWidth() && localY < child.getHeight())) continue;
      // Preserve the caller's coordinates and history even if the child
      // changes its event or removes itself from the hierarchy.
      var local = MotionEvent.obtain(event);
      try {
        local.offsetLocation(dx, dy);
        PointerIcon result = child.onResolvePointerIcon(local, pointerIndex);
        if (result != null) return result;
      } finally {
        local.recycle();
      }
      break;
    }
    return super.onResolvePointerIcon(event, pointerIndex);
  }

  // AOSP ViewGroup.dispatchTouchEvent, without hit testing (a game's views fill
  // the window): the top child that handles the event, then this view.
  public boolean onInterceptTouchEvent(MotionEvent e) { return false; }
  @Override public boolean dispatchTouchEvent(MotionEvent e) {
    if (!onInterceptTouchEvent(e))
      for (int i = getChildCount() - 1; i >= 0; --i) {
        View child = getChildAt(i);
        if (child.getVisibility() == VISIBLE && child.dispatchTouchEvent(e)) return true;
      }
    return super.dispatchTouchEvent(e);
  }
  @Override public View findFocus() {
    if (isFocused()) return this;
    for (int i = 0; i < getChildCount(); ++i) {
      View found = getChildAt(i).findFocus();
      if (found != null) return found;
    }
    return null;
  }
}
