import android.animation.*;
import android.graphics.Path;
import android.graphics.PointF;
import android.graphics.Rect;
import android.util.FloatProperty;
import android.util.IntProperty;
import android.util.NoSuchPropertyException;
import android.util.Property;
import java.util.Arrays;
import java.util.Random;

/** Runs against the framework or as a separately compiled Android SDK client. */
public class PropertyAnimationTest {
  static int checks;
  static void check(boolean ok) {
    if (!ok) throw new AssertionError("check " + checks);
    ++checks;
  }
  static void near(float a, float b) {
    if (!(Math.abs(a - b) < 0.0001f))
      throw new AssertionError("check " + checks + " expected " + b + " got " + a);
    ++checks;
  }
  static void fails(Class<? extends Throwable> expected, Runnable work) {
    try {
      work.run();
    } catch (Throwable failure) {
      if (!expected.isInstance(failure)) throw failure;
      ++checks;
      return;
    }
    throw new AssertionError("expected " + expected.getName());
  }

  public static final class Model {
    float x, y;
    int count, other;
    public int field;
    PointF point;
    int reads, writes;
    public float getX() { ++reads; return x; }
    public float getY() { return y; }
    public int getCount() { return count; }
    public void setX(float value) { x = value; ++writes; }
    public void setY(float value) { y = value; }
    public void setCount(int value) { count = value; }
    public void setOther(int value) { other = value; }
    public void setPoint(PointF p) { point = p; }
    public void setPosition(float x, float y) { this.x = x; this.y = y; }
    public void setPosition(int x, int y) { count = x; other = y; }
    public void pair(int x, int y) { count = x; other = y; }
    public void setTriplet(float x, float y, float z) { this.x = x; this.y = y; count = Math.round(z); }
    public void setBoxed(Float value) { x = value; }
    public void setDouble(double value) { y = (float) value; }
    public boolean isValid() { return true; }
  }
  static final FloatProperty<Model> X = new FloatProperty<>("x") {
    @Override public Float get(Model m) { return m.getX(); }
    @Override public void setValue(Model m, float value) { m.setX(value); }
  };
  static final IntProperty<Model> COUNT = new IntProperty<>("count") {
    @Override public Integer get(Model m) { return m.count; }
    @Override public void setValue(Model m, int v) { m.count = v; }
  };
  static <T extends ValueAnimator> T linear(T animator) {
    animator.setInterpolator(null);
    return animator;
  }

  static void properties() {
    var m = new Model();
    var field = Property.of(Model.class, Integer.class, "field");
    field.set(m, 81);
    check(field.get(m) == 81 && m.field == 81 && !field.isReadOnly());
    var valid = Property.of(Model.class, Boolean.class, "valid");
    check(valid.get(m) && valid.isReadOnly());
    fails(UnsupportedOperationException.class, () -> valid.set(m, false));
    fails(NoSuchPropertyException.class, () -> Property.of(Model.class, Integer.class, "x"));
    fails(NoSuchPropertyException.class, () -> Property.of(Model.class, String.class, "unknown"));
    Property<Model, Float> x = Property.of(Model.class, Float.class, "x");
    x.set(m, 16f);
    near(x.get(m), 16f);
    var a = linear(ObjectAnimator.ofFloat(m, x, 20));
    a.setCurrentFraction(.25f);
    near(m.x, 17);
    check(a.getTarget() == m && a.getPropertyName().equals("x"));
    a.setPropertyName("y");
    a.setFloatValues(12, 10);
    a.setCurrentFraction(.25f);
    near(m.x, 17);
    near(m.y, 11.5f);
    a.setProperty(X);
    a.setCurrentFraction(.75f);
    near(m.x, 10.5f);
    check(a.getAnimatedValue("y") == null && a.getAnimatedValue("x").equals(10.5f));
    linear(ObjectAnimator.ofFloat(m, "boxed", 1, 8)).setCurrentFraction(.5f);
    linear(ObjectAnimator.ofFloat(m, "double", 10, 16)).setCurrentFraction(.5f);
    near(m.x, 4.5f);
    near(m.y, 13f);
    var other = linear(ObjectAnimator.ofInt(m, "other", 200));
    other.setCurrentFraction(.25f);
    check(m.other == 50);
    var renamed = new ObjectAnimator();
    renamed.setProperty(COUNT);
    renamed.setTarget(m);
    renamed.setIntValues(11, 6);
    renamed.setDuration(200);
    linear(renamed).setCurrentPlayTime(100);
    check(m.count == 9 && renamed.getCurrentPlayTime() == 100);
    m.count = 42;
    renamed.setupStartValues();
    m.count = 62;
    renamed.setupEndValues();
    renamed.setCurrentFraction(.5f);
    check(m.count == 52);
  }

