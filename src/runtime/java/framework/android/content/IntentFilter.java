package android.content;

import android.net.Uri;
import android.os.PatternMatcher;
import java.util.*;

/** AOSP 12L IntentFilter action/category/data matching for installed packages. */
public class IntentFilter {
  public static final int NO_MATCH_TYPE = -1, NO_MATCH_DATA = -2, NO_MATCH_ACTION = -3, NO_MATCH_CATEGORY = -4;
  public static final int MATCH_CATEGORY_EMPTY = 0x100000, MATCH_CATEGORY_SCHEME = 0x200000,
      MATCH_CATEGORY_HOST = 0x300000, MATCH_CATEGORY_PORT = 0x400000, MATCH_CATEGORY_PATH = 0x500000,
      MATCH_CATEGORY_SCHEME_SPECIFIC_PART = 0x580000, MATCH_CATEGORY_TYPE = 0x600000,
      MATCH_ADJUSTMENT_NORMAL = 0x8000, MATCH_CATEGORY_MASK = 0xfff0000;
  public static class MalformedMimeTypeException extends android.util.AndroidException {
    public MalformedMimeTypeException(String type) { super(type); }
  }
  // A typical manifest filter has one action and no data constraints.
  // Give only the lists actually used a backing array.
  private List<String> actions = Collections.emptyList(), categories = Collections.emptyList(),
      schemes = Collections.emptyList(), types = Collections.emptyList();
  private List<AuthorityEntry> authorities = Collections.emptyList();
  private List<PatternMatcher> paths = Collections.emptyList(), parts = Collections.emptyList();

