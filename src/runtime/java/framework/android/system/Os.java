package android.system;

import com.venture.runtime.RuntimeEnvironment;
import java.nio.charset.StandardCharsets;
import java.util.Objects;

public final class Os {
  private Os() {}

  // AOSP libcore android/system/Os.java delegates to the process's bionic setenv.
  public static void setenv(String name, String value, boolean overwrite) throws ErrnoException {
    int error = RuntimeEnvironment.host().setEnvironment(
        Objects.requireNonNull(name).getBytes(StandardCharsets.UTF_8),
        Objects.requireNonNull(value).getBytes(StandardCharsets.UTF_8), overwrite);
    if (error != 0) throw new ErrnoException("setenv", error);
  }

  // rename(2): replaces an existing file atomically (RDR VR's bootstrap ProbeRunner).
  public static void rename(String oldPath, String newPath) throws ErrnoException {
    var from = java.nio.file.Path.of(RuntimeEnvironment.toHostPath(Objects.requireNonNull(oldPath)));
    var to = java.nio.file.Path.of(RuntimeEnvironment.toHostPath(Objects.requireNonNull(newPath)));
    try {
      java.nio.file.Files.move(from, to, java.nio.file.StandardCopyOption.ATOMIC_MOVE,
          java.nio.file.StandardCopyOption.REPLACE_EXISTING);
    } catch (java.nio.file.NoSuchFileException e) {
      throw new ErrnoException("rename", OsConstants.ENOENT, e);
    } catch (java.nio.file.AccessDeniedException e) {
      throw new ErrnoException("rename", OsConstants.EACCES, e);
    } catch (java.nio.file.DirectoryNotEmptyException e) {
      throw new ErrnoException("rename", 39 /* ENOTEMPTY */, e);
    } catch (java.io.IOException e) {
      throw new ErrnoException("rename", OsConstants.EIO, e);
    }
  }

  public static String strerror(int error) {
    return RuntimeEnvironment.host().guestErrorString(error);
  }
}
