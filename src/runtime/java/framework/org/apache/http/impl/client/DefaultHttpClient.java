package org.apache.http.impl.client;
import org.apache.http.conn.ClientConnectionManager;
import org.apache.http.params.BasicHttpParams;
import org.apache.http.params.HttpParams;
public class DefaultHttpClient extends AbstractHttpClient {
  public DefaultHttpClient(ClientConnectionManager manager, HttpParams params) { super(manager, params); }
  public DefaultHttpClient(HttpParams params) { super(null, params); }
  public DefaultHttpClient() { super(null, new BasicHttpParams()); }
}
