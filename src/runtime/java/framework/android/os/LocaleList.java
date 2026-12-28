package android.os;

import android.icu.util.ULocale;
import com.venture.runtime.LocaleData;
import java.util.Arrays;
import java.util.LinkedHashSet;
import java.util.Locale;
import java.util.Objects;
import java.util.StringJoiner;

/** Ordered, immutable language preferences. */
public final class LocaleList implements Parcelable {
  private static final LocaleList EMPTY = new LocaleList();
  private static final Locale EN_XA = Locale.forLanguageTag("en-XA");
  private static final Locale AR_XB = Locale.forLanguageTag("ar-XB");
  private final Locale[] locales;
  private volatile String tags;

  public LocaleList(Locale... values) {
    if (values.length == 0) {
      locales = new Locale[0];
      tags = "";
    } else if (values.length == 1) {
      locales = new Locale[] {Objects.requireNonNull(values[0])};
    } else {
      var seen = new LinkedHashSet<Locale>();
      for (Locale locale : values) seen.add(Objects.requireNonNull(locale));
      locales = seen.toArray(Locale[]::new);
    }
  }

  public Locale get(int i) { return i >= 0 && i < locales.length ? locales[i] : null; }
  public int size() { return locales.length; }
  public boolean isEmpty() { return locales.length == 0; }
  public static LocaleList getEmptyLocaleList() { return EMPTY; }
  public int indexOf(Locale locale) {
    for (int i = 0; i < locales.length; i++)
      if (locales[i].equals(locale)) return i;
    return -1;
  }

  // Locale.setDefault can change the primary independently. Keep the explicit
  // list as the fallback, without accumulating old primaries on each change.
  private static LocaleList defaultList = EMPTY, explicit = EMPTY;
  public static synchronized LocaleList getDefault() {
    Locale primary = Locale.getDefault();
    if (!primary.equals(defaultList.get(0))) {
      Locale[] values = new Locale[explicit.size() + 1];
      values[0] = primary;
      System.arraycopy(explicit.locales, 0, values, 1, explicit.size());
      defaultList = new LocaleList(values);
    }
    return defaultList;
  }
  public static LocaleList getAdjustedDefault() { return getDefault(); }
  public static synchronized void setDefault(LocaleList locales) {
    if (locales.isEmpty()) throw new IllegalArgumentException("locales is empty");
    Locale.setDefault(locales.get(0));
    defaultList = explicit = locales;
  }

  public static LocaleList forLanguageTags(String list) {
    if (list == null || list.isEmpty()) return EMPTY;
    String[] parts = list.split(",");
    Locale[] values = new Locale[parts.length];
    for (int i = 0; i < parts.length; i++) values[i] = Locale.forLanguageTag(parts[i]);
    return new LocaleList(values);
  }
  public String toLanguageTags() {
    String result = tags;
    if (result == null) {
      if (locales.length == 1) result = locales[0].toLanguageTag();
      else {
        var joined = new StringJoiner(",");
        for (Locale locale : locales) joined.add(locale.toLanguageTag());
        result = joined.toString();
      }
      tags = result;
    }
    return result;
  }

  private static boolean pseudo(Locale locale) { return EN_XA.equals(locale) || AR_XB.equals(locale); }
  public static boolean isPseudoLocale(ULocale locale) {
    return locale != null && pseudo(locale.toLocale());
  }
  private static String script(Locale locale) {
    if (!locale.getScript().isEmpty()) return locale.getScript();
    if (locale.getLanguage().isEmpty()) return ULocale.addLikelySubtags(ULocale.forLocale(locale)).getScript();
    return LocaleData.script(locale.getLanguage(), locale.getCountry());
  }
  public static boolean matchesLanguageAndScript(Locale supported, Locale desired) {
    if (supported.equals(desired)) return true;
    if (!supported.getLanguage().equals(desired.getLanguage()) || pseudo(supported) || pseudo(desired))
      return false;
    String writing = script(supported);
    if (!writing.isEmpty()) return writing.equals(script(desired));
    return supported.getCountry().isEmpty() || supported.getCountry().equals(desired.getCountry());
  }
  public Locale getFirstMatch(String[] supportedLocales) {
    Objects.requireNonNull(supportedLocales);
    if (size() < 2) return get(0);
    int best = size();
    for (String tag : supportedLocales) {
      Locale supported = Locale.forLanguageTag(tag);
      for (int i = 0; i < best; i++) {
        if (!matchesLanguageAndScript(supported, locales[i])) continue;
        if (i == 0) return locales[0];
        best = i;
        break;
      }
    }
    return locales[best == size() ? 0 : best];
  }

  @Override public boolean equals(Object other) {
    return other instanceof LocaleList list && Arrays.equals(locales, list.locales);
  }
  @Override public int hashCode() { return Arrays.hashCode(locales); }
  @Override public String toString() {
    var result = new StringJoiner(",", "[", "]");
    for (Locale locale : locales) result.add(locale.toString());
    return result.toString();
  }
  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel dest, int flags) { dest.writeString(toLanguageTags()); }
  public static final Parcelable.Creator<LocaleList> CREATOR = new Parcelable.Creator<>() {
    public LocaleList createFromParcel(Parcel in) { return forLanguageTags(in.readString()); }
    public LocaleList[] newArray(int size) { return new LocaleList[size]; }
  };
}
