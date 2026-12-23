package android.webkit;

import java.io.IOException;
import java.io.InputStream;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.util.HexFormat;
import java.util.List;

/** Shared, immutable WebKit binaries. No page data or game code belongs here. */
public final class WebComponent {
  private WebComponent() {}
  private static final String VERSION = "21.0.13.1";
  private static final String REPOSITORY = "https://repo.maven.apache.org/maven2/org/";
  private static final String PLATFORM = classifier(System.getProperty("os.name"), System.getProperty("os.arch"));

  static String classifier(String os, String arch) {
    return switch (arch) {
      case "x86_64", "amd64" -> os.startsWith("Windows") ? "win" : os.equals("Linux") ? "linux" : null;
      case "aarch64", "arm64" -> os.equals("Linux") ? "linux-aarch64" : null;
      default -> null;
    };
  }

  public static boolean supported() {
    return System.getProperty("venture.components") != null && PLATFORM != null;
  }

  record Artifact(String path, long size, String sha256) {
    private boolean valid(Path file) throws Exception {
      if (!Files.isRegularFile(file) || Files.size(file) != size) return false;
      var digest = MessageDigest.getInstance("SHA-256");
      try (var stream = new java.security.DigestInputStream(Files.newInputStream(file), digest)) {
        stream.transferTo(java.io.OutputStream.nullOutputStream());
      }
      return HexFormat.of().formatHex(digest.digest()).equals(sha256);
    }

    Path ensure(Path folder, URL source) throws Exception {
      String name = path.substring(path.lastIndexOf('/') + 1);
      Path target = folder.resolve(name);
      if (valid(target)) return target;
      android.util.Log.i("WebView", "Downloading " + name);
      var connection = source.openConnection();
      connection.setConnectTimeout(15000);
      connection.setReadTimeout(30000);
      try (var in = connection.getInputStream()) {
        return publish(folder, in, true);
      }
    }

    // Archive members have a fixed length. A standalone download must also end there.
    private Path publish(Path folder, InputStream in, boolean standalone) throws Exception {
      String name = path.substring(path.lastIndexOf('/') + 1);
      Path target = folder.resolve(name);
      Path temporary = Files.createTempFile(folder, name, ".part");
      try {
        try (var out = Files.newOutputStream(temporary)) {
          byte[] buffer = new byte[65536];
          for (long left = size; left > 0;) {
            int n = (int) Math.min(left, buffer.length);
            if (in.readNBytes(buffer, 0, n) != n) throw new IOException("Truncated " + name);
            out.write(buffer, 0, n);
            left -= n;
          }
          if (standalone && in.read() != -1) throw new IOException("Oversized " + name);
        }
        if (!valid(temporary)) throw new IOException("Failed verification of " + name);
        Files.move(temporary, target, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        return target;
      } finally {
        Files.deleteIfExists(temporary);
      }
    }
  }

  private static Artifact module(String name, long linuxSize, String linuxHash, long winSize, String winHash,
                                 long armSize, String armHash) {
    String path = "openjfx/javafx-" + name + "/" + VERSION + "/javafx-" + name + "-" + VERSION + "-" + PLATFORM + ".jar";
    return switch (PLATFORM) {
      case "win" -> new Artifact(path, winSize, winHash);
      case "linux-aarch64" -> new Artifact(path, armSize, armHash);
      case "linux" -> new Artifact(path, linuxSize, linuxHash);
      default -> throw new IllegalStateException(PLATFORM);
    };
  }

  // Maven's ARM64 WebKit and media natives link against glibc 2.38.
  // Ubuntu 22.04 ships 2.35. Use the matching ZuluFX build on older hosts.
  // These are uncompressed data offsets in the exact pinned archive. Read only
  // these regular files, never unpack archive paths or load the bundled JVM.
  private record Native(long offset, Artifact file) {}
  private static final List<Native> COMPAT = List.of(
      new Native(8132608, new Artifact("libjfxwebkit.so", 112898640,
          "4e368b37f6fab8c967c6013c66af1dd971d534885f93038cfff2c45cb6653c58")),
      new Native(121866752, new Artifact("libgstreamer-lite.so", 2384864,
          "f27ba5f57b8bf33f4f2ea2759cd1af13bf89d26a24e7458b27775f0a17e22fa1")),
      new Native(124476416, new Artifact("libjfxmedia.so", 563192,
          "a885aaa108c51578a4e2be8e288ddc4944be5637c5b52472288dab67615b8c94")),
      new Native(125152768, new Artifact("libfxplugins.so", 76528,
          "259eabe806c5b9b44db63c1ec50254fb56853c12296328f13a2c6e4c23a49a9a")));

  static boolean needsCompat(String platform, String glibc) {
    return "linux-aarch64".equals(platform)
        && (glibc == null || Runtime.Version.parse(glibc).compareTo(Runtime.Version.parse("2.38")) < 0);
  }

