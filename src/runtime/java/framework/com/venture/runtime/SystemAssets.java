package com.venture.runtime;
public final class SystemAssets {
  private static final String ROOT = "venture/android-32/";
  private static final class Table {
    static final ResourceTable INSTANCE = new ResourceTable(read("resources.arsc"));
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
  public static ResourceTable table() {
    return Table.INSTANCE;
  }
  public static byte[] read(String path) {
    if (path.contains("..") || path.startsWith("/"))
      throw new IllegalArgumentException("Invalid system resource path");
    try (var stream = open(path)) {
      if (stream == null)
        throw new android.content.res.Resources.NotFoundException("System resource " + path);
      return stream.readAllBytes();
    } catch (java.io.IOException e) {
      throw new IllegalStateException(e);
    }
  }
  private static java.io.InputStream open(String path) throws java.io.IOException {
    var stream = SystemAssets.class.getResourceAsStream("/" + ROOT + path);
    if (stream != null || Framework.JAR == null) return stream;
    var entry = Framework.JAR.getEntry(ROOT + path);
    return entry == null ? null : Framework.JAR.getInputStream(entry);
  }
}
