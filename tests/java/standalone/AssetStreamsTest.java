import android.content.res.AssetFileDescriptor;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import java.io.*;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;

public class AssetStreamsTest {
  private static int checks;
  private static void check(boolean ok) {
    if (!ok) throw new AssertionError("asset check " + checks);
    ++checks;
  }
  private static byte[] bytes(String value) { return value.getBytes(StandardCharsets.US_ASCII); }
  private static void equal(byte[] data, String value) { check(Arrays.equals(data, bytes(value))); }
  private static ParcelFileDescriptor open(Path p) throws IOException {
    return ParcelFileDescriptor.open(p.toFile(), ParcelFileDescriptor.MODE_READ_ONLY);
  }

  private static void bounded(Path file) throws Exception {
    Files.write(file, bytes("prefixCONTENTSsuffix"));
    var extras = new Bundle();
    extras.putString("name", "ordinary");
    try (var fd = open(file);
         var asset = new AssetFileDescriptor(fd, 6, 8, extras);
         var in = asset.createInputStream()) {
      check(asset.getLength() == 8 && asset.getStartOffset() == 6);
      check(asset.getExtras().getString("name").equals("ordinary"));
      check(in.available() == 8 && in.getChannel().position() == 6);
      check(in.read() == 'C');
      equal(in.readNBytes(3), "ONT");
      check(in.skip(-5) == 0);
      equal(in.readAllBytes(), "ENTS");
      check(in.getChannel().position() == 14);
      check(in.read() == -1 && in.read(new byte[0]) == 0);
      check(in.skip(100) == 0 && in.available() == 0);
    }
    try (var asset = new AssetFileDescriptor(open(file), 6, 0);
         var in = asset.createInputStream()) {
      check(in.read() == -1 && in.read(new byte[0]) == 0 && in.readAllBytes().length == 0);
    }
    try (var asset = new AssetFileDescriptor(open(file), 6, Long.MAX_VALUE);
         var in = asset.createInputStream()) {
      equal(in.readNBytes(Integer.MAX_VALUE), "CONTENTSsuffix");
      check(in.readAllBytes().length == 0);
    }
    try (var fd = open(file);
         var asset = new AssetFileDescriptor(fd, 0, AssetFileDescriptor.UNKNOWN_LENGTH);
         var input = asset.createInputStream()) {
      check(asset.getDeclaredLength() == -1 && asset.getLength() == 20);
      equal(input.readAllBytes(), "prefixCONTENTSsuffix");
    }
  }

  private static void write(Path file) throws Exception {
    var fd = ParcelFileDescriptor.open(file.toFile(), ParcelFileDescriptor.MODE_READ_WRITE);
    try (var asset = new AssetFileDescriptor(fd, 6, 8);
         var out = asset.createOutputStream()) {
      check(out.getChannel().position() == 6);
      out.write('A');
      out.write(bytes(".BC."), 1, 2);
      check(out.getChannel().position() == 9);
      out.write(bytes("DEFGHlong"));
      out.write('X');
      check(out.getChannel().position() == 14);
    }
    check(!fd.getFileDescriptor().valid());
    equal(Files.readAllBytes(file), "prefixABCDEFGHsuffix");
  }

  private static void append(Path file) throws Exception {
    Files.write(file, bytes("old"));
    int mode = ParcelFileDescriptor.parseMode("wa");
    try (var first = ParcelFileDescriptor.open(file.toFile(), mode);
         var second = ParcelFileDescriptor.open(file.toFile(), mode);
         var asset = new AssetFileDescriptor(second, 0, AssetFileDescriptor.UNKNOWN_LENGTH);
         var one = new FileOutputStream(first.getFileDescriptor());
         var two = asset.createOutputStream()) {
      check(first.getStatSize() == 3);
      one.write('1');
      two.write(bytes("23"));
      one.getChannel().position(0);
      one.getChannel().write(ByteBuffer.wrap(bytes("4")));
      two.write('5');
      check(first.getStatSize() == 8);
    }
    equal(Files.readAllBytes(file), "old12345");
    try (var fd = ParcelFileDescriptor.open(file.toFile(), mode);
         var part = new AssetFileDescriptor(fd, 1, 2)) {
      try (var ignored = part.createOutputStream()) {
        throw new AssertionError("bounded append");
      } catch (IOException expected) {
        check(fd.getFileDescriptor().valid());
      }
    }
    equal(Files.readAllBytes(file), "old12345");
  }

