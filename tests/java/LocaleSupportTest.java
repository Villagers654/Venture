import android.content.pm.ActivityInfo;
import android.content.res.Configuration;
import android.icu.util.ULocale;
import android.os.LocaleList;
import android.os.Parcel;
import android.text.TextUtils;
import android.util.LayoutDirection;
import java.util.Locale;

public class LocaleSupportTest {
  private static void check(boolean ok, String message) {
    if (!ok) throw new AssertionError(message);
  }
  private static Locale tag(String name) { return Locale.forLanguageTag(name); }

  private static void lists() {
    var empty = LocaleList.getEmptyLocaleList();
    check(empty.isEmpty() && empty.getFirstMatch(new String[]{"en"}) == null, "empty match");
    check(LocaleList.forLanguageTags(null) == empty && LocaleList.forLanguageTags("") == empty, "no tags");
    Locale[] input = {Locale.JAPAN, Locale.US, Locale.JAPAN, Locale.FRANCE};
    var list = new LocaleList(input);
    input[0] = Locale.ITALY;
    check(list.size() == 3 && list.indexOf(Locale.JAPAN) == 0 && list.get(-1) == null
        && list.get(3) == null && list.indexOf(null) == -1, "ordered, unique, immutable");
    check(list.toLanguageTags().equals("ja-JP,en-US,fr-FR")
        && list.toString().equals("[ja_JP,en_US,fr_FR]"), "tag formatting");
    boolean nullRejected = false;
    try { new LocaleList(Locale.UK, null); } catch (NullPointerException expected) { nullRejected = true; }
    check(nullRejected, "null entry");
    check(list.getFirstMatch(new String[]{"fr", "en-AU"}).equals(Locale.US), "user preference order");
    check(list.getFirstMatch(new String[]{"it"}).equals(Locale.JAPAN), "first locale fallback");
    check(LocaleList.matchesLanguageAndScript(tag("zh-Hant"), tag("zh-MO"))
        && !LocaleList.matchesLanguageAndScript(tag("zh-Hans"), tag("zh-HK")), "Chinese scripts");
    check(!LocaleList.matchesLanguageAndScript(tag("sr"), tag("sr-Latn"))
        && LocaleList.matchesLanguageAndScript(tag("sr-Latn"), tag("sr-ME")), "Serbian scripts");
    check(LocaleList.matchesLanguageAndScript(tag("qaa"), tag("qaa-MX"))
        && !LocaleList.matchesLanguageAndScript(tag("qaa-FR"), tag("qaa-US")), "unknown script");
    check(LocaleList.isPseudoLocale(new ULocale("en_XA")) && !LocaleList.isPseudoLocale(null)
        && !LocaleList.matchesLanguageAndScript(tag("ar-XB"), tag("ar"))
        && LocaleList.matchesLanguageAndScript(tag("ar-XB"), tag("ar-XB")), "pseudo-locale isolation");
    var saved = LocaleList.getDefault();
    try {
      LocaleList.setDefault(list);
      check(Locale.getDefault().equals(Locale.JAPAN) && LocaleList.getDefault() == list, "explicit default");
      Locale.setDefault(Locale.US);
      check(LocaleList.getAdjustedDefault().toLanguageTags().equals("en-US,ja-JP,fr-FR"), "promote fallback");
      Locale.setDefault(Locale.ITALY);
      check(LocaleList.getDefault().toLanguageTags().equals("it-IT,ja-JP,en-US,fr-FR"), "replace primary");
      boolean rejected = false;
      try { LocaleList.setDefault(empty); } catch (IllegalArgumentException expected) { rejected = true; }
      check(rejected && Locale.getDefault().equals(Locale.ITALY), "reject empty default");
    } finally { LocaleList.setDefault(saved); }
  }

  private static void scripts() {
    String[][] mappings = {{"zh-Hant", "zh-Hant-TW"}, {"zh", "zh-Hans-CN"}, {"sr-ME", "sr-Latn-ME"},
        {"und-Arab", "ar-Arab-EG"}, {"pa-PK", "pa-Arab-PK"}, {"en-u-nu-latn", "en-Latn-US-u-nu-latn"}};
    for (var pair : mappings) {
      var full = ULocale.addLikelySubtags(ULocale.forLocale(tag(pair[0])));
      check(full.toLanguageTag().equals(pair[1]), pair[0] + " -> " + full);
      check(ULocale.addLikelySubtags(ULocale.minimizeSubtags(full)).equals(full), "minimize " + full);
    }
    check(ULocale.addLikelySubtags(new ULocale("zh_HK")).getScript().equals("Hant"), "ICU spelling");
    var calendar = new ULocale("de_DE@numbers=latn;calendar=gregorian");
    check(calendar.toLanguageTag().equals("de-DE-u-ca-gregory-nu-latn")
        && ULocale.forLanguageTag(calendar.toLanguageTag()).getName().equals("de_DE@calendar=gregorian;numbers=latn")
        && calendar.setKeywordValue("numbers", null).getKeywordValue("nu") == null
        && calendar.getKeywordValue("numbers").equals("latn"), "ICU keyword spelling and immutability");
    check(new ULocale("pa_PK").isRightToLeft() && !new ULocale("pa_IN").isRightToLeft(), "region direction");
    check(TextUtils.getLayoutDirectionFromLocale(tag("az-IR")) == LayoutDirection.RTL
        && TextUtils.getLayoutDirectionFromLocale(tag("az-Latn-IR")) == LayoutDirection.LTR, "explicit script");
  }

