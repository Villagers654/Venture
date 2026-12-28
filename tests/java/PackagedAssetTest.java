package android.content.res;

import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import java.io.*;
import java.nio.ByteBuffer;
import java.nio.channels.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.concurrent.atomic.AtomicReference;

public class PackagedAssetTest {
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
  private static void read(Path file) throws Exception {
    Files.write(file, bytes("prefixCONTENTSsuffix"));
    var extras = new Bundle();
    extras.putString("name", "sample");
    try (var fd = open(file);
         var asset = new AssetFileDescriptor(fd, 6, 8, extras).packageAsset();
         var input = asset.createInputStream()) {
      check(asset.getDeclaredLength() == 8 && asset.getLength() == 8 && asset.getStartOffset() == 6);
      check(asset.getExtras().getString("name").equals("sample"));
      check(AssetFileDescriptor.CREATOR.newArray(4).length == 4);
      check(asset.toString().contains("start=6 len=8"));
      check(!input.markSupported());
      check(input.available() == 8);
      check(input.read() == 'C');
      FileChannel channel = input.getChannel();
      check(channel == input.getChannel() && channel.position() == 7 && channel.size() == 8);
      check(channel.position(8) == channel);
      check(input.read() == 'N');
      check(input.available() == 5);
      var dst = ByteBuffer.allocateDirect(13);
      dst.position(3);
      check(channel.read(dst, 11) == 3);
      check(dst.limit() == 13 && dst.position() == 6 && dst.get(3) == 'N' && dst.get(5) == 'S');
      check(input.available() == 5 && channel.position() == 9);
      check(channel.read(dst, 5) == -1 && channel.read(dst, 14) == -1);
      check(channel.read(dst) == 5 && dst.position() == 11 && dst.limit() == 13);
      check(channel.position() == 14 && channel.read(dst) == -1);
      check(channel.read(ByteBuffer.allocate(0)) == 0);
      check(input.read() == -1 && input.read(new byte[0]) == 0);
      check(input.skip(5) == 0 && input.available() == 0);

      channel.position(6);
      var untouched = ByteBuffer.allocate(3);
      try {
        channel.read(new ByteBuffer[]{untouched, untouched.asReadOnlyBuffer()});
        throw new AssertionError("read-only destination");
      } catch (IllegalArgumentException expected) {
        check(channel.position() == 6 && untouched.position() == 0);
      }
      try {
        channel.read(new ByteBuffer[]{untouched, null});
        throw new AssertionError("null destination");
      } catch (NullPointerException expected) {
        check(channel.position() == 6 && untouched.position() == 0);
      }
      ByteBuffer a = ByteBuffer.allocate(4), b = ByteBuffer.allocate(3), c = ByteBuffer.allocate(9);
      check(channel.read(new ByteBuffer[]{a, b, c}, 1, 2) == 8);
      check(a.position() == 0 && b.position() == 3 && c.position() == 5 && c.limit() == 9);
      equal(b.array(), "CON");
      equal(Arrays.copyOf(c.array(), c.position()), "TENTS");
      channel.position(6);
      check(input.skip(-1) == 0 && input.skip(2) == 2);
      equal(input.readNBytes(3), "NTE");
      byte[] part = new byte[12];
      check(input.readNBytes(part, 3, 8) == 3);
      equal(Arrays.copyOfRange(part, 3, 6), "NTS");
      channel.position(6);
      equal(input.readAllBytes(), "CONTENTS");
      channel.position(9);
      var copy = new ByteArrayOutputStream();
      check(channel.transferTo(12, 1000, Channels.newChannel(copy)) == 2);
      check(channel.position() == 9);
      equal(copy.toByteArray(), "TS");
      copy.reset();
      check(input.transferTo(copy) == 5);
      equal(copy.toByteArray(), "TENTS");
      check(input.skip(Long.MAX_VALUE) == 0);
    }
  }
  private static void overlapping(Path file) throws Exception {
    try (var fd = open(file);
         var first = new AssetFileDescriptor(fd, 6, 5).packageAsset();
         var second = new AssetFileDescriptor(fd, 9, 5).packageAsset();
         var one = first.createInputStream();
         var two = second.createInputStream()) {
      equal(one.readNBytes(2), "CO");
      equal(two.readNBytes(2), "TE");
      check(two.getChannel().position() == 11 && one.getChannel().position() == 8);
      equal(one.readAllBytes(), "NTE");
      equal(two.readAllBytes(), "NTS");
      two.getChannel().close();
      check(!two.getChannel().isOpen() && !fd.getFileDescriptor().valid());
    }

    try (var fd = open(file);
         var asset = new AssetFileDescriptor(fd, 6, 0).packageAsset();
         var input = asset.createInputStream()) {
      check(input.read() == -1 && input.read(new byte[0]) == 0);
      check(input.getChannel().read(ByteBuffer.allocate(3)) == -1);
      check(input.skip(Long.MAX_VALUE) == 0);
    }
  }

