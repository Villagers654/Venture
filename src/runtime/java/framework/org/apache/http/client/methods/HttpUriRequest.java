package org.apache.http.client.methods;
public interface HttpUriRequest extends org.apache.http.HttpRequest {
  String getMethod();
  java.net.URI getURI();
  void abort() throws UnsupportedOperationException;
  boolean isAborted();
}
