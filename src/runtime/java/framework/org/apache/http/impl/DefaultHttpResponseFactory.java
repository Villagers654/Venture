package org.apache.http.impl;

import org.apache.http.HttpResponse;
import org.apache.http.ProtocolVersion;
import org.apache.http.StatusLine;
import org.apache.http.message.BasicHttpResponse;
import org.apache.http.message.BasicStatusLine;
import org.apache.http.protocol.HttpContext;

public class DefaultHttpResponseFactory implements org.apache.http.HttpResponseFactory {
  public HttpResponse newHttpResponse(ProtocolVersion version, int status, HttpContext context) {
    if (version == null) throw new IllegalArgumentException("HTTP version may not be null");
    return new BasicHttpResponse(new BasicStatusLine(version, status, reason(status)));
  }
  public HttpResponse newHttpResponse(StatusLine line, HttpContext context) {
    if (line == null) throw new IllegalArgumentException("Status line may not be null");
    return new BasicHttpResponse(line);
  }
  static String reason(int status) {
    return switch (status) {
      case 100 -> "Continue"; case 200 -> "OK"; case 201 -> "Created"; case 202 -> "Accepted";
      case 204 -> "No Content"; case 205 -> "Reset Content"; case 206 -> "Partial Content";
      case 301 -> "Moved Permanently"; case 302 -> "Moved Temporarily"; case 303 -> "See Other";
      case 304 -> "Not Modified"; case 307 -> "Temporary Redirect"; case 400 -> "Bad Request";
      case 401 -> "Unauthorized"; case 403 -> "Forbidden"; case 404 -> "Not Found";
      case 405 -> "Method Not Allowed"; case 408 -> "Request Timeout"; case 409 -> "Conflict";
      case 416 -> "Requested Range Not Satisfiable"; case 417 -> "Expectation Failed";
      case 500 -> "Internal Server Error"; case 501 -> "Not Implemented"; case 502 -> "Bad Gateway";
      case 503 -> "Service Unavailable"; case 504 -> "Gateway Timeout"; case 505 -> "HTTP Version Not Supported";
      default -> null;
    };
  }
}
