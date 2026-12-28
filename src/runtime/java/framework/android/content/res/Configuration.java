package android.content.res;

import static android.content.pm.ActivityInfo.*;

import android.os.LocaleList;
import android.os.Parcel;
import android.os.Parcelable;
import java.util.Locale;
import java.util.Objects;

public class Configuration implements Comparable<Configuration>, Parcelable {
  public static final int ORIENTATION_UNDEFINED = 0, ORIENTATION_PORTRAIT = 1,
                          ORIENTATION_LANDSCAPE = 2, UI_MODE_NIGHT_NO = 0x10,
                          UI_MODE_NIGHT_YES = 0x20, UI_MODE_NIGHT_MASK = 0x30;
  public static final int SCREENLAYOUT_LAYOUTDIR_MASK = 0xC0, SCREENLAYOUT_LAYOUTDIR_SHIFT = 6,
                          SCREENLAYOUT_LAYOUTDIR_UNDEFINED = 0, SCREENLAYOUT_LAYOUTDIR_LTR = 0x40,
                          SCREENLAYOUT_LAYOUTDIR_RTL = 0x80;
  public static final int COLOR_MODE_HDR_MASK = 12, COLOR_MODE_HDR_NO = 4, COLOR_MODE_HDR_SHIFT = 2,
      COLOR_MODE_HDR_UNDEFINED = 0, COLOR_MODE_HDR_YES = 8, COLOR_MODE_UNDEFINED = 0,
      COLOR_MODE_WIDE_COLOR_GAMUT_MASK = 3, COLOR_MODE_WIDE_COLOR_GAMUT_NO = 1,
      COLOR_MODE_WIDE_COLOR_GAMUT_UNDEFINED = 0, COLOR_MODE_WIDE_COLOR_GAMUT_YES = 2;
  public static final int DENSITY_DPI_UNDEFINED = 0;
  public static final int FONT_WEIGHT_ADJUSTMENT_UNDEFINED = Integer.MAX_VALUE;
  public static final int GRAMMATICAL_GENDER_FEMININE = 2, GRAMMATICAL_GENDER_MASCULINE = 3,
      GRAMMATICAL_GENDER_NEUTRAL = 1, GRAMMATICAL_GENDER_NOT_SPECIFIED = 0;
  public static final int HARDKEYBOARDHIDDEN_NO = 1, HARDKEYBOARDHIDDEN_UNDEFINED = 0,
      HARDKEYBOARDHIDDEN_YES = 2;
  public static final int KEYBOARDHIDDEN_NO = 1, KEYBOARDHIDDEN_UNDEFINED = 0, KEYBOARDHIDDEN_YES = 2;
  public static final int KEYBOARD_12KEY = 3, KEYBOARD_NOKEYS = 1, KEYBOARD_QWERTY = 2,
      KEYBOARD_UNDEFINED = 0;
  public static final int MNC_ZERO = 0xffff;
  public static final int NAVIGATIONHIDDEN_NO = 1, NAVIGATIONHIDDEN_UNDEFINED = 0,
      NAVIGATIONHIDDEN_YES = 2;
  public static final int NAVIGATION_DPAD = 2, NAVIGATION_NONAV = 1, NAVIGATION_TRACKBALL = 3,
      NAVIGATION_UNDEFINED = 0, NAVIGATION_WHEEL = 4;
  public static final int ORIENTATION_SQUARE = 3;
  private static final int COMPAT_NEEDED = 0x10000000;
  public static final int SCREENLAYOUT_LONG_MASK = 48, SCREENLAYOUT_LONG_NO = 16,
      SCREENLAYOUT_LONG_UNDEFINED = 0, SCREENLAYOUT_LONG_YES = 32, SCREENLAYOUT_ROUND_MASK = 0x300,
      SCREENLAYOUT_ROUND_NO = 0x100, SCREENLAYOUT_ROUND_UNDEFINED = 0, SCREENLAYOUT_ROUND_YES = 0x200,
      SCREENLAYOUT_SIZE_LARGE = 3, SCREENLAYOUT_SIZE_MASK = 15, SCREENLAYOUT_SIZE_NORMAL = 2,
      SCREENLAYOUT_SIZE_SMALL = 1, SCREENLAYOUT_SIZE_UNDEFINED = 0, SCREENLAYOUT_SIZE_XLARGE = 4,
      SCREENLAYOUT_UNDEFINED = 0;
  public static final int SCREEN_HEIGHT_DP_UNDEFINED = 0, SCREEN_WIDTH_DP_UNDEFINED = 0;
  public static final int SMALLEST_SCREEN_WIDTH_DP_UNDEFINED = 0;
  public static final int TOUCHSCREEN_FINGER = 3, TOUCHSCREEN_NOTOUCH = 1, TOUCHSCREEN_STYLUS = 2,
      TOUCHSCREEN_UNDEFINED = 0;
  public static final int UI_MODE_NIGHT_UNDEFINED = 0, UI_MODE_TYPE_APPLIANCE = 5, UI_MODE_TYPE_CAR = 3,
      UI_MODE_TYPE_DESK = 2, UI_MODE_TYPE_MASK = 15, UI_MODE_TYPE_NORMAL = 1,
      UI_MODE_TYPE_TELEVISION = 4, UI_MODE_TYPE_UNDEFINED = 0, UI_MODE_TYPE_VR_HEADSET = 7,
      UI_MODE_TYPE_WATCH = 6;

