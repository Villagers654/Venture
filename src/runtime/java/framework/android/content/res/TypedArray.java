package android.content.res;

import android.util.TypedValue;
import com.venture.runtime.BinaryResources.Value;
import java.util.Arrays;

public class TypedArray implements AutoCloseable {
  record Cell(Value value, int id, int owner, int flags, int density, int cookie) {
    void copyTo(TypedValue out) {
      out.type = value.type();
      out.data = value.data();
      out.string = value.text();
      out.resourceId = id;
      out.sourceResourceId = owner;
      out.assetCookie = cookie;
      out.density = density;
      out.changingConfigurations = flags;
    }
  }
  // A lookup is frozen before publication. Recycle detaches this handle,
  // never the values that may be shared with another caller.
  static final class Slots {
    // Literal XML values already have immutable storage in the parser.
    // Only allocate metadata for resolved entries.
    final Value[] values;
    private Cell[] metadata;
    void set(int i, Cell cell) {
      if (cell == null) return;
      values[i] = cell.value;
      if (metadata == null) metadata = new Cell[values.length];
      metadata[i] = cell;
    }
    Cell info(int i) { return metadata != null ? metadata[i] : null; }
    private volatile int[] present;
    private static final Slots[] EMPTY = new Slots[33];
    static {
      for (int i = 0; i < EMPTY.length; ++i) EMPTY[i] = new Slots(i);
    }
    static Slots empty(int count) { return count < EMPTY.length ? EMPTY[count] : new Slots(count); }
    Slots(int count) { values = new Value[count]; }
    int[] indices() {
      int[] result = present;
      return result != null ? result : collectIndices();
    }
    private int[] collectIndices() {
      int count = 0;
      for (Value v : values) if (included(v)) ++count;
      int[] result = new int[count];
      for (int i = 0, j = 0; i < values.length; ++i)
        if (included(values[i])) result[j++] = i;
      present = result;
      return result;
    }
    private static boolean included(Value v) {
      return v != null && (v.type() != TypedValue.TYPE_NULL || v.data() == TypedValue.DATA_NULL_EMPTY);
    }
  }

