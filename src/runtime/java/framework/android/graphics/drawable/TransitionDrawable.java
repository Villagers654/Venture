package android.graphics.drawable;

import android.graphics.Canvas;
import android.os.SystemClock;

/** A reversible fade between the first two layers. The clock starts on the first draw. */
public class TransitionDrawable extends LayerDrawable {
  private static final long UNSTARTED = Long.MIN_VALUE;
  private long lastFrame = UNSTARTED;
  private int duration, position;
  private boolean forward, crossFade;

  public TransitionDrawable(Drawable[] layers) {
    super(layers);
  }
  public void setCrossFadeEnabled(boolean enabled) {
    if (crossFade == enabled) return;
    crossFade = enabled;
    invalidateSelf();
  }
  public boolean isCrossFadeEnabled() {
    return crossFade;
  }

  public void startTransition(int durationMillis) {
    forward = true;
    duration = Math.max(0, durationMillis);
    position = 0;
    lastFrame = UNSTARTED;
    invalidateSelf();
  }
  public void resetTransition() {
    forward = false;
    duration = position = 0;
    lastFrame = UNSTARTED;
    invalidateSelf();
  }
  public void reverseTransition(int durationMillis) {
    // Keep speed and sub-alpha progress across any number of reversals.
    // A fresh duration only applies after reaching an endpoint.
    if (running() && lastFrame != UNSTARTED) advance(SystemClock.uptimeMillis());
    if (!running()) {
      duration = Math.max(0, durationMillis);
      position = forward ? duration : 0;
    }
    forward = !forward;
    lastFrame = UNSTARTED;
    invalidateSelf();
  }
  private boolean running() {
    return forward ? position < duration : position > 0;
  }
  private void advance(long now) {
    if (lastFrame != UNSTARTED) {
      long elapsed = Math.max(0, now - lastFrame);
      position = forward ? (int) Math.min(duration, position + elapsed) : (int) Math.max(0, position - elapsed);
    }
    lastFrame = now;
  }

  @Override public void draw(Canvas canvas) {
    if (running()) advance(SystemClock.uptimeMillis());
    int alpha = duration == 0 ? (forward ? 255 : 0) : (int) (255L * position / duration);
    int count = getNumberOfLayers();
    if (count > 0) draw(canvas, getDrawable(0), crossFade ? 255 - alpha : 255);
    if (count > 1) draw(canvas, getDrawable(1), alpha);
    if (running() && isVisible()) invalidateSelf();
  }
  private static void draw(Canvas canvas, Drawable child, int alpha) {
    if (child == null || alpha == 0) return;
    if (alpha == 255) {
      child.draw(canvas);
      return;
    }
    // Children can have their own alpha and nested layers. Modulate the
    // result without overwriting those values or sending invalidations.
    var b = child.getBounds();
    int save = canvas.saveLayerAlpha(b.left, b.top, b.right, b.bottom, alpha);
    try {
      child.draw(canvas);
    } finally {
      canvas.restoreToCount(save);
    }
  }
  @Override public void jumpToCurrentState() {
    if (running()) {
      position = forward ? duration : 0;
      lastFrame = UNSTARTED;
      invalidateSelf();
    }
    super.jumpToCurrentState();
  }
  @Override public ConstantState getConstantState() {
    boolean fade = crossFade;
    return layerState(layers -> {
      var d = new TransitionDrawable(layers);
      d.crossFade = fade;
      return d;
    });
  }
}
