package com.venture.runtime;

import android.app.Application;
import android.content.pm.*;
import android.content.res.*;
import java.io.File;
import java.nio.file.Files;
import java.util.Objects;

public final class RuntimeEnvironment {
  private static volatile Host host = new NativeHost();
  private static volatile RuntimeEnvironment current;
  public final PackageModel manifest;
  public final File apk, data, cache, obb, nativeLib, external;
  public final File codeCache, externalCache, downloadCache, unityCache;
  // Some Android paths are read-only aliases for JNI. Java must not turn
  // arbitrary paths under /system, /data or the app's code into writable files.
  private record Mount(File host, String guest, boolean fromGuest) {
    Mount(File host, String guest) { this(host, guest, true); }
  }
  private final Mount[] mounts;
  private final String guestNativeLib;
  // The APK's classes converted for the host JVM; empty for a native-only APK.
  public final String classesJar;
  public final AssetManager assets;
  public final Resources resources;
  public final PackageManager packageManager;
  public ClassLoader loader;
  public volatile Application application;
  public final java.util.concurrent.ConcurrentMap<String, android.content.ContentProvider> contentProviders =
      new java.util.concurrent.ConcurrentHashMap<>();
  private static volatile long displayPeriod = Long.getLong("venture.displayPeriodNs", 11_111_111L);
  public volatile float refreshRate = (float)(1_000_000_000d / displayPeriod);
  public static void setDisplayPeriod(long period) {
    if (period <= 0) throw new IllegalArgumentException("Invalid display period");
    boolean changed = displayPeriod != period;
    displayPeriod = period;
    RuntimeEnvironment e = current;
    if (e != null) e.refreshRate = (float)(1_000_000_000d / period);
    if (changed) {
      Components.displayPeriodChanged(period);
      if (e != null) android.hardware.display.DisplayManager.ventureDisplayChanged();
    }
  }
  public volatile boolean hostVsync;
  private RuntimeEnvironment(String[] args) {
    if (args.length < 8)
      throw new IllegalArgumentException(
          "Expected package, APK, data, cache, OBB, native libs, SDK, converted jar");
    for (int i = 0; i < 8; ++i)
      if (args[i] == null || args[i].isBlank())
        throw new IllegalArgumentException("Empty launch argument " + i);
    apk = new File(args[1]).getAbsoluteFile();
    data = new File(args[2]).getAbsoluteFile();
    cache = new File(args[3]).getAbsoluteFile();
    File accountCache = cache.getParentFile();
    codeCache = new File(accountCache, "code_cache");
    externalCache = new File(accountCache, "external-data/cache");
    downloadCache = new File(accountCache, "volumes/data/cache");
    unityCache = new File(accountCache, "external-data/files/il2cpp");
    obb = new File(args[4]).getAbsoluteFile();
    nativeLib = new File(args[5]).getAbsoluteFile();
    external = new File(data, "external-data/files");
    android.os.Build.VERSION.SDK_INT = Integer.parseInt(args[6]);
    android.os.Build.VERSION.SDK = args[6];
    // The manifest and app contexts use the same parsed resource table.
    byte[] binary = Objects.requireNonNull(host.readAsset("AndroidManifest.xml"), "Missing manifest");
    var table = new ResourceTable(host.readAsset("resources.arsc"));
    manifest = new PackageModel(BinaryResources.manifest(binary),
        id -> ((id >>> 24) == 1 ? SystemAssets.table() : table).nonConfigurationValue(id));
    if (!manifest.info.packageName.equals(args[0]))
      throw new IllegalArgumentException("APK package differs from ProcessConfig");
    guestNativeLib = "/data/app/" + args[0] +
        (android.os.Build.CPU_ABI.equals("armeabi-v7a") ? "/lib/arm" : "/lib/arm64");
    String app = "/data/user/0/" + args[0], storage = "/storage/emulated/0";
    String shared = storage + "/Android/data/" + args[0];
    // More specific mounts precede their parents in both directions.
    mounts = new Mount[] {
        new Mount(apk, "/data/app/" + args[0] + "/base.apk", false),
        new Mount(nativeLib, guestNativeLib, false),
        new Mount(obb, storage + "/Android/obb/" + args[0]),
        new Mount(cache, app + "/cache"),
        new Mount(codeCache, app + "/code_cache"),
        new Mount(downloadCache, "/data/cache"),
        new Mount(externalCache, shared + "/cache"),
        new Mount(unityCache, shared + "/files/il2cpp"),
        new Mount(external.getParentFile(), shared),
        new Mount(new File(data, "external"), storage),
        new Mount(new File(data, "volumes/data"), "/data", false),
        new Mount(new File(data, "volumes/system"), "/system", false),
        new Mount(data, app)};
    ApplicationInfo info = manifest.info.applicationInfo;
    info.sourceDir = apk.toString();
    info.publicSourceDir = info.sourceDir;
    info.dataDir = data.toString();
    info.nativeLibraryDir = nativeLib.toString();
    resources = Components.newResources(table);
    assets = resources.getAssets();
    packageManager = new PackageManager(manifest);
    // A native-only APK (no classes.dex) passes the APK itself: it has no classes
    // to load, and its NativeActivity comes from the framework.
    classesJar = args[7].equals(args[1]) ? "" : args[7];
    loader = new dalvik.system.PathClassLoader(classesJar,
        guestNativeLibDir(), RuntimeEnvironment.class.getClassLoader());
    if (apk.isFile()) try {
      ((dalvik.system.BaseDexClassLoader) loader).ventureResourceApk(apk);
    } catch (java.io.IOException unreadable) {
      android.util.Log.w("RuntimeEnvironment", "APK Java resources are unavailable ("
          + unreadable.getClass().getSimpleName() + ")");
    }
  }
  public static synchronized void configure(String[] args, Host bridge) {
    if (current != null)
      throw new IllegalStateException("One application per runtime");
    host = Objects.requireNonNull(bridge);
    TlsPolicy.install();
    AndroidCAStore.install();
    AndroidTrustManagers.install();
    AndroidKeyStore.install();
    Components.configureProcess();
    current = new RuntimeEnvironment(args);
    installNativeOpenSslCaBundle(current);
    Components.configured(current);
  }

