package org.apache.http.entity;
import org.apache.http.HttpEntity;
public class HttpEntityWrapper implements HttpEntity {
  protected HttpEntity wrappedEntity;
  public HttpEntityWrapper(HttpEntity wrapped) {
    if (wrapped == null) throw new IllegalArgumentException("wrapped entity must not be null");
    wrappedEntity = wrapped;
  }
  public boolean isRepeatable() { return wrappedEntity.isRepeatable(); }
  public boolean isChunked() { return wrappedEntity.isChunked(); }
  public long getContentLength() { return wrappedEntity.getContentLength(); }
  public org.apache.http.Header getContentType() { return wrappedEntity.getContentType(); }
  public org.apache.http.Header getContentEncoding() { return wrappedEntity.getContentEncoding(); }
  public java.io.InputStream getContent() throws java.io.IOException { return wrappedEntity.getContent(); }
  public void writeTo(java.io.OutputStream out) throws java.io.IOException { wrappedEntity.writeTo(out); }
  public boolean isStreaming() { return wrappedEntity.isStreaming(); }
  public void consumeContent() throws java.io.IOException { wrappedEntity.consumeContent(); }
}
