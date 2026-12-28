package android.animation;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collection;
import java.util.Comparator;
import java.util.IdentityHashMap;
import java.util.List;

/** A dependency graph driven by one frame callback, including nested sets. */
public final class AnimatorSet extends Animator {
  // Members of a "with" group start together, but an "after" edge waits
  // for its particular source, not the longest member of the source group.
  private static final class Group {
    final ArrayList<Node> members = new ArrayList<>();
    int pending;
    long start;
  }
  private static final class Node {
    final Animator child;
    final ArrayList<Node> next = new ArrayList<>();
    Group group = new Group();
    long delay, length, start, begin, end;
    boolean active, finished;
    Node(Animator animator) {
      child = animator;
      group.members.add(this);
    }
  }
  private ArrayList<Node> nodes = new ArrayList<>();
  private IdentityHashMap<Animator, Node> children = new IdentityHashMap<>();
  private Node[] order;
  private boolean graphChanged;
  private long duration = -1, delay, span;
  private TimeInterpolator interpolator;
  private long position, lastTime = -1, delayLeft;
  private int run;
  private boolean started, backwards, ending, sought, initialized, cycle;

  public AnimatorSet() {}
  private boolean contains(Animator animator) {
    if (this == animator || children.containsKey(animator)) return true;
    for (Node node : nodes)
      if (node.child instanceof AnimatorSet set && set.contains(animator)) return true;
    return false;
  }
  private Node node(Animator animator) {
    if (animator == null) throw new NullPointerException("Missing child animator");
    Node result = children.get(animator);
    if (result != null) return result;
    if (animator instanceof AnimatorSet set && set.contains(this))
      throw new IllegalArgumentException("AnimatorSet cannot contain itself");
    result = new Node(animator);
    children.put(animator, result);
    nodes.add(result);
    graphChanged = true;
    return result;
  }
  private void together(Group a, Group b) {
    if (a == b) return;
    if (a.members.size() < b.members.size()) {
      together(b, a);
      return;
    }
    for (Node node : b.members) node.group = a;
    a.members.addAll(b.members);
    graphChanged = true;
  }
  private void before(Node a, Node b) {
    if (!a.next.contains(b)) a.next.add(b);
    graphChanged = true;
  }
  public class Builder {
    private final Node anchor;
    private Builder(Node node) { anchor = node; }
    public Builder with(Animator animator) {
      together(anchor.group, node(animator).group);
      return this;
    }
    public Builder before(Animator animator) {
      AnimatorSet.this.before(anchor, node(animator));
      return this;
    }
    public Builder after(Animator animator) {
      AnimatorSet.this.before(node(animator), anchor);
      return this;
    }
    public Builder after(long delay) { return after(ValueAnimator.ofFloat(0, 1).setDuration(delay)); }
  }
  public Builder play(Animator animator) { return animator == null ? null : new Builder(node(animator)); }
  public void playTogether(Animator... animators) {
    if (animators != null) playTogether(Arrays.asList(animators));
  }
  public void playTogether(Collection<Animator> animators) {
    if (animators == null) return;
    Builder first = null;
    for (Animator animator : animators) {
      if (first == null) first = play(animator);
      else first.with(animator);
    }
  }
  public void playSequentially(Animator... animators) {
    if (animators != null) playSequentially(Arrays.asList(animators));
  }
  public void playSequentially(List<Animator> animators) {
    if (animators == null) return;
    Node previous = null;
    for (Animator animator : animators) {
      Node current = node(animator);
      if (previous != null) before(previous, current);
      previous = current;
    }
  }
  public ArrayList<Animator> getChildAnimations() {
    var result = new ArrayList<Animator>(nodes.size());
    for (Node node : nodes) result.add(node.child);
    return result;
  }
  @Override public void setTarget(Object target) {
    for (Node node : nodes) node.child.setTarget(target);
    initialized = false;
  }
  @Override public void setupStartValues() { for (Node node : nodes) node.child.setupStartValues(); }
  @Override public void setupEndValues() { for (Node node : nodes) node.child.setupEndValues(); }
  @Override public void setStartDelay(long millis) { delay = Math.max(0, millis); }
  @Override public long getStartDelay() { return delay; }
  @Override public AnimatorSet setDuration(long millis) {
    if (millis < 0) throw new IllegalArgumentException("Negative AnimatorSet duration");
    duration = millis;
    return this;
  }
  @Override public long getDuration() { return duration; }
  @Override public void setInterpolator(TimeInterpolator value) { interpolator = value; }
  @Override public TimeInterpolator getInterpolator() { return interpolator; }
  @Override public long getTotalDuration() {
    prepare();
    return span == Long.MAX_VALUE ? DURATION_INFINITE : add(delay, span);
  }
  private static long add(long a, long b) {
    if (b == DURATION_INFINITE || b > Long.MAX_VALUE - a) return Long.MAX_VALUE;
    return a + b;
  }

