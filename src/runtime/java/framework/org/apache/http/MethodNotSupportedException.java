package org.apache.http;
public class MethodNotSupportedException extends HttpException {
  public MethodNotSupportedException(String message) { super(message); }
  public MethodNotSupportedException(String message, Throwable cause) { super(message, cause); }
}
