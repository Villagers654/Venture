package android.graphics.drawable;

/** A drawable with start and end notifications for each playback. */
public interface Animatable2 extends Animatable {
  void registerAnimationCallback(AnimationCallback callback);
  boolean unregisterAnimationCallback(AnimationCallback callback);
  void clearAnimationCallbacks();

  abstract class AnimationCallback {
    public void onAnimationStart(Drawable drawable) {}
    public void onAnimationEnd(Drawable drawable) {}
  }
}
