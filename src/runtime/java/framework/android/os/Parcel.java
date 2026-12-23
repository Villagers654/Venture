package android.os;

import android.util.SparseArray;
import android.util.SparseBooleanArray;
import java.util.ArrayList;

/** In-process parcel. Deliberately not a Binder wire-format implementation. */
public final class Parcel {
  private final ArrayList<Object> values = new ArrayList<>();
  private int position;
  public static Parcel obtain() {
    return new Parcel();
  }
  public void recycle() {
    values.clear();
    position = 0;
  }
  public int dataPosition() {
    return position;
  }
  public int dataSize() {
    return values.size();
  }
  public int dataAvail() {
    return values.size() - position;
  }
  public void setDataPosition(int p) {
    if (p < 0 || p > values.size())
      throw new IndexOutOfBoundsException();
    position = p;
  }
  private void put(Object v) {
    if (position == values.size())
      values.add(v);
    else
      values.set(position, v);
    ++position;
  }
  private Object get() {
    return values.get(position++);
  }
  public void writeInt(int v) {
    put(v);
  }
  public int readInt() {
    return (Integer) get();
  }
  public void writeBoolean(boolean v) { writeInt(v ? 1 : 0); }
  public boolean readBoolean() { return readInt() != 0; }
  public void writeByte(byte v) { writeInt(v); }
  public byte readByte() { return (byte) readInt(); }
  public void writeLong(long v) {
    put(v);
  }
  public long readLong() {
    return (Long) get();
  }
  public void writeFloat(float v) {
    put(v);
  }
  public float readFloat() {
    return (Float) get();
  }
  public void writeDouble(double v) {
    put(v);
  }
  public double readDouble() {
    return (Double) get();
  }
  public void writeString(String v) {
    put(v);
  }
  public String readString() {
    return (String) get();
  }
  public void writeStrongBinder(IBinder binder) { put(binder); }
  public IBinder readStrongBinder() { return (IBinder) get(); }
  public void writeInterfaceToken(String descriptor) { writeString(descriptor); }
  public void enforceInterface(String descriptor) {
    if (!java.util.Objects.equals(descriptor, readString()))
      throw new SecurityException("Binder interface mismatch");
  }
  // Each slot owns a snapshot. Read directly into a caller's buffer
  // without exposing that snapshot or allocating an intermediate clone.
  private void readArray(Object target) {
    Object source = get();
    int length = source == null ? -1 : java.lang.reflect.Array.getLength(source);
    if (length != java.lang.reflect.Array.getLength(target))
      throw new RuntimeException("bad array lengths");
    System.arraycopy(source, 0, target, 0, length);
  }
  public void writeByteArray(byte[] v) {
    put(v == null ? null : v.clone());
  }
  public void writeByteArray(byte[] v, int offset, int length) {
    if (v == null) {
      put(null);
      return;
    }
    if (offset < 0 || length < 0 || offset > v.length - length) throw new ArrayIndexOutOfBoundsException();
    put(java.util.Arrays.copyOfRange(v, offset, offset + length));
  }
  public void readByteArray(byte[] v) { readArray(v); }
  public byte[] createByteArray() {
    byte[] v = (byte[]) get();
    return v == null ? null : v.clone();
  }
  public void writeBooleanArray(boolean[] v) { put(v == null ? null : v.clone()); }
  public boolean[] createBooleanArray() {
    boolean[] v = (boolean[]) get();
    return v == null ? null : v.clone();
  }
  public void readBooleanArray(boolean[] v) { readArray(v); }
  public void writeCharArray(char[] v) { put(v == null ? null : v.clone()); }
  public char[] createCharArray() {
    char[] v = (char[]) get();
    return v == null ? null : v.clone();
  }
  public void readCharArray(char[] v) { readArray(v); }
  public void writeIntArray(int[] v) { put(v == null ? null : v.clone()); }
  public int[] createIntArray() {
    int[] v = (int[]) get();
    return v == null ? null : v.clone();
  }
  public void readIntArray(int[] v) { readArray(v); }
  public void writeLongArray(long[] v) { put(v == null ? null : v.clone()); }
  public long[] createLongArray() {
    long[] v = (long[]) get();
    return v == null ? null : v.clone();
  }
  public void readLongArray(long[] v) { readArray(v); }
  public void writeFloatArray(float[] v) { put(v == null ? null : v.clone()); }
  public float[] createFloatArray() {
    float[] v = (float[]) get();
    return v == null ? null : v.clone();
  }
  public void readFloatArray(float[] v) { readArray(v); }
  public void writeDoubleArray(double[] v) { put(v == null ? null : v.clone()); }
  public double[] createDoubleArray() {
    double[] v = (double[]) get();
    return v == null ? null : v.clone();
  }
  public void readDoubleArray(double[] v) { readArray(v); }
  public void writeStringArray(String[] v) {
    put(v == null ? null : v.clone());
  }
  public void readStringArray(String[] v) { readArray(v); }
  public String[] createStringArray() {
    String[] v = (String[]) get();
    return v == null ? null : v.clone();
  }
  // Sparse values follow the same in-process rules as the individual writes.
  // Array and Bundle slots own snapshots. Other parcelables remain live references.
  @SuppressWarnings("unchecked")
  private static <T> SparseArray<T> copySparseArray(SparseArray<T> source) {
    if (source == null) return null;
    int n = source.size();
    var copy = new SparseArray<T>(n);
    for (int i = 0; i < n; ++i) {
      Object value = source.valueAt(i);
      if (value != null && value.getClass().isArray()) {
        int length = java.lang.reflect.Array.getLength(value);
        Object array = java.lang.reflect.Array.newInstance(value.getClass().getComponentType(), length);
        System.arraycopy(value, 0, array, 0, length);
        value = array;
      } else if (value != null && value.getClass() == Bundle.class) {
        value = new Bundle((Bundle) value);
      }
      copy.append(source.keyAt(i), (T) value);
    }
    return copy;
  }
  public <T> void writeSparseArray(SparseArray<T> value) { put(copySparseArray(value)); }
  @SuppressWarnings("unchecked")
  public <T> SparseArray<T> readSparseArray(ClassLoader loader) {
    return copySparseArray((SparseArray<T>) get());
  }
  public void writeSparseBooleanArray(SparseBooleanArray value) {
    if (value == null) { put(null); return; }
    int n = value.size();
    var copy = new SparseBooleanArray(n);
    for (int i = 0; i < n; ++i) copy.append(value.keyAt(i), value.valueAt(i));
    put(copy);
  }
  public SparseBooleanArray readSparseBooleanArray() {
    var value = (SparseBooleanArray) get();
    return value == null ? null : value.clone();
  }
  public void writeBundle(Bundle v) {
    put(v == null ? null : new Bundle(v));
  }
  public Bundle readBundle() {
    Bundle v = (Bundle) get();
    return v == null ? null : new Bundle(v);
  }
  public Bundle readBundle(ClassLoader loader) {
    return readBundle();
  }
  public void writeParcelable(Parcelable value, int flags) {
    put(value);
  }
  @SuppressWarnings("unchecked")
  public <T extends Parcelable> T readParcelable(ClassLoader loader) {
    return (T) get();
  }
  public void writeNoException() {
    writeInt(0);
  }
  public void readException() {
    int code = readInt();
    if (code != 0)
      throw new IllegalStateException("Parcel exception " + code);
  }
  public byte[] marshall() {
    throw new UnsupportedOperationException("Cross-process parcels are unavailable");
  }
  public void writeMap(java.util.Map map) { put(map == null ? null : new java.util.HashMap<>(map)); }
  @SuppressWarnings({"rawtypes", "unchecked"})
  public java.util.HashMap readHashMap(ClassLoader loader) {
    Object value = get();
    return value == null ? null : new java.util.HashMap((java.util.Map) value);
  }
}
