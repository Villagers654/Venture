package org.apache.http.entity;
public class BasicHttpEntity extends AbstractHttpEntity {
  private java.io.InputStream content;
  private long length = -1;
  public BasicHttpEntity() {}
  public long getContentLength() { return length; }
  public java.io.InputStream getContent() {
    if (content == null) throw new IllegalStateException("Content has not been provided");
    return content;
  }
  public boolean isRepeatable() { return false; }
  public void setContentLength(long len) { length = len; }
  public void setContent(java.io.InputStream in) { content = in; }
  public void writeTo(java.io.OutputStream out) throws java.io.IOException {
    try (java.io.InputStream in = getContent()) {
      in.transferTo(out);
    }
  }
  public boolean isStreaming() { return content != null; }
  @Override public void consumeContent() throws java.io.IOException {
    if (content != null) content.close();
  }
}
