package org.apache.http.entity;
public class ByteArrayEntity extends AbstractHttpEntity implements Cloneable {
  protected final byte[] content;
  public ByteArrayEntity(byte[] bytes) {
    if (bytes == null) throw new IllegalArgumentException("Source byte array may not be null");
    content = bytes;
  }
  public boolean isRepeatable() { return true; }
  public long getContentLength() { return content.length; }
  public java.io.InputStream getContent() { return new java.io.ByteArrayInputStream(content); }
  public void writeTo(java.io.OutputStream out) throws java.io.IOException {
    out.write(content);
    out.flush();
  }
  public boolean isStreaming() { return false; }
  @Override public Object clone() throws CloneNotSupportedException { return super.clone(); }
}
