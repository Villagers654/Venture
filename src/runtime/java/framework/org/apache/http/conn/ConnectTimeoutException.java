package org.apache.http.conn;
public class ConnectTimeoutException extends java.io.InterruptedIOException {
  public ConnectTimeoutException() {}
  public ConnectTimeoutException(String message) { super(message); }
}
