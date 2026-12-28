package android.animation;

import android.view.Choreographer;
import java.util.ArrayList;
import java.util.IdentityHashMap;

/**
 * One Choreographer callback per animation thread, including nested sets.
 * Infinite animations pause after the last window withdraws its request.
 */
public class AnimationHandler {
  private static final ThreadLocal<AnimationHandler> LOCAL = ThreadLocal.withInitial(AnimationHandler::new);
  private final ArrayList<Animator> animators = new ArrayList<>();
  private final Choreographer choreographer = Choreographer.getInstance();
  private final Choreographer.FrameCallback tick = this::dispatch;
  private int live;
  private boolean dispatching, scanning, posted;
  private final IdentityHashMap<Object, Boolean> requestors = new IdentityHashMap<>();
  private final ArrayList<Animator> paused = new ArrayList<>();
  private final Choreographer.FrameCallback pauser = frameTimeNanos -> {
    if (!requestors.isEmpty()) return;
    for (var animator : new ArrayList<>(animators))
      if (animator != null && animator.getTotalDuration() == Animator.DURATION_INFINITE && !animator.isPaused()) {
        paused.add(animator);
        animator.pause();
      }
  };

  static AnimationHandler getInstance() { return LOCAL.get(); }
  void add(Animator animator) {
    animator.frameSlot = animators.size();
    animators.add(animator);
    ++live;
    requestFrame();
  }
  void remove(Animator animator) {
    // A listener may stop another animation while a frame is being delivered.
    // Its slot stays empty until dispatch completes. Restarts always append.
    int slot = animator.frameSlot;
    animator.frameSlot = -1;
    if (!paused.isEmpty()) paused.remove(animator);
    --live;
    if (dispatching) {
      animators.set(slot, null);
    } else {
      if (slot == animators.size() - 1) animators.removeLast();
      else animators.set(slot, null);
      if (live == 0) {
        animators.clear();
        if (posted) choreographer.removeFrameCallback(tick);
        posted = false;
      } else if (!scanning && animators.size() > 2 * live + 16) {
        // A paused neighbor can keep this list alive without another frame.
        compact();
      }
    }
  }
  void requestFrame() {
    if (posted || dispatching) return;
    posted = true;
    choreographer.postFrameCallback(tick);
  }
  private void dispatch(long nanos) {
    long now = nanos / 1_000_000;
    int count = animators.size();
    posted = false;
    dispatching = true;
    try {
      for (int i = 0; i < count; ++i) {
        Animator a = animators.get(i);
        if (a != null && !a.isPaused()) a.doFrame(now);
      }
    } finally {
      dispatching = false;
      if (compact()) requestFrame();
    }
  }
  private boolean compact() {
    int out = 0;
    boolean active = false;
    for (int i = 0; i < animators.size(); ++i) {
      Animator a = animators.get(i);
      if (a == null) continue;
      if (out != i) {
        a.frameSlot = out;
        animators.set(out, a);
      }
      ++out;
      active |= !a.isPaused();
    }
    while (animators.size() > out) animators.removeLast();
    return active;
  }
  void autoCancel(ObjectAnimator next) {
    // Don't move slots until the outer scan finishes. A cancellation
    // listener can synchronously start a replacement, even in another scan.
    boolean outer = scanning;
    scanning = true;
    try {
      for (int i = animators.size() - 1; i >= 0; --i) {
        if (i < animators.size() && animators.get(i) instanceof ObjectAnimator a && a.shouldCancel(next))
          a.cancel();
      }
    } finally {
      scanning = outer;
      if (!scanning && !dispatching && animators.size() > 2 * live + 16) compact();
    }
  }

  /** AOSP ViewRootImpl calls this with its app visibility; the caller's thread is affected. */
  public static void requestAnimatorsEnabled(boolean enable, Object requestor) {
    if (android.os.Looper.myLooper() != null) getInstance().requestAnimatorsEnabledImpl(enable, requestor);
  }
  private void requestAnimatorsEnabledImpl(boolean enable, Object requestor) {
    boolean wasEmpty = requestors.isEmpty();
    if (enable) requestors.put(requestor, Boolean.TRUE);
    else requestors.remove(requestor);
    boolean isEmpty = requestors.isEmpty();
    if (wasEmpty == isEmpty) return;
    if (isEmpty) {
      choreographer.postFrameCallbackDelayed(pauser, Animator.getBackgroundPauseDelay());
    } else {
      choreographer.removeFrameCallback(pauser);
      for (var animator : new ArrayList<>(paused)) animator.resume();
      paused.clear();
    }
  }
}
