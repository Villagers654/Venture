package org.apache.http.client.methods;
public class HttpDelete extends HttpRequestBase {
  public static final String METHOD_NAME = "DELETE";
  public HttpDelete() {}
  public HttpDelete(java.net.URI uri) { setURI(uri); }
  public HttpDelete(String uri) { setURI(java.net.URI.create(uri)); }
  @Override public String getMethod() { return METHOD_NAME; }
}
