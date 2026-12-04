package org.apache.http.params;
public final class HttpProtocolParams implements CoreProtocolPNames {
  private HttpProtocolParams() {}
  public static String getHttpElementCharset(HttpParams p) {
    return p.getParameter(HTTP_ELEMENT_CHARSET) instanceof String s ? s : "US-ASCII";
  }
  public static void setHttpElementCharset(HttpParams p, String charset) { p.setParameter(HTTP_ELEMENT_CHARSET, charset); }
  public static String getContentCharset(HttpParams p) {
    return p.getParameter(HTTP_CONTENT_CHARSET) instanceof String s ? s : "ISO-8859-1";
  }
  public static void setContentCharset(HttpParams p, String charset) { p.setParameter(HTTP_CONTENT_CHARSET, charset); }
  public static org.apache.http.ProtocolVersion getVersion(HttpParams p) {
    return p.getParameter(PROTOCOL_VERSION) instanceof org.apache.http.ProtocolVersion v ? v
        : org.apache.http.HttpVersion.HTTP_1_1;
  }
  public static void setVersion(HttpParams p, org.apache.http.ProtocolVersion version) { p.setParameter(PROTOCOL_VERSION, version); }
  public static String getUserAgent(HttpParams p) { return p.getParameter(USER_AGENT) instanceof String s ? s : null; }
  public static void setUserAgent(HttpParams p, String agent) { p.setParameter(USER_AGENT, agent); }
  public static boolean useExpectContinue(HttpParams p) { return p.getBooleanParameter(USE_EXPECT_CONTINUE, false); }
  public static void setUseExpectContinue(HttpParams p, boolean value) { p.setBooleanParameter(USE_EXPECT_CONTINUE, value); }
}
