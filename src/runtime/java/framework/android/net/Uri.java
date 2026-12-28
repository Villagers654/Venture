package android.net;
public final class Uri implements android.os.Parcelable, Comparable<Uri>,
    com.venture.runtime.ContentChanges.EncodedUri {
  public static final Uri EMPTY = parse("");
  private final String text;
  // AOSP Builder returns HierarchicalUri/OpaqueUri: their components cannot be
  // recovered by reparsing (e.g. a hierarchical "mailto:?subject=x").
  private record Parts(String scheme, String authority, String path, String query, String fragment, String opaque) {}
  private final Parts parts;
  // Parsed URIs can reuse these immutable slices, just as built URIs reuse
  // Parts. Concurrent readers can safely recompute the same String (JLS 17.5).
  private String encodedPath, encodedQuery;
  // Many URIs only get compared or passed on. Allocate the less common
  // caches on demand so these addresses stay as small as a plain URI.
  private static final class Details {
    String encodedAuthority, authority;
    volatile java.util.List<String> segments;
  }
  private Details details;
  private Details details() {
    Details value = details;
    if (value == null) details = value = new Details();
    return value;
  }
  private Uri(String s) {
    this(s, null);
  }
  private Uri(String s, Parts parts) {
    text = s; this.parts = parts;
  }
  public static Uri parse(String s) {
    return new Uri(java.util.Objects.requireNonNull(s));
  }
  public static Uri fromFile(java.io.File f) {
    return new Builder().scheme("file").authority("").path(f.getAbsolutePath()).build();
  }
  public String toString() {
    return text;
  }
  public String getScheme() {
    if (parts != null) return parts.scheme;
    int colon = text.indexOf(':');
    return colon < 0 ? null : text.substring(0, colon);
  }
  // AOSP 12L Uri.StringUri parses separators without RFC syntax validation.
  // Encoded accessors preserve even spaces, malformed '%' escapes and braces.
  private int start() { return parts == null ? text.indexOf(':') + 1 : parts.scheme == null ? 0 : parts.scheme.length() + 1; }
  private int fragmentStart() { return text.indexOf('#', Math.max(0, start() - 1)); }
  private int authorityEnd(int from) {
    for (int i = from; i < text.length(); i++) {
      switch (text.charAt(i)) {
        case '/', '\\', '?', '#': return i;
      }
    }
    return text.length();
  }
  public boolean isRelative() { return start() == 0; }
  public boolean isAbsolute() { return !isRelative(); }
  public boolean isHierarchical() {
    if (parts != null) return parts.opaque == null;
    int from = start();
    return from == 0 || from < text.length() && text.charAt(from) == '/';
  }
  public boolean isOpaque() { return !isHierarchical(); }
  public String getEncodedSchemeSpecificPart() {
    if (parts != null) return parts.opaque != null ? parts.opaque
        : text.substring(start(), text.length() - (parts.fragment == null || parts.fragment.isEmpty() ? 0 : parts.fragment.length() + 1));
    int end = fragmentStart();
    return text.substring(start(), end < 0 ? text.length() : end);
  }
  public String getSchemeSpecificPart() { return decode(getEncodedSchemeSpecificPart()); }
  public String getEncodedAuthority() {
    if (parts != null) return isOpaque() ? null : parts.authority;
    Details d = details();
    String cached = d.encodedAuthority;
    if (cached != null) return cached;
    int start = start();
    if (!text.startsWith("//", start)) return null;
    return d.encodedAuthority = text.substring(start + 2, authorityEnd(start + 2));
  }
  public String getAuthority() {
    Details d = details();
    String cached = d.authority;
    if (cached != null) return cached;
    return d.authority = decode(getEncodedAuthority());
  }
  private static int portSeparator(String authority) {
    if (authority != null) for (int i = authority.length() - 1; i >= 0; i--) {
      char c = authority.charAt(i);
      if (c == ':') return i;
      if (c < '0' || c > '9') return -1;
    }
    return -1;
  }
  public String getHost() {
    String authority = getEncodedAuthority();
    if (authority == null) return null;
    int port = portSeparator(authority);
    return decode(authority.substring(authority.lastIndexOf('@') + 1, port < 0 ? authority.length() : port));
  }
  public int getPort() {
    String authority = getEncodedAuthority();
    int port = portSeparator(authority);
    if (port < 0) return -1;
    try { return Integer.parseInt(decode(authority.substring(port + 1))); }
    catch (NumberFormatException invalid) { return -1; }
  }
  public String getEncodedUserInfo() {
    String authority = getEncodedAuthority();
    int split = authority == null ? -1 : authority.lastIndexOf('@');
    return split < 0 ? null : authority.substring(0, split);
  }
  public String getUserInfo() { return decode(getEncodedUserInfo()); }
  public String getEncodedPath() {
    if (parts != null) return parts.opaque == null ? parts.path : null;
    String cached = encodedPath;
    if (cached != null) return cached;
    if (isOpaque()) return null;
    int from = start();
    if (text.startsWith("//", from)) from = authorityEnd(from + 2);
    int end = text.indexOf('?', from);
    if (end == -1) end = text.length();
    int fragment = text.indexOf('#', from, end);
    return encodedPath = text.substring(from, fragment == -1 ? end : fragment);
  }
  public String getPath() { return decode(getEncodedPath()); }
  public String getEncodedQuery() {
    if (parts != null) return isOpaque() ? null : parts.query;
    String cached = encodedQuery;
    if (cached != null) return cached;
    int from = Math.max(0, start() - 1);
    int query = text.indexOf('?', from);
    if (query < 0) return null;
    int fragment = text.indexOf('#', from);
    if (fragment >= 0 && fragment < query) return null;
    return encodedQuery = text.substring(query + 1, fragment < 0 ? text.length() : fragment);
  }
  public String getQuery() { return decode(getEncodedQuery()); }
  public String getEncodedFragment() {
    if (parts != null) return parts.fragment;
    int i = fragmentStart(); return i < 0 ? null : text.substring(i + 1);
  }
  public String getFragment() { return decode(getEncodedFragment()); }
  public java.util.List<String> getPathSegments() {
    Details d = details;
    var cached = d == null ? null : d.segments;
    if (cached != null) return cached;
    String path = getEncodedPath();
    if (path == null || path.isEmpty()) return java.util.List.of();
    var segments = new java.util.ArrayList<String>(4);
    for (int start = 0; start < path.length();) {
      int end = path.indexOf('/', start);
      if (end == -1) end = path.length();
      if (start < end) segments.add(decode(path.substring(start, end)));
      start = end + 1;
    }
    return details().segments = java.util.Collections.unmodifiableList(segments);
  }
  // Identical text has the same segments when both addresses were parsed
  // (both parts null) or share the very same Builder components.
  @Override public boolean ventureSameEncoded(Uri base) {
    return parts == base.parts && text.equals(base.text);
  }
  // A Builder may include literal separators in its components. Leave those
  // and alternate encodings to the content service's full segment comparison.
  @Override public boolean ventureChildOf(Uri base) {
    return parts == null && base.parts == null && text.length() > base.text.length()
        && text.charAt(base.text.length()) == '/'
        && text.startsWith(base.text);
  }
  public String getLastPathSegment() {
    Details d = details;
    var cached = d == null ? null : d.segments;
    if (cached != null) return cached.isEmpty() ? null : cached.getLast();
    String path = getEncodedPath();
    if (path == null) return null;
    int end = path.length();
    while (end > 0 && path.charAt(end - 1) == '/') --end;
    if (end == 0) return null;
    // Split before decoding so an escaped slash belongs to the segment.
    return decode(path.substring(path.lastIndexOf('/', end - 1) + 1, end));
  }
  @Override public int compareTo(Uri other) { return text.compareTo(other.text); }
  public static Uri fromParts(String scheme, String ssp, String fragment) {
    return new Builder().scheme(java.util.Objects.requireNonNull(scheme))
        .opaquePart(java.util.Objects.requireNonNull(ssp)).fragment(fragment).build();
  }
  public static Uri withAppendedPath(Uri base, String path) { return base.buildUpon().appendEncodedPath(path).build(); }
  public Builder buildUpon() {
    var builder = new Builder().scheme(getScheme()).encodedFragment(getEncodedFragment());
    return isOpaque() ? builder.encodedOpaquePart(getEncodedSchemeSpecificPart())
        : builder.encodedAuthority(getEncodedAuthority()).encodedPath(getEncodedPath()).encodedQuery(getEncodedQuery());
  }
  public java.util.Set<String> getQueryParameterNames() {
    if (isOpaque()) throw new UnsupportedOperationException("This isn't a hierarchical URI.");
    String query = getEncodedQuery();
    if (query == null) return java.util.Set.of();
    var names = new java.util.LinkedHashSet<String>();
    // AOSP includes empty names but ignores a final '&' for this accessor.
    int start = 0;
    do {
      int end = query.indexOf('&', start);
      if (end == -1) end = query.length();
      int equals = query.indexOf('=', start, end);
      names.add(decode(query.substring(start, equals < 0 ? end : equals)));
      start = end + 1;
    } while (start < query.length());
    return java.util.Collections.unmodifiableSet(names);
  }
  public java.util.List<String> getQueryParameters(String key) {
    if (isOpaque()) throw new UnsupportedOperationException("This isn't a hierarchical URI.");
    java.util.Objects.requireNonNull(key);
    String query = getEncodedQuery();
    if (query == null) return java.util.List.of();
    // Android 12L uses form encoding for the plural accessor's key alone.
    String encodedKey = key;
    for (int i = 0; i < key.length(); i++) {
      char c = key.charAt(i);
      if (!alphanumeric(c) && "-_.*".indexOf(c) < 0) {
        encodedKey = java.net.URLEncoder.encode(key, java.nio.charset.StandardCharsets.UTF_8);
        break;
      }
    }
    var values = new java.util.ArrayList<String>();
    findParameter(query, encodedKey, values);
    return java.util.Collections.unmodifiableList(values);
  }
  public String getQueryParameter(String name) {
    if (isOpaque()) throw new UnsupportedOperationException("This isn't a hierarchical URI.");
    java.util.Objects.requireNonNull(name);
    String query = getEncodedQuery();
    if (query == null) return null;
    return findParameter(query, encode(name), null);
  }
  // When no list is supplied, return the first match and treat '+' as space.
  private static String findParameter(String query, String key, java.util.List<String> values) {
    for (int start = 0; ; ) {
      // Skip fields without the initial character. Check the full key only
      // at field boundaries, even for long repeated substrings in values.
      if (!key.isEmpty()) {
        start = query.indexOf(key.charAt(0), start);
        if (start < 0) break;
      }
      int end = query.indexOf('&', start);
      if (end < 0) end = query.length();
      int equals = start + key.length();
      if ((start == 0 || query.charAt(start - 1) == '&') && query.startsWith(key, start)
          && (equals == end || query.charAt(equals) == '=')) {
        String value = equals == end ? "" : query.substring(equals + 1, end);
        if (values == null) return decode(value.replace('+', ' '));
        values.add(decode(value));
      }
      if (end == query.length()) break;
      start = end + 1;
    }
    return null;
  }
  public static final class Builder {
    private String scheme, authority, path, query, fragment, opaque;
    public Builder() {}
    public Builder scheme(String value) { scheme = value; return this; }
    public Builder authority(String value) { return encodedAuthority(encode(value)); }
    public Builder encodedAuthority(String value) { authority = value; opaque = null; return this; }
    public Builder path(String value) { return encodedPath(encode(value, "/")); }
    public Builder encodedPath(String value) { path = value; opaque = null; return this; }
    public Builder query(String value) { return encodedQuery(encode(value)); }
    public Builder encodedQuery(String value) { query = value; opaque = null; return this; }
    public Builder fragment(String value) { return encodedFragment(encode(value)); }
    public Builder encodedFragment(String value) { fragment = value; return this; }
    public Builder opaquePart(String value) { return encodedOpaquePart(encode(value)); }
    public Builder encodedOpaquePart(String value) { opaque = value; return this; }
    public Builder appendPath(String value) { return appendEncodedPath(encode(value)); }
    public Builder appendEncodedPath(String value) {
      return encodedPath(path == null || path.isEmpty() ? "/" + value : path + (path.endsWith("/") ? "" : "/") + value);
    }
    public Builder appendQueryParameter(String name, String value) {
      String part = encode(name) + "=" + encode(value);
      return encodedQuery(query == null || query.isEmpty() ? part : query + "&" + part);
    }
    public Builder clearQuery() { return encodedQuery(null); }
    public Uri build() {
      StringBuilder result = new StringBuilder();
      String builtPath = path == null ? "" : path;
      if (scheme != null) result.append(scheme).append(':');
      if (opaque != null) {
        if (scheme == null) throw new UnsupportedOperationException("An opaque URI must have a scheme.");
        result.append(opaque);
      } else {
        if (authority != null) result.append("//").append(authority);
        if (!builtPath.isEmpty()) {
          if ((scheme != null || authority != null) && !builtPath.startsWith("/")) builtPath = '/' + builtPath;
          result.append(builtPath);
        }
        if (query != null && !query.isEmpty()) result.append('?').append(query);
      }
      if (fragment != null && !fragment.isEmpty()) result.append('#').append(fragment);
      return new Uri(result.toString(), new Parts(scheme, authority, builtPath, query, fragment, opaque));
    }
    @Override public String toString() { return build().toString(); }
  }
  public boolean equals(Object o) {
    return o instanceof Uri u && text.equals(u.text);
  }
  public int hashCode() {
    return text.hashCode();
  }
  public int describeContents() {
    return 0;
  }
  public void writeToParcel(android.os.Parcel p, int f) {
    p.writeString(text);
  }
  public static final android.os.Parcelable.Creator<Uri> CREATOR = new android.os.Parcelable.Creator<>() {
    public Uri createFromParcel(android.os.Parcel parcel) { return parse(parcel.readString()); }
    public Uri[] newArray(int size) { return new Uri[size]; }
  };
  public static String encode(String s) {
    return encode(s, null);
  }
  private static boolean alphanumeric(char c) {
    return c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9';
  }
  private static final boolean[] UNRESERVED = unreserved();
  private static boolean[] unreserved() {
    boolean[] table = new boolean[128];
    for (char c = 0; c < table.length; c++) table[c] = alphanumeric(c) || "_-!.~'()*".indexOf(c) >= 0;
    return table;
  }
  private static boolean allowed(char c, String allow) {
    return c < 128 && UNRESERVED[c] || allow != null && allow.indexOf(c) >= 0;
  }
  private static boolean ascii(String s) {
    for (int i = 0; i < s.length(); i++) if (s.charAt(i) > 127) return false;
    return true;
  }
  public static String encode(String s, String allow) {
    if (s == null) return null;
    int first = 0;
    while (first < s.length() && allowed(s.charAt(first), allow)) first++;
    if (first == s.length()) return s;

    // Normally a single UTF-8 conversion suffices. An explicit non-ASCII
    // allowance must be applied to characters before converting to bytes.
    StringBuilder out = new StringBuilder(s.length());
    int start = 0;
    if (allow != null && !ascii(allow)) {
      for (int i = 0; i < s.length(); i++) {
        char c = s.charAt(i);
        if (c <= 127 || allow.indexOf(c) < 0) continue;
        appendEncoded(out, s.substring(start, i), allow);
        out.append(c);
        start = i + 1;
      }
    }
    appendEncoded(out, s.substring(start), allow);
    return out.toString();
  }
  private static void appendEncoded(StringBuilder out, String s, String allow) {
    final String hex = "0123456789ABCDEF";
    for (byte b : s.getBytes(java.nio.charset.StandardCharsets.UTF_8)) {
      if (b >= 0 && allowed((char) b, allow)) out.append((char) b);
      else out.append('%').append(hex.charAt((b & 255) >> 4)).append(hex.charAt(b & 15));
    }
  }
  public static String decode(String s) {
    if (s == null || s.indexOf('%') < 0) return s;
    // AOSP 12L UriCodec's non-throwing decoder consumes malformed escapes
    // one digit at a time, retaining the partial byte and replacing bad input.
    StringBuilder result = new StringBuilder(s.length());
    java.io.ByteArrayOutputStream bytes = null;
    for (int i = 0; i < s.length();) {
      char c = s.charAt(i++);
      if (c != '%') {
        flushBytes(result, bytes);
        int end = s.indexOf('%', i);
        if (end < 0) return result.append(s, i - 1, s.length()).toString();
        result.append(s, i - 1, end);
        i = end;
        continue;
      }
      int value = 0;
      for (int digit = 0; digit < 2; digit++) {
        if (i == s.length()) {
          flushBytes(result, bytes);
          return result.append('\ufffd').toString();
        }
        c = s.charAt(i++);
        int hex = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
            : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (hex < 0) {
          flushBytes(result, bytes);
          result.append('\ufffd');
          break;
        }
        value = value * 16 + hex;
      }
      // A standalone ASCII escape needs no UTF-8 buffer. Keep a pending
      // multibyte sequence intact, including any malformed continuation.
      if (value < 128 && (bytes == null || bytes.size() == 0)) {
        result.append((char) value);
      } else {
        if (bytes == null) bytes = new java.io.ByteArrayOutputStream();
        bytes.write(value);
      }
    }
    flushBytes(result, bytes);
    return result.toString();
  }
  private static void flushBytes(StringBuilder result, java.io.ByteArrayOutputStream bytes) {
    if (bytes != null && bytes.size() != 0) {
      result.append(bytes.toString(java.nio.charset.StandardCharsets.UTF_8));
      bytes.reset();
    }
  }
}
