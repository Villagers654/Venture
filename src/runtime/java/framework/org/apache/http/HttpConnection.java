package org.apache.http;
public interface HttpConnection {
  void close() throws java.io.IOException;
  boolean isOpen();
  boolean isStale();
  void setSocketTimeout(int timeout);
  int getSocketTimeout();
  void shutdown() throws java.io.IOException;
}
