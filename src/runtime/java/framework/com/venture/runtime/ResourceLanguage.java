package com.venture.runtime;

import android.os.LocaleList;
import java.util.ArrayList;
import java.util.List;

// Lightweight language matching before the full configuration comparison.
final class ResourceLanguage {
  private ResourceLanguage() {}

  // Match the little-endian two-byte field directly, including packed
  // three-letter languages and three-digit regions. Most lookups reject
  // dozens of unrelated translations without decoding a single String.
  static int pack(String value, char base) {
    if (value.length() == 2) return value.charAt(0) | (value.charAt(1) << 8);
    if (value.length() != 3) return value.isEmpty() ? 0 : -1;
    int a = value.charAt(0) - base, b = value.charAt(1) - base, c = value.charAt(2) - base;
    return 0x80 | (c << 2) | (b >> 3) | ((b & 7) << 13) | (a << 8);
  }
  static int alternate(String language) {
    return switch (language) {
      case "id" -> pack("in", 'a');
      case "he" -> pack("iw", 'a');
      case "yi" -> pack("ji", 'a');
      case "fil" -> pack("tl", 'a');
      case "tl" -> pack("fil", 'a');
      case "in" -> pack("id", 'a');
      case "iw" -> pack("he", 'a');
      case "ji" -> pack("yi", 'a');
      default -> -1;
    };
  }

  // For a single language, reduce a long translation list to the few
  // entries that could match. Do the full configuration scoring only there.
  static List<ResourceTable.Entry> candidates(List<ResourceTable.Entry> variants,
      LocaleList locales) {
    if (locales.size() > 1) return variants;
    String language = locales.isEmpty() ? "" : locales.get(0).getLanguage();
    int wanted = pack(language, 'a'), other = alternate(language);
    var result = new ArrayList<ResourceTable.Entry>(4);
    for (int i = 0, n = variants.size(); i < n; i++) {
      var entry = variants.get(i);
      byte[] c = entry.config();
      int code = c.length < 10 ? 0 : (c[8] & 255) | (c[9] & 255) << 8;
      if (code == 0 || code == wanted || code == other) result.add(entry);
    }
    return result;
  }
}
