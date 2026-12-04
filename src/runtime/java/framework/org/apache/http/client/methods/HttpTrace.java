package org.apache.http.client.methods;
public class HttpTrace extends HttpRequestBase {
  public static final String METHOD_NAME = "TRACE";
  public HttpTrace() {}
  public HttpTrace(java.net.URI uri) { setURI(uri); }
  public HttpTrace(String uri) { setURI(java.net.URI.create(uri)); }
  @Override public String getMethod() { return METHOD_NAME; }
}