  private static void readOnly(Path file) throws Exception {
    Files.write(file, bytes("old12345"));
    try (var fd = open(file);
         var asset = new AssetFileDescriptor(fd, 3, 3).packageAsset();
         var input = asset.createInputStream()) {
      var channel = input.getChannel();
      check(channel.size() == 3 && input.available() == 3);
      try {
        channel.position(2);
        throw new AssertionError("early seek");
      } catch (IllegalArgumentException expected) {
        check(channel.position() == 3);
      }
      try {
        channel.write(ByteBuffer.allocate(3));
        throw new AssertionError("writable input");
      } catch (NonWritableChannelException expected) {
        check(channel.position() == 3);
      }
      var copied = new ByteArrayOutputStream();
      check(channel.transferTo(2, 10, Channels.newChannel(copied)) == 0);
      check(channel.transferTo(3, Long.MAX_VALUE, Channels.newChannel(copied)) == 3);
      equal(copied.toByteArray(), "123");
      channel.close();
      try {
        input.read();
        throw new AssertionError("closed reader");
      } catch (IOException expected) {
        check(!channel.isOpen());
      }
    }
  }

  private static void positions(Path file) throws Exception {
    Files.write(file, bytes("headabcdefghitail"));
    try (var fd = open(file);
         var asset = new AssetFileDescriptor(fd, 4, 9).packageAsset();
         var in = asset.createInputStream();
         var raw = new FileInputStream(in.getFD())) {
      // Moving an independently obtained stream must never expose the prefix
      // or suffix through the bounded stream.
      raw.getChannel().position(0);
      check(in.read() == 'a' && in.read() == 'b');
      raw.getChannel().position(12);
      equal(in.readNBytes(3), "cde");
      check(raw.read() == 'i' && in.getChannel().position() == 9);
      equal(in.readAllBytes(), "fghi");
      check(in.read() == -1);
    }
    try (var fd = open(file);
         var asset = new AssetFileDescriptor(fd, Long.MAX_VALUE - 3, Long.MAX_VALUE).packageAsset();
         var in = asset.createInputStream()) {
      check(in.available() == 3);
      check(in.skip(Long.MAX_VALUE) == 3);
      check(in.getChannel().position() == Long.MAX_VALUE && in.available() == 0);
      check(in.read() == -1);
    }
  }

  private static void bulk(Path file) throws Exception {
    byte[] input = new byte[65579];
    for (int i = 0; i < input.length; ++i) input[i] = (byte) (i * 71);
    Files.write(file, input);
    try (var fd = open(file);
         var asset = new AssetFileDescriptor(fd, 19, 65536).packageAsset();
         var in = asset.createInputStream()) {
      check(Arrays.equals(in.readAllBytes(), Arrays.copyOfRange(input, 19, 19 + 65536)));
      check(in.available() == 0);
      in.getChannel().position(19);
      check(in.skip(Long.MAX_VALUE) == 65536);
      check(in.read() == -1);
      in.getChannel().position(19);
      check(in.read() == (input[19] & 255));
    }
    try (var fd = open(file);
         var asset = new AssetFileDescriptor(fd, 65537, 14000).packageAsset();
         var in = asset.createInputStream()) {
      check(Arrays.equals(in.readNBytes(14000), Arrays.copyOfRange(input, 65537, input.length)));
      check(in.read() == -1);
    }
    try (var fd = open(file);
         var asset = new AssetFileDescriptor(fd, 19, 65536).packageAsset();
         var a = asset.createInputStream();
         var b = asset.createInputStream()) {
      AtomicReference<Throwable> fail = new AtomicReference<>();
      Thread reader = new Thread(() -> {
        try {
          for (int i = 19; i < 65555; ++i)
            if (b.read() != (input[i] & 255)) throw new AssertionError(i);
        } catch (Throwable t) {
          fail.set(t);
        }
      });
      reader.start();
      for (int i = 19; i < 65555; i += 1024)
        check(Arrays.equals(a.readNBytes(1024), Arrays.copyOfRange(input, i, i + 1024)));
      reader.join();
      if (fail.get() != null) throw new AssertionError(fail.get());
      check(a.read() == -1 && b.read() == -1);
    }
  }