  // A new Configuration is a delta. Real display and locale defaults are
  // supplied by DeviceConfiguration when the runtime creates Resources.
  public float fontScale;
  public int colorMode;
  public int fontWeightAdjustment = FONT_WEIGHT_ADJUSTMENT_UNDEFINED;
  public int mcc, mnc, orientation, uiMode, screenLayout, touchscreen, keyboard, keyboardHidden,
      hardKeyboardHidden, navigation, navigationHidden;
  public int densityDpi, screenWidthDp, screenHeightDp, smallestScreenWidthDp;
  public Locale locale;
  private LocaleList localeList = LocaleList.getEmptyLocaleList();

  public Configuration() {}
  public Configuration(Configuration c) {
    setTo(c);
  }
  public void setTo(Configuration c) {
    fontScale = c.fontScale;
    colorMode = c.colorMode;
    fontWeightAdjustment = c.fontWeightAdjustment;
    mcc = c.mcc;
    mnc = c.mnc;
    orientation = c.orientation;
    uiMode = c.uiMode;
    screenLayout = c.screenLayout;
    touchscreen = c.touchscreen;
    keyboard = c.keyboard;
    keyboardHidden = c.keyboardHidden;
    hardKeyboardHidden = c.hardKeyboardHidden;
    navigation = c.navigation;
    navigationHidden = c.navigationHidden;
    densityDpi = c.densityDpi;
    screenWidthDp = c.screenWidthDp;
    screenHeightDp = c.screenHeightDp;
    smallestScreenWidthDp = c.smallestScreenWidthDp;
    locale = c.locale;
    localeList = c.localeList;
  }

  public void setToDefaults() {
    fontScale = 1;
    colorMode = mcc = mnc = orientation = uiMode = screenLayout = touchscreen = 0;
    keyboard = keyboardHidden = hardKeyboardHidden = navigation = navigationHidden = 0;
    densityDpi = screenWidthDp = screenHeightDp = smallestScreenWidthDp = 0;
    fontWeightAdjustment = FONT_WEIGHT_ADJUSTMENT_UNDEFINED;
    locale = null;
    localeList = LocaleList.getEmptyLocaleList();
  }

