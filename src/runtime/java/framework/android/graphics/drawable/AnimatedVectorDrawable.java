package android.graphics.drawable;

import android.animation.Animator;
import android.animation.AnimatorInflater;
import android.animation.AnimatorListenerAdapter;
import android.animation.AnimatorSet;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.graphics.*;
import com.venture.runtime.BinaryResources.Node;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.Map;

/** Vector artwork and named animator targets driven by a single frame clock. */
public class AnimatedVectorDrawable extends Drawable implements Animatable2 {
  private record Track(String name, Animator animator) {}

  // The shared state has no callbacks, frame position, bound targets or context.
  private static final class State extends ConstantState {
    final ConstantState vector;
    final VectorScene scene;
    final Track[] tracks;
    final Node themed;

    State(VectorDrawable drawable, DrawableAttrs a, Track[] tracks) {
      vector = drawable.animationState();
      this.tracks = tracks;
      var names = new HashSet<String>();
      for (Track t : tracks) names.add(t.name);
      scene = tracks.length == 0 ? null : new VectorScene(a.child(drawable.definition), names);
      themed = a.themed() || vector.canApplyTheme() ? a.node.copy() : null;
    }

    @Override public Drawable newDrawable() { return newDrawable(null); }
    @Override public Drawable newDrawable(Resources resources) {
      AnimatedVectorDrawable result = new AnimatedVectorDrawable();
      result.install(this, (VectorDrawable) vector.newDrawable(resources));
      return result;
    }
    @Override public boolean canApplyTheme() { return themed != null; }
    @Override public int getChangingConfigurations() { return vector.getChangingConfigurations(); }
  }

  private State state;
  private VectorDrawable vector = new VectorDrawable();
  private AnimatorSet timeline;
  private Map<String, Object> targets;
  private ArrayList<AnimationCallback> callbacks;
  private final Callback redraw = new Callback() {
    @Override public void invalidateDrawable(Drawable who) { invalidateSelf(); }
    @Override public void scheduleDrawable(Drawable who, Runnable task, long when) { scheduleSelf(task, when); }
    @Override public void unscheduleDrawable(Drawable who, Runnable task) { unscheduleSelf(task); }
  };

  public AnimatedVectorDrawable() {}

  void inflateAnimated(DrawableAttrs a, DrawableInflater inflater) {
    if (!(inflater.child(a) instanceof VectorDrawable art) || art.definition == null)
      throw new IllegalArgumentException("An animated-vector requires a vector drawable");
    Context context = new ContextWrapper(null) {
      @Override public Resources getResources() { return a.resources; }
      @Override public Resources.Theme getTheme() { return a.theme != null ? a.theme : super.getTheme(); }
    };
    var tracks = new ArrayList<Track>();
    for (Node node : a.node.children) {
      if (!node.name.equals("target")) continue;
      DrawableAttrs target = a.child(node);
      var value = target.value("name");
      int id = target.id("animation", 0);
      if (value == null || value.text() == null || value.text().isEmpty() || id == 0)
        throw new IllegalArgumentException("An animated-vector target requires a name and animation");
      tracks.add(new Track(value.text(), AnimatorInflater.loadAnimator(context, id)));
    }
    install(new State(art, a, tracks.toArray(Track[]::new)), art);
  }

  private void install(State next, VectorDrawable child) {
    AnimatorSet old = timeline;
    timeline = null;
    targets = null;
    vector.setCallback(null);
    state = next;
    themeSource = state.themed;
    vector = child;
    vector.setBounds(getBounds());
    vector.setState(getState());
    vector.setLevel(getLevel());
    vector.setVisible(isVisible(), false);
    vector.setLayoutDirection(getLayoutDirection());
    vector.setCallback(redraw);
    if (old != null && old.isStarted()) old.cancel();
  }

  // A still icon needs neither a playback graph nor a second raster. Bind
  // only when the caller first starts it or requests the initial frame.
  private AnimatorSet animation() {
    if (timeline != null) return timeline;
    if (state == null || state.scene == null) return null;
    targets = state.scene.bind(vector);
    var animators = new ArrayList<Animator>(state.tracks.length);
    for (Track track : state.tracks) {
      Object target = targets.get(track.name);
      if (target == null) continue;
      Animator copy = track.animator.clone();
      copy.setTarget(target);
      animators.add(copy);
    }
    timeline = new AnimatorSet();
    timeline.playTogether(animators);
    timeline.addListener(new AnimatorListenerAdapter() {
      @Override public void onAnimationStart(Animator animation) { notifyCallbacks(true); }
      @Override public void onAnimationEnd(Animator animation) { notifyCallbacks(false); }
    });
    // Initialize later segments as well. AnimatorSet rewinds an initialized
    // graph at every subsequent start, including delayed and nested tracks.
    timeline.setCurrentPlayTime(0);
    return timeline;
  }