  // Child timing is mutable even without changes to the graph. Rebuild the
  // topological schedule only when one of its inputs has actually changed.
  private void prepare() {
    // Changes made from a callback belong to the next run. Keep the
    // current schedule stable until all its child callbacks have returned.
    if (started) return;
    boolean dirty = graphChanged || order == null;
    for (Node node : nodes) {
      Animator child = node.child;
      if (duration >= 0 && child.getDuration() != duration) child.setDuration(duration);
      if (interpolator != null && child.getInterpolator() != interpolator) child.setInterpolator(interpolator);
      long length = child.getTotalDuration(), startDelay = child.getStartDelay();
      dirty |= node.length != length || node.delay != startDelay;
      node.length = length;
      node.delay = startDelay;
    }
    if (!dirty) return;
    graphChanged = false;
    initialized = false;
    var ready = new ArrayDeque<Group>();
    for (Node node : nodes) {
      node.group.pending = 0;
      node.group.start = 0;
    }
    for (Node node : nodes) for (Node next : node.next) ++next.group.pending;
    for (Node node : nodes)
      if (node.group.pending == 0 && node.group.members.get(0) == node) ready.add(node.group);

    int count = 0;
    span = 0;
    order = new Node[nodes.size()];
    while (!ready.isEmpty()) {
      Group group = ready.remove();
      for (Node node : group.members) {
        order[count++] = node;
        node.start = group.start;
        node.begin = add(group.start, node.delay);
        node.end = add(group.start, node.length);
        span = Math.max(span, node.end);
        for (Node next : node.next) {
          Group target = next.group;
          target.start = Math.max(target.start, node.end);
          if (--target.pending == 0) ready.add(target);
        }
      }
    }
    cycle = count != order.length;
    if (cycle) {
      span = Long.MAX_VALUE;
      order = Arrays.copyOf(order, count);
    }
    // Stable ties preserve dependencies through chains of zero-duration nodes.
    Arrays.sort(order, Comparator.comparingLong(n -> n.begin));
  }

  public long getCurrentPlayTime() { return backwards ? span - position : position; }
  public void setCurrentPlayTime(long time) {
    prepare();
    if (time < 0 || time > span) throw new UnsupportedOperationException("Play time outside AnimatorSet");
    lastTime = -1;
    delayLeft = 0;
    sought = !started;
    seekTo(backwards ? span - time : time);
  }
  private void initializeValues() {
    if (initialized) return;
    initialized = true;
    // Let an implicit start value observe the result of any earlier segment
    // on the same property, even when the first seek goes into a later child.
    for (Node node : order)
      if (node.begin != Long.MAX_VALUE)
        node.child.seekTo(node.end == Long.MAX_VALUE ? 0 : node.end - node.begin);
  }
  @Override void resetBeforeStart() {
    initializeValues();
    position = 0;
    for (int i = order.length - 1; i >= 0; --i) {
      Node node = order[i];
      if (started && !backwards) node.finished = false;
      if (node.begin != Long.MAX_VALUE) node.child.resetBeforeStart();
    }
  }
  @Override void seekTo(long time) {
    initializeValues();
    position = time;
    // A live seek can rewind across any number of finished children. The
    // next pulse must advance them again once it reaches their interval.
    if (started) {
      for (Node node : order)
        if (backwards ? time > node.begin : time < node.end) node.finished = false;
    }
    for (int i = order.length - 1; i >= 0 && order[i].begin > time; --i) {
      Node node = order[i];
      if (node.begin != Long.MAX_VALUE) node.child.resetBeforeStart();
    }
    for (Node node : order) {
      if (node.begin > time) break;
      node.child.seekTo(Math.min(time, node.end) - node.begin);
    }
  }

