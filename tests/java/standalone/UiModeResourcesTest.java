import android.content.res.Configuration;
import android.content.res.Resources;
import android.util.TypedValue;

import static android.content.res.Configuration.*;

/** Switching the UI type must also switch image and layout variants. */
public final class UiModeResourcesTest {
  private static int checks;
  private static void check(boolean value) {
    if (!value) throw new AssertionError("UI type " + checks);
    ++checks;
  }
  private static int id(Resources r, String type, String name) {
    int value = r.getIdentifier(name, type, "android");
    check(value != 0);
    return value;
  }
  private static String path(Resources r, int id) {
    TypedValue out = new TypedValue();
    r.getValue(id, out, true);
    return out.string.toString();
  }
  public static void main(String[] args) {
    Resources system = Resources.getSystem();
    Configuration c = new Configuration(system.getConfiguration());
    int original = c.uiMode;
    Resources r = new Resources(system.getAssets(), system.getDisplayMetrics(), c);
    int icon = id(r, "drawable", "sym_def_app_icon");
    int front = id(r, "mipmap", "sym_def_app_icon_foreground");
    int dialog = id(r, "layout", "user_switching_dialog");
    int car = id(r, "drawable", "car_checkbox");
    for (int night : new int[] {UI_MODE_NIGHT_NO, UI_MODE_NIGHT_YES}) {
      for (int dpi : new int[] {160, 320, 480, 640}) {
        for (int device : new int[] {UI_MODE_TYPE_VR_HEADSET, UI_MODE_TYPE_WATCH, UI_MODE_TYPE_NORMAL,
            UI_MODE_TYPE_CAR, UI_MODE_TYPE_TELEVISION, UI_MODE_TYPE_WATCH, UI_MODE_TYPE_VR_HEADSET}) {
          c.uiMode = device | night;
          c.densityDpi = dpi;
          r.updateConfiguration(c, null);
          boolean watch = device == UI_MODE_TYPE_WATCH;
          check(path(r, icon).contains("-watch") == watch);
          check(path(r, front).endsWith(watch ? ".xml" : ".png"));
          check(path(r, dialog).contains("-television") == (device == UI_MODE_TYPE_TELEVISION));
          try {
            check(path(r, car).contains("-car") && device == UI_MODE_TYPE_CAR);
          } catch (Resources.NotFoundException e) {
            check(device != UI_MODE_TYPE_CAR);
          }
          check(system.getConfiguration().uiMode == original);
        }
      }
    }
    int title = id(r, "layout", "alert_dialog_title_material");
    for (int device : new int[]{UI_MODE_TYPE_WATCH, UI_MODE_TYPE_NORMAL, UI_MODE_TYPE_WATCH}) {
      c.uiMode = device | UI_MODE_NIGHT_NO;
      c.screenLayout &= ~SCREENLAYOUT_ROUND_MASK;
      Resources fresh = new Resources(system.getAssets(), system.getDisplayMetrics(), c);
      check(!path(fresh, title).contains("-watch"));
      for (int shape : new int[]{SCREENLAYOUT_ROUND_YES, SCREENLAYOUT_ROUND_NO, SCREENLAYOUT_ROUND_YES}) {
        c.screenLayout = (c.screenLayout & ~SCREENLAYOUT_ROUND_MASK) | shape;
        r.updateConfiguration(c, null);
        String value = path(r, title);
        if (device != UI_MODE_TYPE_WATCH)
          check(!value.contains("-watch"));
        else
          check(value.contains(shape == SCREENLAYOUT_ROUND_YES ? "-round-watch" : "-notround-watch"));
        // Leaving shape unspecified in a delta preserves the previous value.
        c.screenLayout &= ~SCREENLAYOUT_ROUND_MASK;
        r.updateConfiguration(c, null);
        check(path(r, title).equals(value));
      }
    }
    System.out.println("CASES UI device types " + checks);
  }
}
