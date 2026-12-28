package com.venture.runtime;

import android.content.res.Configuration;
import android.os.LocaleList;
import java.util.Collection;
import java.util.List;
import java.util.Locale;

import static com.venture.runtime.ResourceLanguage.alternate;
import static com.venture.runtime.ResourceLanguage.pack;

/** Android 12L ResTable_config locale qualifiers. Unqualified resources have rank zero. */
final class ResourceLocales {
  private ResourceLocales() {}
  static final int NO_MATCH = Integer.MIN_VALUE;

  // These are byte offsets in the serialized ResTable_config, not offsets
  // in a Java Locale. The computed-script flag precedes the numbering system.
  private static final int SCRIPT = 36, VARIANT = 40, COMPUTED = 52, NUMBERING = 53;

  private static String field(byte[] c, int pos, int size) {
    int length = 0;
    while (length < size && pos + length < c.length && c[pos + length] != 0) ++length;
    return length == 0 ? "" : new String(c, pos, length, java.nio.charset.StandardCharsets.US_ASCII);
  }

  static String tag(byte[] c) {
    if (c.length < 12 || (c[8] == 0 && c[10] == 0)) return "";
    String language = unpack((c[8] & 255) | (c[9] & 255) << 8, 'a');
    var parts = new java.util.StringJoiner("-");
    if (!language.isEmpty()) parts.add(language.equals("tl") ? "fil" : language);
    if (c.length >= SCRIPT + 4 && c[SCRIPT] != 0 && (c.length <= COMPUTED || c[COMPUTED] == 0))
      parts.add(field(c, SCRIPT, 4));
    if (c[10] != 0) parts.add(unpack((c[10] & 255) | (c[11] & 255) << 8, '0'));
    if (c.length > VARIANT && c[VARIANT] != 0) parts.add(field(c, VARIANT, 8));
    if (c.length > NUMBERING && c[NUMBERING] != 0) parts.add("u-nu").add(field(c, NUMBERING, 8));
    return parts.toString();
  }

  // All entries in a type chunk share the same configuration array.
  static List<String> tags(Collection<List<ResourceTable.Entry>> resources) {
    var seen = java.util.Collections.newSetFromMap(new java.util.IdentityHashMap<byte[], Boolean>());
    var names = new java.util.TreeSet<String>();
    for (var options : resources) {
      for (int i = 0; i < options.size(); ++i) {
        byte[] c = options.get(i).config();
        if (!seen.add(c)) continue;
        String name = tag(c);
        if (!name.isEmpty()) names.add(name);
      }
    }
    return List.copyOf(names);
  }

  private static String unpack(int packed, char base) {
    if (packed == 0) return "";
    int a = packed & 255, b = packed >>> 8;
    if (a < 128) return "" + (char) a + (char) b;
    return "" + (char) (base + (b & 31)) + (char) (base + ((b >>> 5) | (a & 3) << 3))
        + (char) (base + ((a >>> 2) & 31));
  }
  private static boolean matches(byte[] c, int start, int size, String value) {
    if (value == null) value = "";
    for (int i = 0; i < size; i++) {
      int b = start + i < c.length ? c[start + i] & 255 : 0;
      if (b == 0) return i == value.length();
      if (i >= value.length() || b != value.charAt(i)) return false;
    }
    return value.length() == size;
  }

