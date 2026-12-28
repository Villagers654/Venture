import android.graphics.Path;
import android.util.AttributeSet;
import android.view.InflateException;
import android.view.animation.PathInterpolator;
import java.lang.reflect.Proxy;
import java.util.HashMap;

public final class PathTimingTest {
  private static final String ANDROID = "http://schemas.android.com/apk/res/android";
  private static int checks;

  private static void near(float actual, float expected) {
    if (!(Math.abs(actual - expected) <= .000001f))
      throw new AssertionError(actual + " != " + expected);
    ++checks;
  }
  private static void fails(Class<? extends RuntimeException> expected, Runnable action) {
    try {
      action.run();
      throw new AssertionError("expected " + expected);
    } catch (RuntimeException e) {
      if (!expected.isInstance(e)) throw e;
      ++checks;
    }
  }

  private static PathInterpolator xml(String... pairs) {
    var values = new HashMap<String, String>();
    for (int i = 0; i < pairs.length; i += 2) values.put(pairs[i], pairs[i + 1]);
    var attrs = (AttributeSet) Proxy.newProxyInstance(PathTimingTest.class.getClassLoader(),
        new Class<?>[] {AttributeSet.class}, (instance, method, args) -> {
          if (method.getName().equals("getAttributeValue") && args.length == 2)
            return ANDROID.equals(args[0]) ? values.get(args[1]) : null;
          throw new AssertionError(method);
        });
    return new PathInterpolator(null, attrs);
  }
  private static void equal(PathInterpolator a, PathInterpolator b) {
    for (int i = -1; i <= 257; ++i) near(a.getInterpolation(i / 256f), b.getInterpolation(i / 256f));
  }

  private static void xmlCurves() {
    equal(xml("controlX1", ".2", "controlY1", "1.4"), new PathInterpolator(.2f, 1.4f));
    equal(xml("controlX1", ".4", "controlY1", "0", "controlX2", ".2", "controlY2", "1"),
        new PathInterpolator(.4f, 0, .2f, 1));
    equal(xml("pathData", "M0,0 C4e-1 0 .2 1 1 1", "controlX2", "0"),
        new PathInterpolator(.4f, 0, .2f, 1));
    equal(xml("pathData", "m0 0 q.25.5 .5.5t.5.5"), xml("pathData", "M0 0 Q.25 .5 .5 .5 .75 .5 1 1"));
    equal(xml("pathData", "M0,0c.125-.5 .25.25 .5.5 s.375 1 .5.5"),
        xml("pathData", "M0 0 C .125 -.5 .25 .25 .5 .5 .75 .75 .875 1.5 1 1"));
    equal(xml("pathData", "M0 0 .25.25 h.25 V.75 l.5.25c"),
        xml("pathData", "m0 0 l.25.25 H.5 v.5 L1 1"));
    var path = new Path();
    path.moveTo(0, 0);
    path.conicTo(1, 0, 1, 1, .70710677f);
    equal(xml("pathData", "M0 0 a1,1,0,0,1,1,1"), new PathInterpolator(path));
    equal(xml("pathData", "M0 0 A0,1,0,1,0,1,1"), new PathInterpolator(.5f, .5f));
    var gap = xml("pathData", "M0 0 L.5.25 m0 .5 L1 1");
    near(gap.getInterpolation(.5f), .75f);
    near(gap.getInterpolation(.25f), .125f);
    near(gap.getInterpolation(.75f), .875f);
  }

  private static void errors() {
    fails(InflateException.class, () -> xml());
    fails(InflateException.class, () -> xml("controlX1", "0"));
    fails(InflateException.class, () -> xml("controlY1", "0"));
    for (String extra : new String[] {"controlX2", "controlY2"})
      fails(InflateException.class, () -> xml("controlX1", ".2", "controlY1", ".5", extra, "1"));
    for (String data : new String[] {"", "M0 0", "M1 0L1 1", "M0 0L1 .5", "M0 0L.5 .2M.6 .2L1 1",
        "M0 0H.5H.2L1 1", "M0 0C1 0 1", "M0 0L.3e- .5", "M0 0W1 1", "M0 0Z1 1",
        "M0 0 L1e100 0 L1 1", "M0 0Q.25 .25 .5 .5 Z L1 1"})
      fails(IllegalArgumentException.class, () -> xml("pathData", data));
  }

  public static void main(String[] args) {
    xmlCurves();
    errors();
    Path path = new Path();
    path.lineTo(.5f, .25f);
    path.lineTo(.5f, .75f);
    path.lineTo(1, 1);
    var timing = new PathInterpolator(path);
    path.reset();
    near(timing.getInterpolation(.5f), .75f);
    near(timing.getInterpolation(Float.NEGATIVE_INFINITY), 0);
    near(timing.getInterpolation(Float.POSITIVE_INFINITY), 1);
    if (!(new PathInterpolator(.5f, 2).getInterpolation(.5f) > 1)) throw new AssertionError();
    System.out.println("CASES timing checks " + checks);
  }
}
