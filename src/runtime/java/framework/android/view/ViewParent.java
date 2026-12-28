package android.view;
public interface ViewParent {
  ViewParent getParent();
  void requestLayout();
  default boolean getChildVisibleRect(View child, android.graphics.Rect bounds, android.graphics.Point offset) {
    return false;
  }
  default void childDrawableStateChanged(View child) {}
  default int getLayoutDirection() { return View.LAYOUT_DIRECTION_LTR; }
  default boolean canResolveLayoutDirection() { return false; }
  default boolean isLayoutDirectionResolved() { return false; }
}
