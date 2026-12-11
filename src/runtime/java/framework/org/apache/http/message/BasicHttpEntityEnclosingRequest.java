package org.apache.http.message;
import org.apache.http.HttpEntity;
import org.apache.http.ProtocolVersion;
import org.apache.http.RequestLine;
public class BasicHttpEntityEnclosingRequest extends BasicHttpRequest implements org.apache.http.HttpEntityEnclosingRequest {
  private HttpEntity entity;
  public BasicHttpEntityEnclosingRequest(String method, String uri) { super(method, uri); }
  public BasicHttpEntityEnclosingRequest(String method, String uri, ProtocolVersion version) { super(method, uri, version); }
  public BasicHttpEntityEnclosingRequest(RequestLine line) { super(line); }
  public HttpEntity getEntity() { return entity; }
  public void setEntity(HttpEntity entity) { this.entity = entity; }
  public boolean expectContinue() {
    org.apache.http.Header h = getFirstHeader("Expect");
    return h != null && "100-continue".equalsIgnoreCase(h.getValue());
  }
}
