package org.apache.http;
public interface HttpResponseFactory {
  HttpResponse newHttpResponse(ProtocolVersion version, int status, org.apache.http.protocol.HttpContext context);
  HttpResponse newHttpResponse(StatusLine line, org.apache.http.protocol.HttpContext context);
}