  // Nontrivial parent regions in Android's LocaleDataTables.cpp. Everything
  // else falls back directly to the language. English has a second level.
  private static String parent(String language, String region) {
    return switch (language) {
      case "ar" -> switch (region) {
        case "DZ", "EH", "LY", "MA", "TN" -> "015";
        default -> "";
      };
      case "en" -> switch (region) {
        case "AT", "BE", "CH", "DE", "DK", "FI", "NL", "SE", "SI" -> "150";
        case "150", "AG", "AI", "AU", "BB", "BM", "BS", "BW", "BZ", "CA", "CC", "CK",
          "CM", "CX", "CY", "DG", "DM", "ER", "FJ", "FK", "FM", "GB", "GD", "GG",
          "GH", "GI", "GM", "GY", "HK", "IE", "IL", "IM", "IN", "IO", "JE", "JM",
          "KE", "KI", "KN", "KY", "LC", "LR", "LS", "MG", "MO", "MS", "MT", "MU",
          "MW", "MY", "NA", "NF", "NG", "NR", "NU", "NZ", "PG", "PH", "PK", "PN",
          "PW", "RW", "SB", "SC", "SD", "SG", "SH", "SL", "SS", "SX", "SZ", "TC",
          "TK", "TO", "TT", "TV", "TZ", "UG", "VC", "VG", "VU", "WS", "ZA", "ZM",
          "ZW" -> "001";
        default -> "";
      };
      case "es" -> switch (region) {
        case "AR", "BO", "BR", "BZ", "CL", "CO", "CR", "CU", "DO", "EC", "GT", "HN",
          "MX", "NI", "PA", "PE", "PR", "PY", "SV", "US", "UY", "VE" -> "419";
        default -> "";
      };
      case "pt" -> switch (region) {
        case "AO", "CH", "CV", "GQ", "GW", "LU", "MO", "MZ", "ST", "TL" -> "PT";
        default -> "";
      };
      case "zh" -> region.equals("MO") ? "HK" : "";
      default -> "";
    };
  }
  private static boolean pseudo(String language, String region) {
    return (language.equals("en") && region.equals("XA")) || (language.equals("ar") && region.equals("XB"));
  }
  private static int regionRank(String language, String script, String requested, String candidate) {
    if (requested.equals(candidate)) return 31;
    String first = parent(language, requested);
    if (!first.isEmpty() && candidate.equals(first)) return 30;
    if (first.equals("150") && candidate.equals("001")) return 29;
    // US and Mexican Spanish can stand in for a missing es-419.
    boolean latinAmerican = language.equals("es") && (candidate.equals("US") || candidate.equals("MX"));
    if (latinAmerican && (first.equals("419") || requested.equals("419"))) return 28;
    if (candidate.isEmpty()) return 27;
    // Apps traditionally put US English in the unqualified resource.
    if (language.equals("en") && (requested.equals("US") || (first.isEmpty()
        && !requested.equals("001") && (!parent(language, candidate).isEmpty() || candidate.equals("001")))))
      return -1;
    int distance = distance(language, requested, latinAmerican ? "419" : candidate);
    boolean typical = candidate.equals(LocaleData.region(language, script))
        || (language.equals("en") && candidate.equals("GB")) || latinAmerican;
    return 20 - 2 * distance + (typical ? 1 : 0);
  }

  private static int distance(String language, String a, String b) {
    // Nearest common parent. The longest chain is e.g. en-AT, en-150,
    // en-001, en. No lists or sets are needed.
    for (int i = 0; ; i++, a = parent(language, a)) {
      String ancestor = b;
      for (int j = 0; ; j++, ancestor = parent(language, ancestor)) {
        if (a.equals(ancestor)) return i + j;
        if (ancestor.isEmpty()) break;
      }
    }
  }

  private static int rank(byte[] c, Locale requested, int index, boolean exact) {
    String language = requested.getLanguage();
    int packed = (c[10] & 255) | (c[11] & 255) << 8;
    String region = requested.getCountry();
    boolean sameCountry = packed == pack(region, '0');
    String candidate = sameCountry ? region : unpack(packed, '0');
    if (!sameCountry && (pseudo(language, region) || pseudo(language, candidate))) return NO_MATCH;

    String script = requested.getScript();
    boolean explicit = c.length >= SCRIPT + 4 && c[SCRIPT] != 0;
    if (!sameCountry || explicit || !script.isEmpty()) {
      if (script.isEmpty()) script = LocaleData.script(language, region);
      if (explicit) {
        if (!script.isEmpty() && !matches(c, SCRIPT, 4, script)) return NO_MATCH;
        if (script.isEmpty() && !sameCountry && packed != 0) return NO_MATCH;
      } else {
        String available = LocaleData.script(language, candidate);
        if (script.isEmpty() || available.isEmpty()) {
          if (!sameCountry && packed != 0) return NO_MATCH;
        } else if (!script.equals(available)) return NO_MATCH;
      }
    }

    int proximity = regionRank(language, script, region, candidate);
    // Preference order precedes region, variant, numbering system and
    // equivalent language code. Leave rank zero for the unqualified entry.
    int order = proximity < 0 ? 0 : Math.max(1, 4095 - index);
    int rank = (order << 8) + (proximity << 3);
    if (matches(c, VARIANT, 8, requested.getVariant())) rank += 4;
    if (matches(c, NUMBERING, 8, requested.getUnicodeLocaleType("nu"))) rank += 2;
    return rank + (exact ? 1 : 0);
  }

  static int rank(byte[] c, Configuration config) {
    int code = (c[8] & 255) | (c[9] & 255) << 8;
    LocaleList locales = config.getLocales();
    for (int i = 0; i < locales.size(); i++) {
      Locale requested = locales.get(i);
      String language = requested.getLanguage();
      boolean exact = code == pack(language, 'a');
      if (!exact && code != alternate(language)) continue;
      int rank = rank(c, requested, i, exact);
      if (rank != NO_MATCH) return rank;
    }
    return NO_MATCH;
  }
}
