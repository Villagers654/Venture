package org.apache.http.entity;
public class InputStreamEntity extends AbstractHttpEntity {
  private final java.io.InputStream content;
  private final long length;
  private boolean consumed;
  public InputStreamEntity(java.io.InputStream in, long length) {
    if (in == null) throw new IllegalArgumentException("Source input stream may not be null");
    content = in;
    this.length = length;
  }
  public boolean isRepeatable() { return false; }
  public long getContentLength() { return length; }
  public java.io.InputStream getContent() { return content; }
  public void writeTo(java.io.OutputStream out) throws java.io.IOException {
    byte[] buffer = new byte[4096];
    long left = length;
    while (left != 0) {
      int n = content.read(buffer, 0, left < 0 ? buffer.length : (int) Math.min(buffer.length, left));
      if (n == -1) break;
      out.write(buffer, 0, n);
      if (left > 0) left -= n;
    }
    consumed = true;
  }
  public boolean isStreaming() { return !consumed; }
  @Override public void consumeContent() throws java.io.IOException {
    consumed = true;
    content.close();
  }
}