  public void setLocale(Locale value) {
    setLocales(value == null ? null : new LocaleList(value));
  }
  public LocaleList getLocales() {
    // A direct write to the deprecated public field supersedes the old list.
    if (localeList == null || !Objects.equals(locale, localeList.get(0)))
      localeList = locale == null ? LocaleList.getEmptyLocaleList() : new LocaleList(locale);
    return localeList;
  }
  public void setLocales(LocaleList locales) {
    localeList = locales == null ? LocaleList.getEmptyLocaleList() : locales;
    locale = localeList.get(0);
    setLayoutDirection(locale);
  }
  public void setLayoutDirection(Locale value) {
    int direction = 1 + android.text.TextUtils.getLayoutDirectionFromLocale(value);
    screenLayout = (screenLayout & ~SCREENLAYOUT_LAYOUTDIR_MASK) | (direction << SCREENLAYOUT_LAYOUTDIR_SHIFT);
  }
  public int getLayoutDirection() {
    return (screenLayout & SCREENLAYOUT_LAYOUTDIR_MASK) == SCREENLAYOUT_LAYOUTDIR_RTL
        ? android.util.LayoutDirection.RTL : android.util.LayoutDirection.LTR;
  }
  public int getGrammaticalGender() { return GRAMMATICAL_GENDER_NOT_SPECIFIED; }
  public boolean isLayoutSizeAtLeast(int size) {
    int actual = screenLayout & SCREENLAYOUT_SIZE_MASK;
    return actual != SCREENLAYOUT_SIZE_UNDEFINED && actual >= size;
  }
  public boolean isScreenRound() { return (screenLayout & SCREENLAYOUT_ROUND_MASK) == SCREENLAYOUT_ROUND_YES; }
  public boolean isScreenHdr() { return (colorMode & COLOR_MODE_HDR_MASK) == COLOR_MODE_HDR_YES; }
  public boolean isScreenWideColorGamut() {
    return (colorMode & COLOR_MODE_WIDE_COLOR_GAMUT_MASK) == COLOR_MODE_WIDE_COLOR_GAMUT_YES;
  }
  public boolean isNightModeActive() { return (uiMode & UI_MODE_NIGHT_MASK) == UI_MODE_NIGHT_YES; }
  public static boolean needNewResources(int changes, int interesting) {
    return (changes & (interesting | CONFIG_ASSETS_PATHS | CONFIG_FONT_SCALE)) != 0;
  }

  // A zero subfield means "unspecified", including inside a packed field.
  private static int overlay(int current, int delta, int mask) {
    int bits = delta & mask;
    return bits == 0 ? current : (current & ~mask) | bits;
  }
  private static int changedBits(int before, int after, int mask) {
    return ((before ^ after) & mask) == 0 ? 0 : after & mask;
  }

  public int updateFrom(Configuration delta) { return changes(delta, true); }
  public int diff(Configuration delta) { return changes(delta, false); }

