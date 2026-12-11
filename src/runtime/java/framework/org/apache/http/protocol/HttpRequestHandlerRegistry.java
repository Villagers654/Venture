package org.apache.http.protocol;

import java.util.LinkedHashMap;
import java.util.Map;

/** HttpCore's handler registry: patterns are "*", "prefix*", "*suffix" or exact; the
 * longest matching pattern wins, and the query string is ignored. */
public class HttpRequestHandlerRegistry implements HttpRequestHandlerResolver {
  private final Map<String, HttpRequestHandler> handlers = new LinkedHashMap<>();
  public synchronized void register(String pattern, HttpRequestHandler handler) {
    if (pattern == null) throw new IllegalArgumentException("URI request pattern may not be null");
    if (handler == null) throw new IllegalArgumentException("HTTP request handler may not be null");
    handlers.put(pattern, handler);
  }
  public synchronized void unregister(String pattern) { if (pattern != null) handlers.remove(pattern); }
  public synchronized void setHandlers(Map<String, ? extends HttpRequestHandler> map) {
    if (map == null) throw new IllegalArgumentException("Map of handlers may not be null");
    handlers.clear();
    handlers.putAll(map);
  }
  public synchronized HttpRequestHandler lookup(String requestURI) {
    if (requestURI == null) throw new IllegalArgumentException("Request URI may not be null");
    int query = requestURI.indexOf('?');
    if (query != -1) requestURI = requestURI.substring(0, query);
    HttpRequestHandler exact = handlers.get(requestURI);
    if (exact != null) return exact;
    String best = null;
    for (String pattern : handlers.keySet())
      if (matchUriRequestPattern(pattern, requestURI) && (best == null || best.length() < pattern.length()
          || (best.length() == pattern.length() && pattern.endsWith("*")))) best = pattern;
    return best == null ? null : handlers.get(best);
  }
  protected boolean matchUriRequestPattern(String pattern, String requestUri) {
    if (pattern.equals("*")) return true;
    return (pattern.endsWith("*") && requestUri.startsWith(pattern.substring(0, pattern.length() - 1)))
        || (pattern.startsWith("*") && requestUri.endsWith(pattern.substring(1)));
  }
}
