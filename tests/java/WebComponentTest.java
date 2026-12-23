package android.webkit;

import java.io.IOException;
import java.nio.file.Files;

/** Exercise the real cache without downloading native binaries on CI. */
public final class WebComponentTest {
  public static void run() throws Exception {
    if (!"win".equals(WebComponent.classifier("Windows 11", "amd64"))
        || !"linux".equals(WebComponent.classifier("Linux", "x86_64"))
        || !"linux-aarch64".equals(WebComponent.classifier("Linux", "aarch64"))
        || !"linux-aarch64".equals(WebComponent.classifier("Linux", "arm64"))
        || WebComponent.classifier("Linux", "arm") != null
        || WebComponent.classifier("Windows 11", "aarch64") != null)
      throw new AssertionError("WebView engine does not match host architecture");
    if (!WebComponent.needsCompat("linux-aarch64", "2.35")
        || !WebComponent.needsCompat("linux-aarch64", null)
        || WebComponent.needsCompat("linux-aarch64", "2.38")
        || WebComponent.needsCompat("linux-aarch64", "2.39")
        || WebComponent.needsCompat("linux", "2.35")
        || WebComponent.needsCompat("win", null))
      throw new AssertionError("WebKit glibc compatibility selection");
    var root = Files.createTempDirectory("venture-components");
    var source = root.resolve("source");
    var url = source.toUri().toURL();
    var artifact = new WebComponent.Artifact("test/component.jar", 3,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    var target = root.resolve("component.jar");
    try {
      for (String invalid : new String[]{"ab", "bad", "abcd"}) {
        Files.writeString(source, invalid);
        try {
          artifact.ensure(root, url);
          throw new AssertionError("Bad component installed");
        } catch (IOException expected) {
          if (Files.exists(target)) throw new AssertionError("Partial download published");
        }
      }
      Files.writeString(source, "abc");
      artifact.ensure(root, url);
      Files.writeString(target, "bad");
      artifact.ensure(root, url);
      Files.delete(source);
      if (!Files.readString(artifact.ensure(root, url)).equals("abc"))
        throw new AssertionError("Verified component unavailable offline");
    } finally {
      Files.deleteIfExists(target);
      Files.deleteIfExists(source);
      Files.delete(root);
    }
  }
}
