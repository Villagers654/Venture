package org.apache.http.protocol;

import org.apache.http.HttpEntity;
import org.apache.http.HttpResponse;
import org.apache.http.HttpStatus;
import org.apache.http.HttpVersion;
import org.apache.http.ProtocolException;

/** Sets the response's framing and content headers from its entity, as HttpCore 4.0. */
public class ResponseContent implements org.apache.http.HttpResponseInterceptor {
  public void process(HttpResponse response, HttpContext context) throws org.apache.http.HttpException, java.io.IOException {
    if (response == null) throw new IllegalArgumentException("HTTP response may not be null");
    if (response.containsHeader(HTTP.TRANSFER_ENCODING)) throw new ProtocolException("Transfer-encoding header already present");
    if (response.containsHeader(HTTP.CONTENT_LEN)) throw new ProtocolException("Content-Length header already present");
    HttpEntity entity = response.getEntity();
    if (entity != null) {
      long length = entity.getContentLength();
      if (entity.isChunked() && !response.getStatusLine().getProtocolVersion().lessEquals(HttpVersion.HTTP_1_0))
        response.addHeader(HTTP.TRANSFER_ENCODING, HTTP.CHUNK_CODING);
      else if (length >= 0) response.addHeader(HTTP.CONTENT_LEN, Long.toString(length));
      if (entity.getContentType() != null && !response.containsHeader(HTTP.CONTENT_TYPE)) response.addHeader(entity.getContentType());
      if (entity.getContentEncoding() != null && !response.containsHeader(HTTP.CONTENT_ENCODING)) response.addHeader(entity.getContentEncoding());
    } else {
      int status = response.getStatusLine().getStatusCode();
      if (status != HttpStatus.SC_NO_CONTENT && status != HttpStatus.SC_NOT_MODIFIED && status != HttpStatus.SC_RESET_CONTENT)
        response.addHeader(HTTP.CONTENT_LEN, "0");
    }
  }
}
