package org.apache.http.params;
public final class BasicHttpParams extends AbstractHttpParams implements java.io.Serializable, Cloneable {
  private final java.util.Map<String, Object> values = new java.util.concurrent.ConcurrentHashMap<>();
  public BasicHttpParams() {}
  public Object getParameter(String name) { return name == null ? null : values.get(name); }
  public HttpParams setParameter(String name, Object value) {
    if (name != null) {
      if (value == null) values.remove(name);
      else values.put(name, value);
    }
    return this;
  }
  public boolean removeParameter(String name) { return name != null && values.remove(name) != null; }
  public boolean isParameterSet(String name) { return getParameter(name) != null; }
  public boolean isParameterSetLocally(String name) { return getParameter(name) != null; }
  public void clear() { values.clear(); }
  public void setParameters(String[] names, Object value) { for (String n : names) setParameter(n, value); }
  public HttpParams copy() {
    BasicHttpParams out = new BasicHttpParams();
    out.values.putAll(values);
    return out;
  }
  @Override public Object clone() { return copy(); }
}
