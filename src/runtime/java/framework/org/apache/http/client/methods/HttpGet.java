package org.apache.http.client.methods;
public class HttpGet extends HttpRequestBase {
  public static final String METHOD_NAME = "GET";
  public HttpGet() {}
  public HttpGet(java.net.URI uri) { setURI(uri); }
  public HttpGet(String uri) { setURI(java.net.URI.create(uri)); }
  @Override public String getMethod() { return METHOD_NAME; }
}
