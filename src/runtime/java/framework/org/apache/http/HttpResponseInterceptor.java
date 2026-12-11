package org.apache.http;
public interface HttpResponseInterceptor {
  void process(HttpResponse response, org.apache.http.protocol.HttpContext context) throws HttpException, java.io.IOException;
}
