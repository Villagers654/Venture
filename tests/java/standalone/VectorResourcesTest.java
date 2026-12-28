import android.R;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Rect;
import android.graphics.drawable.AnimatedVectorDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.VectorDrawable;
import android.util.DisplayMetrics;
import java.io.InputStream;
import java.util.Locale;

/** Resource loads must agree with fresh XML inflation even after edits to the caller's copy. */
public class VectorResourcesTest {
  private static int checks;
  private static void check(boolean value) {
    if (!value) throw new AssertionError("vector resource " + checks);
    ++checks;
  }
  private static int id(Resources r, String name) {
    int id = r.getIdentifier(name, "drawable", "android");
    check(id != 0);
    return id;
  }
  private static Bitmap draw(Drawable d) {
    Bitmap bitmap = Bitmap.createBitmap(36, 24, Bitmap.Config.ARGB_8888);
    d.setBounds(0, 0, 36, 24);
    d.draw(new Canvas(bitmap));
    return bitmap;
  }
  private static Drawable fresh(Resources r, int id, Resources.Theme theme) throws Exception {
    try (var xml = r.getXml(id)) {
      return Drawable.createFromXml(r, xml, theme);
    }
  }
  private static void same(Drawable actual, Drawable expected) {
    check(actual != expected && actual.getClass() == expected.getClass());
    check(actual.isStateful() == expected.isStateful());
    check(actual.getIntrinsicWidth() == expected.getIntrinsicWidth());
    check(actual.getIntrinsicHeight() == expected.getIntrinsicHeight());
    check(actual.isAutoMirrored() == expected.isAutoMirrored());
    check(actual.getAlpha() == expected.getAlpha());
    check(actual.getLevel() == expected.getLevel());
    check(actual.isVisible() == expected.isVisible());
    check(actual.canApplyTheme() == expected.canApplyTheme());
    check(actual.getBounds().equals(new Rect()));
    check(draw(actual).sameAs(draw(expected)));
    if (actual instanceof AnimatedVectorDrawable a) {
      a.reset();
      ((AnimatedVectorDrawable) expected).reset();
      check(draw(a).sameAs(draw(expected)));
    }
  }
  private static void load(Resources r, int id, Resources.Theme theme) throws Exception {
    Drawable first = r.getDrawable(id, theme);
    same(first, fresh(r, id, theme));
    Drawable second = r.getDrawable(id, theme);
    check(first != second);
    first.mutate();
    first.setAlpha(17);
    first.setLevel(42);
    first.setTint(0xff123456);
    first.setVisible(false, false);
    first.setBounds(1, 2, 3, 4);
    first.setState(new int[]{R.attr.state_checked});
    first.setAutoMirrored(!first.isAutoMirrored());
    same(second, fresh(r, id, theme));
    same(r.getDrawable(id, theme), fresh(r, id, theme));
    check(first.getAlpha() == 17 && first.getLevel() == 42 && !first.isVisible());
  }

  private static void variants() throws Exception {
    var system = Resources.getSystem();
    Resources r = new Resources(system.getAssets(), system.getDisplayMetrics(), system.getConfiguration());
    var day = r.newTheme();
    day.applyStyle(R.style.Theme_Material_Light, true);
    var night = r.newTheme();
    night.applyStyle(R.style.Theme_Material, true);
    for (String name : new String[]{"ft_avd_toarrow", "ic_menu_copy_material", "btn_checkbox_checked_mtrl",
        "ft_avd_toarrow_animation", "btn_checkbox_unchecked_to_checked_mtrl_animation"}) {
      int id = id(r, name);
      var theme = r.newTheme();
      load(r, id, null);
      load(r, id, theme);
      theme.setTo(day);
      load(r, id, theme);
      theme.applyStyle(R.style.Theme_Material, true);
      load(r, id, theme);
      theme.setTo(night);
      load(r, id, theme);
      theme.rebase();
      load(r, id, theme);
      load(r, id, day);
    }
    int id = id(r, "ic_menu_copy_material");
    DisplayMetrics metrics = r.getDisplayMetrics();
    int width = r.getDrawable(id, day).getIntrinsicWidth();
    metrics.density *= 2;
    check(r.getDrawable(id, day).getIntrinsicWidth() == 2 * width);
    load(r, id, day);
    metrics.density /= 2;
    check(r.getDrawable(id, day).getIntrinsicWidth() == width);
    var config = new Configuration(r.getConfiguration());
    config.densityDpi *= 2;
    config.setLocale(Locale.forLanguageTag("ar"));
    r.updateConfiguration(config, null);
    load(r, id, day);
    check(r.getDrawable(id, day).getIntrinsicWidth() == 2 * width);
    load(r, id, system.newTheme());
    r.getConfiguration().setLocale(Locale.US);
    load(r, id, day);
  }

  private static void custom() throws Exception {
    Resources system = Resources.getSystem();
    int icon = id(system, "ft_avd_toarrow");
    int other = id(system, "btn_radio_on_mtrl");
    class Alternating extends Resources {
      int reads;
      Alternating() { super(system.getAssets(), system.getDisplayMetrics(), system.getConfiguration()); }
      @Override public InputStream openRawResource(int id) {
        return super.openRawResource(id == icon && ++reads % 2 == 0 ? other : id);
      }
    }
    var r = new Alternating();
    for (int i = 0; i < 8; ++i) {
      Drawable d = r.getDrawable(icon, null);
      check(d instanceof VectorDrawable);
      same(d, fresh(system, i % 2 == 0 ? icon : other, null));
      check(r.reads == i + 1);
    }
  }

  public static void main(String[] args) throws Exception {
    variants();
    custom();
    System.out.println("CASES vector resource " + checks);
  }
}