  private static <T> List<T> append(List<T> list, T value) {
    if (list.isEmpty()) list = new ArrayList<>(1);
    list.add(value);
    return list;
  }
  private static <T> List<T> copy(List<T> list) {
    return list.isEmpty() ? Collections.emptyList() : new ArrayList<>(list);
  }
  private int priority;
  public IntentFilter() {}
  public IntentFilter(String action) { addAction(action); }
  public IntentFilter(String action, String type) throws MalformedMimeTypeException { addAction(action); addDataType(type); }
  public IntentFilter(IntentFilter other) {
    actions = copy(other.actions); categories = copy(other.categories); schemes = copy(other.schemes);
    types = copy(other.types); authorities = copy(other.authorities); paths = copy(other.paths);
    parts = copy(other.parts); priority = other.priority;
  }
  public void addAction(String action) { if (!actions.contains(Objects.requireNonNull(action))) actions = append(actions, action); }
  public boolean hasAction(String action) { return actions.contains(action); }
  public boolean matchAction(String action) { return hasAction(action); }
  public int countActions() { return actions.size(); }
  public String getAction(int index) { return actions.get(index); }
  public Iterator<String> actionsIterator() { return actions.iterator(); }
  public void addCategory(String category) { if (!categories.contains(Objects.requireNonNull(category))) categories = append(categories, category); }
  public boolean hasCategory(String category) { return categories.contains(category); }
  public int countCategories() { return categories.size(); }
  public String getCategory(int index) { return categories.get(index); }
  public Iterator<String> categoriesIterator() { return categories.isEmpty() ? null : categories.iterator(); }
  public void setPriority(int priority) { this.priority = priority; }
  public int getPriority() { return priority; }
  public void addDataScheme(String scheme) { if (!schemes.contains(Objects.requireNonNull(scheme))) schemes = append(schemes, scheme); }
  public int countDataSchemes() { return schemes.size(); }
  public String getDataScheme(int index) { return schemes.get(index); }
  public boolean hasDataScheme(String scheme) { return schemes.contains(scheme); }
  public void addDataType(String type) throws MalformedMimeTypeException {
    int slash = type.indexOf('/');
    if (slash <= 0 || slash == type.length() - 1) throw new MalformedMimeTypeException(type);
    if (!types.contains(type)) types = append(types, type);
  }
  public int countDataTypes() { return types.size(); }
  public String getDataType(int index) {
    String type = types.get(index);
    return type.endsWith("/*") ? type.substring(0, type.length() - 2) : type;
  }
  public boolean hasDataType(String type) {
    if (type == null) return false;
    if (types.contains(type) || !types.isEmpty() && type.equals("*/*") || types.contains("*/*")) return true;
    int slash = type.indexOf('/');
    if (slash <= 0) return false;
    boolean wildcard = type.endsWith("/*");
    for (String candidate : types) {
      if ((wildcard || candidate.length() == slash + 2 && candidate.charAt(slash + 1) == '*')
          && type.regionMatches(0, candidate, 0, slash + 1)) return true;
    }
    return false;
  }
  public static final class AuthorityEntry {
    private final String host;
    private final int port;
    public AuthorityEntry(String host, String port) {
      this.host = Objects.requireNonNull(host); this.port = port == null ? -1 : Integer.parseInt(port);
    }
    public String getHost() { return host; }
    public int getPort() { return port; }
    public int match(Uri data) {
      String candidate = data == null ? null : data.getHost();
      if (candidate == null) return NO_MATCH_DATA;
      if (host.startsWith("*")) {
        int n = host.length() - 1;
        if (!candidate.regionMatches(true, candidate.length() - n, host, 1, n)) return NO_MATCH_DATA;
      } else if (!candidate.equalsIgnoreCase(host)) return NO_MATCH_DATA;
      return port < 0 ? MATCH_CATEGORY_HOST : port == data.getPort() ? MATCH_CATEGORY_PORT : NO_MATCH_DATA;
    }
  }
  public void addDataAuthority(String host, String port) { authorities = append(authorities, new AuthorityEntry(host, port)); }
  public int countDataAuthorities() { return authorities.size(); }
  public AuthorityEntry getDataAuthority(int index) { return authorities.get(index); }
  public int matchDataAuthority(Uri data) {
    for (var authority : authorities) { int match = authority.match(data); if (match >= 0) return match; }
    return NO_MATCH_DATA;
  }
  public void addDataPath(String path, int type) { paths = append(paths, new PatternMatcher(path, type)); }
  public int countDataPaths() { return paths.size(); }
  public PatternMatcher getDataPath(int index) { return paths.get(index); }
  public boolean hasDataPath(String path) {
    for (var matcher : paths) if (matcher.match(path)) return true;
    return false;
  }
  public void addDataSchemeSpecificPart(String part, int type) { parts = append(parts, new PatternMatcher(part, type)); }
  public int countDataSchemeSpecificParts() { return parts.size(); }
  public PatternMatcher getDataSchemeSpecificPart(int index) { return parts.get(index); }
  public boolean hasDataSchemeSpecificPart(String part) {
    for (var matcher : parts) if (matcher.match(part)) return true;
    return false;
  }
  public int matchData(String type, String scheme, Uri data) {
    int match = MATCH_CATEGORY_EMPTY;
    if (types.isEmpty() && schemes.isEmpty())
      return type == null && data == null ? match + MATCH_ADJUSTMENT_NORMAL : NO_MATCH_DATA;
    if (!schemes.isEmpty()) {
      if (!schemes.contains(scheme == null ? "" : scheme)) return NO_MATCH_DATA;
      match = MATCH_CATEGORY_SCHEME;
      if (!parts.isEmpty() && data != null)
        match = hasDataSchemeSpecificPart(data.getSchemeSpecificPart()) ? MATCH_CATEGORY_SCHEME_SPECIFIC_PART : NO_MATCH_DATA;
      if (match != MATCH_CATEGORY_SCHEME_SPECIFIC_PART && !authorities.isEmpty()) {
        int authority = matchDataAuthority(data);
        if (authority < 0) return NO_MATCH_DATA;
        if (paths.isEmpty()) match = authority;
        else if (hasDataPath(data.getPath())) match = MATCH_CATEGORY_PATH;
        else return NO_MATCH_DATA;
      }
      if (match == NO_MATCH_DATA) return match;
    } else if (scheme != null && !scheme.isEmpty() && !scheme.equals("content") && !scheme.equals("file")) {
      return NO_MATCH_DATA;
    }
    if (!types.isEmpty()) {
      if (!hasDataType(type)) return NO_MATCH_TYPE;
      match = MATCH_CATEGORY_TYPE;
    } else if (type != null) return NO_MATCH_TYPE;
    return match + MATCH_ADJUSTMENT_NORMAL;
  }
  public String matchCategories(Set<String> requested) {
    if (requested != null) for (String category : requested) if (!categories.contains(category)) return category;
    return null;
  }
  public int match(String action, String type, String scheme, Uri data, Set<String> categories, String logTag) {
    if (action != null && !hasAction(action)) return NO_MATCH_ACTION;
    int match = matchData(type, scheme, data);
    if (match < 0) return match;
    return matchCategories(categories) == null ? match : NO_MATCH_CATEGORY;
  }
  public int match(ContentResolver resolver, Intent intent, boolean resolve, String logTag) {
    return match(intent.getAction(), resolve ? intent.resolveType(resolver) : intent.getType(),
        intent.getScheme(), intent.getData(), intent.getCategories(), logTag);
  }
}
