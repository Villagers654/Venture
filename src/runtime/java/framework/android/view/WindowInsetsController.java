package android.view;
public interface WindowInsetsController {
  int APPEARANCE_OPAQUE_STATUS_BARS = 1;
  int APPEARANCE_OPAQUE_NAVIGATION_BARS = 1 << 1;
  int APPEARANCE_LOW_PROFILE_BARS = 1 << 2;
  int APPEARANCE_LIGHT_STATUS_BARS = 1 << 3;
  int APPEARANCE_LIGHT_NAVIGATION_BARS = 1 << 4;
  int APPEARANCE_SEMI_TRANSPARENT_STATUS_BARS = 1 << 5;
  int APPEARANCE_SEMI_TRANSPARENT_NAVIGATION_BARS = 1 << 6;
  int BEHAVIOR_SHOW_BARS_BY_TOUCH = 0;
  int BEHAVIOR_DEFAULT = 1;
  int BEHAVIOR_SHOW_BARS_BY_SWIPE = 1;
  int BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE = 2;

  void hide(int types);
  void show(int types);
  void setSystemBarsBehavior(int behavior);
  int getSystemBarsBehavior();
  void setSystemBarsAppearance(int appearance, int mask);
  int getSystemBarsAppearance();

  interface OnControllableInsetsChangedListener {
    void onControllableInsetsChanged(WindowInsetsController controller, int typeMask);
  }

  // A Quest app window has no system bars to control: the mask is always 0,
  // reported once on registration as Android does.
  default void addOnControllableInsetsChangedListener(OnControllableInsetsChangedListener listener) {
    listener.onControllableInsetsChanged(this, 0);
  }
  default void removeOnControllableInsetsChangedListener(OnControllableInsetsChangedListener listener) {}
}
