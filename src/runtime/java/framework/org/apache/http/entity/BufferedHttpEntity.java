package org.apache.http.entity;
import org.apache.http.HttpEntity;
public class BufferedHttpEntity extends HttpEntityWrapper {
  private final byte[] buffer;
  public BufferedHttpEntity(HttpEntity entity) throws java.io.IOException {
    super(entity);
    if (!entity.isRepeatable() || entity.getContentLength() < 0) {
      java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
      entity.writeTo(out);
      buffer = out.toByteArray();
    } else {
      buffer = null;
    }
  }
  @Override public long getContentLength() { return buffer != null ? buffer.length : wrappedEntity.getContentLength(); }
  @Override public java.io.InputStream getContent() throws java.io.IOException {
    return buffer != null ? new java.io.ByteArrayInputStream(buffer) : wrappedEntity.getContent();
  }
  @Override public boolean isChunked() { return buffer == null && wrappedEntity.isChunked(); }
  @Override public boolean isRepeatable() { return true; }
  @Override public void writeTo(java.io.OutputStream out) throws java.io.IOException {
    if (buffer != null) out.write(buffer);
    else wrappedEntity.writeTo(out);
  }
  @Override public boolean isStreaming() { return buffer == null && wrappedEntity.isStreaming(); }
}
