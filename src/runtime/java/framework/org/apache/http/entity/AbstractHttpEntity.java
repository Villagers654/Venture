package org.apache.http.entity;
import org.apache.http.Header;
import org.apache.http.message.BasicHeader;
public abstract class AbstractHttpEntity implements org.apache.http.HttpEntity {
  protected Header contentType, contentEncoding;
  protected boolean chunked;
  protected AbstractHttpEntity() {}
  public Header getContentType() { return contentType; }
  public Header getContentEncoding() { return contentEncoding; }
  public boolean isChunked() { return chunked; }
  public void setContentType(Header header) { contentType = header; }
  public void setContentType(String type) { contentType = type == null ? null : new BasicHeader("Content-Type", type); }
  public void setContentEncoding(Header header) { contentEncoding = header; }
  public void setContentEncoding(String encoding) {
    contentEncoding = encoding == null ? null : new BasicHeader("Content-Encoding", encoding);
  }
  public void setChunked(boolean value) { chunked = value; }
  public void consumeContent() throws java.io.IOException {
    if (isStreaming()) {
      java.io.InputStream in = getContent();
      if (in != null) in.close();
    }
  }
}
