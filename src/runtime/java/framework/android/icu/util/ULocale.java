package android.icu.util;

import com.venture.runtime.LocaleData;
import java.io.Serializable;
import java.util.Locale;
import java.util.Set;

/** Immutable locale and likely-subtag operations used by AndroidX, backed by the JDK and CLDR. */
public final class ULocale implements Comparable<ULocale>, Serializable {
  private static final long serialVersionUID = 1L;
  public static final char UNICODE_LOCALE_EXTENSION = 'u', PRIVATE_USE_EXTENSION = 'x';
  public enum Category { DISPLAY, FORMAT }
  public static final ULocale CANADA = forLocale(Locale.CANADA);
  public static final ULocale CANADA_FRENCH = forLocale(Locale.CANADA_FRENCH);
  public static final ULocale CHINA = forLocale(Locale.CHINA);
  public static final ULocale CHINESE = forLocale(Locale.CHINESE);
  public static final ULocale ENGLISH = forLocale(Locale.ENGLISH);
  public static final ULocale FRANCE = forLocale(Locale.FRANCE);
  public static final ULocale FRENCH = forLocale(Locale.FRENCH);
  public static final ULocale GERMAN = forLocale(Locale.GERMAN);
  public static final ULocale GERMANY = forLocale(Locale.GERMANY);
  public static final ULocale ITALIAN = forLocale(Locale.ITALIAN);
  public static final ULocale ITALY = forLocale(Locale.ITALY);
  public static final ULocale JAPAN = forLocale(Locale.JAPAN);
  public static final ULocale JAPANESE = forLocale(Locale.JAPANESE);
  public static final ULocale KOREA = forLocale(Locale.KOREA);
  public static final ULocale KOREAN = forLocale(Locale.KOREAN);
  public static final ULocale PRC = forLocale(Locale.PRC);
  public static final ULocale ROOT = forLocale(Locale.ROOT);
  public static final ULocale SIMPLIFIED_CHINESE = forLocale(Locale.SIMPLIFIED_CHINESE);
  public static final ULocale TAIWAN = forLocale(Locale.TAIWAN);
  public static final ULocale TRADITIONAL_CHINESE = forLocale(Locale.TRADITIONAL_CHINESE);
  public static final ULocale UK = forLocale(Locale.UK);
  public static final ULocale US = forLocale(Locale.US);

  private final Locale locale;
  private ULocale(Locale locale) { this.locale = locale; }
  public ULocale(String id) { this(parse(id)); }
  private static Locale parse(String id) {
    int at = id.indexOf('@');
    String base = at < 0 ? id : id.substring(0, at);
    Locale locale = Locale.forLanguageTag(base.replace("__", "-").replace('_', '-'));
    if (at < 0) return locale;
    var builder = new Locale.Builder().setLocale(locale);
    for (String item : id.substring(at + 1).split(";")) {
      int equal = item.indexOf('=');
      if (equal <= 0) continue;
      setKeyword(builder, item.substring(0, equal), item.substring(equal + 1));
    }
    return builder.build();
  }
  private static String keyword(String key) {
    return switch (key.toLowerCase(Locale.ROOT)) {
      case "calendar" -> "ca";
      case "collation" -> "co";
      case "currency" -> "cu";
      case "numbers" -> "nu";
      case "hours" -> "hc";
      case "timezone" -> "tz";
      default -> key.toLowerCase(Locale.ROOT);
    };
  }
  private static String legacyKey(String key) {
    return switch (key) {
      case "ca" -> "calendar";
      case "co" -> "collation";
      case "cu" -> "currency";
      case "nu" -> "numbers";
      case "hc" -> "hours";
      case "tz" -> "timezone";
      default -> key;
    };
  }
  private static void setKeyword(Locale.Builder builder, String key, String value) {
    String name = keyword(key);
    if (value != null) {
      value = value.toLowerCase(Locale.ROOT).replace('_', '-');
      if (name.equals("ca") && value.equals("gregorian")) value = "gregory";
      if (name.equals("co") && value.equals("phonebook")) value = "phonebk";
    }
    if (name.length() == 2) builder.setUnicodeLocaleKeyword(name, value);
    else if (name.length() == 1) builder.setExtension(name.charAt(0), value);
  }
  public ULocale(String language, String country) { this(language, country, ""); }
  public ULocale(String language, String country, String variant) {
    this(Locale.of(language, country, variant));
  }
  public static ULocale forLocale(Locale locale) { return locale == null ? null : new ULocale(locale); }
  public static ULocale forLanguageTag(String tag) { return forLocale(Locale.forLanguageTag(tag)); }
  public static ULocale getDefault() { return forLocale(Locale.getDefault()); }
  public static ULocale getDefault(Category category) {
    return forLocale(Locale.getDefault(Locale.Category.valueOf(category.name())));
  }
  public Locale toLocale() { return locale; }
  public String toLanguageTag() { return locale.toLanguageTag(); }
  public String getLanguage() { return locale.getLanguage(); }
  public String getScript() { return locale.getScript(); }
  public String getCountry() { return locale.getCountry(); }
  public String getVariant() { return locale.getVariant(); }
  public String getExtension(char key) { return locale.getExtension(key); }
  public Set<Character> getExtensionKeys() { return locale.getExtensionKeys(); }
  public Set<String> getUnicodeLocaleAttributes() { return locale.getUnicodeLocaleAttributes(); }
  public Set<String> getUnicodeLocaleKeys() { return locale.getUnicodeLocaleKeys(); }
  public String getUnicodeLocaleType(String key) { return locale.getUnicodeLocaleType(key); }
  public String getISO3Language() { return locale.getISO3Language(); }
  public String getISO3Country() { return locale.getISO3Country(); }
  public static String[] getISOLanguages() { return Locale.getISOLanguages(); }
  public static String[] getISOCountries() { return Locale.getISOCountries(); }
  public String getDisplayCountry() { return locale.getDisplayCountry(); }
  public String getDisplayCountry(ULocale display) { return locale.getDisplayCountry(display.locale); }
  public String getDisplayLanguage() { return locale.getDisplayLanguage(); }
  public String getDisplayLanguage(ULocale display) { return locale.getDisplayLanguage(display.locale); }
  public String getDisplayScript() { return locale.getDisplayScript(); }
  public String getDisplayScript(ULocale display) { return locale.getDisplayScript(display.locale); }
  public String getDisplayVariant() { return locale.getDisplayVariant(); }
  public String getDisplayVariant(ULocale display) { return locale.getDisplayVariant(display.locale); }
  public String getDisplayName() { return locale.getDisplayName(); }
  public String getDisplayName(ULocale display) { return locale.getDisplayName(display.locale); }
  public boolean isRightToLeft() {
    return android.text.TextUtils.getLayoutDirectionFromLocale(locale) == android.util.LayoutDirection.RTL;
  }