  private static void changes(Path file) throws Exception {
    Files.write(file, bytes("beforeabcdefafter"));
    try (var asset = new AssetFileDescriptor(open(file), 6, 6);
         var in = asset.createInputStream();
         var writer = ParcelFileDescriptor.open(file.toFile(), ParcelFileDescriptor.MODE_READ_WRITE);
         var part = new AssetFileDescriptor(writer, 8, 3);
         var out = part.createOutputStream()) {
      check(in.read() == 'a' && in.read() == 'b');
      out.write(bytes("XYZ"));
      equal(in.readNBytes(3), "XYZ");
      check(in.read() == 'f' && in.read() == -1);
      check(out.getChannel().position() == 11);
    }
    equal(Files.readAllBytes(file), "beforeabXYZfafter");
    Files.write(file, bytes("headabcdefghitail"));
    try (var fd = open(file);
         var asset = new AssetFileDescriptor(fd, 4, 9);
         var in = asset.createInputStream();
         var edit = new RandomAccessFile(file.toFile(), "rw")) {
      check(in.read() == 'a' && in.read() == 'b');
      edit.setLength(6);
      check(in.read() == -1);
      edit.seek(6);
      edit.write(bytes("XYZ0123end"));
      equal(in.readAllBytes(), "XYZ0123");
    }
  }

  // Extend after readAllBytes has obtained its size estimate.
  private static void growth(Path file) throws Exception {
    byte[] data = new byte[150123];
    new java.util.Random(231).nextBytes(data);
    Files.write(file, Arrays.copyOf(data, 103));
    try (var edit = new RandomAccessFile(file.toFile(), "rw");
         var asset = new AssetFileDescriptor(open(file), 3, 150000);
         var in = new AssetFileDescriptor.AutoCloseInputStream(asset) {
           private boolean extended;
           @Override public int read(byte[] b, int off, int len) throws IOException {
             int n = super.read(b, off, len);
             if (!extended) {
               edit.seek(103);
               edit.write(data, 103, data.length - 103);
               extended = true;
             }
             return n;
           }
         }) {
      check(Arrays.equals(in.readAllBytes(), Arrays.copyOfRange(data, 3, 150003)));
      check(in.read() == -1 && in.getChannel().position() == 150003);
    }
  }

  private static void transferBoundaries(Path file) throws Exception {
    byte[] data = new byte[131089];
    new java.util.Random(180).nextBytes(data);
    Files.write(file, data);
    for (int size : new int[]{8191, 8192, 32767, 32768, 32769, 65535, 65536, 65537, 131072}) {
      try (var descriptor = new AssetFileDescriptor(open(file), 3, size);
           var in = descriptor.createInputStream()) {
        var out = new ByteArrayOutputStream();
        check(in.transferTo(out) == size && in.read() == -1);
        check(Arrays.equals(out.toByteArray(), Arrays.copyOfRange(data, 3, size + 3)));
      }
    }
    try (var descriptor = new AssetFileDescriptor(open(file), 3, 65537);
         var in = new AssetFileDescriptor.AutoCloseInputStream(descriptor) {
           @Override public int read(byte[] bytes, int off, int len) throws IOException {
             int n = super.read(bytes, off, len);
             for (int i = 0; i < n; ++i) bytes[off + i] ^= 1;
             return n;
           }
         }) {
      var out = new ByteArrayOutputStream();
      check(in.transferTo(out) == 65537);
      for (int i = 3; i < 65540; ++i) data[i] ^= 1;
      check(Arrays.equals(out.toByteArray(), Arrays.copyOfRange(data, 3, 65540)));
    }
  }

  public static void main(String[] args) throws Exception {
    Path p = Files.createTempFile("asset-stream", ".dat");
    try {
      bounded(p);
      write(p);
      append(p);
      changes(p);
      growth(p);
      transferBoundaries(p);
      System.out.println("CASES asset checks " + checks);
    } finally {
      Files.deleteIfExists(p);
    }
  }
}