  static void evaluations() {
    check(new IntEvaluator().evaluate(.5f, 10, 5) == 7);
    near(new FloatEvaluator().evaluate(.5f, 2, 7), 4.5f);
    var a = linear(ValueAnimator.ofInt(10, 5));
    a.setCurrentFraction(.5f);
    check(a.getAnimatedValue().equals(8));
    a.setEvaluator(new IntEvaluator());
    a.setCurrentFraction(.5f);
    check(a.getAnimatedValue().equals(7));
    int[] pair = new int[2];
    check(new IntArrayEvaluator(pair).evaluate(.5f, new int[] {10, -11}, new int[] {5, -4}) == pair);
    check(Arrays.equals(pair, new int[] {7, -7}));
    float[] floats = new FloatArrayEvaluator().evaluate(.25f, new float[] {2, -3}, new float[] {10, 1});
    check(Arrays.equals(floats, new float[] {4, -2}));
    Rect rect = new Rect();
    check(new RectEvaluator(rect).evaluate(.5f, new Rect(9, 2, 13, 20), new Rect(4, 8, 7, 12)) == rect);
    check(rect.equals(new Rect(7, 5, 10, 16)));
    PointF pt = new PointF();
    check(new PointFEvaluator(pt).evaluate(.75f, new PointF(12, 4), new PointF(4, -4)) == pt);
    near(pt.x, 6);
    near(pt.y, -2);

    var gamma = linear(ValueAnimator.ofArgb(0xff000000, 0xffffffff));
    gamma.setCurrentFraction(.5f);
    check(gamma.getAnimatedValue().equals(0xffbababa));
    var color = linear(ObjectAnimator.ofArgb(new Model(), COUNT, 0, 0xffffffff));
    color.setCurrentFraction(.5f);
    check(((Model) color.getTarget()).count == 0x80bababa);
    check(new ArgbEvaluator().evaluate(.5f, 0, 0xffffffff).equals(0x80bababa));
    var listener = new ValueAnimator.DurationScaleChangeListener() {
      @Override public void onChanged(float scale) {}
    };
    check(ValueAnimator.getDurationScale() == 1 && ValueAnimator.areAnimatorsEnabled());
    check(ValueAnimator.registerDurationScaleChangeListener(listener));
    check(!ValueAnimator.registerDurationScaleChangeListener(listener));
    check(ValueAnimator.unregisterDurationScaleChangeListener(listener));
    check(!ValueAnimator.unregisterDurationScaleChangeListener(listener));
  }

