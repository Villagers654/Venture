package org.apache.http.message;
import org.apache.http.ProtocolVersion;
public class BasicStatusLine implements org.apache.http.StatusLine, Cloneable, java.io.Serializable {
  private final ProtocolVersion version;
  private final int code;
  private final String reason;
  public BasicStatusLine(ProtocolVersion version, int code, String reason) {
    this.version = version;
    this.code = code;
    this.reason = reason;
  }
  public ProtocolVersion getProtocolVersion() { return version; }
  public int getStatusCode() { return code; }
  public String getReasonPhrase() { return reason; }
  @Override public String toString() { return version + " " + code + (reason == null ? "" : " " + reason); }
  @Override public Object clone() throws CloneNotSupportedException { return super.clone(); }
}