  // Android reports a few broader changes for diff than for an update.
  // Compare the sparse fields directly, without copying a whole Configuration.
  private int changes(Configuration c, boolean apply) {
    int changed = 0;
    if (c.fontScale > 0 && fontScale != c.fontScale) {
      if (apply) fontScale = c.fontScale;
      changed |= CONFIG_FONT_SCALE;
    }
    LocaleList next = c.getLocales();
    if (!next.isEmpty() && !next.equals(getLocales())) {
      changed |= CONFIG_LOCALE;
      if (apply) localeList = next;
      if (!apply || !next.get(0).equals(locale)) {
        changed |= CONFIG_LAYOUT_DIRECTION;
        if (apply) {
          locale = next.get(0);
          // setLocale already supplied the layout bits in a normal delta.
          // Only a direct write to the legacy locale field needs a lookup.
          if ((c.screenLayout & SCREENLAYOUT_LAYOUTDIR_MASK) == 0) setLayoutDirection(locale);
        }
      }
    }
    int layout = overlay(screenLayout, c.screenLayout, SCREENLAYOUT_LAYOUTDIR_MASK);
    if (layout != screenLayout) changed |= CONFIG_LAYOUT_DIRECTION;
    if (apply) {
      int updated = overlay(layout, c.screenLayout, SCREENLAYOUT_SIZE_MASK);
      updated = overlay(updated, c.screenLayout, SCREENLAYOUT_LONG_MASK);
      updated = overlay(updated, c.screenLayout, SCREENLAYOUT_ROUND_MASK);
      if (c.screenLayout != 0) updated = (updated & ~COMPAT_NEEDED) | (c.screenLayout & COMPAT_NEEDED);
      if (layout != updated) changed |= CONFIG_SCREEN_LAYOUT;
      screenLayout = updated;
    } else {
      int specified = c.screenLayout & ~SCREENLAYOUT_LAYOUTDIR_MASK;
      if (specified != 0 && specified != (screenLayout & ~SCREENLAYOUT_LAYOUTDIR_MASK))
        changed |= CONFIG_SCREEN_LAYOUT;
    }
    int color = overlay(colorMode, c.colorMode, COLOR_MODE_WIDE_COLOR_GAMUT_MASK);
    color = overlay(color, c.colorMode, COLOR_MODE_HDR_MASK);
    if (color != colorMode) {
      changed |= CONFIG_COLOR_MODE;
      if (apply) colorMode = color;
    }
    if (c.uiMode != 0 && c.uiMode != uiMode) {
      changed |= CONFIG_UI_MODE;
      if (apply) {
        uiMode = overlay(uiMode, c.uiMode, UI_MODE_TYPE_MASK);
        uiMode = overlay(uiMode, c.uiMode, UI_MODE_NIGHT_MASK);
      }
    }
    if (c.mcc != 0 && mcc != c.mcc) {
      if (apply) mcc = c.mcc;
      changed |= CONFIG_MCC;
    }
    if (c.mnc != 0 && mnc != c.mnc) {
      if (apply) mnc = c.mnc;
      changed |= CONFIG_MNC;
    }
    if (c.touchscreen != 0 && touchscreen != c.touchscreen) {
      if (apply) touchscreen = c.touchscreen;
      changed |= CONFIG_TOUCHSCREEN;
    }
    if (c.keyboard != 0 && keyboard != c.keyboard) {
      if (apply) keyboard = c.keyboard;
      changed |= CONFIG_KEYBOARD;
    }
    if (c.keyboardHidden != 0 && keyboardHidden != c.keyboardHidden) {
      if (apply) keyboardHidden = c.keyboardHidden;
      changed |= CONFIG_KEYBOARD_HIDDEN;
    }
    if (c.hardKeyboardHidden != 0 && hardKeyboardHidden != c.hardKeyboardHidden) {
      if (apply) hardKeyboardHidden = c.hardKeyboardHidden;
      changed |= CONFIG_KEYBOARD_HIDDEN;
    }
    if (c.navigation != 0 && navigation != c.navigation) {
      if (apply) navigation = c.navigation;
      changed |= CONFIG_NAVIGATION;
    }
    if (c.navigationHidden != 0 && navigationHidden != c.navigationHidden) {
      if (apply) navigationHidden = c.navigationHidden;
      changed |= CONFIG_KEYBOARD_HIDDEN;
    }
    if (c.orientation != 0 && orientation != c.orientation) {
      if (apply) orientation = c.orientation;
      changed |= CONFIG_ORIENTATION;
    }
    if (c.screenWidthDp != 0 && screenWidthDp != c.screenWidthDp) {
      if (apply) screenWidthDp = c.screenWidthDp;
      changed |= CONFIG_SCREEN_SIZE;
    }
    if (c.screenHeightDp != 0 && screenHeightDp != c.screenHeightDp) {
      if (apply) screenHeightDp = c.screenHeightDp;
      changed |= CONFIG_SCREEN_SIZE;
    }
    if (c.smallestScreenWidthDp != 0 && smallestScreenWidthDp != c.smallestScreenWidthDp) {
      if (apply) smallestScreenWidthDp = c.smallestScreenWidthDp;
      changed |= CONFIG_SMALLEST_SCREEN_SIZE;
    }
    if (c.densityDpi != 0 && densityDpi != c.densityDpi) {
      if (apply) densityDpi = c.densityDpi;
      changed |= CONFIG_DENSITY;
    }
    if (c.fontWeightAdjustment != FONT_WEIGHT_ADJUSTMENT_UNDEFINED && fontWeightAdjustment != c.fontWeightAdjustment) {
      if (apply) fontWeightAdjustment = c.fontWeightAdjustment;
      changed |= CONFIG_FONT_WEIGHT_ADJUSTMENT;
    }
    return changed;
  }

