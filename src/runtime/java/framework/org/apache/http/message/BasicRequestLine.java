package org.apache.http.message;
import org.apache.http.ProtocolVersion;
public class BasicRequestLine implements org.apache.http.RequestLine, Cloneable, java.io.Serializable {
  private final String method, uri;
  private final ProtocolVersion version;
  public BasicRequestLine(String method, String uri, ProtocolVersion version) {
    this.method = method;
    this.uri = uri;
    this.version = version;
  }
  public String getMethod() { return method; }
  public ProtocolVersion getProtocolVersion() { return version; }
  public String getUri() { return uri; }
  @Override public String toString() { return method + " " + uri + " " + version; }
  @Override public Object clone() throws CloneNotSupportedException { return super.clone(); }
}
