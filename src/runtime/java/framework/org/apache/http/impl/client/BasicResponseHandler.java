package org.apache.http.impl.client;
import org.apache.http.HttpEntity;
import org.apache.http.HttpResponse;
import org.apache.http.StatusLine;
import org.apache.http.client.HttpResponseException;
public class BasicResponseHandler implements org.apache.http.client.ResponseHandler<String> {
  public BasicResponseHandler() {}
  public String handleResponse(HttpResponse response) throws java.io.IOException {
    StatusLine status = response.getStatusLine();
    if (status.getStatusCode() >= 300) throw new HttpResponseException(status.getStatusCode(), status.getReasonPhrase());
    HttpEntity entity = response.getEntity();
    return entity == null ? null : org.apache.http.util.EntityUtils.toString(entity);
  }
}
