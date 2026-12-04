package org.apache.http.client.methods;
public class HttpPut extends HttpEntityEnclosingRequestBase {
  public static final String METHOD_NAME = "PUT";
  public HttpPut() {}
  public HttpPut(java.net.URI uri) { setURI(uri); }
  public HttpPut(String uri) { setURI(java.net.URI.create(uri)); }
  @Override public String getMethod() { return METHOD_NAME; }
}
