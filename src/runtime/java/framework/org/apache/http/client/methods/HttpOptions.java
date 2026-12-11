package org.apache.http.client.methods;
public class HttpOptions extends HttpRequestBase {
  public static final String METHOD_NAME = "OPTIONS";
  public HttpOptions() {}
  public HttpOptions(java.net.URI uri) { setURI(uri); }
  public HttpOptions(String uri) { setURI(java.net.URI.create(uri)); }
  @Override public String getMethod() { return METHOD_NAME; }
}
