package org.apache.http.client;
import org.apache.http.HttpHost;
import org.apache.http.HttpRequest;
import org.apache.http.HttpResponse;
import org.apache.http.client.methods.HttpUriRequest;
import org.apache.http.protocol.HttpContext;
import java.io.IOException;
public interface HttpClient {
  org.apache.http.params.HttpParams getParams();
  org.apache.http.conn.ClientConnectionManager getConnectionManager();
  HttpResponse execute(HttpUriRequest request) throws IOException, ClientProtocolException;
  HttpResponse execute(HttpUriRequest request, HttpContext context) throws IOException, ClientProtocolException;
  HttpResponse execute(HttpHost target, HttpRequest request) throws IOException, ClientProtocolException;
  HttpResponse execute(HttpHost target, HttpRequest request, HttpContext context) throws IOException, ClientProtocolException;
  <T> T execute(HttpUriRequest request, ResponseHandler<? extends T> handler) throws IOException, ClientProtocolException;
  <T> T execute(HttpUriRequest request, ResponseHandler<? extends T> handler, HttpContext context)
      throws IOException, ClientProtocolException;
  <T> T execute(HttpHost target, HttpRequest request, ResponseHandler<? extends T> handler)
      throws IOException, ClientProtocolException;
  <T> T execute(HttpHost target, HttpRequest request, ResponseHandler<? extends T> handler, HttpContext context)
      throws IOException, ClientProtocolException;
}
