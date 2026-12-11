package org.apache.http;
/** The peer closed the connection before a complete request arrived. */
public class ConnectionClosedException extends java.io.IOException {
  public ConnectionClosedException(String message) { super(message); }
}
