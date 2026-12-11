package org.apache.http;
public interface HttpServerConnection extends HttpConnection {
  HttpRequest receiveRequestHeader() throws HttpException, java.io.IOException;
  void receiveRequestEntity(HttpEntityEnclosingRequest request) throws HttpException, java.io.IOException;
  void sendResponseHeader(HttpResponse response) throws HttpException, java.io.IOException;
  void sendResponseEntity(HttpResponse response) throws HttpException, java.io.IOException;
  void flush() throws java.io.IOException;
}
