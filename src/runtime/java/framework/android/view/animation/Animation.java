package android.view.animation;

/** Legacy view animation type used in app callback signatures. */
public abstract class Animation implements Cloneable {
  public interface AnimationListener {
    void onAnimationStart(Animation animation);
    void onAnimationEnd(Animation animation);
    void onAnimationRepeat(Animation animation);
  }
}
