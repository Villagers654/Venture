import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.*;
import android.util.Xml;
import java.io.StringReader;

public final class ProgressArtworkTest {
  static int checks;
  static void check(boolean value) {
    if (!value) throw new AssertionError("progress artwork " + checks);
    ++checks;
  }
  static Bitmap frame(Drawable d) {
    Bitmap b = Bitmap.createBitmap(84, 64, Bitmap.Config.ARGB_8888);
    d.setBounds(7, 3, 73, 57);
    d.draw(new Canvas(b));
    return b;
  }
  static Drawable inflate(String body) throws Exception {
    var p = Xml.newPullParser();
    String tag = "com.android.internal.graphics.drawable.AnimationScaleListDrawable";
    p.setInput(new StringReader("<" + tag + " xmlns:android=\"http://schemas.android.com/apk/res/android\">"
        + body + "</" + tag + ">"));
    return Drawable.createFromXml(Resources.getSystem(), p);
  }
  public static void main(String[] args) throws Exception {
    Resources r = Resources.getSystem();
    for (String name : new String[]{"progress_small_material", "progress_medium_material", "progress_large_material"}) {
      int id = r.getIdentifier(name, "drawable", "android");
      check(id != 0);
      var theme = r.newTheme();
      theme.applyStyle(android.R.style.Theme_Material_Light, true);
      Drawable d = r.getDrawable(id, theme);
      check(d instanceof DrawableContainer && d instanceof Animatable);
      check(d.getCurrent() instanceof AnimatedVectorDrawable && !((Animatable) d).isRunning());
      check(d.getIntrinsicWidth() > 0 && d.getIntrinsicHeight() > 0);
      try (var xml = r.getXml(id)) {
        Drawable p = Drawable.createFromXml(r, xml, theme);
        check(p.getCurrent() != d.getCurrent() && p.getCurrent().getClass() == d.getCurrent().getClass());
        check(frame(d).sameAs(frame(p)));
      }
      check(d.getConstantState() != null);
      Drawable clone = d.getConstantState().newDrawable().mutate();
      check(clone instanceof Animatable && clone.getCurrent() != d.getCurrent());
      check(frame(clone).sameAs(frame(d)));
      clone.setAlpha(57);
      check(clone.getCurrent().getAlpha() == 57 && d.getCurrent().getAlpha() == 255);
      clone.setLevel(940);
      check(clone.getCurrent().getLevel() == 940 && d.getCurrent().getLevel() == 0);
      check(!((Animatable) clone).isRunning());
    }
    Drawable still = inflate("<item android:drawable=\"#0088ff\"/>");
    check(still.getCurrent() instanceof ColorDrawable);
    ((Animatable) still).start();
    check(!((Animatable) still).isRunning());
    check(frame(still).getPixel(40, 12) == 0xff0088ff);
    Drawable both = inflate("""
        <item>
          <animation-list>
            <item android:duration="100" android:drawable="#ff0000"/>
            <item android:duration="200" android:drawable="#0000ff"/>
          </animation-list>
        </item>
        <item android:drawable="#00ff00"/>""");
    check(both.getCurrent() instanceof AnimationDrawable);
    check(frame(both).getPixel(25, 30) == 0xffff0000);
    check(frame(both.getConstantState().newDrawable()).sameAs(frame(both)));
    check(inflate("").getCurrent() == null);
    System.out.println("CASES progress images " + checks);
  }
}
