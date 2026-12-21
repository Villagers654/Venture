package com.venture.runtime.web;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.Enumeration;
import java.util.HashSet;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * file:///android_asset/ for a browser that is not Android's: the APK's assets a
 * page asks for are unpacked into the game's cache, and addresses are translated
 * both ways, so the app keeps seeing the Android ones.
 */
final class AssetFiles {
  static final String ANDROID_PREFIX = "file:///android_asset/";
  private static final String APK_FOLDER = "assets/";
  private static final String UNPACK_FOLDER = "webview-assets";
  private static final String PATH_END_CHARACTERS = "/?#";

  private final File apk;
  private final Path root;
  private final String hostPrefix;
  private final Set<String> unpacked = new HashSet<>();

  AssetFiles(File apk, File cacheFolder) {
    this.apk = apk;
    root = new File(cacheFolder, UNPACK_FOLDER).toPath().toAbsolutePath().normalize();
    String address = root.toUri().toASCIIString();
    hostPrefix = address.endsWith("/") ? address : address + "/";
  }

  /** The address the host browser can load for an Android one; unpacks the asset folder it names. */
  String toHost(String url) {
    if (url == null || !url.startsWith(ANDROID_PREFIX)) return url;
    String rest = url.substring(ANDROID_PREFIX.length());
    unpack(firstSegment(rest));
    return hostPrefix + rest;
  }

  /** The Android address of a host one made by toHost; any other address unchanged. */
  String toGuest(String url) {
    if (url == null || !url.startsWith(hostPrefix)) return url;
    return ANDROID_PREFIX + url.substring(hostPrefix.length());
  }

  private static String firstSegment(String rest) {
    int end = rest.length();
    for (int i = 0; i < rest.length(); i++)
      if (PATH_END_CHARACTERS.indexOf(rest.charAt(i)) >= 0) {
        end = i;
        break;
      }
    return rest.substring(0, end);
  }

  /** Unpacks assets/<top> (a file, or a folder with everything under it) once per run. */
  private synchronized void unpack(String top) {
    if (top.isEmpty() || apk == null || !unpacked.add(top)) return;
    String file = APK_FOLDER + top, folder = file + "/";
    int copied = 0;
    try (ZipFile zip = new ZipFile(apk)) {
      for (Enumeration<? extends ZipEntry> entries = zip.entries(); entries.hasMoreElements();) {
        ZipEntry entry = entries.nextElement();
        String name = entry.getName();
        if (entry.isDirectory() || !(name.equals(file) || name.startsWith(folder))) continue;
        Path target = root.resolve(name.substring(APK_FOLDER.length())).normalize();
        if (!target.startsWith(root)) continue;  // an entry name that climbs out of the folder
        if (Files.isRegularFile(target) && Files.size(target) == entry.getSize()) continue;
        Files.createDirectories(target.getParent());
        try (InputStream in = zip.getInputStream(entry)) {
          Files.copy(in, target, StandardCopyOption.REPLACE_EXISTING);
        }
        copied++;
      }
      if (copied > 0) WebLog.info("Unpacked " + copied + " file(s) of assets/" + top + " for the web engine");
    } catch (IOException e) {
      WebLog.warn("Could not unpack assets/" + top + ": " + e.getMessage());
    }
  }
}
