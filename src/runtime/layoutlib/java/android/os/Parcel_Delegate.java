package android.os;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Objects;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicLong;

/**
 * In-process backing for layoutlib's Parcel. AOSP handles Bundle, Parcelable
 * and lazy values itself, including patching lengths and copying byte ranges.
 * Media3 marshals its subtitle cues this way even without a Binder service.
 */
public final class Parcel_Delegate {
  private static final AtomicLong next = new AtomicLong();
  private static final ConcurrentHashMap<Long, Parcel_Delegate> parcels = new ConcurrentHashMap<>();
  private ByteBuffer bytes = allocate(0);
  private int size;

  private static ByteBuffer allocate(int n) {
    return ByteBuffer.allocate(n).order(ByteOrder.LITTLE_ENDIAN);
  }
  private static Parcel_Delegate get(long id) {
    return Objects.requireNonNull(parcels.get(id), "released parcel");
  }
  private void reserve(int n) {
    if (n > bytes.capacity()) {
      ByteBuffer larger = allocate(Math.max(n, Math.max(64, bytes.capacity() * 2)));
      larger.put(bytes.array(), 0, size).position(bytes.position());
      bytes = larger;
    }
  }
  private ByteBuffer write(int n) {
    int end = Math.addExact(bytes.position(), n);
    reserve(end);
    size = Math.max(size, end);
    return bytes;
  }
  private ByteBuffer read(int n) {
    Objects.checkFromIndexSize(bytes.position(), n, size);
    return bytes;
  }
  private static int padded(int n) {
    return Math.addExact(n, 3) & ~3;
  }
  private void putBytes(byte[] data, int offset, int length, int terminator) {
    int count = padded(Math.addExact(length, terminator));
    write(count).put(data, offset, length);
    for (int i = length; i < count; i++) bytes.put((byte) 0);
  }
  private byte[] takeBytes(int length, int terminator) {
    int count = padded(Math.addExact(length, terminator));
    int start = read(count).position();
    bytes.position(start + count);
    return Arrays.copyOfRange(bytes.array(), start, start + length);
  }

  static long nativeCreate() {
    long id = next.incrementAndGet();
    parcels.put(id, new Parcel_Delegate());
    return id;
  }
  static void nativeDestroy(long id) { parcels.remove(id); }
  static void nativeFreeBuffer(long id) {
    var p = get(id);
    p.bytes = allocate(0);
    p.size = 0;
  }
  static int nativeDataSize(long id) { return get(id).size; }
  static int nativeDataAvail(long id) { return nativeDataSize(id) - nativeDataPosition(id); }
  static int nativeDataPosition(long id) { return get(id).bytes.position(); }
  static int nativeDataCapacity(long id) { return get(id).bytes.capacity(); }
  static void nativeSetDataCapacity(long id, int n) { get(id).reserve(n); }
  static void nativeSetDataPosition(long id, int pos) {
    var p = get(id);
    Objects.checkFromIndexSize(pos, 0, p.size);
    p.bytes.position(pos);
  }
  static void nativeSetDataSize(long id, int n) {
    var p = get(id);
    if (n < 0) throw new IllegalArgumentException();
    p.reserve(n);
    if (n > p.size) Arrays.fill(p.bytes.array(), p.size, n, (byte) 0);
    p.size = n;
    if (p.bytes.position() > n) p.bytes.position(n);
  }
  static int nativeWriteInt(long id, int v) { get(id).write(4).putInt(v); return 0; }
  static int nativeWriteLong(long id, long v) { get(id).write(8).putLong(v); return 0; }
  static int nativeWriteFloat(long id, float v) { get(id).write(4).putFloat(v); return 0; }
  static int nativeWriteDouble(long id, double v) { get(id).write(8).putDouble(v); return 0; }
  static int nativeReadInt(long id) { return get(id).read(4).getInt(); }
  static long nativeReadLong(long id) { return get(id).read(8).getLong(); }
  static float nativeReadFloat(long id) { return get(id).read(4).getFloat(); }
  static double nativeReadDouble(long id) { return get(id).read(8).getDouble(); }

  static void nativeWriteByteArray(long id, byte[] data, int off, int len) {
    Objects.checkFromIndexSize(off, len, data.length);
    nativeWriteInt(id, len);
    get(id).putBytes(data, off, len, 0);
  }
  static byte[] nativeCreateByteArray(long id) {
    int len = nativeReadInt(id);
    return len < 0 ? null : get(id).takeBytes(len, 0);
  }
  static boolean nativeReadByteArray(long id, byte[] dst, int len) {
    if (nativeReadInt(id) != len) return false;
    System.arraycopy(get(id).takeBytes(len, 0), 0, dst, 0, len);
    return true;
  }
  static void nativeWriteString8(long id, String s) {
    if (s == null) { nativeWriteInt(id, -1); return; }
    byte[] data = s.getBytes(StandardCharsets.UTF_8);
    nativeWriteInt(id, data.length);
    get(id).putBytes(data, 0, data.length, 1);
  }
  static String nativeReadString8(long id) {
    int n = nativeReadInt(id);
    return n < 0 ? null : new String(get(id).takeBytes(n, 1), StandardCharsets.UTF_8);
  }
  static void nativeWriteString16(long id, String s) {
    if (s == null) { nativeWriteInt(id, -1); return; }
    byte[] data = s.getBytes(StandardCharsets.UTF_16LE);
    nativeWriteInt(id, s.length());
    get(id).putBytes(data, 0, data.length, 2);
  }
  static String nativeReadString16(long id) {
    int n = nativeReadInt(id);
    return n < 0 ? null : new String(get(id).takeBytes(Math.multiplyExact(n, 2), 2), StandardCharsets.UTF_16LE);
  }
  static byte[] nativeMarshall(long id) {
    var p = get(id);
    return Arrays.copyOf(p.bytes.array(), p.size);
  }
  static void nativeUnmarshall(long id, byte[] data, int off, int len) {
    Objects.checkFromIndexSize(off, len, data.length);
    nativeSetDataSize(id, len);
    get(id).bytes.position(0).put(data, off, len);
  }
  static void nativeAppendFrom(long id, long from, int off, int len) {
    var src = get(from);
    Objects.checkFromIndexSize(off, len, src.size);
    get(id).write(len).put(src.bytes.array(), off, len);
  }
}
