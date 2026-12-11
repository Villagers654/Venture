package org.apache.http;
public class UnsupportedHttpVersionException extends ProtocolException {
  public UnsupportedHttpVersionException() {}
  public UnsupportedHttpVersionException(String message) { super(message); }
}
