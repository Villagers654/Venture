package org.apache.http.util;
import org.apache.http.HttpEntity;
public final class EntityUtils {
  private EntityUtils() {}
  public static byte[] toByteArray(HttpEntity entity) throws java.io.IOException {
    if (entity == null) throw new IllegalArgumentException("HTTP entity may not be null");
    try (java.io.InputStream in = entity.getContent()) {
      return in == null ? new byte[0] : in.readAllBytes();
    }
  }
  public static String getContentCharSet(HttpEntity entity) {
    if (entity == null) throw new IllegalArgumentException("HTTP entity may not be null");
    if (entity.getContentType() == null || entity.getContentType().getValue() == null) return null;
    for (String part : entity.getContentType().getValue().split(";")) {
      String p = part.trim();
      if (p.regionMatches(true, 0, "charset=", 0, 8)) return p.substring(8).replace("\"", "");
    }
    return null;
  }
  public static String toString(HttpEntity entity, String defaultCharset) throws java.io.IOException {
    String charset = getContentCharSet(entity);
    if (charset == null) charset = defaultCharset == null ? "ISO-8859-1" : defaultCharset;
    return new String(toByteArray(entity), charset);
  }
  public static String toString(HttpEntity entity) throws java.io.IOException { return toString(entity, null); }
}
