package org.apache.http.conn;
public interface ClientConnectionManager {
  void closeIdleConnections(long idletime, java.util.concurrent.TimeUnit unit);
  void closeExpiredConnections();
  void shutdown();
}
