package org.apache.http.client.methods;
public class HttpHead extends HttpRequestBase {
  public static final String METHOD_NAME = "HEAD";
  public HttpHead() {}
  public HttpHead(java.net.URI uri) { setURI(uri); }
  public HttpHead(String uri) { setURI(java.net.URI.create(uri)); }
  @Override public String getMethod() { return METHOD_NAME; }
}