  private static void configurations() {
    var c = new Configuration();
    check(c.getLocales().isEmpty() && c.locale == null && c.fontScale == 0 && c.densityDpi == 0
        && c.uiMode == 0 && c.orientation == 0 && c.screenLayout == 0 && c.colorMode == 0
        && c.screenWidthDp == 0 && c.screenHeightDp == 0 && c.smallestScreenWidthDp == 0
        && c.fontWeightAdjustment == Configuration.FONT_WEIGHT_ADJUSTMENT_UNDEFINED, "new override is empty");
    c.setToDefaults();
    check(c.fontScale == 1 && c.getLocales().isEmpty() && c.uiMode == 0, "explicit defaults restore unit scale");
    var list = LocaleList.forLanguageTags("ar,fr-FR");
    c.setLocales(list);
    check(c.getLocales() == list && c.getLayoutDirection() == LayoutDirection.RTL, "primary drives layout");
    var other = new Configuration(c);
    other.setLocales(LocaleList.forLanguageTags("ar,de-DE"));
    check(!c.equals(other) && c.compareTo(other) > 0 && c.diff(other) == (ActivityInfo.CONFIG_LOCALE | ActivityInfo.CONFIG_LAYOUT_DIRECTION),
        "secondary locale participates");
    check(c.getLocales() == list && c.updateFrom(other) == ActivityInfo.CONFIG_LOCALE
        && c.getLocales().equals(other.getLocales()), "diff is read-only, update applies");
    c.setLocale(tag("ar"));
    check(c.getLocales().size() == 1, "same primary clears stale alternates");
    c.locale = Locale.JAPAN;
    check(c.getLocales().size() == 1 && c.getLocales().get(0).equals(Locale.JAPAN), "legacy field");
    c.setLocales(null);
    check(c.locale == null && c.getLocales().isEmpty(), "clear locale");

    Configuration base = new Configuration();
    base.setLocale(Locale.US);
    base.fontScale = 1f;
    base.densityDpi = 360;
    base.screenWidthDp = 960;
    base.screenHeightDp = 540;
    base.smallestScreenWidthDp = 540;
    base.uiMode = Configuration.UI_MODE_TYPE_VR_HEADSET | Configuration.UI_MODE_NIGHT_NO;
    base.screenLayout = Configuration.SCREENLAYOUT_LAYOUTDIR_LTR | Configuration.SCREENLAYOUT_SIZE_LARGE;
    base.colorMode = Configuration.COLOR_MODE_HDR_NO | Configuration.COLOR_MODE_WIDE_COLOR_GAMUT_YES;
    Configuration sparse = new Configuration();
    sparse.setToDefaults();
    sparse.setLocales(list);
    sparse.uiMode = Configuration.UI_MODE_NIGHT_YES;
    sparse.screenLayout |= Configuration.SCREENLAYOUT_ROUND_YES;
    sparse.colorMode = Configuration.COLOR_MODE_HDR_YES;
    sparse.screenWidthDp = base.screenWidthDp + 1;
    sparse.smallestScreenWidthDp = base.smallestScreenWidthDp + 1;
    int expected = ActivityInfo.CONFIG_LOCALE | ActivityInfo.CONFIG_LAYOUT_DIRECTION
        | ActivityInfo.CONFIG_UI_MODE | ActivityInfo.CONFIG_COLOR_MODE | ActivityInfo.CONFIG_SCREEN_LAYOUT
        | ActivityInfo.CONFIG_SCREEN_SIZE | ActivityInfo.CONFIG_SMALLEST_SCREEN_SIZE;
    var merged = new Configuration(base);
    check(merged.updateFrom(sparse) == expected && merged.isNightModeActive()
        && merged.isLayoutSizeAtLeast(Configuration.SCREENLAYOUT_SIZE_NORMAL) && merged.isScreenRound()
        && merged.isScreenHdr() && merged.isScreenWideColorGamut()
        && (merged.uiMode & Configuration.UI_MODE_TYPE_MASK) == Configuration.UI_MODE_TYPE_VR_HEADSET,
        "independent packed fields");
    check(base.updateFrom(Configuration.generateDelta(base, merged)) == expected && base.equals(merged)
        && base.hashCode() == merged.hashCode() && base.diff(merged) == 0, "delta round trip");
    check(Configuration.needNewResources(ActivityInfo.CONFIG_FONT_SCALE, 0)
        && !Configuration.needNewResources(ActivityInfo.CONFIG_DENSITY, ActivityInfo.CONFIG_LOCALE), "invalidation");

    Parcel p = Parcel.obtain();
    try {
      list.writeToParcel(p, 0);
      merged.writeToParcel(p, 0);
      p.writeInt(123);
      p.setDataPosition(0);
      check(LocaleList.CREATOR.createFromParcel(p).equals(list)
          && Configuration.CREATOR.createFromParcel(p).equals(merged) && p.readInt() == 123, "parcel boundary");
    } finally { p.recycle(); }
  }

