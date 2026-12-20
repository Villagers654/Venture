package android.system;

import com.venture.runtime.RuntimeEnvironment;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.IOException;
import java.lang.ref.WeakReference;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.Objects;
import java.util.WeakHashMap;

public final class Os {
  private Os() {}

  // A FileInputStream on an existing descriptor shares its position and is
  // closed with the owning stream. Attach one per descriptor, not one per
  // seek. Neither side of this table should keep a closed file alive.
  private static final WeakHashMap<FileDescriptor, WeakReference<FileChannel>> channels = new WeakHashMap<>();

  private static FileChannel channel(FileDescriptor fd) {
    synchronized (channels) {
      var ref = channels.get(fd);
      FileChannel channel = ref == null ? null : ref.get();
      if (channel == null) {
        channel = new FileInputStream(fd).getChannel();
        channels.put(fd, new WeakReference<>(channel));
      }
      return channel;
    }
  }

  // ImageDecoder checks seekability with SEEK_CUR and seeks to the start
  // of an asset region before passing its descriptor to the native decoder.
  public static long lseek(FileDescriptor fd, long offset, int whence) throws ErrnoException {
    if (fd == null || !fd.valid()) throw new ErrnoException("lseek", OsConstants.EBADF);
    synchronized (fd) {
      try {
        FileChannel file = channel(fd);
        long base = switch (whence) {
          case OsConstants.SEEK_SET -> 0L;
          case OsConstants.SEEK_CUR -> file.position();
          case OsConstants.SEEK_END -> file.size();
          default -> throw new ErrnoException("lseek", OsConstants.EINVAL);
        };
        long position = Math.addExact(base, offset);
        if (position < 0) throw new ErrnoException("lseek", OsConstants.EINVAL);
        if (whence != OsConstants.SEEK_CUR || offset != 0) file.position(position);
        return position;
      } catch (ArithmeticException overflow) {
        throw new ErrnoException("lseek", OsConstants.EINVAL, overflow);
      } catch (IOException e) {
        throw new ErrnoException("lseek", fd.valid() ? OsConstants.ESPIPE : OsConstants.EBADF, e);
      }
    }
  }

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

  // sysconf(3) with the values Venture's guest libc answers (hle/libc/process.cpp): 100 Hz
  // clock ticks, 4 KiB pages, at most eight CPUs and the device memory ActivityManager reports.
  public static int getuid() { return android.os.Process.myUid(); }
  public static int geteuid() { return android.os.Process.myUid(); }
  public static int getgid() { return android.os.Process.myUid(); }
  public static int getegid() { return android.os.Process.myUid(); }
  public static int getpid() { return android.os.Process.myPid(); }
  public static int gettid() { return android.os.Process.myTid(); }
  public static long sysconf(int name) {
    long memory = Long.getLong("venture.device.memory", 8L * 1024 * 1024 * 1024);
    return switch (name) {
      case OsConstants._SC_ARG_MAX -> 131072;
      case OsConstants._SC_CHILD_MAX, OsConstants._SC_OPEN_MAX -> 32768;
      case OsConstants._SC_CLK_TCK -> 100;
      case OsConstants._SC_PAGESIZE, OsConstants._SC_PAGE_SIZE -> 4096;
      case OsConstants._SC_NPROCESSORS_CONF, OsConstants._SC_NPROCESSORS_ONLN ->
          Math.max(1, Math.min(8, Runtime.getRuntime().availableProcessors()));
      case OsConstants._SC_PHYS_PAGES -> memory / 4096;
      case OsConstants._SC_AVPHYS_PAGES -> memory / 8192;
      default -> -1;
    };
  }

  public static String strerror(int error) {
    return RuntimeEnvironment.host().guestErrorString(error);
  }
}
