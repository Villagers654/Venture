package org.apache.http.client.utils;
import org.apache.http.NameValuePair;
public class URLEncodedUtils {
  public static final String CONTENT_TYPE = "application/x-www-form-urlencoded";
  public URLEncodedUtils() {}
  public static String format(java.util.List<? extends NameValuePair> parameters, String encoding) {
    StringBuilder out = new StringBuilder();
    for (NameValuePair p : parameters) {
      if (out.length() > 0) out.append('&');
      try {
        out.append(java.net.URLEncoder.encode(p.getName(), encoding));
        if (p.getValue() != null) out.append('=').append(java.net.URLEncoder.encode(p.getValue(), encoding));
      } catch (java.io.UnsupportedEncodingException e) {
        throw new IllegalArgumentException(e);
      }
    }
    return out.toString();
  }
}
