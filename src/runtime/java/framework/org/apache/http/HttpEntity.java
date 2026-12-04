package org.apache.http;
public interface HttpEntity {
  boolean isRepeatable();
  boolean isChunked();
  long getContentLength();
  Header getContentType();
  Header getContentEncoding();
  java.io.InputStream getContent() throws java.io.IOException, IllegalStateException;
  void writeTo(java.io.OutputStream out) throws java.io.IOException;
  boolean isStreaming();
  void consumeContent() throws java.io.IOException;
}
