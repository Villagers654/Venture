package android.os;

import android.util.SparseArray;
import android.util.SparseBooleanArray;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.function.Function;
import java.util.function.IntFunction;

/** In-process parcel. Deliberately not a Binder wire-format implementation. */
public final class Parcel {
  private final ArrayList<Object> values = new ArrayList<>();
  private int position;
  // Appending shares the stored arrays across slots. Keep both parcels
  // copy-on-write until recycle, even if an append overlaps this parcel.
  private boolean sharedArrays;
  // The existing local Bundle and map slots copy their mappings, while
  // writeParcelable retains its object. New typed writes own their nested
  // containers, even when a creator's counterpart calls those same methods.
  private boolean typedWrite;
  private Object previous() {
    return !sharedArrays && position < values.size() ? values.get(position) : null;
  }
  private void putArray(Object value) { put(BundleValues.storedArray(value, previous())); }
  public static Parcel obtain() {
    return new Parcel();
  }
  public static Parcel obtain(IBinder binder) { return obtain(); }
  public void recycle() {
    values.clear();
    position = 0;
    sharedArrays = false;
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
  public void enforceNoDataAvail() {
    if (dataAvail() != 0) throw new BadParcelableException("Parcel data remains unread");
  }
  public void appendFrom(Parcel source, int offset, int length) {
    if (offset < 0 || length < 0 || offset > source.dataSize() - length)
      throw new IndexOutOfBoundsException();
    if (length == 0) return;
    sharedArrays = source.sharedArrays = true;
    if (source == this && position > offset && position < offset + length) {
      for (Object item : values.subList(offset, offset + length).toArray()) put(item);
    } else {
      for (int i = 0; i < length; ++i) put(source.values.get(offset + i));
    }
  }
  public boolean hasFileDescriptors() { return hasFileDescriptors(0, dataSize()); }
  public boolean hasFileDescriptors(int offset, int length) {
    if (offset < 0 || length < 0 || offset > dataSize() - length) throw new IllegalArgumentException("Invalid range");
    return BundleValues.hasFileDescriptors(values.subList(offset, offset + length));
  }
  private void put(Object v) {
    if (position == values.size())
      values.add(v);
    else
      values.set(position, v);
    ++position;
  }
  private Object get() {
    Object value = values.get(position);
    ++position;
    return value;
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
  public void writeSize(android.util.Size size) {
    writeInt(size.getWidth());
    writeInt(size.getHeight());
  }
  public android.util.Size readSize() { return new android.util.Size(readInt(), readInt()); }
  public void writeSizeF(android.util.SizeF size) {
    writeFloat(size.getWidth());
    writeFloat(size.getHeight());
  }
  public android.util.SizeF readSizeF() { return new android.util.SizeF(readFloat(), readFloat()); }

  public void writeStrongBinder(IBinder binder) { put(binder); }
  public void writeStrongInterface(IInterface value) { writeStrongBinder(value == null ? null : value.asBinder()); }
  public IBinder readStrongBinder() { return (IBinder) get(); }
  public void writeBinderArray(IBinder[] items) {
    writeBinderList(items == null ? null : java.util.Arrays.asList(items));
  }
  public void writeBinderList(List<IBinder> items) {
    writeInt(items == null ? -1 : items.size());
    if (items != null) for (IBinder item : items) writeStrongBinder(item);
  }
  public IBinder[] createBinderArray() { return handles(IBinder[]::new, Function.identity()); }
  public void readBinderArray(IBinder[] target) { readHandles(target, Function.identity()); }
  public ArrayList<IBinder> createBinderArrayList() { return handleList(Function.identity()); }
  public void readBinderList(List<IBinder> target) { replaceList(target, this::readStrongBinder); }

  public <T extends IInterface> void writeInterfaceArray(T[] items) {
    writeInterfaceList(items == null ? null : java.util.Arrays.asList(items));
  }
  public <T extends IInterface> void writeInterfaceList(List<T> items) {
    writeInt(items == null ? -1 : items.size());
    if (items != null) for (T item : items) writeStrongInterface(item);
  }
  public <T extends IInterface> T[] createInterfaceArray(IntFunction<T[]> factory, Function<IBinder, T> wrap) {
    return handles(factory, wrap);
  }
  public <T extends IInterface> ArrayList<T> createInterfaceArrayList(Function<IBinder, T> wrap) {
    return handleList(wrap);
  }
  public <T extends IInterface> void readInterfaceArray(T[] target, Function<IBinder, T> wrap) {
    readHandles(target, wrap);
  }
  public <T extends IInterface> void readInterfaceList(List<T> target, Function<IBinder, T> wrap) {
    replaceList(target, () -> wrap.apply(readStrongBinder()));
  }
  private <T> T[] handles(IntFunction<T[]> factory, Function<IBinder, T> wrap) {
    int n = count(1);
    if (n < 0) return null;
    T[] result = factory.apply(n);
    for (int i = 0; i < n; ++i) result[i] = wrap.apply(readStrongBinder());
    return result;
  }
  private <T> void readHandles(T[] target, Function<IBinder, T> wrap) {
    if (count(1) != target.length) throw new RuntimeException("bad array lengths");
    for (int i = 0; i < target.length; ++i) target[i] = wrap.apply(readStrongBinder());
  }
  private <T> ArrayList<T> handleList(Function<IBinder, T> wrap) {
    int n = count(1);
    if (n < 0) return null;
    var result = new ArrayList<T>(n);
    for (int i = 0; i < n; ++i) result.add(wrap.apply(readStrongBinder()));
    return result;
  }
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
    putArray(v);
  }
  public void writeByteArray(byte[] v, int offset, int length) {
    if (v == null) {
      put(null);
      return;
    }
    if (offset < 0 || length < 0 || offset > v.length - length) throw new ArrayIndexOutOfBoundsException();
    if (previous() instanceof byte[] old && old.length == length) {
      System.arraycopy(v, offset, old, 0, length);
      put(old);
    } else {
      put(java.util.Arrays.copyOfRange(v, offset, offset + length));
    }
  }
  public void readByteArray(byte[] v) { readArray(v); }
  public byte[] createByteArray() {
    byte[] v = (byte[]) get();
    return v == null ? null : v.clone();
  }
  public void writeBlob(byte[] value) { writeByteArray(value); }
  public void writeBlob(byte[] value, int offset, int length) { writeByteArray(value, offset, length); }
  public byte[] readBlob() { return createByteArray(); }
  public void writeBooleanArray(boolean[] v) { putArray(v); }
  public boolean[] createBooleanArray() {
    boolean[] v = (boolean[]) get();
    return v == null ? null : v.clone();
  }
  public void readBooleanArray(boolean[] v) { readArray(v); }
  public void writeCharArray(char[] v) { putArray(v); }
  public char[] createCharArray() {
    char[] v = (char[]) get();
    return v == null ? null : v.clone();
  }
  public void readCharArray(char[] v) { readArray(v); }
  public void writeIntArray(int[] v) { putArray(v); }
  public int[] createIntArray() {
    int[] v = (int[]) get();
    return v == null ? null : v.clone();
  }
  public void readIntArray(int[] v) { readArray(v); }
  public void writeLongArray(long[] v) { putArray(v); }
  public long[] createLongArray() {
    long[] v = (long[]) get();
    return v == null ? null : v.clone();
  }
  public void readLongArray(long[] v) { readArray(v); }
  public void writeFloatArray(float[] v) { putArray(v); }
  public float[] createFloatArray() {
    float[] v = (float[]) get();
    return v == null ? null : v.clone();
  }
  public void readFloatArray(float[] v) { readArray(v); }
  public void writeDoubleArray(double[] v) { putArray(v); }
  public double[] createDoubleArray() {
    double[] v = (double[]) get();
    return v == null ? null : v.clone();
  }
  public void readDoubleArray(double[] v) { readArray(v); }
  public void writeStringArray(String[] v) {
    putArray(v);
  }
  public void readStringArray(String[] v) { readArray(v); }
  public String[] createStringArray() {
    String[] v = (String[]) get();
    return v == null ? null : v.clone();
  }
  // Fixed arrays use the ordinary leaf encodings. Each additional dimension
  // has a row count. Verify a row before allocating it, including empty rows.
  private static void checkShape(Class<?> type, int[] dimensions) {
    for (int length : dimensions) {
      if (length < 0 || !type.isArray()) throw new BadParcelableException("Invalid array dimensions");
      type = type.getComponentType();
    }
    if (dimensions.length == 0 || type.isArray()) throw new BadParcelableException("Wrong array rank");
    if (!(type.isPrimitive() && type != short.class || type == IBinder.class
        || Parcelable.class.isAssignableFrom(type) || IInterface.class.isAssignableFrom(type)))
      throw new BadParcelableException("Unsupported fixed array type");
  }
  public <T> void writeFixedArray(T value, int flags, int... dimensions) {
    if (value == null) {
      writeInt(-1);
      return;
    }
    checkShape(value.getClass(), dimensions);
    writeRows(value, flags, dimensions, 0);
  }
  private void writeRows(Object value, int flags, int[] dimensions, int depth) {
    if (value == null || java.lang.reflect.Array.getLength(value) != dimensions[depth])
      throw new BadParcelableException("Wrong fixed array length");
    if (depth + 1 < dimensions.length) {
      writeInt(dimensions[depth]);
      for (Object row : (Object[]) value) writeRows(row, flags, dimensions, depth + 1);
    } else if (value instanceof IBinder[] array) {
      writeBinderArray(array);
    } else if (value instanceof IInterface[] array) {
      writeInterfaceArray(array);
    } else if (value instanceof Parcelable[] array) {
      writeTypedArray(array, flags);
    } else {
      putArray(value);
    }
  }
  public <T> T createFixedArray(Class<T> type, int... dimensions) {
    return createRows(type, null, null, dimensions);
  }
  public <T, S extends Parcelable> T createFixedArray(Class<T> type, Parcelable.Creator<S> creator,
                                                       int... dimensions) {
    return createRows(type, creator, null, dimensions);
  }
  public <T, S extends IInterface> T createFixedArray(Class<T> type, Function<IBinder, S> wrap,
                                                      int... dimensions) {
    return createRows(type, null, wrap, dimensions);
  }
  private <T> T createRows(Class<T> type, Parcelable.Creator<?> creator, Function<IBinder, ?> wrap,
                            int[] dimensions) {
    checkShape(type, dimensions);
    return type.cast(readRows(type, null, creator, wrap, dimensions, 0));
  }
  public <T> void readFixedArray(T target) { readRows(target.getClass(), target, null, null, null, 0); }
  public <T, S extends Parcelable> void readFixedArray(T target, Parcelable.Creator<S> creator) {
    readRows(target.getClass(), target, creator, null, null, 0);
  }
  public <T, S extends IInterface> void readFixedArray(T target, Function<IBinder, S> wrap) {
    readRows(target.getClass(), target, null, wrap, null, 0);
  }
  private Object readRows(Class<?> type, Object target, Parcelable.Creator<?> creator,
                          Function<IBinder, ?> wrap, int[] shape, int depth) {
    if (!type.isArray() || shape == null && target == null || dataAvail() == 0)
      throw new BadParcelableException("Missing array row");
    int expected = shape == null ? java.lang.reflect.Array.getLength(target) : shape[depth];
    Class<?> component = type.getComponentType();
    if (component.isPrimitive()) {
      Object stored = get();
      if (depth == 0 && target == null && (stored == null || Integer.valueOf(-1).equals(stored))) return null;
      if (component == short.class || !type.isInstance(stored) || java.lang.reflect.Array.getLength(stored) != expected)
        throw new BadParcelableException("Wrong primitive array");
      if (target == null) return BundleValues.copyArray(stored);
      System.arraycopy(stored, 0, target, 0, expected);
      return target;
    }
    int n = count(1);
    if (n < 0 && depth == 0 && target == null) return null;
    if (n != expected) throw new BadParcelableException("Wrong fixed array length");
    Object[] out = target == null ? (Object[]) java.lang.reflect.Array.newInstance(component, n) : (Object[]) target;
    for (int i = 0; i < n; ++i) {
      Object value;
      if (component.isArray()) value = readRows(component, out[i], creator, wrap, shape, depth + 1);
      else if (component == IBinder.class) value = readStrongBinder();
      else if (wrap != null && IInterface.class.isAssignableFrom(component)) value = wrap.apply(readStrongBinder());
      else if (creator != null && Parcelable.class.isAssignableFrom(component)) value = readTypedObject(creator);
      else throw new BadParcelableException("Missing fixed array element reader");
      out[i] = checked(value, component);
    }
    return out;
  }

  public void writeValue(Object value) {
    put(BundleValues.store(value, previous()));
  }
  public Object readValue(ClassLoader loader) { return BundleValues.snapshot(get(), loader); }

  public void writeSerializable(java.io.Serializable value) { writeValue(value); }
  public java.io.Serializable readSerializable() { return readSerializable(null, java.io.Serializable.class); }
  public <T> T readSerializable(ClassLoader loader, Class<T> type) { return checked(readValue(loader), type); }

  private static <T> T checked(Object value, Class<T> type) {
    if (value == null) return null;
    if (!type.isInstance(value)) throw new BadParcelableException("Expected " + type.getName()
        + ", got " + value.getClass().getName());
    return type.cast(value);
  }

  // Local sparse slots also own their immediate arrays and Bundle mappings.
  @SuppressWarnings("unchecked")
  private static <T> SparseArray<T> copySparseArray(SparseArray<T> source, boolean reading) {
    if (source == null) return null;
    int n = source.size();
    // Compact on write. A stored copy has exactly n slots, so a read
    // can clone the sorted arrays in bulk and detach just the payloads.
    var copy = reading ? source.clone() : new SparseArray<T>(n);
    for (int i = 0; i < n; ++i) {
      Object value = source.valueAt(i);
      if (value != null && value.getClass().isArray()) value = BundleValues.copyArray(value);
      else if (value != null && value.getClass() == Bundle.class) value = ((Bundle) value).parcelCopy();
      else if (reading) continue;
      if (reading) copy.setValueAt(i, (T) value);
      else copy.append(source.keyAt(i), (T) value);
    }
    return copy;
  }
  public <T> void writeSparseArray(SparseArray<T> value) {
    if (typedWrite) writeValue(value instanceof Parcelable ? copySparseArray(value, false) : value);
    else put(copySparseArray(value, false));
  }
  @SuppressWarnings("unchecked")
  public <T> SparseArray<T> readSparseArray(ClassLoader loader) {
    Object slot = get();
    if (slot instanceof BundleValues.Snapshot saved) return (SparseArray<T>) saved.read(loader);
    return copySparseArray((SparseArray<T>) slot, true);
  }
  public <T> SparseArray<T> readSparseArray(ClassLoader loader, Class<? extends T> type) {
    SparseArray<T> result = readSparseArray(loader);
    if (result != null)
      for (int i = 0; i < result.size(); ++i) checked(result.valueAt(i), type);
    return result;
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
  public void writeBundle(Bundle value) {
    if (value == null) put(null);
    else if (typedWrite) writeValue(value);
    else put(value.parcelCopy());
  }
  public Bundle readBundle() { return readBundle(null); }
  public Bundle readBundle(ClassLoader loader) {
    Object slot = get();
    if (slot == null) return null;
    if (slot instanceof BundleValues.Snapshot saved) return (Bundle) saved.read(loader);
    Bundle copy = ((Bundle) slot).parcelCopy();
    if (loader != null) copy.setClassLoader(loader);
    return copy;
  }
  public void writePersistableBundle(PersistableBundle value) { writeValue(value); }
  public PersistableBundle readPersistableBundle() { return readPersistableBundle(null); }
  public PersistableBundle readPersistableBundle(ClassLoader loader) {
    return (PersistableBundle) readValue(loader);
  }
  public void writeParcelable(Parcelable value, int flags) {
    if (value != null && typedWrite) writeValue(value);
    else put(value);
  }
  private Object parcelableSlot(ClassLoader loader) {
    Object slot = get();
    return slot instanceof BundleValues.Snapshot saved ? saved.read(loader) : slot;
  }
  @SuppressWarnings("unchecked")
  public <T extends Parcelable> T readParcelable(ClassLoader loader) { return (T) parcelableSlot(loader); }
  public <T> T readParcelable(ClassLoader loader, Class<T> type) {
    Parcelable value = checked(parcelableSlot(loader), Parcelable.class);
    return checked(value, type);
  }

  // Typed slots use the supplied creator directly. Some of Venture's framework
  // classes implement their own writeToParcel in terms of writeParcelable.
  public <T extends Parcelable> void writeTypedObject(T value, int flags) {
    writeInt(value == null ? 0 : 1);
    if (value == null) return;
    boolean outer = typedWrite;
    typedWrite = true;
    try {
      value.writeToParcel(this, flags);
    } finally {
      typedWrite = outer;
    }
  }
  public <T> T readTypedObject(Parcelable.Creator<T> creator) {
    return readInt() == 0 ? null : creator.createFromParcel(this);
  }
  private int count(int slots) {
    int size = readInt();
    if (size > dataAvail() / slots) throw new BadParcelableException("Truncated parcel collection");
    return size;
  }
  public <T extends Parcelable> void writeTypedArray(T[] array, int flags) {
    writeInt(array == null ? -1 : array.length);
    if (array != null) for (T item : array) writeTypedObject(item, flags);
  }
  public <T> T[] createTypedArray(Parcelable.Creator<T> creator) {
    int n = count(1);
    if (n < 0) return null;
    T[] result = creator.newArray(n);
    for (int i = 0; i < n; ++i) result[i] = readTypedObject(creator);
    return result;
  }
  public <T> void readTypedArray(T[] target, Parcelable.Creator<T> creator) {
    if (count(1) != target.length) throw new RuntimeException("bad array lengths");
    for (int i = 0; i < target.length; ++i) target[i] = readTypedObject(creator);
  }
  public <T extends Parcelable> void writeTypedList(List<T> list) { writeTypedList(list, 0); }
  public <T extends Parcelable> void writeTypedList(List<T> list, int flags) {
    writeInt(list == null ? -1 : list.size());
    if (list != null) for (T item : list) writeTypedObject(item, flags);
  }
  public <T> ArrayList<T> createTypedArrayList(Parcelable.Creator<T> creator) {
    int n = count(1);
    if (n < 0) return null;
    ArrayList<T> result = new ArrayList<>(n);
    for (int i = 0; i < n; ++i) result.add(readTypedObject(creator));
    return result;
  }
  public <T> void readTypedList(List<T> target, Parcelable.Creator<T> creator) {
    replaceList(target, () -> readTypedObject(creator));
  }
  public <T extends Parcelable> void writeTypedSparseArray(SparseArray<T> value, int flags) {
    writeInt(value == null ? -1 : value.size());
    if (value != null) for (int i = 0; i < value.size(); ++i) {
      writeInt(value.keyAt(i));
      writeTypedObject(value.valueAt(i), flags);
    }
  }
  public <T extends Parcelable> SparseArray<T> createTypedSparseArray(Parcelable.Creator<T> creator) {
    int n = count(2);
    if (n < 0) return null;
    SparseArray<T> result = new SparseArray<>(n);
    for (int i = 0; i < n; ++i) result.append(readInt(), readTypedObject(creator));
    return result;
  }

  public static final Parcelable.Creator<String> STRING_CREATOR = new Parcelable.Creator<>() {
    public String createFromParcel(Parcel in) { return in.readString(); }
    public String[] newArray(int size) { return new String[size]; }
  };
  public void writeStringList(List<String> list) {
    writeInt(list == null ? -1 : list.size());
    if (list != null) for (String item : list) writeString(item);
  }
  public ArrayList<String> createStringArrayList() {
    int n = count(1);
    if (n < 0) return null;
    var result = new ArrayList<String>(n);
    for (int i = 0; i < n; ++i) result.add(readString());
    return result;
  }
  public void readStringList(List<String> target) { replaceList(target, this::readString); }
  private <T> void replaceList(List<T> target, java.util.function.Supplier<? extends T> reader) {
    int n = Math.max(0, count(1));
    int common = Math.min(n, target.size());
    for (int i = 0; i < common; ++i) target.set(i, reader.get());
    for (int i = common; i < n; ++i) target.add(reader.get());
    if (n < target.size()) target.subList(n, target.size()).clear();
  }

  public <T extends Parcelable> void writeParcelableList(List<T> list, int flags) {
    writeInt(list == null ? -1 : list.size());
    if (list != null) for (T item : list) writeValue(item);
  }
  public <T extends Parcelable> List<T> readParcelableList(List<T> target, ClassLoader loader) {
    replaceList(target, () -> readParcelable(loader));
    return target;
  }
  public <T> List<T> readParcelableList(List<T> target, ClassLoader loader, Class<? extends T> type) {
    replaceList(target, () -> readParcelable(loader, type));
    return target;
  }
  public <T extends Parcelable> void writeParcelableArray(T[] array, int flags) {
    writeInt(array == null ? -1 : array.length);
    if (array != null) for (T item : array) writeValue(item);
  }
  public Parcelable[] readParcelableArray(ClassLoader loader) { return readParcelableArray(loader, Parcelable.class); }
  @SuppressWarnings("unchecked")
  public <T> T[] readParcelableArray(ClassLoader loader, Class<T> type) {
    int n = count(1);
    if (n < 0) return null;
    T[] result = (T[]) java.lang.reflect.Array.newInstance(type, n);
    for (int i = 0; i < n; ++i) result[i] = readParcelable(loader, type);
    return result;
  }

  public void writeArray(Object[] array) { writeValue(array); }
  public Object[] readArray(ClassLoader loader) { return (Object[]) readValue(loader); }
  @SuppressWarnings("unchecked")
  public <T> T[] readArray(ClassLoader loader, Class<T> type) {
    Object[] values = readArray(loader);
    if (values == null) return null;
    T[] result = (T[]) java.lang.reflect.Array.newInstance(type, values.length);
    for (int i = 0; i < values.length; ++i) result[i] = checked(values[i], type);
    return result;
  }
  public void writeList(List<?> list) {
    writeValue(list instanceof Parcelable ? new ArrayList<>(list) : list);
  }
  public ArrayList readArrayList(ClassLoader loader) { return (ArrayList) readValue(loader); }
  @SuppressWarnings("unchecked")
  public <T> ArrayList<T> readArrayList(ClassLoader loader, Class<? extends T> type) {
    ArrayList<T> list = readArrayList(loader);
    if (list != null) for (Object item : list) checked(item, type);
    return list;
  }
  @SuppressWarnings({"unchecked", "rawtypes"})
  public void readList(List target, ClassLoader loader) {
    ArrayList list = readArrayList(loader);
    if (list != null) target.addAll(list);
  }
  public <T> void readList(List<? super T> target, ClassLoader loader, Class<T> type) {
    ArrayList<T> list = readArrayList(loader, type);
    if (list != null) target.addAll(list);
  }

  public void writeMap(Map<?, ?> map) {
    if (typedWrite) writeValue(map instanceof Parcelable ? new HashMap<>(map) : map);
    else put(map == null ? null : new HashMap<>(map));
  }
  public HashMap readHashMap(ClassLoader loader) {
    Object slot = get();
    if (slot instanceof BundleValues.Snapshot saved) return (HashMap) saved.read(loader);
    return slot == null ? null : new HashMap<>((Map<?, ?>) slot);
  }
  @SuppressWarnings("unchecked")
  public <K, V> HashMap<K, V> readHashMap(ClassLoader loader, Class<? extends K> key, Class<? extends V> value) {
    HashMap<K, V> map = readHashMap(loader);
    if (map != null) for (var entry : map.entrySet()) {
      checked(entry.getKey(), key);
      checked(entry.getValue(), value);
    }
    return map;
  }
  @SuppressWarnings({"rawtypes", "unchecked"})
  public void readMap(Map target, ClassLoader loader) {
    HashMap map = readHashMap(loader);
    if (map != null) target.putAll(map);
  }
  public <K, V> void readMap(Map<? super K, ? super V> target, ClassLoader loader, Class<K> key, Class<V> value) {
    HashMap<K, V> map = readHashMap(loader, key, value);
    if (map != null) target.putAll(map);
  }

  public void writeNoException() { writeInt(0); }
  public void readException() {
    int code = readInt();
    if (code != 0) throw new IllegalStateException("Parcel exception " + code);
  }
  public byte[] marshall() {
    throw new UnsupportedOperationException("Cross-process parcels are unavailable");
  }
}