  @Override public void start() {
    AnimatorSet set = animation();
    if (set == null || set.isStarted()) return;
    set.start();
    if (!isVisible() && set.getTotalDuration() == Animator.DURATION_INFINITE) set.pause();
    invalidateSelf();
  }
  boolean canReverse() {
    AnimatorSet set = animation();
    return set != null && set.getTotalDuration() != Animator.DURATION_INFINITE;
  }
  void reverse() {
    if (!canReverse()) return;
    timeline.reverse();
    invalidateSelf();
  }
  @Override public boolean isRunning() { return timeline != null && timeline.isRunning(); }
  @Override public void stop() {
    if (timeline != null && timeline.isStarted()) timeline.end();
  }
  public void reset() {
    AnimatorSet set = animation();
    if (set == null) return;
    if (set.isStarted()) set.cancel();
    if (set == timeline && !set.isStarted()) set.setCurrentPlayTime(0);
    invalidateSelf();
  }
  @Override public boolean setVisible(boolean visible, boolean restart) {
    boolean changed = super.setVisible(visible, restart);
    changed |= vector.setVisible(visible, restart);
    if (timeline != null && timeline.isStarted() && timeline.getTotalDuration() == Animator.DURATION_INFINITE) {
      if (visible) timeline.resume();
      else timeline.pause();
    }
    return changed;
  }

  @Override public void registerAnimationCallback(AnimationCallback callback) {
    if (callback == null) return;
    if (callbacks == null) callbacks = new ArrayList<>();
    if (!callbacks.contains(callback)) callbacks.add(callback);
  }
  @Override public boolean unregisterAnimationCallback(AnimationCallback callback) {
    return callbacks != null && callbacks.remove(callback);
  }
  @Override public void clearAnimationCallbacks() {
    if (callbacks != null) callbacks.clear();
  }
  private void notifyCallbacks(boolean start) {
    if (callbacks == null || callbacks.isEmpty()) return;
    for (AnimationCallback callback : new ArrayList<>(callbacks)) {
      if (start) callback.onAnimationStart(this);
      else callback.onAnimationEnd(this);
    }
  }

  @Override public void draw(Canvas canvas) { vector.draw(canvas); }
  @Override protected void onBoundsChange(Rect bounds) { vector.setBounds(bounds); }
  @Override protected boolean onStateChange(int[] states) { return vector.setState(states); }
  @Override protected boolean onLevelChange(int level) { return vector.setLevel(level); }
  @Override public boolean onLayoutDirectionChanged(int direction) { return vector.setLayoutDirection(direction); }
  @Override public boolean isStateful() { return vector.isStateful(); }
  @Override public boolean hasFocusStateSpecified() { return vector.hasFocusStateSpecified(); }
  @Override public void setAlpha(int alpha) { vector.setAlpha(alpha); }
  @Override public int getAlpha() { return vector.getAlpha(); }
  @Override public void setColorFilter(ColorFilter filter) { vector.setColorFilter(filter); }
  @Override public ColorFilter getColorFilter() { return vector.getColorFilter(); }
  @Override public void setTintList(ColorStateList tint) { vector.setTintList(tint); }
  @Override public void setTintBlendMode(BlendMode mode) { vector.setTintBlendMode(mode); }
  @Override public void setAutoMirrored(boolean mirror) { vector.setAutoMirrored(mirror); }
  @Override public boolean isAutoMirrored() { return vector.isAutoMirrored(); }
  @Override public int getIntrinsicWidth() { return vector.getIntrinsicWidth(); }
  @Override public int getIntrinsicHeight() { return vector.getIntrinsicHeight(); }
  @Override public void getOutline(Outline outline) { vector.getOutline(outline); }
  @Override public void setHotspot(float x, float y) { vector.setHotspot(x, y); }
  @Override public void setHotspotBounds(int l, int t, int r, int b) { vector.setHotspotBounds(l, t, r, b); }
  @Override public void getHotspotBounds(Rect out) { vector.getHotspotBounds(out); }
  @Override public Insets getOpticalInsets() { return vector.getOpticalInsets(); }
  @Override public int getOpacity() { return vector.getOpacity(); }
  @Override public int getChangingConfigurations() {
    return super.getChangingConfigurations() | vector.getChangingConfigurations();
  }
  @Override public ConstantState getConstantState() { return state; }
}