  @Override public boolean isStarted() { return started; }
  @Override public boolean isRunning() { return started && delayLeft == 0; }
  @Override public void start() { start(false); }
  public void reverse() { start(!started || !backwards); }
  private void start(boolean reverse) {
    requireLooper();
    if (started && reverse == backwards) return;
    prepare();
    if (cycle || reverse && span == Long.MAX_VALUE)
      throw new UnsupportedOperationException("Cannot play a cycle or reverse an infinite AnimatorSet");
    if (started) {
      backwards = reverse;
      delayLeft = 0;
      lastTime = -1;
      for (Node node : order)
        node.finished = !node.active && (reverse ? position < node.begin : position > node.end);
      return;
    }
    long initial = sought && (!reverse || position != 0) ? position : reverse ? span : 0;
    delayLeft = reverse || sought ? 0 : delay;
    position = initial;
    int current = begin(reverse);
    if (run != current) return;
    if (order.length == 0 && delayLeft == 0) {
      finish();
      return;
    }
    requestFrames();
    if (reverse || initialized) seekTo(position);
    if (run == current && delayLeft == 0) pulse();
  }
  private int begin(boolean reverse) {
    int current = ++run;
    clearPause();
    started = true;
    ending = sought = false;
    backwards = reverse;
    lastTime = -1;
    for (Node node : order) node.active = node.finished = false;
    notifyStart(reverse);
    return current;
  }
  @Override void doFrame(long now) {
    if (!started || isPaused()) return;
    long elapsed = lastTime < 0 ? 0 : Math.max(0, now - lastTime);
    lastTime = now;
    if (elapsed < delayLeft) {
      delayLeft -= elapsed;
      return;
    }
    elapsed -= delayLeft;
    delayLeft = 0;
    position = backwards ? Math.max(0, position - elapsed) : Math.min(span, add(position, elapsed));
    int current = run;
    pulse();
    if (current == run && position == (backwards ? 0 : span)) finish();
  }
  @Override void drive(long time, boolean reverse, boolean done) {
    delayLeft = Math.max(0, -time);
    if (!started && begin(reverse) != run) return;
    if (time < 0 || isPaused()) return;
    position = time;
    backwards = reverse;
    int current = run;
    pulse();
    if (current == run && done) finish();
  }
  private void pulse() {
    int current = run;
    for (int i = 0; i < order.length; ++i) {
      Node node = order[backwards ? order.length - 1 - i : i];
      if (node.finished || (backwards ? position > node.end : position < node.start)) continue;
      if (node.active && !node.child.isStarted()) {
        node.finished = true; // Cancelled independently.
        node.active = false;
        continue;
      }
      boolean done = backwards ? position <= node.begin : position >= node.end;
      long time = Math.min(position, node.end) - node.begin;
      node.active = true;
      node.child.drive(backwards ? Math.max(0, time) : time, backwards, done);
      if (current != run) return;
      node.finished = done;
      node.active = !done;
    }
  }

  @Override public void pause() {
    if (!started || isPaused()) return;
    super.pause();
    lastTime = -1;
    for (Node node : order) if (node.active) node.child.pause();
  }
  @Override public void resume() {
    if (!isPaused()) return;
    super.resume();
    for (Node node : order) if (node.active) node.child.resume();
    if (handler != null) handler.requestFrame();
  }
  @Override public void end() { stop(false); }
  @Override public void cancel() { stop(true); }
  private void stop(boolean cancel) {
    requireLooper();
    if (!started || ending) return;
    int current = run;
    ending = true;
    if (cancel) notifyCancel();
    for (int i = 0; i < order.length && current == run; ++i) {
      Node node = order[backwards ? order.length - 1 - i : i];
      if (cancel) {
        if (node.active) node.child.cancel();
      } else if (!node.finished) {
        if (node.child.isPaused()) node.child.resume();
        node.child.drive(backwards || node.end == Long.MAX_VALUE ? 0 : node.end - node.begin, backwards, true);
      }
    }
    if (current == run) finish();
  }
  private void finish() {
    stopFrames();
    boolean reverse = backwards;
    started = ending = backwards = false;
    position = 0;
    clearPause();
    ++run;
    notifyEnd(reverse);
  }
  @Override public AnimatorSet clone() {
    var copy = (AnimatorSet) super.clone();
    copy.nodes = new ArrayList<>();
    copy.children = new IdentityHashMap<>();
    copy.order = null;
    copy.started = copy.backwards = copy.ending = copy.sought = copy.initialized = false;
    copy.run = 0;
    copy.position = 0;
    var mapped = new IdentityHashMap<Node, Node>();
    for (Node node : nodes) mapped.put(node, copy.node(node.child.clone()));
    for (Node node : nodes) {
      Node target = mapped.get(node);
      copy.together(mapped.get(node.group.members.get(0)).group, target.group);
      for (Node next : node.next) target.next.add(mapped.get(next));
    }
    return copy;
  }
  @Override public String toString() { return "AnimatorSet " + getChildAnimations(); }
}