  private static void transfers(Path file) throws Exception {
    int size = 150_013;
    byte[] data = new byte[2 * size + 73];
    new java.util.Random(171).nextBytes(data);
    Files.write(file, data);
    try (var fd = open(file);
         var first = new AssetFileDescriptor(fd, 13, size).packageAsset();
         var second = new AssetFileDescriptor(fd, size + 41, size).packageAsset();
         var a = first.createInputStream();
         var b = second.createInputStream()) {
      var left = new ByteArrayOutputStream();
      var right = new ByteArrayOutputStream();
      check(a.transferTo(new OutputStream() {
        public void write(int value) { throw new AssertionError(); }
        public void write(byte[] bytes, int offset, int count) throws IOException {
          if (left.size() == 0) {
            check(b.transferTo(right) == size);
            b.getChannel().position(second.getStartOffset());
            check(Arrays.equals(b.readNBytes(97), Arrays.copyOfRange(data, size + 41, size + 138)));
          }
          left.write(bytes, offset, count);
        }
      }) == size);
      check(Arrays.equals(left.toByteArray(), Arrays.copyOfRange(data, 13, size + 13)));
      check(Arrays.equals(right.toByteArray(), Arrays.copyOfRange(data, size + 41, 2 * size + 41)));
      check(a.read() == -1 && a.getChannel().position() == size + 13);
      var failure = new IOException("destination closed");
      a.getChannel().position(13);
      try {
        a.transferTo(new OutputStream() {
          public void write(int value) throws IOException { throw failure; }
        });
        throw new AssertionError("destination error was swallowed");
      } catch (IOException e) {
        check(e == failure);
      }
      left.reset();
      a.getChannel().position(13);
      check(a.transferTo(left) == size);
      check(Arrays.equals(left.toByteArray(), Arrays.copyOfRange(data, 13, size + 13)));
    }
  }

  private static void transferBoundaries(Path file) throws Exception {
    byte[] data = new byte[131089];
    new java.util.Random(180).nextBytes(data);
    Files.write(file, data);
    for (int size : new int[]{8191, 8192, 32767, 32768, 32769, 65535, 65536, 65537, 131072}) {
      try (var descriptor = new AssetFileDescriptor(open(file), 3, size).packageAsset();
           var in = descriptor.createInputStream()) {
        var out = new ByteArrayOutputStream();
        check(in.transferTo(out) == size && in.read() == -1);
        check(Arrays.equals(out.toByteArray(), Arrays.copyOfRange(data, 3, size + 3)));
      }
    }
    try (var descriptor = new AssetFileDescriptor(open(file), 3, 65537).packageAsset();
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

  private static void fileTransfers(Path file) throws Exception {
    byte[] data = new byte[150103];
    new java.util.Random(239).nextBytes(data);
    Files.write(file, data);
    Path target = Files.createTempFile("asset-copy", ".dat");
    try {
      for (int size : new int[]{32767, 32768, 65537, data.length + 100}) {
        Files.write(target, bytes("old"));
        int n = Math.min(size, data.length - 20);
        try (var entry = new AssetFileDescriptor(open(file), 13, size + 7).packageAsset();
             var in = entry.createInputStream();
             var out = new FileOutputStream(target.toFile(), true)) {
          check(in.read() == (data[13] & 255) && in.skip(6) == 6);
          check(in.transferTo(out) == n);
          check(in.getChannel().position() == 20 + n && in.read() == -1);
          check(in.transferTo(out) == 0);
          check(out.getChannel().position() == 3 + n);
        }
        byte[] copy = Files.readAllBytes(target);
        check(copy.length == n + 3 && Arrays.equals(copy, 0, 3, bytes("old"), 0, 3));
        check(Arrays.equals(copy, 3, copy.length, data, 20, 20 + n));
      }

      int[] writes = {0};
      try (var entry = new AssetFileDescriptor(open(file), 11, 65536).packageAsset();
           var in = entry.createInputStream();
           var out = new FileOutputStream(target.toFile()) {
             @Override public void write(byte[] buffer, int off, int count) throws IOException {
               ++writes[0];
               check(count <= 8192);
               super.write(buffer, off, count);
             }
           }) {
        check(in.transferTo(out) == 65536);
      }
      check(writes[0] == 8);
      check(Arrays.equals(Files.readAllBytes(target), Arrays.copyOfRange(data, 11, 65547)));
    } finally {
      Files.deleteIfExists(target);
    }
  }

  public static void main(String[] args) throws Exception {
    Path p = Files.createTempFile("asset-stream", ".dat");
    try {
      read(p);
      overlapping(p);
      readOnly(p);
      positions(p);
      bulk(p);
      transfers(p);
      transferBoundaries(p);
      fileTransfers(p);
      System.out.println("CASES packaged asset checks " + checks);
    } finally {
      Files.deleteIfExists(p);
    }
  }
}