  private static void scopedResources() {
    var system = android.content.res.Resources.getSystem();
    var original = new Configuration(system.getConfiguration());
    var metrics = system.getDisplayMetrics();
    check(original.fontScale == 1f && !original.getLocales().isEmpty()
        && original.screenWidthDp == Math.round(metrics.widthPixels / metrics.density)
        && original.densityDpi == metrics.densityDpi, "system display profile");
    var root = new android.content.ContextWrapper(null) {
      @Override public android.content.res.Resources getResources() { return system; }
    };
    var display = new Configuration();
    display.uiMode = Configuration.UI_MODE_TYPE_VR_HEADSET | Configuration.UI_MODE_NIGHT_YES;
    display.densityDpi = 240;
    display.fontScale = 1.25f;
    display.screenWidthDp = 683;
    display.fontWeightAdjustment = 125;
    var standalone = new android.content.res.Resources(system.getAssets(), metrics, new Configuration());
    check(standalone.getConfiguration().fontScale == 1 && !standalone.getConfiguration().getLocales().isEmpty()
        && standalone.getDisplayMetrics() != metrics, "empty explicit Resources override");
    var parent = root.createConfigurationContext(display);
    var language = new Configuration();
    language.setLocales(LocaleList.forLanguageTags("qaa,fr-FR"));
    var child = parent.createConfigurationContext(language);
    language.setLocale(Locale.GERMANY);
    var sibling = parent.createConfigurationContext(language);
    check("Annuler".equals(child.getString(android.R.string.cancel))
        && "Abbrechen".equals(sibling.getString(android.R.string.cancel)), "independent fallback lists");
    var res = child.getResources();
    var config = res.getConfiguration();
    check(res.getAssets() == system.getAssets() && child.getAssets() == res.getAssets(), "shared assets");
    check(config.screenWidthDp == 683 && config.uiMode == display.uiMode && config.fontScale == 1.25f
        && config.fontWeightAdjustment == 125, "language override keeps parent settings");
    check(res.getDisplayMetrics().density == 1.5f && res.getDisplayMetrics().scaledDensity == 1.875f,
        "density and scale follow override");
    var next = new Configuration();
    next.setLocale(tag("ar-EG"));
    res.updateConfiguration(next, null);
    check(config.getLayoutDirection() == LayoutDirection.RTL && config.uiMode == display.uiMode
        && res.getDisplayMetrics().densityDpi == 240 && config.screenWidthDp == 683,
        "in-place language update preserves metrics and profile");
    var font = new Configuration();
    font.fontScale = 2f;
    res.updateConfiguration(font, null);
    check(res.getDisplayMetrics().scaledDensity == 3f && res.getDisplayMetrics().density == 1.5f,
        "font-only update");
    var physical = new android.util.DisplayMetrics();
    physical.setTo(metrics);
    physical.densityDpi = 400;
    physical.density = 2.5f;
    res.updateConfiguration(null, physical);
    check(config.densityDpi == 400 && res.getDisplayMetrics().scaledDensity == 5f
        && config.locale.equals(tag("ar-EG")), "metrics-only update");
    check(parent.getResources().getConfiguration().fontScale == 1.25f
        && sibling.getResources().getDisplayMetrics().densityDpi == 240
        && system.getConfiguration().equals(original), "parent, sibling and system isolated");
    check(child.getTheme().getResources() == child.getResources(), "child theme uses child resources");
  }

  public static void main(String[] args) {
    lists();
    scripts();
    configurations();
    scopedResources();
  }
}
