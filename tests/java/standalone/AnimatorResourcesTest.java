import android.R;
import android.animation.*;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.Resources;
import android.view.InflateException;
import android.view.View;
import android.view.LayoutInflater;
import java.io.ByteArrayInputStream;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Arrays;
import java.util.List;
import static android.util.TypedValue.*;

public final class AnimatorResourcesTest {
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("animator resource check " + checks);
    ++checks;
  }
  private static void near(float a, float b) {
    if (!(Math.abs(a - b) < .001f)) throw new AssertionError(checks + " expected " + b + ", got " + a);
    ++checks;
  }
  public static final class Model {
    float x, y;
    int count;
    public float getX() { return x; }
    public void setX(float value) { x = value; }
    public float getY() { return y; }
    public void setY(float value) { y = value; }
    public int getCount() { return count; }
    public void setCount(int value) { count = value; }
  }

  // Compiled Android XML. Keep attribute IDs, references and type codes so
  // the test exercises the resource parser and theme resolution together.
  private static final int DOC = 0x7f0b0001;
  private static final List<String> pool = List.of(
      "duration", "startOffset", "repeatCount", "repeatMode", "interpolator", "ordering",
      "propertyName", "valueFrom", "valueTo", "valueType", "fraction", "value",
      "pathData", "propertyXName", "propertyYName", "animation", "state_pressed", "stateListAnimator", "View",
      "set", "animator", "objectAnimator", "propertyValuesHolder", "keyframe",
      "x", "y", "count", "alpha", "M1,2 L21,12", "M3,4 L27,16", "M1,2 H9",
      "selector", "item", "http://schemas.android.com/apk/res/android");
  private static final int[] ids = {
      R.attr.duration, R.attr.startOffset, R.attr.repeatCount, R.attr.repeatMode, R.attr.interpolator,
      R.attr.ordering, R.attr.propertyName, R.attr.valueFrom, R.attr.valueTo, R.attr.valueType,
      R.attr.fraction, R.attr.value, R.attr.pathData, R.attr.propertyXName, R.attr.propertyYName,
      R.attr.animation, R.attr.state_pressed, R.attr.stateListAnimator
  };
  private record Attr(String name, int type, int value) {}
  private static Attr number(String name, int value) { return new Attr(name, TYPE_INT_DEC, value); }
  private static Attr decimal(String name, float value) {
    return new Attr(name, TYPE_FLOAT, Float.floatToIntBits(value));
  }
  private static Attr text(String name, String value) { return new Attr(name, TYPE_STRING, pool.indexOf(value)); }
  private static final Attr LINEAR = new Attr("interpolator", TYPE_REFERENCE, R.interpolator.linear);
  private static final class Doc {
    final ByteBuffer b = ByteBuffer.allocate(4096).order(ByteOrder.LITTLE_ENDIAN);
    Doc() {
      b.putInt(0x00080003).putInt(0);
      int at = b.position(), data = at + 28 + 4 * pool.size();
      b.putInt(0x001c0001).putInt(0).putInt(pool.size()).putInt(0).putInt(0).putInt(data - at).putInt(0);
      b.position(data);
      for (int i = 0; i < pool.size(); ++i) {
        String name = pool.get(i);
        b.putInt(at + 28 + 4 * i, b.position() - data);
        b.putShort((short) name.length());
        for (char c : name.toCharArray()) b.putChar(c);
        b.putChar((char) 0);
      }
      while (b.position() % 4 != 0) b.put((byte) 0);
      b.putInt(at + 4, b.position() - at);
      b.putInt(0x00080180).putInt(8 + 4 * ids.length);
      for (int id : ids) b.putInt(id);
    }
    Doc begin(String tag, Attr... attrs) {
      b.putInt(0x00100102).putInt(36 + attrs.length * 20).putInt(1).putInt(-1);
      b.putInt(-1).putInt(pool.indexOf(tag)).putInt(0x00140014).putInt(attrs.length).putInt(0);
      for (Attr a : attrs) {
        b.putInt(pool.size() - 1).putInt(pool.indexOf(a.name)).putInt(-1);
        b.putInt(8 | (a.type << 24)).putInt(a.value);
      }
      return this;
    }
    Doc end(String tag) {
      b.putInt(0x00100103).putInt(24).putInt(1).putInt(-1).putInt(-1).putInt(pool.indexOf(tag));
      return this;
    }
    Doc element(String tag, Attr... attrs) { return begin(tag, attrs).end(tag); }
    byte[] bytes() {
      b.putInt(4, b.position());
      return Arrays.copyOf(b.array(), b.position());
    }
    Context context() {
      byte[] bytes = bytes();
      var resources = new Resources(Resources.getSystem().getAssets(), null, null) {
        @Override public InputStream openRawResource(int id) {
          if (id == DOC + 1) {
            return new ByteArrayInputStream(new Doc().element("View",
                new Attr("stateListAnimator", TYPE_REFERENCE, DOC)).bytes());
          }
          return id == DOC ? new ByteArrayInputStream(bytes) : super.openRawResource(id);
        }
      };
      return new ContextWrapper(null) {
        @Override public Resources getResources() { return resources; }
        @Override public ClassLoader getClassLoader() { return AnimatorResourcesTest.class.getClassLoader(); }
      };
    }
    Animator read() { return AnimatorInflater.loadAnimator(context(), DOC); }
  }

  private static void sets() {
    Doc doc = new Doc().begin("set", number("ordering", 1))
        .element("objectAnimator", text("propertyName", "x"), number("duration", 120), LINEAR,
            new Attr("valueFrom", TYPE_DIMENSION, 2 << 8), new Attr("valueTo", TYPE_DIMENSION, 14 << 8))
        .begin("set")
        .element("objectAnimator", text("propertyName", "y"), number("duration", 80),
            number("startOffset", 20), LINEAR, decimal("valueFrom", 4), decimal("valueTo", 12))
        .element("objectAnimator", text("propertyName", "count"), number("valueType", 1),
            number("duration", 50), number("repeatCount", 1), number("repeatMode", ValueAnimator.REVERSE),
            number("valueFrom", 1), number("valueTo", 11), LINEAR)
        .end("set").end("set");
    AnimatorSet set = (AnimatorSet) doc.read();
    check(set.getChildAnimations().size() == 2 && set.getTotalDuration() == 220);
    var other = (AnimatorSet) doc.read();
    set.setTarget(new Model());
    check(other.getChildAnimations().get(0) != set.getChildAnimations().get(0));
    Model m = new Model();
    other.setTarget(m);
    other.setCurrentPlayTime(60);
    near(m.x, 8);
    other.setCurrentPlayTime(180);
    near(m.x, 14);
    near(m.y, 8);
    // Reversing the second iteration uses float time and truncates
    // the distance traveled, including just below an integer.
    check(m.count == 1 + (int) (10 * (2 - 60 / 50f)));
    other.setCurrentPlayTime(195);
    near(m.y, 9.5f);
    check(m.count == 6);
    other.setCurrentPlayTime(220);
    near(m.y, 12);
    check(m.count == 1);
  }

  private static void values() {
    var color = (ValueAnimator) new Doc().element("animator", LINEAR,
        new Attr("valueFrom", TYPE_INT_COLOR_ARGB8, 0xff000000),
        new Attr("valueTo", TYPE_INT_COLOR_ARGB8, 0xffffffff)).read();
    color.setCurrentFraction(.5f);
    check(color.getAnimatedValue().equals(0xffbababa));
    var curve = (ObjectAnimator) new Doc().begin("objectAnimator", LINEAR)
        .begin("propertyValuesHolder", text("propertyName", "x"))
        .element("keyframe", decimal("fraction", 0), decimal("value", 2))
        .element("keyframe", decimal("value", 5))
        .element("keyframe", decimal("value", 23))
        .element("keyframe", decimal("fraction", .75f), decimal("value", 32))
        .end("propertyValuesHolder")
        .begin("propertyValuesHolder", text("propertyName", "y"))
        .element("keyframe", decimal("fraction", .5f), decimal("value", 12))
        .element("keyframe", decimal("value", 16),
            new Attr("interpolator", TYPE_REFERENCE, R.interpolator.accelerate_quad))
        .end("propertyValuesHolder")
        .element("propertyValuesHolder", text("propertyName", "count"), number("valueType", 1),
            number("valueTo", 22))
        .end("objectAnimator").read();
    check(curve.getValues().length == 3);
    Model m = new Model();
    m.x = 100;
    m.y = 4;
    m.count = 2;
    curve.setTarget(m);
    curve.setCurrentFraction(.25f);
    near(m.x, 5);
    near(m.y, 8);
    check(m.count == 7);
    curve.setCurrentFraction(.75f);
    near(m.x, 32);
    near(m.y, 13);
    curve.setCurrentFraction(1);
    near(m.x, 100);
    near(m.y, 16);
    check(m.count == 22);
  }

  private static void paths() {
    var motion = (ObjectAnimator) new Doc().element("objectAnimator", LINEAR,
        text("pathData", "M1,2 L21,12"), text("propertyXName", "x"), text("propertyYName", "y")).read();
    Model target = new Model();
    motion.setTarget(target);
    for (int i = 0; i <= 256; ++i) {
      motion.setCurrentFraction(i / 256f);
      near(target.x, 1 + 20 * i / 256f);
      near(target.y, 2 + 10 * i / 256f);
    }
    var morph = (ValueAnimator) new Doc().element("animator", LINEAR, number("valueType", 2),
        text("valueFrom", "M1,2 L21,12"), text("valueTo", "M3,4 L27,16")).read();
    var clone = morph.clone();
    morph.setCurrentFraction(.25f);
    Object first = morph.getAnimatedValue();
    clone.setCurrentFraction(.75f);
    check(first != null && first != clone.getAnimatedValue());
    try {
      new Doc().element("animator", number("valueType", 2), text("valueFrom", "M1,2 L21,12"),
          text("valueTo", "M1,2 H9")).read();
      throw new AssertionError("incompatible path");
    } catch (InflateException expected) { ++checks; }
  }

  static Context selector() {
    return new Doc().begin("selector")
        .begin("item", new Attr("state_pressed", TYPE_INT_BOOLEAN, 0))
        .element("objectAnimator", text("propertyName", "alpha"), LINEAR,
            number("duration", 50), decimal("valueFrom", .1f), decimal("valueTo", .6f))
        .end("item")
        .element("item", new Attr("animation", TYPE_REFERENCE, R.animator.fade_in))
        .end("selector").context();
  }

  public static void main(String[] args) {
    sets();
    values();
    paths();
    var c = selector();
    var states = AnimatorInflater.loadStateListAnimator(c, DOC);
    check(states != states.clone());
    var inflated = LayoutInflater.from(c).inflate(DOC + 1, null, false);
    check(inflated.getStateListAnimator() != null);
    inflated.setStateListAnimator(states);
    check(inflated.getStateListAnimator() == states);
    inflated.setPressed(true);
    inflated.jumpDrawablesToCurrentState();
    near(inflated.getAlpha(), 1);
    inflated.setStateListAnimator(null);
    check(inflated.getStateListAnimator() == null);
    for (var property : java.util.List.of(View.X, View.Y, View.TRANSLATION_X, View.TRANSLATION_Y, View.ALPHA)) {
      var animator = ObjectAnimator.ofFloat(inflated, property, 0, 1);
      animator.setInterpolator(null);
      for (int step = 0; step <= 32; ++step) {
        animator.setCurrentFraction(step / 32f);
        near(property.get(inflated), step / 32f);
      }
    }
    for (int id : new int[]{R.animator.fade_in, R.animator.fade_out}) {
      var v = new View(c);
      var animation = (ObjectAnimator) AnimatorInflater.loadAnimator(c, id);
      check(animation.getDuration() > 0 && "alpha".equals(animation.getPropertyName()));
      animation.setTarget(v);
      animation.setCurrentFraction(1);
      near(v.getAlpha(), id == R.animator.fade_in ? 1 : 0);
    }
    try {
      new Doc().begin("set").element("item").end("set").read();
      throw new AssertionError("unexpected child");
    } catch (InflateException expected) { ++checks; }
    try {
      AnimatorInflater.loadStateListAnimator(new Doc().begin("selector").element("item").end("selector").context(), DOC);
      throw new AssertionError("missing animator");
    } catch (InflateException expected) { ++checks; }
    System.out.println("CASES animator resources " + checks);
  }
}