  static void curves() {
    var empty = Keyframe.ofFloat(0);
    check(empty.getFraction() == 0 && empty.getType() == float.class && !empty.hasValue());
    empty.setValue(17);
    check(!empty.hasValue() && empty.getValue().equals(0f));
    empty.setValue(4f);
    var turn = Keyframe.ofFloat(.25f, 12f);
    turn.setInterpolator(t -> t * t);
    var copy = turn.clone();
    turn.setFraction(.5f);
    turn.setValue(2f);
    check(copy.getFraction() == .25f && copy.getValue().equals(12f));
    near(copy.getInterpolator().getInterpolation(.5f), .25f);
    var obj = Keyframe.ofObject(.4f, "v");
    check(obj.hasValue() && obj.getType() == String.class);
    obj.setValue(null);
    check(!obj.hasValue() && obj.clone().getValue() == null);

    var m = new Model();
    var x = PropertyValuesHolder.ofKeyframe(X, empty, copy, Keyframe.ofFloat(1, 0));
    var y = PropertyValuesHolder.ofKeyframe("count", Keyframe.ofInt(0, 31), Keyframe.ofInt(.5f), Keyframe.ofInt(1, 42));
    var a = linear(ObjectAnimator.ofPropertyValuesHolder(m, x, y));
    m.count = 17;
    a.setCurrentFraction(.125f);
    check(m.count == 28);
    near(m.x, 6);
    a.setCurrentFraction(.5f);
    near(m.x, 8);
    check(m.count == 17);
    check(a.getAnimatedValue("count").equals(17) && a.getAnimatedValue("x").equals(8f));
    check(a.getPropertyName().equals("x,count"));
    var cloned = a.clone();
    var next = new Model();
    next.count = -1;
    cloned.setTarget(next);
    cloned.setCurrentFraction(.5f);
    check(next.count == -1);
    cloned.getValues()[0].setKeyframes(Keyframe.ofFloat(0, 2), Keyframe.ofFloat(1, 4));
    cloned.setCurrentFraction(.5f);
    near(next.x, 3);
    a.setCurrentFraction(.5f);
    near(m.x, 8);
    check(m.count == 17);
    var early = linear(ValueAnimator.ofPropertyValuesHolder(PropertyValuesHolder.ofKeyframe("v",
        Keyframe.ofFloat(.25f, 0), Keyframe.ofFloat(.75f, 10))));
    early.setCurrentFraction(0);
    near((Float) early.getAnimatedValue(), -5);
    early.setCurrentFraction(1);
    near((Float) early.getAnimatedValue(), 15);

    var plain = linear(ValueAnimator.ofFloat(10));
    plain.setDuration(80);
    plain.setRepeatCount(2);
    plain.setRepeatMode(ValueAnimator.REVERSE);
    plain.setStartDelay(9);
    check(plain.getTotalDuration() == 249);
    for (int i = 0; i <= 12; ++i) {
      plain.setCurrentFraction(i * .25f);
      near((float) plain.getAnimatedValue(), (4 - Math.abs(i % 8 - 4)) * 2.5f);
    }
    plain.setCurrentPlayTime(-5);
    near((float) plain.getAnimatedValue(), 0);
    plain.setCurrentPlayTime(999);
    near((float) plain.getAnimatedValue(), 10);
    check(!plain.isStarted() && plain.getCurrentPlayTime() == 240);
    plain.setRepeatCount(ValueAnimator.INFINITE);
    check(plain.getTotalDuration() == Animator.DURATION_INFINITE);
    plain.setCurrentFraction(41.25f);
    near((Float) plain.getAnimatedValue(), 7.5f);
    plain.setInterpolator(t -> t * 1.5f);
    plain.setCurrentFraction(2.75f);
    near((float) plain.getAnimatedValue(), 11.25f);

    var text = linear(ValueAnimator.ofObject((TypeEvaluator<String>) (t, from, to) ->
        from + (int) (10 * t) + to, "A", "B", "C"));
    text.setCurrentFraction(.75f);
    check(text.getAnimatedValue().equals("B5C"));
    var order = new StringBuilder();
    m.x = 0;
    var listeners = linear(ObjectAnimator.ofFloat(m, X, 0, 8));
    ValueAnimator.AnimatorUpdateListener append = v -> order.append('b');
    listeners.addUpdateListener(v -> {
      near(m.x, 0);
      near((Float) v.getAnimatedValue(), 4);
      order.append('a');
      v.removeAllUpdateListeners();
      v.addUpdateListener(x1 -> order.append('c'));
    });
    listeners.addUpdateListener(append);
    listeners.setCurrentFraction(.5f);
    near(m.x, 4);
    listeners.setCurrentFraction(1);
    check(order.toString().equals("abc"));
    near(m.x, 8);
  }

