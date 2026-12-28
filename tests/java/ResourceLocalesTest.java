package com.venture.runtime;

import android.content.res.Configuration;
import android.os.LocaleList;
import android.util.DisplayMetrics;
import java.util.Locale;

public class ResourceLocalesTest {
  private static final Configuration CONFIG = new Configuration();
  private static final DisplayMetrics DISPLAY = new DisplayMetrics();

  private static void text(int id, String tags, String expected) {
    CONFIG.setLocales(LocaleList.forLanguageTags(tags));
    String actual = SystemAssets.table().resolve(id, CONFIG, DISPLAY).text();
    if (!expected.equals(actual)) throw new AssertionError(tags + " expected " + expected + ", got " + actual);
  }

  // The raw bytes come from Android's ResTable_config, including the packed
  // language "fil" (ad 05) and the numeric region "419" (a4 24).
  private static int rank(String request, int language, int country, String script, String numbers) {
    CONFIG.setLocale(Locale.forLanguageTag(request));
    byte[] c = new byte[64];
    c[8] = (byte) (language >> 8);
    c[9] = (byte) language;
    c[10] = (byte) (country >> 8);
    c[11] = (byte) country;
    for (int i = 0; i < script.length(); i++) c[36 + i] = (byte) script.charAt(i);
    for (int i = 0; i < numbers.length(); i++) c[53 + i] = (byte) numbers.charAt(i);
    return ResourceLocales.rank(c, CONFIG);
  }
  private static void check(boolean ok, String message) {
    if (!ok) throw new AssertionError(message);
  }

  private static void tags() {
    byte[] c = new byte[64];
    check(ResourceLocales.tag(c).isEmpty(), "unqualified");
    c[8] = (byte) 0xad;
    c[9] = 5;
    check("fil".equals(ResourceLocales.tag(c)), "packed language");
    c[8] = 't';
    c[9] = 'l';
    check("fil".equals(ResourceLocales.tag(c)), "canonical language");
    c[8] = 'e';
    c[9] = 's';
    c[10] = (byte) 0xa4;
    c[11] = 0x24;
    byte[] data = "LatnPOSIX".getBytes(java.nio.charset.StandardCharsets.US_ASCII);
    System.arraycopy(data, 0, c, 36, data.length);
    check("es-Latn-419-POSIX".equals(ResourceLocales.tag(c)), "explicit script");
    c[52] = 1;
    data = "mathbold".getBytes(java.nio.charset.StandardCharsets.US_ASCII);
    System.arraycopy(data, 0, c, 53, data.length);
    check("es-419-POSIX-u-nu-mathbold".equals(ResourceLocales.tag(c)), "computed script");
    check("es-419".equals(ResourceLocales.tag(java.util.Arrays.copyOf(c, 32))), "legacy layout");
    check(ResourceLocales.tag(new byte[0]).isEmpty(), "no data");

    var assets = new android.content.res.AssetManager(new ResourceTable(null));
    String[] names = assets.getLocales();
    check(assets.getNonSystemLocales().length == 0, "no app locales");
    check(java.util.Arrays.asList(names).containsAll(java.util.List.of("de", "fr", "fil")),
        "system languages");
    for (int i = 1; i < names.length; i++)
      check(names[i - 1].compareTo(names[i]) < 0, "sorted unique names");
    names[0] = "";
    check(!assets.getLocales()[0].isEmpty(), "defensive copy");
    var app = new android.content.res.AssetManager(new ResourceTable(SystemAssets.read("resources.arsc")));
    check(java.util.Arrays.equals(app.getNonSystemLocales(), assets.getLocales()), "app translations");
    check(java.util.Arrays.equals(app.getLocales(), assets.getLocales()), "deduplicate system tags");
  }