  private final Resources resources;
  private final Resources.Theme theme;
  private final String element;
  private Slots slots;
  private int[] positions;
  TypedArray(Resources r, Slots values, Resources.Theme theme, com.venture.runtime.LayoutAttributes source) {
    this.theme = theme;
    resources = r;
    slots = values;
    element = source == null ? null : source.node.name;
  }
  private Slots data() {
    if (slots == null) throw new IllegalStateException("TypedArray already recycled");
    return slots;
  }
  public int length() { return data().values.length; }
  // Index lists are immutable once published. Read the shared list
  // once for the whole walk, and release it when this handle is recycled.
  private int[] readIndices() {
    positions = data().indices();
    return positions;
  }
  public int getIndexCount() { return readIndices().length; }
  public int getIndex(int index) {
    int[] list = positions;
    return list != null ? list[index] : readIndices()[index];
  }
  public Resources getResources() { return resources; }
  public String getPositionDescription() {
    return element == null ? "<internal>" : "binary XML <" + element + ">";
  }
  private Cell cell(int i) {
    Slots s = data();
    java.util.Objects.checkIndex(i, s.values.length);
    return s.info(i);
  }
  private Value value(int i) {
    Value v = data().values[i];
    return v == null || v.type() == TypedValue.TYPE_NULL ? null : v;
  }
  public boolean hasValue(int i) { return value(i) != null; }
  public boolean hasValueOrEmpty(int i) { return Slots.included(data().values[i]); }
  public int getResourceId(int i, int d) {
    Cell c = cell(i);
    return c == null || c.id == 0 || c.value.type() == TypedValue.TYPE_NULL ? d : c.id;
  }
  public int getSourceResourceId(int i, int d) {
    Cell c = cell(i);
    return c == null || c.owner == 0 ? d : c.owner;
  }
  public int getChangingConfigurations() {
    int mask = 0;
    Cell[] metadata = data().metadata;
    if (metadata == null) return 0;
    for (Cell c : metadata)
      if (c != null && c.value.type() != TypedValue.TYPE_NULL) mask |= c.flags;
    return mask;
  }
  private static String text(Value v) {
    return v.type() == TypedValue.TYPE_STRING ? v.text() : TypedValue.coerceToString(v.type(), v.data());
  }
  public String getString(int i) {
    Value v = value(i);
    return v == null ? null : text(v);
  }
  public String getNonResourceString(int i) {
    Value v = value(i);
    Cell c = slots.info(i);
    return v != null && v.type() == TypedValue.TYPE_STRING && (c == null || c.cookie < 0) ? v.text() : null;
  }
  public CharSequence getText(int i) { return getString(i); }
  public CharSequence[] getTextArray(int i) {
    int id = getResourceId(i, 0);
    return id == 0 ? null : resources.getTextArray(id);
  }
  private static boolean integer(Value v) {
    return v.type() >= TypedValue.TYPE_FIRST_INT && v.type() <= TypedValue.TYPE_LAST_INT;
  }
  private UnsupportedOperationException mismatch(int i, String name) {
    return new UnsupportedOperationException(getPositionDescription() + " requires " + name + " at index " + i);
  }
  public int getInt(int i, int d) {
    Value v = value(i);
    if (v == null) return d;
    if (integer(v)) return v.data();
    String s = text(v);
    return s == null || s.isEmpty() ? d : Long.decode(s).intValue();
  }
  public int getInteger(int i, int d) {
    Value v = value(i);
    if (v == null) return d;
    if (!integer(v)) throw mismatch(i, "an integer");
    return v.data();
  }
  public int getColor(int i, int d) {
    Value v = value(i);
    if (v == null) return d;
    if (integer(v)) return resources.themedColor(getResourceId(i, 0), v.data(), theme);
    ColorStateList colors = getColorStateList(i);
    return colors == null ? d : colors.getDefaultColor();
  }
  public ColorStateList getColorStateList(int i) {
    Value v = value(i);
    if (v == null) return null;
    if (integer(v)) return ColorStateList.valueOf(resources.themedColor(getResourceId(i, 0), v.data(), theme));
    if (v.type() == TypedValue.TYPE_STRING && getResourceId(i, 0) != 0)
      return resources.getColorStateList(getResourceId(i, 0), theme);
    throw mismatch(i, "a color");
  }
  public boolean getBoolean(int i, boolean d) {
    Value v = value(i);
    if (v == null) return d;
    if (integer(v)) return v.data() != 0;
    String s = text(v);
    return "1".equals(s) || "true".equals(s) || "TRUE".equals(s);
  }
  public float getFloat(int i, float d) {
    Value v = value(i);
    if (v == null) return d;
    if (v.type() == TypedValue.TYPE_FLOAT) return Float.intBitsToFloat(v.data());
    return integer(v) ? v.data() : Float.parseFloat(text(v));
  }
  public float getFraction(int i, int base, int parent, float d) {
    Value v = value(i);
    if (v == null) return d;
    if (v.type() != TypedValue.TYPE_FRACTION) throw mismatch(i, "a fraction");
    return TypedValue.complexToFraction(v.data(), base, parent);
  }
  private Value dimension(int i) {
    Value v = value(i);
    if (v != null && v.type() != TypedValue.TYPE_DIMENSION) throw mismatch(i, "a dimension");
    return v;
  }
  public float getDimension(int i, float d) {
    Value v = dimension(i);
    return v == null ? d : TypedValue.complexToDimension(v.data(), resources.getDisplayMetrics());
  }
  public int getDimensionPixelSize(int i, int d) {
    Value v = dimension(i);
    return v == null ? d : TypedValue.complexToDimensionPixelSize(v.data(), resources.getDisplayMetrics());
  }
  public int getDimensionPixelOffset(int i, int d) {
    Value v = dimension(i);
    return v == null ? d : TypedValue.complexToDimensionPixelOffset(v.data(), resources.getDisplayMetrics());
  }
  public int getLayoutDimension(int i, int d) {
    Value v = value(i);
    if (v == null) return d;
    if (integer(v)) return v.data();
    return v.type() == TypedValue.TYPE_DIMENSION
        ? TypedValue.complexToDimensionPixelSize(v.data(), resources.getDisplayMetrics()) : d;
  }
  public int getLayoutDimension(int i, String name) {
    Value v = value(i);
    if (v != null && integer(v)) return v.data();
    if (v == null || v.type() != TypedValue.TYPE_DIMENSION) throw mismatch(i, name);
    return TypedValue.complexToDimensionPixelSize(v.data(), resources.getDisplayMetrics());
  }
  public android.graphics.Typeface getFont(int i) {
    Value v = value(i);
    if (v == null) return null;
    if (v.type() == TypedValue.TYPE_ATTRIBUTE) throw mismatch(i, "a resolved font");
    int id = getResourceId(i, 0);
    return id == 0 || v.type() != TypedValue.TYPE_STRING || !v.text().startsWith("res/")
        ? null : resources.getFont(id);
  }
  public android.graphics.drawable.Drawable getDrawable(int i) {
    int id = getResourceId(i, 0);
    if (id != 0) return resources.getDrawable(id, theme);
    Value v = value(i);
    if (v != null && v.type() >= TypedValue.TYPE_FIRST_COLOR_INT && v.type() <= TypedValue.TYPE_LAST_COLOR_INT)
      return new android.graphics.drawable.ColorDrawable(v.data());
    return null;
  }
  public boolean getValue(int i, TypedValue out) {
    Value v = value(i);
    if (v == null) return false;
    Cell c = slots.info(i);
    if (c == null) c = new Cell(v, 0, 0, 0, 0, -1);
    c.copyTo(out);
    return true;
  }
  public TypedValue peekValue(int i) {
    TypedValue v = new TypedValue();
    return getValue(i, v) ? v : null;
  }
  public int getType(int i) {
    Value v = value(i);
    return v == null ? TypedValue.TYPE_NULL : v.type();
  }
  @Override public String toString() { return Arrays.toString(data().values); }
  @Override public void close() { recycle(); }
  public void recycle() {
    data();
    slots = null;
    positions = null;
  }
}