  public static Configuration generateDelta(Configuration base, Configuration change) {
    Configuration d = new Configuration();
    d.fontScale = base.fontScale != change.fontScale ? change.fontScale : 0;
    if (!base.getLocales().equals(change.getLocales())) {
      d.localeList = change.getLocales();
      d.locale = change.locale;
    }
    d.screenLayout = changedBits(base.screenLayout, change.screenLayout, SCREENLAYOUT_SIZE_MASK)
        | changedBits(base.screenLayout, change.screenLayout, SCREENLAYOUT_LONG_MASK)
        | changedBits(base.screenLayout, change.screenLayout, SCREENLAYOUT_LAYOUTDIR_MASK)
        | changedBits(base.screenLayout, change.screenLayout, SCREENLAYOUT_ROUND_MASK);
    d.uiMode = changedBits(base.uiMode, change.uiMode, UI_MODE_TYPE_MASK)
        | changedBits(base.uiMode, change.uiMode, UI_MODE_NIGHT_MASK);
    d.colorMode = changedBits(base.colorMode, change.colorMode, COLOR_MODE_HDR_MASK)
        | changedBits(base.colorMode, change.colorMode, COLOR_MODE_WIDE_COLOR_GAMUT_MASK);
    if (base.mcc != change.mcc) d.mcc = change.mcc;
    if (base.mnc != change.mnc) d.mnc = change.mnc;
    if (base.touchscreen != change.touchscreen) d.touchscreen = change.touchscreen;
    if (base.keyboard != change.keyboard) d.keyboard = change.keyboard;
    if (base.keyboardHidden != change.keyboardHidden) d.keyboardHidden = change.keyboardHidden;
    if (base.hardKeyboardHidden != change.hardKeyboardHidden) d.hardKeyboardHidden = change.hardKeyboardHidden;
    if (base.navigation != change.navigation) d.navigation = change.navigation;
    if (base.navigationHidden != change.navigationHidden) d.navigationHidden = change.navigationHidden;
    if (base.orientation != change.orientation) d.orientation = change.orientation;
    if (base.screenWidthDp != change.screenWidthDp) d.screenWidthDp = change.screenWidthDp;
    if (base.screenHeightDp != change.screenHeightDp) d.screenHeightDp = change.screenHeightDp;
    if (base.smallestScreenWidthDp != change.smallestScreenWidthDp) d.smallestScreenWidthDp = change.smallestScreenWidthDp;
    if (base.densityDpi != change.densityDpi) d.densityDpi = change.densityDpi;
    if (base.fontWeightAdjustment != change.fontWeightAdjustment) d.fontWeightAdjustment = change.fontWeightAdjustment;
    return d;
  }

  private static int compareLocales(LocaleList a, LocaleList b) {
    if (a == b) return 0;
    if (a.isEmpty() != b.isEmpty()) return a.isEmpty() ? 1 : -1;
    for (int i = 0; i < Math.min(a.size(), b.size()); i++) {
      Locale x = a.get(i), y = b.get(i);
      if (x.equals(y)) continue;
      int n = x.getLanguage().compareTo(y.getLanguage());
      if (n == 0) n = x.getCountry().compareTo(y.getCountry());
      if (n == 0) n = x.getVariant().compareTo(y.getVariant());
      if (n == 0) n = x.toLanguageTag().compareTo(y.toLanguageTag());
      if (n != 0) return n;
    }
    return Integer.compare(a.size(), b.size());
  }

