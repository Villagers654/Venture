package com.venture.dex;

import java.io.*;
import java.net.*;
import java.nio.file.*;
import java.util.*;
import java.util.jar.*;

/** Run with -Xverify:all. Loading, linking and reflecting never initialize app classes. */
public final class Verify {
    // dalvik.system.BaseDexClassLoader.APK_FIRST (keep the two lists alike): an app's own class in these packages
    // wins over the framework's at run time, so it is the one verified (4XVR bundles a newer Apache HttpClient whose
    // SyncBasicHttpParams extends its own BasicHttpParams, not the framework's final legacy one).
    static final String[] APK_FIRST = {
        "com.google.android.gms.tasks.", "com.google.android.play.core.tasks.",
        "com.google.android.play.core.assetpacks.", "com.google.android.play.core.listener.",
        "androidx.lifecycle.", "org.apache.http.",
    };
    static boolean apkFirst(String name) {
        for (String prefix : APK_FIRST) if (name.startsWith(prefix)) return true;
        return false;
    }
    /** The class path in order, except that an APK_FIRST class the app jar holds comes from the app jar. */
    static final class Loader extends URLClassLoader {
        private final JarFile app;
        Loader(URL[] urls, JarFile app) {
            super(urls, ClassLoader.getPlatformClassLoader());
            this.app = app;
        }
        @Override protected Class<?> loadClass(String name, boolean resolve) throws ClassNotFoundException {
            if (!apkFirst(name)) return super.loadClass(name, resolve);
            synchronized (getClassLoadingLock(name)) {
                Class<?> c = findLoadedClass(name);
                if (c == null) {
                    JarEntry entry = app.getJarEntry(name.replace('.', '/') + ".class");
                    if (entry == null) c = super.loadClass(name, false);
                    else try (InputStream in = app.getInputStream(entry)) {
                        byte[] bytes = in.readAllBytes();
                        c = defineClass(name, bytes, 0, bytes.length);
                    } catch (IOException e) {
                        throw new ClassNotFoundException(name, e);
                    }
                }
                if (resolve) resolveClass(c);
                return c;
            }
        }
    }
    private static String escape(String s) {
        return s.replace("\\", "\\\\").replace("\"", "\\\"").replace("\r", "\\r").replace("\n", "\\n").replace("\t", "\\t");
    }
    public static void main(String[] args) throws Exception {
        List<URL> urls = new ArrayList<>();
        for (String path : args[2].split(java.util.regex.Pattern.quote(File.pathSeparator)))
            if (!path.isEmpty()) urls.add(Path.of(path).toUri().toURL());
        urls.add(Path.of(args[0]).toUri().toURL());
        int failures = 0;
        long loading = 0, verifying = 0;
        try (JarFile jar = new JarFile(args[0]); var loader = new Loader(urls.toArray(URL[]::new), jar);
             PrintWriter log = new PrintWriter(args[1], "UTF-8")) {
            var entries = jar.entries();
            while (entries.hasMoreElements()) {
                String file = entries.nextElement().getName();
                if (!file.endsWith(".class")) continue;
                String name = file.substring(0, file.length() - 6).replace('/', '.');
                long start = System.nanoTime();
                boolean loaded = false;
                try {
                    Class<?> cls = Class.forName(name, false, loader);
                    loading += System.nanoTime() - start;
                    loaded = true;
                    // HotSpot verifies method bodies at linking/reflection; resolve descriptor types too.
                    start = System.nanoTime();
                    cls.getDeclaredMethods(); cls.getDeclaredConstructors(); cls.getDeclaredFields();
                } catch (LinkageError | ClassNotFoundException | SecurityException e) {
                    ++failures;
                    log.println("{\"class\":\"" + escape(name) + "\",\"kind\":\"" + e.getClass().getName()
                        + "\",\"detail\":\"" + escape(String.valueOf(e.getMessage())) + "\"}");
                } finally {
                    if (loaded) verifying += System.nanoTime() - start;
                    else loading += System.nanoTime() - start;
                }
            }
        }
        System.out.printf(Locale.ROOT, "phases load=%.6f verify=%.6f%n", loading/1e9, verifying/1e9);
        System.out.println("verification failures: " + failures);
        if (failures != 0) System.exit(2);
    }
}
