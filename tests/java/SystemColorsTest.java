import android.R;
import android.app.Application;
import android.content.res.ColorStateList;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.drawable.ColorDrawable;
import android.os.Parcel;
import android.util.TypedValue;

public final class SystemColorsTest {
  private static void check(boolean ok, String message) {
    if (!ok) throw new AssertionError(message);
  }
  private static void palette(Resources r) throws Exception {
    check(R.color.system_primary_container_light == 0x0106005e, "first role ID");
    check(r.getColor(R.color.system_accent1_600) == 0xff00668b, "existing Android 12L accent");
    check(r.getColor(0x0106005e) == 0xffd9e2ff, "Android 14 primary container");
    check(r.getColor(0x01060060) == 0xff475d92, "Android 14 primary");
    check(r.getColor(R.color.system_error_1000) == 0xff000000, "Android 15 error");
    check(r.getColor(0x01ae0003) == 0xff000000, "staged scrim");
    int count = 0;
    for (var f : R.color.class.getFields()) {
      String name = f.getName();
      if (!name.startsWith("system_")) continue;
      ++count;
      int id = f.getInt(null), color = r.getColor(id);
      String full = "android:color/" + name;
      check(r.getIdentifier(name, "color", "android") == id, name);
      check(r.getIdentifier(full, null, null) == id && full.equals(r.getResourceName(id)), full);
      TypedValue v = new TypedValue();
      r.getValue(id, v, true);
      check(v.resourceId == id && v.data == color && v.type >= 28 && v.type <= 31, "value " + name);
      check(r.getColorStateList(id).getDefaultColor() == color, "list " + name);
      check(((ColorDrawable) r.getDrawable(id)).getColor() == color, "drawable " + name);
    }
    check(count == 194, "framework palette size " + count);
  }
  private static void themes(Resources r) {
    int legacy = r.getIdentifier("Blue_700", "color", "android");
    check(legacy != 0x0106005e && r.getColor(legacy) == 0xff3367d6, "preserve private blue");
    check(r.getResourceEntryName(legacy).equals("Blue_700"), "private name");
    check(r.getColor(R.color.white) == -1 && r.getColor(R.color.transparent) == 0, "basic colors");
    var theme = r.newTheme();
    theme.applyStyle(R.style.Theme_Material_Light, true);
    var old = new Configuration(r.getConfiguration());
    var cfg = new Configuration(old);
    try {
      for (int night : new int[]{Configuration.UI_MODE_NIGHT_NO, Configuration.UI_MODE_NIGHT_YES,
                                 Configuration.UI_MODE_NIGHT_NO}) {
        cfg.uiMode = (old.uiMode & ~Configuration.UI_MODE_NIGHT_MASK) | night;
        r.updateConfiguration(cfg, null);
        int background = night == Configuration.UI_MODE_NIGHT_YES ? 0xff121318 : 0xfffaf8ff;
        int id = R.color.system_surface_disabled;
        check(r.getColor(id) == background, "surface switches with night mode");
        int tinted = (background & 0xffffff) | (Math.round(255 * 0.26f) << 24);
        check(r.getColor(id, theme) == tinted && r.getColorStateList(id, theme).getDefaultColor() == tinted,
            "disabledAlpha from theme");
        check(((ColorDrawable) r.getDrawable(id, theme)).getColor() == tinted, "themed drawable");
      }
    } finally {
      r.updateConfiguration(old, null);
    }
    var app = new Application() {
      @Override public Resources getResources() { return r; }
    };
    check(app.getColorStateList(R.color.system_primary_light).getDefaultColor() == app.getColor(0x01060060),
        "context colors");
    var a = theme.obtainStyledAttributes(new int[]{R.attr.textColorPrimary, R.attr.disabledAlpha, 0});
    try {
      check(a.getColorStateList(0).getDefaultColor() == a.getColor(0, 0), "theme list matches default");
      check(a.getColorStateList(2) == null && a.getColor(2, 17) == 17, "missing attribute");
    } finally {
      a.recycle();
    }
    check(r.getIdentifier("system_missing_test_color", "color", "android") == 0, "unknown name");
    try {
      r.getColor(0x01ae0010);
      throw new AssertionError("unknown ID");
    } catch (Resources.NotFoundException expected) {}
  }

  private static void states(Resources r) {
    ColorStateList list = r.getColorStateList(R.color.primary_text_dark);
    check(list.isStateful() && list.getDefaultColor() == r.getColor(R.color.primary_text_dark),
        "compiled framework selector");
    int[] enabled = {R.attr.state_enabled};
    check(list.getColorForState(enabled, 1) != list.getColorForState(new int[0], 1), "disabled state");
    int[][] rules = {{-R.attr.state_enabled}, {R.attr.state_pressed}, {}};
    int[] values = {0x408090a0, 0xffff0000, 0xff010203};
    list = new ColorStateList(rules, values);
    rules[0][0] = R.attr.state_enabled;
    values[0] = 0;
    check(!list.isOpaque() && list.withAlpha(255).isOpaque(), "independent alpha");
    check(list.getColorForState(new int[]{0, R.attr.state_enabled}, 0) == 0x408090a0, "state terminator");
    check(list.getColorForState(null, 0) == 0xff010203, "null state uses wildcard");
    var parcel = Parcel.obtain();
    list.writeToParcel(parcel, 0);
    parcel.setDataPosition(0);
    var read = ColorStateList.CREATOR.createFromParcel(parcel);
    parcel.recycle();
    check(read.getColorForState(new int[]{R.attr.state_enabled, R.attr.state_pressed}, 0) == 0xffff0000,
        "parcel preserves first matching rule");
  }
  public static void main(String[] args) throws Exception {
    Resources r = Resources.getSystem();
    palette(r);
    themes(r);
    states(r);
  }
}
