package org.apache.http;
/** A message header (Android's legacy Apache HttpClient, org.apache.http.legacy). */
public interface Header {
  String getName();
  String getValue();
}
