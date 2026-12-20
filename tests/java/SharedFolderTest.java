import android.os.Looper;
import android.os.storage.StorageManager;
import com.venture.runtime.Host;
import com.venture.runtime.HostDocuments;
import com.venture.runtime.RuntimeEnvironment;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.LinkedHashMap;
import java.util.Map;

/** A launcher share is a removable volume for this launch only. */
public final class SharedFolderTest {
  public static void main(String[] args) throws Exception {
    Path root = Files.createTempDirectory("venture-share");
    try {
      Path movies = Path.of(System.getenv("VENTURE_SHARED_FOLDER")).toRealPath();
      var mounted = new LinkedHashMap<String, Path>();
      Host host = (Host) java.lang.reflect.Proxy.newProxyInstance(Host.class.getClassLoader(), new Class<?>[]{Host.class},
          (proxy, method, values) -> switch (method.getName()) {
            case "readAsset" -> "AndroidManifest.xml".equals(values[0]) ? FrameworkTest.obbManifest() : null;
            case "mountDocumentRoot" -> {
              mounted.put((String) values[0], Path.of((String) values[1]));
              yield true;
            }
            case "log" -> null;
            default -> throw new UnsupportedOperationException(method.getName());
          });
      RuntimeEnvironment.configure(new String[]{"test.game", root.resolve("base.apk").toString(),
          root.resolve("data").toString(), root.resolve("cache").toString(), root.resolve("obb").toString(),
          root.resolve("lib").toString(), "32", root.resolve("app.jar").toString()}, host);
      Looper.prepareMainLooper();
      HostDocuments.installIfGranted();
      var volumes = new StorageManager().getStorageVolumes();
      if (volumes.size() != 2 || !volumes.get(1).isRemovable()) throw new AssertionError(volumes);
      var volume = volumes.get(1);
      if (!mounted.equals(Map.of(volume.getUuid(), movies))) throw new AssertionError(mounted);
      if (!Files.readString(volume.getDirectory().toPath().resolve("movie.mp4")).equals("sample"))
        throw new AssertionError("Cannot read the movie");
      // Saving another picker grant must leave the launcher's folder out of the grant store.
      String picked = HostDocuments.grant(Files.createDirectory(root.resolve("picked")).toFile());
      var lines = Files.readAllLines(root.resolve("document-roots/test.game.txt"));
      if (lines.size() != 1 || !lines.get(0).startsWith(picked + "\t")) throw new AssertionError(lines);
    } finally {
      try (var paths = Files.walk(root)) {
        for (Path path : paths.sorted(java.util.Comparator.reverseOrder()).toList()) Files.delete(path);
      }
    }
  }
}
