import android.R;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.*;
import android.util.StateSet;
import android.util.Xml;
import java.io.StringReader;
import org.xmlpull.v1.XmlPullParserException;

/** SDK client for animated selectors, using a deterministic drawable callback. */
public final class AnimatedSelectorsTest {
  private static final int RED = 0xffff0000, GREEN = 0xff00ff00, BLUE = 0xff0000ff;
  private static final int[] ON = {R.attr.state_checked}, OFF = {}, FOCUS = {R.attr.state_focused};
  private static int checks;
  private static void check(boolean value) {
    if (!value) throw new AssertionError("animated selector " + checks);
    ++checks;
  }
  private static int pixel(Drawable drawable) {
    var b = Bitmap.createBitmap(4, 4, Bitmap.Config.ARGB_8888);
    drawable.setBounds(0, 0, 4, 4);
    drawable.draw(new Canvas(b));
    return b.getPixel(2, 2);
  }
  private static final class Clock implements Drawable.Callback {
    Runnable pending, onDraw;
    int schedules;
    @Override public void invalidateDrawable(Drawable who) {
      Runnable action = onDraw;
      onDraw = null;
      if (action != null) action.run();
    }
    @Override public void scheduleDrawable(Drawable who, Runnable what, long when) {
      check(pending == null);
      pending = what;
      ++schedules;
    }
    @Override public void unscheduleDrawable(Drawable who, Runnable what) {
      if (pending == what) pending = null;
    }
    void tick() {
      Runnable next = pending;
      pending = null;
      check(next != null);
      next.run();
    }
  }
  private static AnimationDrawable frames() {
    var frames = new AnimationDrawable();
    frames.addFrame(new ColorDrawable(RED), 15);
    frames.addFrame(new ColorDrawable(GREEN), 35);
    frames.addFrame(new ColorDrawable(BLUE), 20);
    return frames;
  }
  private static AnimatedStateListDrawable selector() {
    var d = new AnimatedStateListDrawable();
    d.addState(ON, new ColorDrawable(BLUE), 20);
    d.addTransition(10, 20, frames(), true);
    d.addState(FOCUS, new ColorDrawable(GREEN), 30);
    d.addState(StateSet.WILD_CARD, new ColorDrawable(RED), 10);
    return d;
  }
  private static void framesAndCopies() {
    var d = selector();
    var clock = new Clock();
    d.setCallback(clock);
    check(d.isStateful() && d.hasFocusStateSpecified());
    check(pixel(d) == RED);
    check(d.getStateDrawable(d.findStateDrawableIndex(OFF)) == d.getCurrent());
    for (int n = 0; n < 128; ++n) {
      int before = clock.schedules;
      check(d.setState(ON));
      check(d.getCurrent() instanceof AnimationDrawable && pixel(d) == RED);
      check(!d.setState(ON.clone()) && clock.schedules == before + 1);
      clock.tick();
      check(pixel(d) == GREEN);
      check(d.setState(OFF));
      check(pixel(d) == GREEN);
      clock.tick();
      check(pixel(d) == RED && clock.pending == null);
      d.jumpToCurrentState();
      check(d.getCurrent() instanceof ColorDrawable && pixel(d) == RED);
    }
    d.setState(ON);
    clock.tick();
    var other = (AnimatedStateListDrawable) d.getConstantState().newDrawable();
    check(other != d && other.getCurrent() != d.getCurrent());
    check(other.getStateSet(0) != d.getStateSet(0));
    check(pixel(other) == RED && pixel(d) == GREEN);
    clock.tick();
    check(pixel(d) == BLUE && clock.pending == null);
    d.jumpToCurrentState();
    check(pixel(d) == BLUE && d.getCurrent() instanceof ColorDrawable);
    d.setState(OFF);
    check(pixel(d) == BLUE);
    clock.tick();
    check(pixel(d) == GREEN);
    Runnable old = clock.pending;
    d.setState(FOCUS);
    check(d.getCurrent() instanceof ColorDrawable && pixel(d) == GREEN && clock.pending == null);
    old.run();
    check(clock.pending == null && pixel(d) == GREEN);
    d.setState(OFF);
    d.setState(ON);
    check(clock.pending != null);
    d.setVisible(false, false);
    check(clock.pending == null && pixel(d) == BLUE);
    d.setState(OFF);
    check(clock.pending == null && pixel(d) == RED);
    d.setVisible(true, false);
    d.setState(ON);
    clock.tick();
    d.setVisible(true, true);
    check(pixel(d) == RED);
    d.jumpToCurrentState();
    check(clock.pending == null && pixel(d) == BLUE && pixel(other) == RED);
  }
  private static void interrupts() {
    var d = selector();
    var clock = new Clock();
    d.setCallback(clock);
    d.setState(ON);
    clock.tick();
    Runnable old = clock.pending;
    d.setState(OFF);
    check(clock.pending != null && pixel(d) == GREEN);
    // The old callback could already be in the UI thread's queue.
    old.run();
    check(clock.pending != null && pixel(d) == GREEN);
    clock.tick();
    check(clock.pending == null && pixel(d) == RED);
    d.jumpToCurrentState();

    d.setState(ON);
    clock.onDraw = () -> d.setState(FOCUS);
    clock.tick();
    check(d.getCurrent() instanceof ColorDrawable && pixel(d) == GREEN);
    check(clock.pending == null);

    d.setState(OFF);
    d.setState(ON);
    old = clock.pending;
    d.setVisible(true, true);
    old.run();
    check(clock.pending != null && pixel(d) == RED);
    clock.tick();
    check(clock.pending != null && pixel(d) == GREEN);
    d.setVisible(false, false);
    check(clock.pending == null && pixel(d) == BLUE);
  }

