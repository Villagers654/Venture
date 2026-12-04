package org.apache.http;
public interface HttpResponse extends HttpMessage {
  StatusLine getStatusLine();
  void setStatusLine(StatusLine line);
  void setStatusLine(ProtocolVersion version, int code);
  void setStatusLine(ProtocolVersion version, int code, String reason);
  void setStatusCode(int code);
  void setReasonPhrase(String reason);
  HttpEntity getEntity();
  void setEntity(HttpEntity entity);
  java.util.Locale getLocale();
  void setLocale(java.util.Locale locale);
}