  // Preserve explicit subtags, variants and extensions. CLDR's und entries
  // supply a language when the caller specified only a script or region.
  public static ULocale addLikelySubtags(ULocale value) {
    String language = value.getLanguage(), script = value.getScript(), region = value.getCountry();
    if (script.equals("Zzzz")) script = "";
    if (region.equals("ZZ")) region = "";
    if (language.isEmpty() || language.equals("und")) {
      String match = script.isEmpty() || region.isEmpty() ? null : LocaleData.und(script + "-" + region);
      if (match == null && !script.isEmpty()) match = LocaleData.und(script);
      if (match == null && !region.isEmpty()) match = LocaleData.und(region);
      Locale likely = Locale.forLanguageTag(match == null ? LocaleData.und("") : match);
      language = likely.getLanguage();
      if (script.isEmpty()) script = likely.getScript();
      if (region.isEmpty()) region = likely.getCountry();
    } else {
      if (region.isEmpty()) region = LocaleData.region(language, script);
      if (script.isEmpty()) script = LocaleData.script(language, value.getCountry());
    }
    if (language.equals(value.getLanguage()) && script.equals(value.getScript())
        && region.equals(value.getCountry())) return value;
    return forLocale(new Locale.Builder().setLocale(value.locale).setLanguage(language)
        .setScript(script).setRegion(region).build());
  }

  public static ULocale minimizeSubtags(ULocale value) {
    ULocale full = addLikelySubtags(value);
    var builder = new Locale.Builder().setLocale(full.locale).setScript("").setRegion("");
    ULocale shortForm = forLocale(builder.build());
    if (addLikelySubtags(shortForm).equals(full)) return shortForm;
    shortForm = forLocale(builder.setRegion(full.getCountry()).build());
    if (addLikelySubtags(shortForm).equals(full)) return shortForm;
    shortForm = forLocale(builder.setRegion("").setScript(full.getScript()).build());
    return addLikelySubtags(shortForm).equals(full) ? shortForm : value;
  }

  public String getBaseName() {
    StringBuilder name = new StringBuilder(getLanguage());
    if (!getScript().isEmpty()) name.append('_').append(getScript());
    if (!getCountry().isEmpty() || !getVariant().isEmpty()) name.append('_').append(getCountry());
    if (!getVariant().isEmpty()) name.append('_').append(getVariant());
    return name.toString();
  }
  public String getKeywordValue(String key) {
    String name = keyword(key);
    if (name.length() == 1) return getExtension(name.charAt(0));
    if (name.length() != 2) return null;
    String value = getUnicodeLocaleType(name);
    if (name.equals("ca") && "gregory".equals(value)) return "gregorian";
    if (name.equals("co") && "phonebk".equals(value)) return "phonebook";
    if (name.equals("cu") && value != null) return value.toUpperCase(Locale.ROOT);
    return value;
  }
  public ULocale setKeywordValue(String key, String value) {
    var builder = new Locale.Builder().setLocale(locale);
    setKeyword(builder, key, value);
    return forLocale(builder.build());
  }
  public java.util.Iterator<String> getKeywords() {
    if (!locale.hasExtensions()) return null;
    var keys = new java.util.TreeSet<String>();
    for (String key : getUnicodeLocaleKeys()) keys.add(legacyKey(key));
    for (char key : getExtensionKeys()) if (key != 'u') keys.add(String.valueOf(key));
    return keys.isEmpty() ? null : keys.iterator();
  }
  public String getName() {
    var keys = getKeywords();
    if (keys == null) return getBaseName();
    var name = new StringBuilder(getBaseName());
    char separator = '@';
    while (keys.hasNext()) {
      String key = keys.next();
      name.append(separator).append(key).append('=').append(getKeywordValue(key));
      separator = ';';
    }
    return name.toString();
  }
  @Override public String toString() { return getName(); }
  @Override public boolean equals(Object other) { return other instanceof ULocale u && locale.equals(u.locale); }
  @Override public int hashCode() { return locale.hashCode(); }
  @Override public int compareTo(ULocale other) { return toLanguageTag().compareTo(other.toLanguageTag()); }
  @Override public Object clone() { return this; }
}
