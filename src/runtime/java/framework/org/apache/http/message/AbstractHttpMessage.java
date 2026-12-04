package org.apache.http.message;
import org.apache.http.Header;
import org.apache.http.params.BasicHttpParams;
import org.apache.http.params.HttpParams;
import java.util.ArrayList;
import java.util.List;
public abstract class AbstractHttpMessage implements org.apache.http.HttpMessage {
  private final List<Header> headers = new ArrayList<>();
  protected HttpParams params;
  protected AbstractHttpMessage(HttpParams params) { this.params = params; }
  protected AbstractHttpMessage() { this(null); }
  public synchronized boolean containsHeader(String name) { return getFirstHeader(name) != null; }
  public synchronized Header[] getHeaders(String name) {
    return headers.stream().filter(h -> h.getName().equalsIgnoreCase(name)).toArray(Header[]::new);
  }
  public synchronized Header getFirstHeader(String name) {
    for (Header h : headers) if (h.getName().equalsIgnoreCase(name)) return h;
    return null;
  }
  public synchronized Header getLastHeader(String name) {
    for (int i = headers.size() - 1; i >= 0; --i)
      if (headers.get(i).getName().equalsIgnoreCase(name)) return headers.get(i);
    return null;
  }
  public synchronized Header[] getAllHeaders() { return headers.toArray(new Header[0]); }
  public synchronized void addHeader(Header header) { if (header != null) headers.add(header); }
  public void addHeader(String name, String value) { addHeader(new BasicHeader(name, value)); }
  public synchronized void setHeader(Header header) {
    if (header == null) return;
    for (int i = 0; i < headers.size(); ++i)
      if (headers.get(i).getName().equalsIgnoreCase(header.getName())) {
        headers.set(i, header);
        return;
      }
    headers.add(header);
  }
  public void setHeader(String name, String value) { setHeader(new BasicHeader(name, value)); }
  public synchronized void setHeaders(Header[] given) {
    headers.clear();
    if (given != null) for (Header h : given) addHeader(h);
  }
  public synchronized void removeHeader(Header header) { headers.remove(header); }
  public synchronized void removeHeaders(String name) { headers.removeIf(h -> h.getName().equalsIgnoreCase(name)); }
  public synchronized HttpParams getParams() {
    if (params == null) params = new BasicHttpParams();
    return params;
  }
  public synchronized void setParams(HttpParams params) { this.params = params; }
}
