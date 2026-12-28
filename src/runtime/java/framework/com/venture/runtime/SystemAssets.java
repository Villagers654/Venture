package com.venture.runtime;
public final class SystemAssets {
  public static java.util.List<String> localeTags() { return Table.INSTANCE.localeTags(); }

  private static final String ROOT = "venture/android-32/";
  private static final class Table {
    static final ResourceTable INSTANCE = new ResourceTable(read("resources.arsc"), true);
  }
  // The resources ship once, in venture-framework.jar. A 2D process runs
  // venture-framework-2d.jar instead, which reads them from the jar beside it.
  private static final class Framework {
    static final java.util.zip.ZipFile JAR = open();
    private static java.util.zip.ZipFile open() {
      try {
        var source = SystemAssets.class.getProtectionDomain().getCodeSource();
        if (source == null) return null;
        var jar = java.nio.file.Path.of(source.getLocation().toURI()).resolveSibling("venture-framework.jar");
        return java.nio.file.Files.isRegularFile(jar) ? new java.util.zip.ZipFile(jar.toFile()) : null;
      } catch (java.io.IOException | java.net.URISyntaxException | IllegalArgumentException e) {
        return null;
      }
    }
  }
  // Color-only apps need neither the framework archive nor its full index.
  private static final ResourceTable COLORS = new ResourceTable();
  public static ResourceTable table() { return COLORS; }
  static ResourceTable packaged() { return Table.INSTANCE; }

  // Android 12L used the later public roles' IDs for private colors. Rebase
  // just those entries and references in the bundled table and XML. Neither
  // application resources nor calls with inlined SDK IDs go through this.
  static int packagedId(int id) {
    return id >= android.R.color.system_primary_container_light && id <= android.R.color.system_error_1000
        ? id | 0x8000 : id;
  }
  public static byte[] read(String path) {
    if (path.contains("..") || path.startsWith("/"))
      throw new IllegalArgumentException("Invalid system resource path");
    try (var stream = open(path)) {
      if (stream == null)
        throw new android.content.res.Resources.NotFoundException("System resource " + path);
      byte[] data = readBytes(stream);
      if (path.endsWith(".xml")) BinaryResources.rebaseFrameworkColors(data);
      return data;
    } catch (java.io.IOException e) {
      throw new IllegalStateException(e);
    }
  }
  // Jar and file streams usually know the uncompressed length. Reading
  // into the final array avoids another full copy of resources.arsc.
  // Treat available() only as a hint and always read through EOF.
  static byte[] readBytes(java.io.InputStream stream) throws java.io.IOException {
    int hint = stream.available();
    if (hint <= 0 || hint > 64 * 1024 * 1024) return stream.readAllBytes();
    byte[] bytes = new byte[hint];
    int count = stream.readNBytes(bytes, 0, hint);
    if (count < hint) return java.util.Arrays.copyOf(bytes, count);
    int next = stream.read();
    if (next < 0) return bytes;
    byte[] tail = stream.readAllBytes();
    byte[] result = java.util.Arrays.copyOf(bytes, Math.addExact(hint + 1, tail.length));
    result[hint] = (byte) next;
    System.arraycopy(tail, 0, result, hint + 1, tail.length);
    return result;
  }
  private static java.io.InputStream open(String path) throws java.io.IOException {
    var stream = SystemAssets.class.getResourceAsStream("/" + ROOT + path);
    if (stream != null || Framework.JAR == null) return stream;
    var entry = Framework.JAR.getEntry(ROOT + path);
    return entry == null ? null : Framework.JAR.getInputStream(entry);
  }
}