  static void converters() {
    var converter = new BidirectionalTypeConverter<Integer, Float>(Integer.class, Float.class) {
      @Override public Float convert(Integer value) { return value * .25f; }
      @Override public Integer convertBack(Float value) { return (int) (value * 4); }
    };
    check(converter.invert().convert(13f) == 52 && converter.invert().invert() == converter);
    var m = new Model();
    m.x = 6;
    var animator = linear(ObjectAnimator.ofObject(m, X, converter, new IntEvaluator(), 40));
    animator.setCurrentFraction(.5f);
    near(m.x, 8);
    check(animator.getAnimatedValue().equals(8f));
    var half = new TypeConverter<Integer, Float>(Integer.class, Float.class) {
      @Override public Float convert(Integer value) { return value / 2f; }
    };
    var noStart = ObjectAnimator.ofObject(m, X, half, new IntEvaluator(), 40);
    fails(IllegalArgumentException.class, () -> noStart.setCurrentFraction(.5f));
    var named = PropertyValuesHolder.ofObject("x", new IntEvaluator(), 8, 28);
    named.setConverter(half);
    linear(ObjectAnimator.ofPropertyValuesHolder(m, named)).setCurrentFraction(.75f);
    near(m.x, 11.5f);
    var pair = new TypeConverter<Integer, int[]>(Integer.class, int[].class) {
      @Override public int[] convert(Integer n) { return new int[] {n, -n}; }
    };
    var multi = ObjectAnimator.ofMultiInt(m, "pair", pair, new IntEvaluator(), 1, 17);
    linear(multi).setCurrentFraction(.75f);
    check(m.count == 13 && m.other == -13);
    var keys = PropertyValuesHolder.ofMultiInt("pair", pair, new IntEvaluator(),
        Keyframe.ofInt(0, 22), Keyframe.ofInt(1, 14));
    linear(ObjectAnimator.ofPropertyValuesHolder(m, keys)).setCurrentFraction(.25f);
    check(m.count == 20 && m.other == -20);
  }

  static void paths() {
    var m = new Model();
    Path p = new Path();
    fails(IllegalArgumentException.class, () -> ObjectAnimator.ofFloat(m, "x", "y", p));
    p.moveTo(1, 3);
    p.lineTo(7, 3);
    p.lineTo(7, 11);
    var a = linear(ObjectAnimator.ofFloat(m, "x", "y", p));
    var b = linear(ObjectAnimator.ofInt(m, "count", "other", p));
    var helper = linear(ObjectAnimator.ofMultiFloat(m, "position", p));
    var points = linear(ObjectAnimator.ofObject(m, "point", (TypeConverter<PointF, ?>) null, p));
    var intPair = linear(ObjectAnimator.ofMultiInt(m, "position", p));
    var axis = linear(ObjectAnimator.ofFloat(m, X, null, p));
    var rounded = linear(ObjectAnimator.ofInt(m, null, COUNT, p));
    var pointName = Property.of(Model.class, Float.class, "y");
    var extract = new TypeConverter<PointF, Float>(PointF.class, Float.class) {
      @Override public Float convert(PointF value) { return value.x + value.y; }
    };
    var sum = linear(ObjectAnimator.ofObject(m, pointName, extract, p));
    p.reset();
    PointF samePoint = null;
    for (int i = 0; i <= 56; ++i) {
      float f = i / 56f;
      float x = 1 + Math.min(6, i * .25f), y = 3 + Math.max(0, i * .25f - 6);
      a.setCurrentFraction(f);
      near(m.x, x);
      near(m.y, y);
      // A path is parameterized by float fractions of its length. At
      // half-pixel ties round that sampled coordinate, not an ideal double.
      int ix = Math.round(m.x), iy = Math.round(m.y);
      b.setCurrentFraction(f);
      check(m.count == ix && m.other == iy);
      points.setCurrentFraction(f);
      near(m.point.x, x);
      near(m.point.y, y);
      if (samePoint == null) samePoint = m.point;
      check(samePoint == m.point && samePoint == points.getAnimatedValue());
      helper.setCurrentFraction(f);
      near(m.x, x);
      near(m.y, y);
      intPair.setCurrentFraction(f);
      check(m.count == ix && m.other == iy);
      axis.setCurrentFraction(f);
      near(m.x, x);
      rounded.setCurrentFraction(f);
      check(m.count == iy);
      sum.setCurrentFraction(f);
      near(m.y, x + y);
    }
    var other = new Model();
    var copy = points.clone();
    copy.setTarget(other);
    copy.setCurrentFraction(0);
    check(other.point != samePoint);
    near(other.point.x, 1);
    near(samePoint.y, 11);

    p.moveTo(4, 9);
    p.lineTo(10, 9);
    p.moveTo(60, 7);
    p.lineTo(60, 13);
    var jump = ObjectAnimator.ofFloat(m, "x", "y", p);
    jump.setInterpolator(t -> 2 * t - .5f);
    jump.setCurrentFraction(0);
    near(m.x, -2);
    near(m.y, 9);
    jump.setCurrentFraction(.5f);
    near(m.x, 10);
    jump.setCurrentFraction(.625f);
    near(m.x, 60);
    near(m.y, 10);
    jump.setCurrentFraction(1);
    near(m.y, 19);
    p.reset();
    p.moveTo(7, 4);
    linear(ObjectAnimator.ofMultiInt(m, "position", p)).setCurrentFraction(.2f);
    check(m.count == 7 && m.other == 4);

    var three = linear(ObjectAnimator.ofMultiFloat(m, "triplet", new float[][] {{1, 20, 30}, {5, 10, 40}}));
    three.setCurrentFraction(.75f);
    near(m.x, 4);
    near(m.y, 12.5f);
    check(m.count == 38);
    var clone = three.clone();
    clone.setCurrentFraction(0);
    check(((float[]) three.getAnimatedValue())[2] == 37.5f);
    linear(ObjectAnimator.ofMultiInt(m, "position", new int[][] {{10, 12}, {5, 4}})).setCurrentFraction(.5f);
    check(m.count == 7 && m.other == 8);
    fails(IllegalArgumentException.class, () -> ObjectAnimator.ofMultiInt(m, "position", new int[][] {{4}}));
    fails(IllegalArgumentException.class,
        () -> ObjectAnimator.ofMultiFloat(m, "position", new float[][] {{4, 8}, {9}}));
  }

