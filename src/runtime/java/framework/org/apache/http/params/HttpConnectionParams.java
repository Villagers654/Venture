package org.apache.http.params;
public final class HttpConnectionParams implements CoreConnectionPNames {
  private HttpConnectionParams() {}
  public static int getSoTimeout(HttpParams p) { return p.getIntParameter(SO_TIMEOUT, 0); }
  public static void setSoTimeout(HttpParams p, int timeout) { p.setIntParameter(SO_TIMEOUT, timeout); }
  public static boolean getTcpNoDelay(HttpParams p) { return p.getBooleanParameter(TCP_NODELAY, true); }
  public static void setTcpNoDelay(HttpParams p, boolean value) { p.setBooleanParameter(TCP_NODELAY, value); }
  public static int getSocketBufferSize(HttpParams p) { return p.getIntParameter(SOCKET_BUFFER_SIZE, -1); }
  public static void setSocketBufferSize(HttpParams p, int size) { p.setIntParameter(SOCKET_BUFFER_SIZE, size); }
  public static int getLinger(HttpParams p) { return p.getIntParameter(SO_LINGER, -1); }
  public static void setLinger(HttpParams p, int value) { p.setIntParameter(SO_LINGER, value); }
  public static int getConnectionTimeout(HttpParams p) { return p.getIntParameter(CONNECTION_TIMEOUT, 0); }
  public static void setConnectionTimeout(HttpParams p, int timeout) { p.setIntParameter(CONNECTION_TIMEOUT, timeout); }
  public static boolean isStaleCheckingEnabled(HttpParams p) { return p.getBooleanParameter(STALE_CONNECTION_CHECK, true); }
  public static void setStaleCheckingEnabled(HttpParams p, boolean value) { p.setBooleanParameter(STALE_CONNECTION_CHECK, value); }
}
