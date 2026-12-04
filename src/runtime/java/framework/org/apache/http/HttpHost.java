package org.apache.http;
public final class HttpHost implements Cloneable {
  public static final String DEFAULT_SCHEME_NAME = "http";
  private final String host, scheme;
  private final int port;
  public HttpHost(String host, int port, String scheme) {
    if (host == null) throw new IllegalArgumentException("Host name may not be null");
    this.host = host;
    this.port = port;
    this.scheme = scheme == null ? DEFAULT_SCHEME_NAME : scheme.toLowerCase(java.util.Locale.ENGLISH);
  }
  public HttpHost(String host, int port) { this(host, port, null); }
  public HttpHost(String host) { this(host, -1, null); }
  public HttpHost(HttpHost other) { this(other.host, other.port, other.scheme); }
  public String getHostName() { return host; }
  public int getPort() { return port; }
  public String getSchemeName() { return scheme; }
  public String toURI() { return scheme + "://" + toHostString(); }
  public String toHostString() { return port == -1 ? host : host + ":" + port; }
  @Override public String toString() { return toURI(); }
  @Override public boolean equals(Object o) {
    return o instanceof HttpHost h && host.equalsIgnoreCase(h.host) && port == h.port && scheme.equals(h.scheme);
  }
  @Override public int hashCode() { return host.toLowerCase(java.util.Locale.ENGLISH).hashCode() ^ port ^ scheme.hashCode(); }
  @Override public Object clone() throws CloneNotSupportedException { return super.clone(); }
}
