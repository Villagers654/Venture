package libcore.io;

import java.lang.reflect.Field;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Objects;
import sun.misc.Unsafe;

/**
 * Android's byte-array and raw-address accessors. Protobuf takes this class as
 * proof of Android and then requires the raw-address overloads: without them,
 * versions 3.19 and later (in Tink, which EOS uses) fail in their static
 * initializer instead of falling back.
 */
public final class Memory {
  private static final Unsafe UNSAFE = unsafe();

  private Memory() {}

  private static Unsafe unsafe() {
    try {
      Field field = Unsafe.class.getDeclaredField("theUnsafe");
      field.setAccessible(true);
      return (Unsafe) field.get(null);
    } catch (ReflectiveOperationException e) {
      throw new ExceptionInInitializerError(e);
    }
  }

  public static byte peekByte(long address) { return UNSAFE.getByte(address); }
  public static void pokeByte(long address, byte value) { UNSAFE.putByte(address, value); }

  public static short peekShort(long address, boolean swap) {
    short value = UNSAFE.getShort(address);
    return swap ? Short.reverseBytes(value) : value;
  }

  public static int peekInt(long address, boolean swap) {
    int value = UNSAFE.getInt(address);
    return swap ? Integer.reverseBytes(value) : value;
  }

  public static long peekLong(long address, boolean swap) {
    long value = UNSAFE.getLong(address);
    return swap ? Long.reverseBytes(value) : value;
  }

  public static void pokeShort(long address, short value, boolean swap) {
    UNSAFE.putShort(address, swap ? Short.reverseBytes(value) : value);
  }

  public static void pokeInt(long address, int value, boolean swap) {
    UNSAFE.putInt(address, swap ? Integer.reverseBytes(value) : value);
  }

  public static void pokeLong(long address, long value, boolean swap) {
    UNSAFE.putLong(address, swap ? Long.reverseBytes(value) : value);
  }

  public static void peekByteArray(long address, byte[] dst, int offset, int count) {
    Objects.checkFromIndexSize(offset, count, dst.length);
    UNSAFE.copyMemory(null, address, dst, Unsafe.ARRAY_BYTE_BASE_OFFSET + offset, count);
  }

  public static void pokeByteArray(long address, byte[] src, int offset, int count) {
    Objects.checkFromIndexSize(offset, count, src.length);
    UNSAFE.copyMemory(src, Unsafe.ARRAY_BYTE_BASE_OFFSET + offset, null, address, count);
  }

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
