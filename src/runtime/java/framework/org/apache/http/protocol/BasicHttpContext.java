package org.apache.http.protocol;
public class BasicHttpContext implements HttpContext {
  private final HttpContext parent;
  private final java.util.Map<String, Object> map = new java.util.concurrent.ConcurrentHashMap<>();
  public BasicHttpContext() { this(null); }
  public BasicHttpContext(HttpContext parent) { this.parent = parent; }
  public Object getAttribute(String id) {
    Object value = id == null ? null : map.get(id);
    return value == null && parent != null ? parent.getAttribute(id) : value;
  }
  public void setAttribute(String id, Object value) {
    if (id == null) return;
    if (value == null) map.remove(id);
    else map.put(id, value);
  }
  public Object removeAttribute(String id) { return id == null ? null : map.remove(id); }
}
