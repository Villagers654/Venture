package org.apache.http.message;
import org.apache.http.ProtocolVersion;
import org.apache.http.RequestLine;
public class BasicHttpRequest extends AbstractHttpMessage implements org.apache.http.HttpRequest {
  private final RequestLine line;
  public BasicHttpRequest(String method, String uri) { this(new BasicRequestLine(method, uri, org.apache.http.HttpVersion.HTTP_1_1)); }
  public BasicHttpRequest(String method, String uri, ProtocolVersion version) { this(new BasicRequestLine(method, uri, version)); }
  public BasicHttpRequest(RequestLine line) {
    if (line == null) throw new IllegalArgumentException("Request line may not be null");
    this.line = line;
  }
  public ProtocolVersion getProtocolVersion() { return line.getProtocolVersion(); }
  public RequestLine getRequestLine() { return line; }
}
