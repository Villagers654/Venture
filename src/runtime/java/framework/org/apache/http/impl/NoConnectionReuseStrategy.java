package org.apache.http.impl;
public class NoConnectionReuseStrategy implements org.apache.http.ConnectionReuseStrategy {
  public boolean keepAlive(org.apache.http.HttpResponse response, org.apache.http.protocol.HttpContext context) {
    if (response == null) throw new IllegalArgumentException("HTTP response may not be null");
    return false;
  }
}
