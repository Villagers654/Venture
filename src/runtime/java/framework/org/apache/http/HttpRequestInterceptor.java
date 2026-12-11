package org.apache.http;
public interface HttpRequestInterceptor {
  void process(HttpRequest request, org.apache.http.protocol.HttpContext context) throws HttpException, java.io.IOException;
}