  private static void duringSelection() {
    var d = selector();
    var clock = new Clock();
    d.setCallback(clock);
    clock.onDraw = d::jumpToCurrentState;
    d.setState(ON);
    check(d.getCurrent() instanceof ColorDrawable && pixel(d) == BLUE);
    check(clock.pending == null);
    clock.onDraw = () -> d.setState(FOCUS);
    d.setState(OFF);
    check(d.getCurrent() instanceof ColorDrawable && pixel(d) == GREEN);
    check(clock.pending == null);
  }

  private static final class Motion extends ColorDrawable implements Animatable {
    int starts, stops;
    Runnable end;
    Motion() { super(GREEN); }
    @Override public void start() { ++starts; }
    @Override public boolean isRunning() { return starts > stops; }
    @Override public void stop() { ++stops; if (end != null) end.run(); }
  }
  private static void callbacks() {
    var d = new AnimatedStateListDrawable();
    Motion motion = new Motion();
    d.addState(ON, new ColorDrawable(BLUE), 2);
    d.addState(FOCUS, new ColorDrawable(GREEN), 3);
    d.addState(OFF, new ColorDrawable(RED), 1);
    d.addTransition(1, 2, motion, false);
    d.setState(ON);
    check(d.getCurrent() == motion && motion.starts == 1 && motion.isRunning());
    d.setState(new int[]{R.attr.state_checked, R.attr.state_enabled});
    check(motion.starts == 1 && motion.stops == 0);
    d.setState(OFF);
    check(motion.stops == 1 && pixel(d) == RED);
    d.setState(ON);
    motion.end = () -> d.setState(FOCUS);
    d.setState(OFF);
    check(motion.stops == 2 && d.getState() == FOCUS && pixel(d) == GREEN);
    d.setState(OFF);
    d.setState(ON);
    d.selectDrawable(d.findStateDrawableIndex(OFF));
    check(motion.stops == 3 && d.getState() == FOCUS && pixel(d) == GREEN);
    var noMatch = new AnimatedStateListDrawable();
    noMatch.addState(ON, new ColorDrawable(BLUE));
    noMatch.setState(ON);
    check(pixel(noMatch) == BLUE);
    noMatch.setState(OFF);
    check(noMatch.getCurrent() == null);
  }
  private static AnimatedStateListDrawable inflate(String children) throws Exception {
    var parser = Xml.newPullParser();
    parser.setInput(new StringReader("<animated-selector xmlns:android='http://schemas.android.com/apk/res/android'>"
        + children + "</animated-selector>"));
    return (AnimatedStateListDrawable) Drawable.createFromXml(Resources.getSystem(), parser);
  }
  private static void xml() throws Exception {
    String tags = """
        <item android:id="@2" android:state_checked="true" android:drawable="#00f"/>
        <item android:id="@1" android:drawable="#f00"/>
        <transition android:fromId="@1" android:toId="@2" android:reversible="true">
          <animation-list>
            <item android:duration="10" android:drawable="#0f0"/>
            <item android:duration="20" android:drawable="#00f"/>
          </animation-list>
        </transition>""";
    var d = inflate(tags);
    var clock = new Clock();
    d.setCallback(clock);
    check(pixel(d) == RED);
    d.setState(ON);
    check(pixel(d) == GREEN && clock.pending != null);
    clock.tick();
    check(pixel(d) == BLUE && clock.pending == null);
    try {
      inflate(tags.replace("android:toId=\"@2\"", ""));
      throw new AssertionError("transition without destination");
    } catch (XmlPullParserException expected) { ++checks; }
    Resources system = Resources.getSystem();
    Configuration c = new Configuration(system.getConfiguration());
    c.uiMode = (c.uiMode & ~Configuration.UI_MODE_TYPE_MASK) | Configuration.UI_MODE_TYPE_WATCH;
    Resources watch = new Resources(system.getAssets(), system.getDisplayMetrics(), c);
    for (String name : new String[]{"btn_check_material_anim", "btn_radio_material_anim", "seekbar_thumb_material_anim",
        "switch_thumb_material_anim", "switch_thumb_watch_default_dark_anim"}) {
      Resources resources = name.contains("_watch_") ? watch : system;
      int id = resources.getIdentifier(name, "drawable", "android");
      check(id != 0);
      Drawable loaded = resources.getDrawable(id, resources.newTheme());
      check(loaded instanceof AnimatedStateListDrawable && loaded.isStateful());
      loaded.setVisible(false, false);
      loaded.setState(new int[]{R.attr.state_enabled, R.attr.state_checked, R.attr.state_pressed});
      loaded.jumpToCurrentState();
      check(loaded.getCurrent() != null);
    }
  }
  public static void main(String[] args) throws Exception {
    framesAndCopies();
    interrupts();
    duringSelection();
    callbacks();
    xml();
    System.out.println("CASES animated selectors " + checks);
  }
}