  private static void installCompat(Path folder) throws Exception {
    Files.createDirectories(folder);
    boolean complete = true;
    for (Native entry : COMPAT)
      if (!entry.file.valid(folder.resolve(entry.file.path))) complete = false;
    if (complete) return;
    var archive = new Artifact("zulu21.54.201-ca-fx-jre21.0.13.1-linux_aarch64.tar.gz", 101838358,
        "27f2953e08bb6f0a136788a28ff7f70de6e79c9ba67df54ac051a64d0464b00a");
    Path source = archive.ensure(folder, java.net.URI.create("https://cdn.azul.com/zulu/bin/" + archive.path).toURL());
    try (var in = new java.util.zip.GZIPInputStream(Files.newInputStream(source), 65536)) {
      long position = 0;
      for (Native entry : COMPAT) {
        Artifact file = entry.file;
        in.skipNBytes(entry.offset - position);
        file.publish(folder, in, false);
        position = entry.offset + file.size;
      }
    } finally {
      Files.deleteIfExists(source);
    }
  }

  static URLClassLoader install() throws Exception {
    var files = List.of(
        module("base",
            753232, "e7f4925b7e3fff970e343b4fe866939f443b75f27b701965d7796b1e7f47007b",
            753232, "bf9ab62f549b38a6dd7c174b470fbe0cacaaabc2f32dcad18778c2f81bb6a194",
            753232, "69d6d058dcca2937a55109bf287571cc062616fc2a547f684265d7bcf17a6131"),
        module("graphics",
            4684495, "85fd7bf5668d57ad2f33a45e10e964c5eb345071d40179c9d30f88e5b82848f4",
            5911215, "3fd9276661219e04a9a010fc4f9d2c96dd806b20d07131cc7148359fc27a8820",
            4698487, "4763a9d240ab6d7f9f87a67b85b6c2890198a9c484e8749014a3b70856ddf9c5"),
        module("controls",
            2582587, "d206fcc8844e9bf243b1a33af244648b8d998eaad37c0dfefc3ca84289c36b0d",
            2582587, "4abe72cae6e8fe033d435623a65c57fa9ee11c9c93fc96d7f24ca7fca1217c3c",
            2582587, "6263e62a9b83ece6542d9d76bf57ae4609aefbb8b0b4df46a62bd05b4c562dd3"),
        module("media",
            1560535, "9eff8962b99d3dddfaaf37474aa843d5440622b15fbf244ffa33a67a181a91bd",
            1095659, "2098c7bda0c1d139f657d32119cc0593e3ae65863b41e4f5a8b2bfe2d7c054a2",
            1497595, "0dd5bf39a51f5190ce526d068192dffc54ee9ae9f8bc72263f01ac54d0574f33"),
        module("web",
            45169125, "dc650c3f5b4fe43a1138b301ed19c44e18d2f54dea54b91fa48ffa9e0aa85a46",
            37603751, "b3a5be5f5084ad7209f134d31195f0e4b5ef76f1941ebee5e6390ad9b6168584",
            44064670, "0275484d1994667b5e1153e2cc4c96539b5c765cc8b0cd9a68dd597d1fa52d20"),
        new Artifact("testfx/openjfx-monocle/21.0.2/openjfx-monocle-21.0.2.jar", 257923,
            "3d0b0c186a9f495aa4e3d058c612b2a9cf44a97ffbcecd75d441aed8263fac50"));
    Path folder = Path.of(System.getProperty("venture.components"), "webview-" + VERSION + "-" + PLATFORM);
    Files.createDirectories(folder);
    boolean compat = needsCompat(PLATFORM, System.getProperty("venture.glibc"));
    Path libraries = folder.resolve("compat");
    URL[] urls = new URL[files.size()];
    try (var channel = FileChannel.open(folder.resolve("install.lock"), StandardOpenOption.CREATE,
                                        StandardOpenOption.WRITE); var lock = channel.lock()) {
      for (int i = 0; i < files.size(); ++i) {
        Artifact file = files.get(i);
        urls[i] = file.ensure(folder, java.net.URI.create(REPOSITORY + file.path).toURL()).toUri().toURL();
      }
      if (compat) installCompat(libraries);
    }
    System.setProperty("javafx.cachedir", folder.resolve(compat ? "native-compat" : "native").toString());
    if (compat) return new URLClassLoader(urls, ClassLoader.getPlatformClassLoader()) {
      @Override public URL findResource(String name) {
        for (Native entry : COMPAT) {
          if (name.equals(entry.file.path)) {
            try { return libraries.resolve(name).toUri().toURL(); }
            catch (java.net.MalformedURLException e) { throw new IllegalStateException(e); }
          }
        }
        return super.findResource(name);
      }
    };
    return new URLClassLoader(urls, ClassLoader.getPlatformClassLoader());
  }
}