  @Override public int compareTo(Configuration c) {
    int n = Float.compare(fontScale, c.fontScale);
    if (n != 0) return n;
    if (mcc != c.mcc) return Integer.compare(mcc, c.mcc);
    if (mnc != c.mnc) return Integer.compare(mnc, c.mnc);
    n = compareLocales(getLocales(), c.getLocales());
    if (n != 0) return n;
    if (touchscreen != c.touchscreen) return Integer.compare(touchscreen, c.touchscreen);
    if (keyboard != c.keyboard) return Integer.compare(keyboard, c.keyboard);
    if (keyboardHidden != c.keyboardHidden) return Integer.compare(keyboardHidden, c.keyboardHidden);
    if (hardKeyboardHidden != c.hardKeyboardHidden) return Integer.compare(hardKeyboardHidden, c.hardKeyboardHidden);
    if (navigation != c.navigation) return Integer.compare(navigation, c.navigation);
    if (navigationHidden != c.navigationHidden) return Integer.compare(navigationHidden, c.navigationHidden);
    if (orientation != c.orientation) return Integer.compare(orientation, c.orientation);
    if (colorMode != c.colorMode) return Integer.compare(colorMode, c.colorMode);
    if (screenLayout != c.screenLayout) return Integer.compare(screenLayout, c.screenLayout);
    if (uiMode != c.uiMode) return Integer.compare(uiMode, c.uiMode);
    if (screenWidthDp != c.screenWidthDp) return Integer.compare(screenWidthDp, c.screenWidthDp);
    if (screenHeightDp != c.screenHeightDp) return Integer.compare(screenHeightDp, c.screenHeightDp);
    if (smallestScreenWidthDp != c.smallestScreenWidthDp) return Integer.compare(smallestScreenWidthDp, c.smallestScreenWidthDp);
    if (densityDpi != c.densityDpi) return Integer.compare(densityDpi, c.densityDpi);
    if (fontWeightAdjustment != c.fontWeightAdjustment) return Integer.compare(fontWeightAdjustment, c.fontWeightAdjustment);
    return 0;
  }
  public boolean equals(Configuration c) { return c != null && (this == c || compareTo(c) == 0); }
  @Override public boolean equals(Object c) { return c instanceof Configuration config && equals(config); }
  @Override public int hashCode() {
    int result = 31 * Float.hashCode(fontScale) + getLocales().hashCode();
    result = 31 * result + mcc;
    result = 31 * result + mnc;
    result = 31 * result + touchscreen;
    result = 31 * result + keyboard;
    result = 31 * result + keyboardHidden;
    result = 31 * result + hardKeyboardHidden;
    result = 31 * result + navigation;
    result = 31 * result + navigationHidden;
    result = 31 * result + orientation;
    result = 31 * result + colorMode;
    result = 31 * result + screenLayout;
    result = 31 * result + uiMode;
    result = 31 * result + screenWidthDp;
    result = 31 * result + screenHeightDp;
    result = 31 * result + smallestScreenWidthDp;
    result = 31 * result + densityDpi;
    result = 31 * result + fontWeightAdjustment;
    return result;
  }
  @Override public String toString() {
    return "{" + fontScale + " " + mcc + "mcc" + mnc + "mnc " + getLocales() + " sw"
        + smallestScreenWidthDp + "dp w" + screenWidthDp + "dp h" + screenHeightDp + "dp "
        + densityDpi + "dpi uiMode=0x" + Integer.toHexString(uiMode) + "}";
  }

  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel dest, int flags) {
    dest.writeFloat(fontScale);
    getLocales().writeToParcel(dest, flags);
    dest.writeInt(mcc);
    dest.writeInt(mnc);
    dest.writeInt(touchscreen);
    dest.writeInt(keyboard);
    dest.writeInt(keyboardHidden);
    dest.writeInt(hardKeyboardHidden);
    dest.writeInt(navigation);
    dest.writeInt(navigationHidden);
    dest.writeInt(orientation);
    dest.writeInt(colorMode);
    dest.writeInt(screenLayout);
    dest.writeInt(uiMode);
    dest.writeInt(screenWidthDp);
    dest.writeInt(screenHeightDp);
    dest.writeInt(smallestScreenWidthDp);
    dest.writeInt(densityDpi);
    dest.writeInt(fontWeightAdjustment);
  }
  public void readFromParcel(Parcel in) {
    fontScale = in.readFloat();
    localeList = LocaleList.CREATOR.createFromParcel(in);
    locale = localeList.get(0);
    mcc = in.readInt();
    mnc = in.readInt();
    touchscreen = in.readInt();
    keyboard = in.readInt();
    keyboardHidden = in.readInt();
    hardKeyboardHidden = in.readInt();
    navigation = in.readInt();
    navigationHidden = in.readInt();
    orientation = in.readInt();
    colorMode = in.readInt();
    screenLayout = in.readInt();
    uiMode = in.readInt();
    screenWidthDp = in.readInt();
    screenHeightDp = in.readInt();
    smallestScreenWidthDp = in.readInt();
    densityDpi = in.readInt();
    fontWeightAdjustment = in.readInt();
  }
  public static final Parcelable.Creator<Configuration> CREATOR = new Parcelable.Creator<>() {
    public Configuration createFromParcel(Parcel in) {
      Configuration result = new Configuration();
      result.readFromParcel(in);
      return result;
    }
    public Configuration[] newArray(int size) { return new Configuration[size]; }
  };
}
