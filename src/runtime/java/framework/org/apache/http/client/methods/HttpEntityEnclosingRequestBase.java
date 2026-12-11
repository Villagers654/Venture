package org.apache.http.client.methods;
import org.apache.http.HttpEntity;
public abstract class HttpEntityEnclosingRequestBase extends HttpRequestBase implements org.apache.http.HttpEntityEnclosingRequest {
  private HttpEntity entity;
  public HttpEntityEnclosingRequestBase() {}
  public HttpEntity getEntity() { return entity; }
  public void setEntity(HttpEntity entity) { this.entity = entity; }
  public boolean expectContinue() {
    org.apache.http.Header h = getFirstHeader("Expect");
    return h != null && "100-continue".equalsIgnoreCase(h.getValue());
  }
}
