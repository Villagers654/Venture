package org.apache.http.client.entity;
import org.apache.http.NameValuePair;
public class UrlEncodedFormEntity extends org.apache.http.entity.StringEntity {
  public UrlEncodedFormEntity(java.util.List<? extends NameValuePair> parameters, String encoding)
      throws java.io.UnsupportedEncodingException {
    super(org.apache.http.client.utils.URLEncodedUtils.format(parameters, encoding == null ? "ISO-8859-1" : encoding), encoding);
    setContentType("application/x-www-form-urlencoded");
  }
  public UrlEncodedFormEntity(java.util.List<? extends NameValuePair> parameters) throws java.io.UnsupportedEncodingException {
    this(parameters, null);
  }
}
