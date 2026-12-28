package libcore.io;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/**
 * Android byte-array accessors. Firebase Auth resolves Memory.class before
 * probing for Android's raw-address overloads. Leave those overloads absent
 * so callers use their portable fallback on the host JVM.
 */
public final class Memory {
  private Memory() {}

  public static short peekShort(byte[] src, int offset, ByteOrder order) {
    return ByteBuffer.wrap(src).order(order).getShort(offset);
  }

  public static int peekInt(byte[] src, int offset, ByteOrder order) {
    return ByteBuffer.wrap(src).order(order).getInt(offset);
  }

  public static long peekLong(byte[] src, int offset, ByteOrder order) {
    return ByteBuffer.wrap(src).order(order).getLong(offset);
  }

  public static void pokeShort(byte[] dst, int offset, short value, ByteOrder order) {
    ByteBuffer.wrap(dst).order(order).putShort(offset, value);
  }

  public static void pokeInt(byte[] dst, int offset, int value, ByteOrder order) {
    ByteBuffer.wrap(dst).order(order).putInt(offset, value);
  }

  public static void pokeLong(byte[] dst, int offset, long value, ByteOrder order) {
    ByteBuffer.wrap(dst).order(order).putLong(offset, value);
  }
}
