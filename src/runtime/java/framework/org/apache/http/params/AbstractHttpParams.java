package org.apache.http.params;
public abstract class AbstractHttpParams implements HttpParams {
  protected AbstractHttpParams() {}
  public long getLongParameter(String name, long fallback) {
    return getParameter(name) instanceof Number n ? n.longValue() : fallback;
  }
  public HttpParams setLongParameter(String name, long value) { return setParameter(name, value); }
  public int getIntParameter(String name, int fallback) {
    return getParameter(name) instanceof Number n ? n.intValue() : fallback;
  }
  public HttpParams setIntParameter(String name, int value) { return setParameter(name, value); }
  public double getDoubleParameter(String name, double fallback) {
    return getParameter(name) instanceof Number n ? n.doubleValue() : fallback;
  }
  public HttpParams setDoubleParameter(String name, double value) { return setParameter(name, value); }
  public boolean getBooleanParameter(String name, boolean fallback) {
    return getParameter(name) instanceof Boolean b ? b : fallback;
  }
  public HttpParams setBooleanParameter(String name, boolean value) { return setParameter(name, value); }
  public boolean isParameterTrue(String name) { return getBooleanParameter(name, false); }
  public boolean isParameterFalse(String name) { return !getBooleanParameter(name, true); }
}