  static void sets() {
    var m = new Model();
    m.x = -4;
    var first = linear(ObjectAnimator.ofFloat(m, X, 12).setDuration(80));
    var second = linear(ObjectAnimator.ofFloat(m, X, 52).setDuration(100));
    second.setStartDelay(20);
    var parallel = linear(ObjectAnimator.ofFloat(m, "y", 0, 100).setDuration(200));
    var count = linear(ObjectAnimator.ofInt(m, COUNT, 0, 25).setDuration(25));
    count.setRepeatCount(1);
    count.setRepeatMode(ValueAnimator.REVERSE);
    var set = new AnimatorSet();
    set.play(second).after(first).before(count);
    set.play(first).with(parallel);
    set.setStartDelay(75);
    check(set.getTotalDuration() == 325);
    check(set.getStartDelay() == 75 && set.getDuration() < 0);
    check(!set.isStarted() && !set.isRunning() && set.getCurrentPlayTime() == 0);
    var children = set.getChildAnimations();
    check(children.size() == 4 && children.get(0) == second);
    children.clear();
    check(set.getChildAnimations().size() == 4);

    var random = new Random(7249);
    for (int i = 0; i < 1000; ++i) {
      int t = random.nextInt(251);
      set.setCurrentPlayTime(t);
      check(set.getCurrentPlayTime() == t);
      float expectedX = t <= 80 ? -4 + .2f * t : t <= 100 ? 12 : 12 + .4f * Math.min(t - 100, 100);
      near(m.x, expectedX);
      near(m.y, Math.min(100, t / 2f));
      check(Math.abs(m.count - Math.max(0, 25 - Math.abs(225 - t))) <= 1);
    }
    check(m.reads == 2);
    fails(UnsupportedOperationException.class, () -> set.setCurrentPlayTime(-1));
    fails(UnsupportedOperationException.class, () -> set.setCurrentPlayTime(251));

    var other = new Model();
    other.x = 8;
    var copy = set.clone();
    copy.setTarget(other);
    check(copy.getTotalDuration() == 325 && copy.getChildAnimations().get(0) != second);
    copy.setCurrentPlayTime(20);
    near(other.x, 9);
    copy.setCurrentPlayTime(150);
    near(other.x, 32);
    near(other.y, 75);
    parallel.setDuration(400);
    check(set.getTotalDuration() == 475 && copy.getTotalDuration() == 325);

    var nest = new AnimatorSet();
    var marker = ValueAnimator.ofFloat(1, 2).setDuration(30);
    nest.playSequentially(marker, copy);
    check(nest.getTotalDuration() == 355);
    nest.setCurrentPlayTime(0);
    near(other.x, 8);
    nest.setCurrentPlayTime(145);
    near(other.x, 10);
    nest.setDuration(10);
    nest.setInterpolator(t -> t * t);
    check(nest.getTotalDuration() == 145 && marker.getDuration() == 10);
    nest.setCurrentPlayTime(90);
    near(other.x, 9);
    near(other.y, 25);
    check(nest.getInterpolator() == marker.getInterpolator());
    fails(IllegalArgumentException.class, () -> nest.setDuration(-1));
    fails(IllegalArgumentException.class, () -> copy.play(nest));

    var graph = new AnimatorSet();
    var a = ValueAnimator.ofInt(1, 2).setDuration(400);
    var b = ValueAnimator.ofInt(1, 2).setDuration(90);
    var c = ValueAnimator.ofInt(1, 2).setDuration(50);
    var d = ValueAnimator.ofInt(1, 2).setDuration(20);
    graph.play(c).with(d).after(b);
    graph.play(d).after(a);
    graph.play(a).after(30);
    check(graph.getTotalDuration() == 480);
    b.setDuration(490);
    check(graph.getTotalDuration() == 540);
    b.setRepeatCount(ValueAnimator.INFINITE);
    check(graph.getTotalDuration() == Animator.DURATION_INFINITE);
    graph.setCurrentPlayTime(850);
    check(graph.getCurrentPlayTime() == 850);
    b.setRepeatCount(0);
    graph.play(c).before(a);
    check(graph.getTotalDuration() == Animator.DURATION_INFINITE);
    check(new AnimatorSet().getTotalDuration() == 0);
    var states = new StateListAnimator();
    states.addState(new int[]{android.R.attr.state_pressed}, set);
    states.addState(new int[0], graph);
    var clone = states.clone();
    check(clone != states);
    clone.jumpToCurrentState();
  }

