package org.apache.http.protocol;

import java.io.IOException;
import org.apache.http.ConnectionReuseStrategy;
import org.apache.http.HttpEntityEnclosingRequest;
import org.apache.http.HttpException;
import org.apache.http.HttpRequest;
import org.apache.http.HttpResponse;
import org.apache.http.HttpResponseFactory;
import org.apache.http.HttpServerConnection;
import org.apache.http.HttpStatus;
import org.apache.http.HttpVersion;
import org.apache.http.MethodNotSupportedException;
import org.apache.http.ProtocolException;
import org.apache.http.ProtocolVersion;
import org.apache.http.UnsupportedHttpVersionException;
import org.apache.http.entity.ByteArrayEntity;
import org.apache.http.params.HttpParams;

/** HttpCore 4.0's server request loop step: one request in, its handler, one response out. */
public class HttpService {
  private HttpParams params;
  private HttpProcessor processor;
  private HttpRequestHandlerResolver handlerResolver;
  private ConnectionReuseStrategy connStrategy;
  private HttpResponseFactory responseFactory;

  public HttpService(HttpProcessor proc, ConnectionReuseStrategy connStrategy, HttpResponseFactory responseFactory) {
    setHttpProcessor(proc);
    setConnReuseStrategy(connStrategy);
    setResponseFactory(responseFactory);
  }
  public void setHttpProcessor(HttpProcessor processor) {
    if (processor == null) throw new IllegalArgumentException("HTTP processor may not be null");
    this.processor = processor;
  }
  public void setConnReuseStrategy(ConnectionReuseStrategy connStrategy) {
    if (connStrategy == null) throw new IllegalArgumentException("Connection reuse strategy may not be null");
    this.connStrategy = connStrategy;
  }
  public void setResponseFactory(HttpResponseFactory responseFactory) {
    if (responseFactory == null) throw new IllegalArgumentException("Response factory may not be null");
    this.responseFactory = responseFactory;
  }
  public void setHandlerResolver(HttpRequestHandlerResolver handlerResolver) { this.handlerResolver = handlerResolver; }
  public HttpParams getParams() { return params; }
  public void setParams(HttpParams params) { this.params = params; }

  public void handleRequest(HttpServerConnection conn, HttpContext context) throws IOException, HttpException {
    context.setAttribute(ExecutionContext.HTTP_CONNECTION, conn);
    HttpResponse response = null;
    try {
      HttpRequest request = conn.receiveRequestHeader();
      if (params != null) request.setParams(params);
      ProtocolVersion version = request.getRequestLine().getProtocolVersion();
      if (!version.lessEquals(HttpVersion.HTTP_1_1)) version = HttpVersion.HTTP_1_1;
      if (request instanceof HttpEntityEnclosingRequest enclosing) {
        if (enclosing.expectContinue()) {
          response = responseFactory.newHttpResponse(version, HttpStatus.SC_CONTINUE, context);
          if (response.getStatusLine().getStatusCode() < 200) {
            conn.sendResponseHeader(response);
            conn.flush();
            response = null;
            conn.receiveRequestEntity(enclosing);
          }
        } else conn.receiveRequestEntity(enclosing);
      }
      if (response == null) {
        response = responseFactory.newHttpResponse(version, HttpStatus.SC_OK, context);
        if (params != null) response.setParams(params);
        context.setAttribute(ExecutionContext.HTTP_REQUEST, request);
        context.setAttribute(ExecutionContext.HTTP_RESPONSE, response);
        processor.process(request, context);
        doService(request, response, context);
      }
      if (request instanceof HttpEntityEnclosingRequest enclosing && enclosing.getEntity() != null)
        enclosing.getEntity().consumeContent();
      if (!canResponseHaveBody(request, response)) response.setEntity(null);
    } catch (HttpException ex) {
      response = responseFactory.newHttpResponse(HttpVersion.HTTP_1_0, HttpStatus.SC_INTERNAL_SERVER_ERROR, context);
      if (params != null) response.setParams(params);
      handleException(ex, response);
    }
    processor.process(response, context);
    conn.sendResponseHeader(response);
    conn.sendResponseEntity(response);
    conn.flush();
    if (!connStrategy.keepAlive(response, context)) conn.close();
  }

  private static boolean canResponseHaveBody(HttpRequest request, HttpResponse response) {
    if ("HEAD".equalsIgnoreCase(request.getRequestLine().getMethod())) return false;
    int status = response.getStatusLine().getStatusCode();
    return status >= HttpStatus.SC_OK && status != HttpStatus.SC_NO_CONTENT
        && status != HttpStatus.SC_NOT_MODIFIED && status != HttpStatus.SC_RESET_CONTENT;
  }

  protected void handleException(HttpException ex, HttpResponse response) {
    if (ex instanceof MethodNotSupportedException) response.setStatusCode(HttpStatus.SC_NOT_IMPLEMENTED);
    else if (ex instanceof UnsupportedHttpVersionException) response.setStatusCode(HttpStatus.SC_HTTP_VERSION_NOT_SUPPORTED);
    else if (ex instanceof ProtocolException) response.setStatusCode(HttpStatus.SC_BAD_REQUEST);
    else response.setStatusCode(HttpStatus.SC_INTERNAL_SERVER_ERROR);
    String message = ex.getMessage() == null ? ex.toString() : ex.getMessage();
    ByteArrayEntity entity = new ByteArrayEntity(message.getBytes(java.nio.charset.StandardCharsets.US_ASCII));
    entity.setContentType("text/plain; charset=US-ASCII");
    response.setEntity(entity);
  }

  protected void doService(HttpRequest request, HttpResponse response, HttpContext context) throws HttpException, IOException {
    HttpRequestHandler handler = handlerResolver == null ? null : handlerResolver.lookup(request.getRequestLine().getUri());
    if (handler != null) handler.handle(request, response, context);
    else response.setStatusCode(HttpStatus.SC_NOT_IMPLEMENTED);
  }
}
