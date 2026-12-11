package org.apache.http.client;
public interface ResponseHandler<T> {
  T handleResponse(org.apache.http.HttpResponse response) throws ClientProtocolException, java.io.IOException;
}
