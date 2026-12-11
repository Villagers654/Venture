package org.apache.http.protocol;
public interface HttpRequestHandler {
  void handle(org.apache.http.HttpRequest request, org.apache.http.HttpResponse response, HttpContext context)
      throws org.apache.http.HttpException, java.io.IOException;
}
