package android.content.res;
import com.venture.runtime.RuntimeEnvironment;
import com.venture.runtime.ResourceTable;
import com.venture.runtime.AssetReadTrace;
import com.venture.runtime.SystemAssets;
import android.os.LocaleList;
import java.io.*;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
public class AssetManager implements AutoCloseable {
  public static final int ACCESS_UNKNOWN = 0, ACCESS_RANDOM = 1, ACCESS_STREAMING = 2,
                          ACCESS_BUFFER = 3;
  // Resources created with the same manager share the parsed application data.
  final ResourceTable table;
  public AssetManager() { this(null); }
  public AssetManager(ResourceTable table) { this.table = table; }

  public InputStream open(String name) throws IOException {
    return open(name, ACCESS_STREAMING);
  }
  public InputStream open(String name, int mode) throws IOException {
    if (mode < ACCESS_UNKNOWN || mode > ACCESS_BUFFER) throw new IllegalArgumentException("Bad access mode");
    String path = "assets/" + java.util.Objects.requireNonNull(name);
    var trace = AssetReadTrace.begin(path);
    return AssetReadTrace.opened(RuntimeEnvironment.host().openAsset(path, mode), trace);
  }
  private volatile String[] locales;

  /** All languages represented in the installed and system resource tables. */
  public String[] getLocales() {
    String[] result = locales;
    if (result == null) {
      var tags = new java.util.TreeSet<>(SystemAssets.localeTags());
      if (table != null) tags.addAll(table.localeTags());
      locales = result = tags.toArray(String[]::new);
    }
    return result.clone();
  }
  public String[] getNonSystemLocales() {
    return table == null ? new String[0] : table.localeTags().toArray(String[]::new);
  }
  private volatile Map<String, List<Locale>> supported;

  private static boolean onlyPseudo(List<String> tags) {
    for (String tag : tags)
      if (!tag.equals("en-XA") && !tag.equals("ar-XB")) return false;
    return true;
  }
  private Map<String, List<Locale>> supported() {
    Map<String, List<Locale>> byLanguage = supported;
    if (byLanguage == null) {
      List<String> tags = table == null ? List.of() : table.localeTags();
      if (onlyPseudo(tags)) tags = SystemAssets.localeTags();
      byLanguage = new HashMap<>();
      // ResourcesImpl also considers unqualified resources to support English.
      byLanguage.put("en", new ArrayList<>(List.of(Locale.forLanguageTag("en-Latn"))));
      for (String tag : tags) {
        Locale locale = Locale.forLanguageTag(tag);
        byLanguage.computeIfAbsent(locale.getLanguage(), key -> new ArrayList<>()).add(locale);
      }
      supported = byLanguage;
    }
    return byLanguage;
  }

  // Promote the first supported preference without dropping the rest of
  // the list. Contexts sharing an AssetManager can request different orders.
  LocaleList adjustLocales(LocaleList requested) {
    if (requested.size() < 2) return requested;
    var byLanguage = supported();
    for (int i = 0; i < requested.size(); i++) {
      Locale locale = requested.get(i);
      if (locale.getLanguage().equals("tl"))
        locale = new Locale.Builder().setLocale(locale).setLanguage("fil").build();
      List<Locale> choices = byLanguage.get(locale.getLanguage());
      if (choices == null) continue;
      for (Locale candidate : choices) {
        if (!LocaleList.matchesLanguageAndScript(candidate, locale)) continue;
        if (i == 0) return requested;
        Locale[] result = new Locale[requested.size()];
        result[0] = requested.get(i);
        for (int j = 0; j < result.length; ++j)
          if (j != i) result[j < i ? j + 1 : j] = requested.get(j);
        return new LocaleList(result);
      }
    }
    return requested;
  }

  public String[] list(String path) throws IOException {
    return RuntimeEnvironment.host().listAssets("assets/" + path);
  }
  public AssetFileDescriptor openFd(String name) throws IOException {
    return openNonAssetFd("assets/" + java.util.Objects.requireNonNull(name));
  }
  public AssetFileDescriptor openNonAssetFd(String path) throws IOException {
    return openNonAssetFd(0, path);
  }
  public AssetFileDescriptor openNonAssetFd(int cookie, String path) throws IOException {
    java.util.Objects.requireNonNull(path);
    // Zero searches all assets. Venture currently exposes one merged package.
    if (cookie != 0 && cookie != 1) throw new FileNotFoundException(path);
    return RuntimeEnvironment.host().openAssetFd(path).packageAsset();
  }
  public InputStream openNonAsset(String path) throws IOException {
    var trace = AssetReadTrace.begin(path);
    return AssetReadTrace.opened(RuntimeEnvironment.host().openAsset(
        java.util.Objects.requireNonNull(path), ACCESS_STREAMING), trace);
  }
  public void close() {} // Process-owned shared PackageAssets remains alive for native consumers.
}