  private static void preferences() {
    var assets = new android.content.res.AssetManager(new ResourceTable(null));
    var prefs = new Configuration();
    prefs.setLocales(LocaleList.forLanguageTags("qaa,ar-EG,fr-FR"));
    var resources = new android.content.res.Resources(assets, DISPLAY, prefs);
    var current = resources.getConfiguration();
    check("ar-EG,qaa,fr-FR".equals(current.getLocales().toLanguageTags()), "promote supported");
    check("qaa,ar-EG,fr-FR".equals(prefs.getLocales().toLanguageTags()), "unchanged caller");
    check(current.getLayoutDirection() == android.util.LayoutDirection.RTL, "promoted direction");
    prefs.setLocales(LocaleList.forLanguageTags("qaa,sr-Latn,ar"));
    resources.updateConfiguration(prefs, null);
    check("sr-Latn,qaa,ar".equals(current.getLocales().toLanguageTags()), "explicit script");
    check(current.getLayoutDirection() == android.util.LayoutDirection.LTR, "updated direction");
    prefs.setLocales(LocaleList.forLanguageTags("qaa,qab,tl-PH,fr"));
    resources.updateConfiguration(prefs, null);
    check("tl-PH,qaa,qab,fr".equals(current.getLocales().toLanguageTags()), "legacy language");
    prefs.setLocales(LocaleList.forLanguageTags("qaa,qab"));
    resources.updateConfiguration(prefs, null);
    check("qaa,qab".equals(current.getLocales().toLanguageTags()), "no supported locale");
    prefs.setLocales(LocaleList.forLanguageTags("en-US,fr"));
    resources.updateConfiguration(prefs, null);
    check("en-US,fr".equals(current.getLocales().toLanguageTags()), "English first");
  }

  public static void main(String[] args) {
    preferences();
    tags();
    text(android.R.string.cancel, "en-US", "Cancel");
    text(android.R.string.cancel, "fil-PH", "Kanselahin");
    text(android.R.string.cancel, "he-IL", "ביטול");
    text(android.R.string.cancel, "id", "Batal");
    text(android.R.string.cancel, "qaa,ar,fr", "إلغاء");
    text(android.R.string.cancel, "qaa,fr,ar", "Annuler");
    text(android.R.string.cancel, "sr-Latn", "Otkaži");
    text(android.R.string.cancel, "sr-Cyrl", "Откажи");
    text(android.R.string.copy, "zh-Hant", "複製");
    text(android.R.string.copy, "zh-MO", "複製");
    text(android.R.string.copy, "zh-SG", "复制");
    text(android.R.string.copy, "zh", "复制");
    CONFIG.locale = Locale.GERMAN;
    check("Kopieren".equals(SystemAssets.table().resolve(android.R.string.copy, CONFIG, DISPLAY).text()),
        "direct locale mutation invalidates selection");
    CONFIG.setLocales(null);
    check("Copy".equals(SystemAssets.table().resolve(android.R.string.copy, CONFIG, DISPLAY).text()),
        "no locale uses the unqualified entry");

    int fil = 0xad05, tl = 0x746c, es = 0x6573, latinAmerica = 0xa424, us = 0x5553;
    check(rank("fil", fil, 0, "", "") > rank("fil", tl, 0, "", "")
        && rank("tl", fil, 0, "", "") > 0, "encoded and equivalent languages");
    check(rank("es-MX", es, latinAmerica, "", "") > rank("es-MX", es, us, "", "")
        && rank("es-419", es, us, "", "") > rank("es-419", es, 0, "", ""), "regional fallback");
    check(rank("es-419", es, latinAmerica, "", "") > rank("es-419", es, us, "", ""), "numeric region");
    check(rank("es", es, 0, "Cyrl", "") == ResourceLocales.NO_MATCH, "script mismatch");
    check(rank("es-u-nu-latn", es, 0, "", "latn") > rank("es-u-nu-latn", es, 0, "", ""), "numbers");
    check(rank("en-US", 0x656e, 0x4742, "", "") < 0, "prefer default over en-GB for US English");
    check(rank("en-US", 0x656e, 0x5841, "", "") == ResourceLocales.NO_MATCH, "exclude pseudo-locale");
  }
}
