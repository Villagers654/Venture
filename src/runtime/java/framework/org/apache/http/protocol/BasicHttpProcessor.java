package org.apache.http.protocol;

import java.util.ArrayList;
import java.util.List;
import org.apache.http.HttpException;
import org.apache.http.HttpRequest;
import org.apache.http.HttpRequestInterceptor;
import org.apache.http.HttpResponse;
import org.apache.http.HttpResponseInterceptor;

public final class BasicHttpProcessor implements HttpProcessor, Cloneable {
  private final List<HttpRequestInterceptor> requests = new ArrayList<>();
  private final List<HttpResponseInterceptor> responses = new ArrayList<>();
  public void addRequestInterceptor(HttpRequestInterceptor i) { if (i != null) requests.add(i); }
  public void addRequestInterceptor(HttpRequestInterceptor i, int index) { if (i != null) requests.add(index, i); }
  public void addResponseInterceptor(HttpResponseInterceptor i) { if (i != null) responses.add(i); }
  public void addResponseInterceptor(HttpResponseInterceptor i, int index) { if (i != null) responses.add(index, i); }
  public final void addInterceptor(HttpRequestInterceptor i) { addRequestInterceptor(i); }
  public final void addInterceptor(HttpRequestInterceptor i, int index) { addRequestInterceptor(i, index); }
  public final void addInterceptor(HttpResponseInterceptor i) { addResponseInterceptor(i); }
  public final void addInterceptor(HttpResponseInterceptor i, int index) { addResponseInterceptor(i, index); }
  public int getRequestInterceptorCount() { return requests.size(); }
  public HttpRequestInterceptor getRequestInterceptor(int index) { return index < 0 || index >= requests.size() ? null : requests.get(index); }
  public int getResponseInterceptorCount() { return responses.size(); }
  public HttpResponseInterceptor getResponseInterceptor(int index) { return index < 0 || index >= responses.size() ? null : responses.get(index); }
  public void clearRequestInterceptors() { requests.clear(); }
  public void clearResponseInterceptors() { responses.clear(); }
  public void clearInterceptors() { requests.clear(); responses.clear(); }
  public void process(HttpRequest request, HttpContext context) throws java.io.IOException, HttpException {
    for (HttpRequestInterceptor i : requests) i.process(request, context);
  }
  public void process(HttpResponse response, HttpContext context) throws java.io.IOException, HttpException {
    for (HttpResponseInterceptor i : responses) i.process(response, context);
  }
  public BasicHttpProcessor copy() {
    BasicHttpProcessor copy = new BasicHttpProcessor();
    copy.requests.addAll(requests);
    copy.responses.addAll(responses);
    return copy;
  }
  @Override public Object clone() { return copy(); }
}
