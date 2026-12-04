package org.apache.http.client.methods;
import org.apache.http.ProtocolVersion;
import org.apache.http.RequestLine;
import org.apache.http.message.BasicRequestLine;
public abstract class HttpRequestBase extends org.apache.http.message.AbstractHttpMessage implements HttpUriRequest, Cloneable {
  private java.net.URI uri;
  private volatile boolean aborted;
  private volatile Runnable abortHook;
  public HttpRequestBase() {}
  public abstract String getMethod();
  public ProtocolVersion getProtocolVersion() { return org.apache.http.params.HttpProtocolParams.getVersion(getParams()); }
  public java.net.URI getURI() { return uri; }
  public RequestLine getRequestLine() {
    String text = uri == null ? "/" : uri.toASCIIString();
    return new BasicRequestLine(getMethod(), text.isEmpty() ? "/" : text, getProtocolVersion());
  }
  public void setURI(java.net.URI uri) { this.uri = uri; }
  public void abort() {
    aborted = true;
    Runnable hook = abortHook;
    if (hook != null) hook.run();
  }
  public boolean isAborted() { return aborted; }
  /** What abort() does while the request is in flight (the client's connection close). */
  public void ventureAbortHook(Runnable hook) { abortHook = hook; }
  @Override public Object clone() throws CloneNotSupportedException { return super.clone(); }
}