  static void delayedSteps() {
    // Android's animated Wi-Fi icon switches groups using delayed, zero-duration
    // scale changes. Seeking before a step must restore its starting value.
    Model m = new Model();
    var x = ObjectAnimator.ofFloat(m, "x", 1, 0).setDuration(0);
    var y = ObjectAnimator.ofFloat(m, "y", 0, 1).setDuration(0);
    x.setStartDelay(167);
    var later = new AnimatorSet();
    later.playTogether(y);
    later.setStartDelay(333);
    var set = new AnimatorSet();
    set.playTogether(x, later, ValueAnimator.ofInt(0, 1).setDuration(833));
    for (int t : new int[]{0, 166, 167, 332, 333, 833, 0, 334, 332, 168, 166}) {
      set.setCurrentPlayTime(t);
      near(m.x, t < 167 ? 1 : 0);
      near(m.y, t < 333 ? 0 : 1);
      check(later.getCurrentPlayTime() == 0 && y.getCurrentPlayTime() == 0);
    }
    set.setCurrentPlayTime(0);
    later.setCurrentPlayTime(0);
    near(m.y, 1);
  }

  static void interruptedWrites() {
    var a = new Model();
    var b = new Model();
    var target = linear(ObjectAnimator.ofFloat(a, X, 10, 30));
    target.addUpdateListener(v -> target.setTarget(b));
    target.setCurrentFraction(.25f);
    check(a.writes == 0 && b.writes == 0 && target.getTarget() == b);
    target.removeAllUpdateListeners();
    target.setCurrentFraction(.5f);
    near(b.x, 20);
    check(a.writes == 0 && b.writes == 1);
    var copy = target.clone();
    copy.setTarget(null);
    check(copy.getTarget() == null && target.getTarget() == b);
    copy.setCurrentFraction(.25f);
    near((float) copy.getAnimatedValue(), 15);
    check(a.writes == 0 && b.writes == 1);
  }

