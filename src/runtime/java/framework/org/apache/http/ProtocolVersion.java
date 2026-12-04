package org.apache.http;
public class ProtocolVersion implements java.io.Serializable, Cloneable {
  protected final String protocol;
  protected final int major, minor;
  public ProtocolVersion(String protocol, int major, int minor) {
    this.protocol = protocol;
    this.major = major;
    this.minor = minor;
  }
  public final String getProtocol() { return protocol; }
  public final int getMajor() { return major; }
  public final int getMinor() { return minor; }
  @Override public Object clone() throws CloneNotSupportedException { return super.clone(); }
  @Override public boolean equals(Object o) {
    return o instanceof ProtocolVersion v && protocol.equals(v.protocol) && major == v.major && minor == v.minor;
  }
  @Override public int hashCode() { return protocol.hashCode() ^ (major * 100000) ^ minor; }
  @Override public String toString() { return protocol + "/" + major + "." + minor; }
}
