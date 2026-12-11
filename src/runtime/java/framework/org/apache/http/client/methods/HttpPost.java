package org.apache.http.client.methods;
public class HttpPost extends HttpEntityEnclosingRequestBase {
  public static final String METHOD_NAME = "POST";
  public HttpPost() {}
  public HttpPost(java.net.URI uri) { setURI(uri); }
  public HttpPost(String uri) { setURI(java.net.URI.create(uri)); }
  @Override public String getMethod() { return METHOD_NAME; }
}