  private static void installNativeOpenSslCaBundle(RuntimeEnvironment env) {
    String filename = "venture-ca-bundle.pem";
    try {
      Files.createDirectories(env.cache.toPath());
      var cache = env.cache.toPath();
      if (!Files.isDirectory(cache, java.nio.file.LinkOption.NOFOLLOW_LINKS)
          || !cache.toRealPath().equals(cache.getParent().toRealPath().resolve("cache")))
        throw new java.io.IOException("Refusing redirected certificate cache");
      var temporary = Files.createTempFile(cache, "venture-ca-", ".tmp");
      int count;
      try {
        try (var out = Files.newOutputStream(temporary, java.nio.file.LinkOption.NOFOLLOW_LINKS)) {
          count = AndroidCAStore.writePemBundle(out);
        }
        Files.move(temporary, cache.resolve(filename), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
      } finally {
        Files.deleteIfExists(temporary);
      }
      File nativeCaDirectory = new File(env.cache, "venture-native-cacerts");
      int directoryCount = AndroidCAStore.writeOpenSslCaDirectory(nativeCaDirectory.toPath());
      String guestCaPath = "/data/data/" + env.manifest.info.packageName + "/cache/" + filename;
      android.system.Os.setenv("SSL_CERT_FILE", guestCaPath, true);
      android.util.Log.i("RuntimeEnvironment",
          "Native TLS trust: roots=" + count + " directory_roots=" + directoryCount +
              " SSL_CERT_FILE=" + guestCaPath);
    } catch (Exception e) {
      android.util.Log.e("RuntimeEnvironment",
          "Could not configure native TLS trust bundle for " + env.manifest.info.packageName, e);
    }
  }
  public static void configure(String[] args) {
    configure(args, new NativeHost());
  }
  public static void configureDisplay(
      int width, int height, int density, float refresh, boolean vsync) {
    if (width <= 0 || height <= 0 || density <= 0 || !Float.isFinite(refresh) || refresh <= 0)
      throw new IllegalArgumentException("Invalid display profile");
    Runnable update = () -> {
      RuntimeEnvironment e = get();
      var m = e.resources.getDisplayMetrics();
      m.widthPixels = width;
      m.heightPixels = height;
      m.densityDpi = density;
      m.density = density / 160f;
      m.scaledDensity = m.density * e.resources.getConfiguration().fontScale;
      m.xdpi = m.ydpi = density;
      e.refreshRate = refresh;
      e.hostVsync = vsync;
      DeviceConfiguration.updateDisplay(e.resources.getConfiguration(), m);
      android.hardware.display.DisplayManager.ventureDisplayChanged();
    };
    var main = android.os.Looper.getMainLooper();
    if (main == null)
      throw new IllegalStateException("Android main Looper is not ready");
    if (main.isCurrentThread())
      update.run();
    else
      new android.os.Handler(main).post(update);
  }
  public static Host host() {
    return host;
  }
  // The configured application, or null while it is being configured.
  public static RuntimeEnvironment current() { return current; }
  public static RuntimeEnvironment get() {
    RuntimeEnvironment e = current;
    if (e == null)
      throw new IllegalStateException("Framework not configured");
    return e;
  }
  public static Resources resources() {
    return get().resources;
  }
  public static File directory(File f) {
    if (!f.isDirectory() && !f.mkdirs())
      throw new IllegalStateException("Cannot create application directory " + f);
    return f;
  }
  public static String toGuestPath(String path) {
    RuntimeEnvironment e = get();
    var p = new File(path).toPath().toAbsolutePath().normalize();
    for (Mount mount : e.mounts) {
      var root = mount.host.toPath().normalize();
      if (!p.startsWith(root) || (mount.host == e.apk && !p.equals(root))) continue;
      String tail = root.relativize(p).toString().replace('\\', '/');
      return mount.guest + (tail.isEmpty() ? "" : "/" + tail);
    }
    throw new IllegalArgumentException("Path is outside this application");
  }
  private static boolean under(String path, String root) {
    return path.startsWith(root) && (path.length() == root.length() || path.charAt(root.length()) == '/');
  }
  private static String guestPath(String path) {
    // Resolve ".." in the Android namespace before choosing the backing drive.
    if (File.separatorChar == '\\') path = path.replace('\\', '/');
    if (path.contains("/.") || path.contains("//")) {
      var parts = new java.util.ArrayDeque<String>();
      for (String part : path.split("/")) {
        if (part.isEmpty() || part.equals(".")) continue;
        if (part.equals("..")) parts.pollLast();
        else parts.addLast(part);
      }
      path = "/" + String.join("/", parts);
    }
    if (under(path, "/data/data")) return "/data/user/0" + path.substring("/data/data".length());
    for (String alias : new String[] {"/sdcard", "/storage/self/primary", "/mnt/sdcard"})
      if (under(path, alias)) return "/storage/emulated/0" + path.substring(alias.length());
    return path;
  }
  // File(Context.getDataDir(), "cache") and paths built from a host-backed
  // storage directory must cross the same mount boundaries as Android paths.
  // Project the parent first so ".." can also leave a detached cache.
  private String androidPath(String path) {
    if (!path.startsWith(data.getPath()) && !path.startsWith(cache.getParent())) return path;
    String local = new File(path).getPath();
    for (Mount mount : mounts) {
      if (!mount.fromGuest) continue;
      String root = mount.host.getPath();
      if (local.equals(root) || local.startsWith(root + File.separator))
        return mount.guest + local.substring(root.length()).replace(File.separatorChar, '/');
    }
    return path;
  }
  /**
   * The host path of an Android absolute path under one of this application's mounts
   * (/storage/emulated/0/..., /data/user/0/<pkg>/..., ...), or the path unchanged. Apps hardcode
   * these or receive them from native code, while java.io here opens host paths.
   */
  public static String toHostPath(String path) {
    if (path == null) return null;
    RuntimeEnvironment e = current;
    if (e != null) path = e.androidPath(path);
    if (!path.startsWith("/") || path.startsWith("//")) return path;
    // /system/fonts files are installed host fonts (hle/libc/system_fonts.h).
    if (path.startsWith("/system/fonts/")) {
      String font = GuestFiles.systemFont(path);
      if (font != null) return font;
    }
    if (e == null) return path;
    String guest = guestPath(path);
    for (Mount mount : e.mounts)
      if (mount.fromGuest && under(guest, mount.guest))
        return mount.host.getPath() + hostName(guest.substring(mount.guest.length())).replace('/', File.separatorChar);
    return path;
  }
  /**
   * An Android file name (or '/'-separated relative path) as a host one: on Windows the
   * characters NTFS forbids (:*?"<>| and controls) become U+F000+c, as Cygwin, MSYS and WSL
   * store them, and as native code does (paths::host_name). Firebase names its preferences
   * "com.google.firebase.common.prefs:<id>". Unchanged on other hosts.
   */
  public static String hostName(String name) {
    if (name == null || File.separatorChar != '\\') return name;
    StringBuilder out = null;
    for (int i = 0; i < name.length(); i++) {
      char c = name.charAt(i);
      boolean forbidden = (c > 0 && c < 0x20) || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|';
      if (forbidden && out == null) out = new StringBuilder(name.length()).append(name, 0, i);
      if (out != null) out.append(forbidden ? (char) (0xF000 + c) : c);
    }
    return out == null ? name : out.toString();
  }
  public String guestNativeLibDir() {
    return guestNativeLib;
  }
  public static void trace(String operation) {
    if (Boolean.getBoolean("venture.trace.framework"))
      host.log(3, "Framework", operation);
  }
}
