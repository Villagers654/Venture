package org.apache.http;
public interface ConnectionReuseStrategy {
  boolean keepAlive(HttpResponse response, org.apache.http.protocol.HttpContext context);
}
