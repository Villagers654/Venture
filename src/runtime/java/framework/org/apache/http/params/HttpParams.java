package org.apache.http.params;
public interface HttpParams {
  Object getParameter(String name);
  HttpParams setParameter(String name, Object value);
  HttpParams copy();
  boolean removeParameter(String name);
  long getLongParameter(String name, long fallback);
  HttpParams setLongParameter(String name, long value);
  int getIntParameter(String name, int fallback);
  HttpParams setIntParameter(String name, int value);
  double getDoubleParameter(String name, double fallback);
  HttpParams setDoubleParameter(String name, double value);
  boolean getBooleanParameter(String name, boolean fallback);
  HttpParams setBooleanParameter(String name, boolean value);
  boolean isParameterTrue(String name);
  boolean isParameterFalse(String name);
}
