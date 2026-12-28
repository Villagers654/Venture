package android.widget;

import android.animation.ValueAnimator;
import android.content.Context;
import android.graphics.BlendMode;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.util.AttributeSet;

import static android.view.animation.AnimationUtils.currentAnimationTimeMillis;

/**
 * Android 12+ edge distance and spring motion. Software canvases use
 * a tinted glow because they have no RenderNode to stretch.
 */
public class EdgeEffect {
  public static final BlendMode DEFAULT_BLEND_MODE = BlendMode.SRC_ATOP;
  private static final int[] ATTRS = {android.R.attr.colorEdgeEffect};
  private static final double FREQUENCY = 24.657, DAMPING = 0.98;
  private static final double DECAY = FREQUENCY * DAMPING;
  private static final double OMEGA = FREQUENCY * Math.sqrt(1 - DAMPING * DAMPING);
  private enum State { IDLE, HELD, SPRING }
  private State state = State.IDLE;
  private int width, height;
  private float radius, capHeight;
  private float distance, velocity, displacement = 0.5f;
  private long updated;
  private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

  public EdgeEffect(Context context) { this(context, null); }
  public EdgeEffect(Context context, AttributeSet attrs) {
    int color = 0xff666666;
    if (context != null) {
      try (var values = context.obtainStyledAttributes(attrs, ATTRS)) {
        color = values.getColor(0, color);
      }
    }
    paint.setColor(0x33000000 | (color & 0xffffff));
    paint.setBlendMode(DEFAULT_BLEND_MODE);
  }
  public void setSize(int width, int height) {
    this.width = width;
    this.height = height;
    // Arc subtending 60 degrees, as in the platform glow renderer.
    radius = width * 1.2f;
    capHeight = Math.min(height, radius * (1 - (float) Math.cos(Math.PI / 6)));
  }
  public int getMaxHeight() { return height; }
  public void setColor(int color) { paint.setColor(color); }
  public int getColor() { return paint.getColor(); }
  public void setBlendMode(BlendMode mode) { paint.setBlendMode(mode); }
  public BlendMode getBlendMode() { return paint.getBlendMode(); }
  public boolean isFinished() { return state == State.IDLE; }
  public void finish() {
    state = State.IDLE;
    distance = velocity = 0;
  }
  public float getDistance() { return distance; }
  public void onPull(float deltaDistance) { onPull(deltaDistance, 0.5f); }
  public void onPull(float deltaDistance, float displacement) {
    if (!ValueAnimator.areAnimatorsEnabled()) {
      finish();
      return;
    }
    this.displacement = Math.max(0, Math.min(1, displacement));
    velocity = 0;
    distance = Math.max(0, Math.min(1, distance + deltaDistance));
    state = distance == 0 ? State.IDLE : State.HELD;
  }
  public float onPullDistance(float deltaDistance, float displacement) {
    if (!ValueAnimator.areAnimatorsEnabled()) return 0;
    // Consume outward motion even beyond the visual limit, but consume
    // inward motion only up to the distance still held at this edge.
    float consumed = Math.max(0, distance + deltaDistance) - distance;
    if (consumed != 0 || distance != 0) onPull(consumed, displacement);
    return consumed;
  }
  public void onRelease() {
    if (state == State.HELD) spring(0);
  }
  public void onAbsorb(int velocity) {
    if (ValueAnimator.areAnimatorsEnabled()) spring(velocity * 13f);
    else finish();
  }
  private void spring(float speed) {
    velocity = speed;
    updated = currentAnimationTimeMillis();
    state = State.SPRING;
  }

  // Solve the damped oscillator in pixels, preserving the Android spring
  // constants and its short linear finish near the resting position.
  private void advance(long now) {
    float dt = (now - updated) / 1000f;
    if (dt < 0.001f) return;
    updated = now;
    if (height <= 0) {
      finish();
      return;
    }
    float pixels = distance * height;
    if (Math.abs(velocity) <= 200 && Math.abs(pixels) < 8
        && Math.signum(velocity) == -Math.signum(distance)) {
      velocity = Math.signum(velocity) * 200;
      distance += velocity * dt / height;
      if (distance <= 0) finish();
      return;
    }
    double b = (DECAY * distance * height + velocity) / OMEGA;
    double cos = Math.cos(OMEGA * dt), sin = Math.sin(OMEGA * dt);
    double factor = Math.exp(-DECAY * dt);
    double position = factor * (pixels * cos + b * sin);
    distance = (float) position / height;
    velocity = (float) (-DECAY * position + factor * OMEGA * (b * cos - pixels * sin));
    if (distance > 1) {
      distance = 1;
      velocity = 0;
    } else if (distance < 0 || Math.abs(velocity) < 0.01 && distance * height < 0.001) {
      finish();
    }
  }
  public boolean draw(Canvas canvas) {
    if (state == State.IDLE) return false;
    if (!ValueAnimator.areAnimatorsEnabled()) {
      finish();
      return false;
    }
    if (state == State.SPRING) {
      advance(currentAnimationTimeMillis());
      if (distance == 0 && velocity == 0) {
        finish();
        return true;  // Request one last frame to clear the previous glow.
      }
    }
    if (width > 0 && height > 0 && distance > 0) glow(canvas);
    return true;
  }
  private void glow(Canvas canvas) {
    float scale = (float) Math.sqrt(distance);
    int saved = canvas.save();
    int alpha = paint.getAlpha();
    try {
      canvas.scale(1, scale);
      if (!canvas.clipRect(0, 0, width, capHeight)) return;
      paint.setAlpha(Math.min(38, Math.round(distance * 204)));
      float center = width * (0.25f + displacement * 0.5f);
      canvas.drawCircle(center, capHeight - radius, radius, paint);
    } finally {
      paint.setAlpha(alpha);
      canvas.restoreToCount(saved);
    }
  }
}
