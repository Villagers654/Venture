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
  public boolean isComparable(ProtocolVersion that) { return that != null && protocol.equals(that.protocol); }
  public int compareToVersion(ProtocolVersion that) {
    if (!isComparable(that)) throw new IllegalArgumentException("Versions for different protocols cannot be compared");
    return major != that.major ? major - that.major : minor - that.minor;
  }
  public final boolean greaterEquals(ProtocolVersion version) { return isComparable(version) && compareToVersion(version) >= 0; }
  public final boolean lessEquals(ProtocolVersion version) { return isComparable(version) && compareToVersion(version) <= 0; }
  @Override public Object clone() throws CloneNotSupportedException { return super.clone(); }
  @Override public boolean equals(Object o) {
    return o instanceof ProtocolVersion v && protocol.equals(v.protocol) && major == v.major && minor == v.minor;
  }
  @Override public int hashCode() { return protocol.hashCode() ^ (major * 100000) ^ minor; }
  @Override public String toString() { return protocol + "/" + major + "." + minor; }
}
