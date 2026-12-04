package org.apache.http.entity;
public class StringEntity extends AbstractHttpEntity implements Cloneable {
  protected final byte[] content;
  public StringEntity(String s, String charset) throws java.io.UnsupportedEncodingException {
    if (s == null) throw new IllegalArgumentException("Source string may not be null");
    String cs = charset == null ? "ISO-8859-1" : charset;
    content = s.getBytes(cs);
    setContentType("text/plain; charset=" + cs);
  }
  public StringEntity(String s) throws java.io.UnsupportedEncodingException { this(s, null); }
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
