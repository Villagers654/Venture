package org.apache.http.message;
import org.apache.http.HttpEntity;
import org.apache.http.ProtocolVersion;
import org.apache.http.StatusLine;
public class BasicHttpResponse extends AbstractHttpMessage implements org.apache.http.HttpResponse {
  private StatusLine status;
  private HttpEntity entity;
  private java.util.Locale locale = java.util.Locale.getDefault();
  public BasicHttpResponse(StatusLine status) { this.status = status; }
  public BasicHttpResponse(ProtocolVersion version, int code, String reason) { this(new BasicStatusLine(version, code, reason)); }
  public ProtocolVersion getProtocolVersion() { return status.getProtocolVersion(); }
  public StatusLine getStatusLine() { return status; }
  public void setStatusLine(StatusLine line) { status = line; }
  public void setStatusLine(ProtocolVersion version, int code) { status = new BasicStatusLine(version, code, null); }
  public void setStatusLine(ProtocolVersion version, int code, String reason) { status = new BasicStatusLine(version, code, reason); }
  public void setStatusCode(int code) { status = new BasicStatusLine(status.getProtocolVersion(), code, null); }
  public void setReasonPhrase(String reason) { status = new BasicStatusLine(status.getProtocolVersion(), status.getStatusCode(), reason); }
  public HttpEntity getEntity() { return entity; }
  public void setEntity(HttpEntity entity) { this.entity = entity; }
  public java.util.Locale getLocale() { return locale; }
  public void setLocale(java.util.Locale locale) { this.locale = locale; }
}