  static void retarget() {
    var random = new Random(844);
    var old = new Model();
    var next = new Model();
    for (int i = 0; i < 1800; ++i) {
      int start = random.nextInt(1000) - 500;
      int end = random.nextInt(1000) - 500;
      int other = random.nextInt(1000) - 500;
      old.x = start;
      old.reads = 0;
      next.x = other;
      next.reads = 0;
      var animator = linear((i & 1) == 0 ? ObjectAnimator.ofFloat(old, "x", end)
          : ObjectAnimator.ofFloat(old, X, end));
      animator.setCurrentFraction(.5f);
      near(old.x, (start + end) * .5f);
      var retargeted = (i & 2) == 0 ? animator.clone() : animator;
      retargeted.setTarget(next);
      for (int j = 0; j <= 16; ++j) {
        float t = j / 16f;
        retargeted.setCurrentFraction(t);
        near(next.x, other + (end - other) * t);
        near((float) retargeted.getAnimatedValue("x"), next.x);
        near(old.x, (start + end) * .5f);
      }
      check(old.reads == 1 && next.reads == 1);
      next.x = 3;
      retargeted.setFloatValues(14);
      retargeted.setCurrentFraction(.5f);
      near(next.x, 8.5f);
      check(next.reads == 2);
    }
  }

  static void numeric() {
    Random rng = new Random(2107);
    // Compare ordinary numbers with individually editable keyframes,
    // including extrapolation and the closest floats to each boundary.
    for (int count = 1; count <= 65; ++count) {
      int[] whole = new int[count];
      float[] decimal = new float[count];
      for (int j = 0; j < count; ++j) {
        whole[j] = rng.nextInt();
        decimal[j] = rng.nextFloat() * 400 - 200;
      }
      var a = ValueAnimator.ofInt(whole);
      var b = ValueAnimator.ofFloat(decimal);
      var c = ValueAnimator.ofPropertyValuesHolder(PropertyValuesHolder.ofInt("", whole));
      var d = ValueAnimator.ofPropertyValuesHolder(PropertyValuesHolder.ofFloat("", decimal));
      whole[0] = 12;
      decimal[0] = 1;
      var copy = b.clone();
      var items = new ValueAnimator[]{a, b, c, d, copy};
      float[] point = new float[1];
      for (var item : items) item.setInterpolator(f -> point[0]);
      int last = Math.max(1, count - 1);
      for (int j = 0; j < 512; ++j) {
        float edge = (float) (j % (last + 1)) / last;
        point[0] = switch (j / (last + 1)) {
          case 0 -> edge;
          case 1 -> Math.nextDown(edge);
          case 2 -> Math.nextUp(edge);
          default -> rng.nextFloat() * 2 - .5f;
        };
        for (var item : items) item.setCurrentFraction(.5f);
        check(a.getAnimatedValue().equals(c.getAnimatedValue()));
        check(b.getAnimatedValue().equals(d.getAnimatedValue()));
        check(copy.getAnimatedValue().equals(d.getAnimatedValue()));
        check(a.getAnimatedValue() == a.getAnimatedValue(""));
        check(b.getAnimatedValue("other") == null);
        if (j == 213) {
          Object v = copy.getAnimatedValue();
          check(copy.getValues() == copy.getValues());
          check(copy.getAnimatedValue().equals(v));
        }
      }
      Object original = b.getAnimatedValue();
      copy.getValues()[0].setFloatValues(3, 3);
      copy.setCurrentFraction(.25f);
      check(copy.getAnimatedValue().equals(3f));
      check(b.getAnimatedValue().equals(original));
      check(copy.getValues()[0] != b.getValues()[0]);
      check(b.getAnimatedValue().equals(original));
    }
    var a = linear(ValueAnimator.ofFloat(1, 9));
    a.addUpdateListener(current -> {
      check(current.getAnimatedValue().equals(5f));
      current.getValues()[0].setPropertyName("amount");
      check(current.getAnimatedValue("amount").equals(5f));
      current.removeAllUpdateListeners();
    });
    a.setCurrentFraction(.5f);
    a.setFloatValues(12, 2);
    a.setCurrentFraction(.75f);
    check(a.getAnimatedValue("amount").equals(4.5f));
    var b = linear(ValueAnimator.ofInt(2, 8));
    b.setCurrentFraction(.5f);
    b.setEvaluator((TypeEvaluator<Integer>) (t, start, end) -> end - start);
    check(b.getAnimatedValue().equals(5));
    b.setCurrentFraction(.25f);
    check(b.getAnimatedValue().equals(6));
  }

  public static void main(String[] args) {
    numeric();
    properties();
    evaluations();
    curves();
    converters();
    paths();
    interruptedWrites();
    retarget();
    sets();
    delayedSteps();
    System.out.println("CASES property animation checks " + checks);
  }
}
