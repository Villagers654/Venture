package android.view;

import android.graphics.Matrix;
import android.os.Parcel;
import java.util.Arrays;

/** Android pointer-event values. Host input must explicitly construct an event. */
public final class MotionEvent extends InputEvent {
  public static final int ACTION_DOWN = 0, ACTION_UP = 1, ACTION_MOVE = 2, ACTION_CANCEL = 3,
      ACTION_OUTSIDE = 4, ACTION_POINTER_DOWN = 5, ACTION_POINTER_UP = 6, ACTION_HOVER_MOVE = 7,
      ACTION_SCROLL = 8, ACTION_MASK = 255, ACTION_POINTER_INDEX_MASK = 0xff00,
      ACTION_POINTER_INDEX_SHIFT = 8, TOOL_TYPE_UNKNOWN = 0, TOOL_TYPE_FINGER = 1,
      TOOL_TYPE_STYLUS = 2, TOOL_TYPE_MOUSE = 3, AXIS_X = 0, AXIS_Y = 1, AXIS_PRESSURE = 2,
      AXIS_SIZE = 3, AXIS_TOUCH_MAJOR = 4, AXIS_TOUCH_MINOR = 5, AXIS_TOOL_MAJOR = 6,
      AXIS_TOOL_MINOR = 7, AXIS_ORIENTATION = 8, CLASSIFICATION_NONE = 0;
  @Deprecated public static final int ACTION_POINTER_ID_MASK = ACTION_POINTER_INDEX_MASK,
      ACTION_POINTER_ID_SHIFT = ACTION_POINTER_INDEX_SHIFT,
      ACTION_POINTER_1_DOWN = ACTION_POINTER_DOWN, ACTION_POINTER_1_UP = ACTION_POINTER_UP,
      ACTION_POINTER_2_DOWN = 261, ACTION_POINTER_2_UP = 262,
      ACTION_POINTER_3_DOWN = 517, ACTION_POINTER_3_UP = 518;
  public static final int AXIS_VSCROLL = 9, AXIS_HSCROLL = 10, AXIS_Z = 11, AXIS_RX = 12, AXIS_RY = 13,
      AXIS_RZ = 14, AXIS_HAT_X = 15, AXIS_HAT_Y = 16, AXIS_LTRIGGER = 17, AXIS_RTRIGGER = 18,
      AXIS_THROTTLE = 19, AXIS_RUDDER = 20, AXIS_WHEEL = 21, AXIS_GAS = 22, AXIS_BRAKE = 23,
      AXIS_DISTANCE = 24, AXIS_TILT = 25, AXIS_SCROLL = 26, AXIS_RELATIVE_X = 27, AXIS_RELATIVE_Y = 28,
      AXIS_GENERIC_1 = 32, AXIS_GENERIC_2 = 33, AXIS_GENERIC_3 = 34, AXIS_GENERIC_4 = 35,
      AXIS_GENERIC_5 = 36, AXIS_GENERIC_6 = 37, AXIS_GENERIC_7 = 38, AXIS_GENERIC_8 = 39,
      AXIS_GENERIC_9 = 40, AXIS_GENERIC_10 = 41, AXIS_GENERIC_11 = 42, AXIS_GENERIC_12 = 43,
      AXIS_GENERIC_13 = 44, AXIS_GENERIC_14 = 45, AXIS_GENERIC_15 = 46, AXIS_GENERIC_16 = 47,
      AXIS_GESTURE_X_OFFSET = 48, AXIS_GESTURE_Y_OFFSET = 49, AXIS_GESTURE_SCROLL_X_DISTANCE = 50,
      AXIS_GESTURE_SCROLL_Y_DISTANCE = 51, AXIS_GESTURE_PINCH_SCALE_FACTOR = 52;
  public static final int INVALID_POINTER_ID = -1, TOOL_TYPE_ERASER = 4, FLAG_CANCELED = 32,
      FLAG_WINDOW_IS_OBSCURED = 1, FLAG_WINDOW_IS_PARTIALLY_OBSCURED = 2,
      EDGE_TOP = 1, EDGE_BOTTOM = 2, EDGE_LEFT = 4, EDGE_RIGHT = 8,
      CLASSIFICATION_AMBIGUOUS_GESTURE = 1, CLASSIFICATION_DEEP_PRESS = 2,
      CLASSIFICATION_TWO_FINGER_SWIPE = 3, CLASSIFICATION_PINCH = 5;
  public static final int ACTION_HOVER_ENTER = 9, ACTION_HOVER_EXIT = 10, ACTION_BUTTON_PRESS = 11,
      ACTION_BUTTON_RELEASE = 12, BUTTON_PRIMARY = 1, BUTTON_SECONDARY = 2, BUTTON_TERTIARY = 4,
      BUTTON_BACK = 8, BUTTON_FORWARD = 16, BUTTON_STYLUS_PRIMARY = 32, BUTTON_STYLUS_SECONDARY = 64;
  private static final String[] GESTURES = {"AXIS_GESTURE_X_OFFSET", "AXIS_GESTURE_Y_OFFSET",
      "AXIS_GESTURE_SCROLL_X_DISTANCE", "AXIS_GESTURE_SCROLL_Y_DISTANCE", "AXIS_GESTURE_PINCH_SCALE_FACTOR"};
  // AOSP's axis names, by axis number (AXIS_GENERIC_1..16 are 32..47).
  private static final String[] AXIS_NAMES = {"AXIS_X", "AXIS_Y", "AXIS_PRESSURE", "AXIS_SIZE",
      "AXIS_TOUCH_MAJOR", "AXIS_TOUCH_MINOR", "AXIS_TOOL_MAJOR", "AXIS_TOOL_MINOR", "AXIS_ORIENTATION",
      "AXIS_VSCROLL", "AXIS_HSCROLL", "AXIS_Z", "AXIS_RX", "AXIS_RY", "AXIS_RZ", "AXIS_HAT_X", "AXIS_HAT_Y",
      "AXIS_LTRIGGER", "AXIS_RTRIGGER", "AXIS_THROTTLE", "AXIS_RUDDER", "AXIS_WHEEL", "AXIS_GAS",
      "AXIS_BRAKE", "AXIS_DISTANCE", "AXIS_TILT", "AXIS_SCROLL", "AXIS_RELATIVE_X", "AXIS_RELATIVE_Y"};
  // AOSP: the axis's symbolic name, else its number (IronSource's ad SDK reads
  // these at start: Vampire Survivors VR).
  public static String axisToString(int axis) {
    if (axis >= 0 && axis < AXIS_NAMES.length) return AXIS_NAMES[axis];
    if (axis >= AXIS_GENERIC_1 && axis < AXIS_GENERIC_1 + 16) return "AXIS_GENERIC_" + (axis - AXIS_GENERIC_1 + 1);
    if (axis >= AXIS_GESTURE_X_OFFSET && axis <= AXIS_GESTURE_PINCH_SCALE_FACTOR)
      return GESTURES[axis - AXIS_GESTURE_X_OFFSET];
    return Integer.toString(axis);
  }
  // AOSP: a symbolic name or a number; -1 when it is neither.
  public static int axisFromString(String symbolicName) {
    if (symbolicName == null) throw new NullPointerException("symbolicName");
    String name = symbolicName.startsWith("AXIS_") ? symbolicName : "AXIS_" + symbolicName;
    for (int i = 0; i < AXIS_NAMES.length; ++i) if (AXIS_NAMES[i].equals(name)) return i;
    for (int i = 0; i < GESTURES.length; ++i) if (GESTURES[i].equals(name)) return AXIS_GESTURE_X_OFFSET + i;
    if (name.startsWith("AXIS_GENERIC_")) {
      try {
        int n = Integer.parseInt(name.substring("AXIS_GENERIC_".length()));
        if (n >= 1 && n <= 16) return AXIS_GENERIC_1 + n - 1;
      } catch (NumberFormatException ignored) {
      }
    }
    try {
      return Integer.parseInt(symbolicName);
    } catch (NumberFormatException e) {
      return -1;
    }
  }
  private static final String[] ACTION_NAMES = {"ACTION_DOWN", "ACTION_UP", "ACTION_MOVE", "ACTION_CANCEL",
      "ACTION_OUTSIDE", "ACTION_POINTER_DOWN", "ACTION_POINTER_UP", "ACTION_HOVER_MOVE", "ACTION_SCROLL",
      "ACTION_HOVER_ENTER", "ACTION_HOVER_EXIT", "ACTION_BUTTON_PRESS", "ACTION_BUTTON_RELEASE"};

  public static String actionToString(int action) {
    int masked = action & ACTION_MASK;
    if (masked == ACTION_POINTER_DOWN || masked == ACTION_POINTER_UP)
      return ACTION_NAMES[masked] + "(" + ((action & ACTION_POINTER_INDEX_MASK) >> ACTION_POINTER_INDEX_SHIFT) + ")";
    return action >= 0 && action < ACTION_NAMES.length ? ACTION_NAMES[action] : Integer.toString(action);
  }

  public static final class PointerProperties {
    public int id, toolType;
    public PointerProperties() { clear(); }
    private PointerProperties(int id) { this.id = id; toolType = TOOL_TYPE_UNKNOWN; }
    public PointerProperties(PointerProperties other) { copyFrom(other); }
    @Override public boolean equals(Object other) {
      return other instanceof PointerProperties p && id == p.id && toolType == p.toolType;
    }
    @Override public int hashCode() { return id | (toolType << 8); }
    public void clear() { id = -1; toolType = TOOL_TYPE_UNKNOWN; }
    public void copyFrom(PointerProperties other) { id = other.id; toolType = other.toolType; }
  }
  public static final class PointerCoords {
    public float x, y, pressure, size, touchMajor, touchMinor, toolMajor, toolMinor, orientation;
    // Extra axes are packed in axis-number order. Ordinary touches need no array.
    private long axes;
    private float[] values;
    private boolean resampled;
    public PointerCoords() {}
    public PointerCoords(PointerCoords other) { copyFrom(other); }
    public boolean isResampled() { return resampled; }
    public void clear() {
      x = y = pressure = size = touchMajor = touchMinor = toolMajor = toolMinor = orientation = 0;
      axes = 0;
      resampled = false;
    }
    public void copyFrom(PointerCoords p) {
      if (p == this) return;
      x = p.x; y = p.y; pressure = p.pressure; size = p.size; touchMajor = p.touchMajor;
      touchMinor = p.touchMinor; toolMajor = p.toolMajor; toolMinor = p.toolMinor; orientation = p.orientation;
      resampled = p.resampled;
      axes = p.axes;
      int size = Long.bitCount(axes);
      if (size > 0) {
        if (values == null || values.length < size) values = new float[size];
        System.arraycopy(p.values, 0, values, 0, size);
      }
    }
    private static void checkAxis(int axis) {
      if (axis < 0 || axis > 63) throw new IllegalArgumentException("Axis out of range");
    }
    public float getAxisValue(int axis) {
      return switch (axis) {
        case 0 -> x; case 1 -> y; case 2 -> pressure; case 3 -> size; case 4 -> touchMajor;
        case 5 -> touchMinor; case 6 -> toolMajor; case 7 -> toolMinor; case 8 -> orientation;
        default -> {
          checkAxis(axis);
          long bit = 1L << axis;
          yield (axes & bit) == 0 ? 0f : values[Long.bitCount(axes & (bit - 1))];
        }
      };
    }
    public void setAxisValue(int axis, float value) {
      switch (axis) {
        case 0 -> x = value; case 1 -> y = value; case 2 -> pressure = value; case 3 -> size = value;
        case 4 -> touchMajor = value; case 5 -> touchMinor = value; case 6 -> toolMajor = value;
        case 7 -> toolMinor = value; case 8 -> orientation = value;
        default -> {
          checkAxis(axis);
          long bit = 1L << axis;
          int index = Long.bitCount(axes & (bit - 1));
          if ((axes & bit) == 0) {
            int size = Long.bitCount(axes);
            if (values == null) values = new float[8];
            else if (size == values.length) values = Arrays.copyOf(values, size * 2);
            System.arraycopy(values, index, values, index + 1, size - index);
            axes |= bit;
          }
          values[index] = value;
        }
      }
    }
  }
  // Once stored, points and properties are never modified or exposed. Copies can
  // share samples even when the original is recycled, transformed or extended.
  private abstract static class Sample {
    final long time;
    Sample(long time) { this.time = time; }
    abstract PointerCoords point(int index);
  }
  // Single-pointer samples need no array. Public accessors validate the index.
  private static final class Single extends Sample {
    private final PointerCoords value;
    Single(long time, PointerCoords point) { super(time); value = point; }
    @Override PointerCoords point(int index) { return value; }
  }
  private static final class Multiple extends Sample {
    private final PointerCoords[] values;
    Multiple(long time, PointerCoords[] points) { super(time); values = points; }
    @Override PointerCoords point(int index) { return values[index]; }
  }
  private long downTime;
  private int action, actionButton, meta, buttons, device = -1, edges, source, flags;
  private int displayId, classification;
  private float xPrecision = 1, yPrecision = 1;
  // Keep raw samples intact. A window transform applies to current and
  // historical points alike and can be changed without walking the history.
  private float[] transform, inverse;
  private boolean hasOrientation;
  private static final PointerProperties[] SINGLE_POINTER = {new PointerProperties(0)};
  private PointerProperties[] properties;
  private Sample sample;
  private MotionEvent() {}
  // Most events have no history. A dispatch copy shares the completed
  // samples until one of the copies receives another batch.
  private static final Sample[] EMPTY_HISTORY = {};
  private Sample[] history = EMPTY_HISTORY;
  private int historySize;
  private boolean sharedHistory;

  private void remember(Sample previous) {
    int n = historySize;
    Sample[] items = history;
    if (n == items.length || sharedHistory) items = writableHistory(n);
    items[n] = previous;
    historySize = n + 1;
  }
  private Sample[] writableHistory(int n) {
    // Match the previous ArrayList capacity and growth for live batches.
    if (n == 0) {
      history = new Sample[10];
    } else {
      int capacity = n < history.length ? history.length : n + Math.max(1, n >> 1);
      history = Arrays.copyOf(history, capacity);
    }
    sharedHistory = false;
    return history;
  }
  private static Sample copy(long time, PointerCoords[] values, int count) {
    if (values == null || values.length < count) throw new IllegalArgumentException("Missing pointer coordinates");
    if (count == 1) return new Single(time, new PointerCoords(values[0]));
    PointerCoords[] result = new PointerCoords[count];
    for (int i = 0; i < count; ++i) result[i] = new PointerCoords(values[i]);
    return new Multiple(time, result);
  }
  public static MotionEvent obtain(long down, long time, int action, float x, float y, int meta) {
    return obtain(down, time, action, x, y, 1, 1, meta, 1, 1, 0, 0);
  }
  public static MotionEvent obtain(long down, long time, int action, float x, float y, float pressure,
      float size, int meta, float xp, float yp, int device, int edges) {
    MotionEvent event = new MotionEvent();
    event.downTime = down;
    event.action = action;
    event.meta = meta;
    event.xPrecision = xp;
    event.yPrecision = yp;
    event.device = device;
    event.edges = edges;
    event.source = InputDevice.SOURCE_CLASS_POINTER;
    event.properties = SINGLE_POINTER;
    PointerCoords coords = new PointerCoords();
    coords.x = x;
    coords.y = y;
    coords.pressure = pressure;
    coords.size = size;
    event.sample = new Single(time, coords);
    return event;
  }
  @Deprecated
  public static MotionEvent obtain(long down, long time, int action, int count, float x, float y,
      float pressure, float size, int meta, float xp, float yp, int device, int edges) {
    return obtain(down, time, action, x, y, pressure, size, meta, xp, yp, device, edges);
  }
  public static MotionEvent obtain(long down, long time, int action, int count, PointerProperties[] properties,
      PointerCoords[] coords, int meta, int buttons, float xp, float yp, int device, int edges, int source, int flags) {
    return obtain(down, time, action, count, properties, coords, meta, buttons, xp, yp, device, edges, source,
        0, flags, CLASSIFICATION_NONE);
  }
  public static MotionEvent obtain(long down, long time, int action, int count, PointerProperties[] properties,
      PointerCoords[] coords, int meta, int buttons, float xp, float yp, int device, int edges, int source,
      int displayId, int flags, int classification) {
    if (count < 1 || count > 32 || properties == null || properties.length < count)
      throw new IllegalArgumentException("Pointer count");
    PointerProperties[] owned = new PointerProperties[count];
    for (int i = 0; i < count; ++i) owned[i] = new PointerProperties(properties[i]);
    return fromPointers(down, time, action, owned, coords, meta, buttons, xp, yp, device, edges, source,
        displayId, flags, classification);
  }
  // Only pass privately owned properties here. getPointerProperties copies
  // them out, so a caller can freely reuse both its input and output objects.
  private static MotionEvent fromPointers(long down, long time, int action, PointerProperties[] properties,
      PointerCoords[] coords, int meta, int buttons, float xp, float yp, int device, int edges, int source,
      int displayId, int flags, int classification) {
    MotionEvent event = new MotionEvent(); event.downTime = down; event.action = action; event.meta = meta;
    event.buttons = buttons; event.device = device; event.edges = edges; event.source = source; event.flags = flags;
    event.displayId = displayId;
    event.classification = classification;
    event.xPrecision = xp; event.yPrecision = yp; event.properties = properties;
    event.sample = copy(time, coords, properties.length);
    for (int i = 0; i < properties.length; ++i) event.hasOrientation |= event.sample.point(i).orientation != 0;
    return event;
  }
  // API 9's form, with pointer ids instead of properties (Unity 5's touchpad
  // events, Drift). AOSP leaves the tool type unknown.
  public static MotionEvent obtain(long down, long time, int action, int count, int[] ids,
      PointerCoords[] coords, int meta, float xp, float yp, int device, int edges, int source, int flags) {
    if (count < 1 || count > 32 || ids == null || ids.length < count) throw new IllegalArgumentException("Pointer count");
    PointerProperties[] properties = SINGLE_POINTER;
    if (count != 1 || ids[0] != 0) {
      properties = new PointerProperties[count];
      for (int i = 0; i < count; ++i) properties[i] = new PointerProperties(ids[i]);
    }
    return fromPointers(down, time, action, properties, coords, meta, 0, xp, yp, device, edges, source,
        0, flags, CLASSIFICATION_NONE);
  }
  public static MotionEvent obtainNoHistory(MotionEvent other) {
    if (other == null) throw new IllegalArgumentException("other motion event must not be null");
    MotionEvent event = new MotionEvent();
    event.properties = other.properties;
    event.sample = other.sample;
    event.downTime = other.downTime;
    event.action = other.action;
    event.meta = other.meta;
    event.buttons = other.buttons;
    event.xPrecision = other.xPrecision;
    event.yPrecision = other.yPrecision;
    event.device = other.device;
    event.edges = other.edges;
    event.source = other.source;
    event.displayId = other.displayId;
    event.flags = other.flags;
    event.classification = other.classification;
    event.actionButton = other.actionButton;
    event.hasOrientation = other.hasOrientation;
    if (other.transform != null) event.transform = other.transform.clone();
    return event;
  }
  public static MotionEvent obtain(MotionEvent other) {
    MotionEvent event = obtainNoHistory(other);
    if (other.historySize != 0) {
      event.history = other.history;
      event.historySize = other.historySize;
      event.sharedHistory = other.sharedHistory = true;
    }
    return event;
  }
  public int getSource() { return source; }
  public void setSource(int value) { source = value; }
  public int getDeviceId() { return device; }
  public long getEventTime() { return sample.time; }
  public long getEventTimeNanos() { return getEventTime() * 1_000_000L; }
  public long getDownTime() { return downTime; }
  public int getAction() { return action; }
  public int getActionMasked() { return action & ACTION_MASK; }
  public int getActionIndex() { return (action & ACTION_POINTER_INDEX_MASK) >> 8; }
  public void setAction(int value) { action = value; }
  public int getMetaState() { return meta; }
  public int getButtonState() { return buttons; }
  public int getActionButton() { return actionButton; }
  public void setActionButton(int value) { actionButton = value; }
  public void setButtonState(int value) { buttons = value; }
  public int getFlags() { return flags; }
  public int getEdgeFlags() { return edges; }
  public void setEdgeFlags(int value) { edges = value; }
  public int getClassification() { return classification; }
  public boolean isButtonPressed(int mask) { return mask != 0 && (buttons & mask) == mask; }
  public float getXPrecision() { return xPrecision; }
  public float getYPrecision() { return yPrecision; }
  public int getPointerCount() { return properties.length; }
  private void checkPointer(int index) {
    if (index < 0 || index >= properties.length) throw new IllegalArgumentException("Invalid pointer index");
  }
  private Sample previous(int position) {
    if (position < 0 || position >= historySize) throw new IllegalArgumentException("Invalid history position");
    return history[position];
  }
  public int getPointerId(int index) { checkPointer(index); return properties[index].id; }
  public int getToolType(int index) { checkPointer(index); return properties[index].toolType; }
  public void getPointerProperties(int index, PointerProperties out) {
    checkPointer(index);
    out.copyFrom(properties[index]);
  }
  public int findPointerIndex(int id) {
    for (int i = 0; i < properties.length; ++i) if (properties[i].id == id) return i;
    return -1;
  }

  public void offsetLocation(float dx, float dy) {
    if (dx == 0 && dy == 0) return;
    if (transform == null) transform = new float[]{1, 0, 0, 0, 1, 0, 0, 0, 1};
    transform[Matrix.MTRANS_X] += dx;
    transform[Matrix.MTRANS_Y] += dy;
    inverse = null;
  }
  public void setLocation(float x, float y) { offsetLocation(x - getX(), y - getY()); }
  public void transform(Matrix matrix) {
    if (matrix == null) throw new IllegalArgumentException("Missing motion matrix");
    Matrix result = new Matrix();
    if (transform != null) result.setValues(transform);
    result.postConcat(matrix);
    transform = new float[9];
    result.getValues(transform);
    inverse = null;
  }
  private boolean ignoreTransform() {
    return isFromSource(InputDevice.SOURCE_CLASS_JOYSTICK) || isFromSource(InputDevice.SOURCE_CLASS_POSITION)
        || isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE);
  }
  private float axis(PointerCoords point, int axis, float[] matrix) {
    if (matrix == null || ignoreTransform()) return point.getAxisValue(axis);
    if (axis == AXIS_X || axis == AXIS_Y) {
      int row = axis == AXIS_X ? 0 : 3;
      float position = matrix[row] * point.x + matrix[row + 1] * point.y;
      return isFromSource(InputDevice.SOURCE_CLASS_POINTER) ? position + matrix[row + 2] : position;
    }
    if (axis == AXIS_RELATIVE_X || axis == AXIS_RELATIVE_Y) {
      int row = axis == AXIS_RELATIVE_X ? 0 : 3;
      return matrix[row] * point.getAxisValue(AXIS_RELATIVE_X) + matrix[row + 1] * point.getAxisValue(AXIS_RELATIVE_Y);
    }
    if (axis == AXIS_ORIENTATION && hasOrientation) {
      double x = Math.sin(point.orientation), y = -Math.cos(point.orientation);
      return (float) Math.atan2(matrix[0] * x + matrix[1] * y, -matrix[3] * x - matrix[4] * y);
    }
    return point.getAxisValue(axis);
  }
  private void map(PointerCoords point, float[] matrix) {
    if (matrix == null || ignoreTransform()) return;
    float x = axis(point, AXIS_X, matrix);
    point.y = axis(point, AXIS_Y, matrix);
    point.x = x;
    point.orientation = axis(point, AXIS_ORIENTATION, matrix);
    if ((point.axes & ((1L << AXIS_RELATIVE_X) | (1L << AXIS_RELATIVE_Y))) != 0) {
      float dx = axis(point, AXIS_RELATIVE_X, matrix);
      point.setAxisValue(AXIS_RELATIVE_Y, axis(point, AXIS_RELATIVE_Y, matrix));
      point.setAxisValue(AXIS_RELATIVE_X, dx);
    }
  }
  private void coordinates(Sample from, int index, PointerCoords out) {
    checkPointer(index);
    out.copyFrom(from.point(index));
    map(out, transform);
  }
  public void getPointerCoords(int index, PointerCoords out) { coordinates(sample, index, out); }
  public void getHistoricalPointerCoords(int index, int position, PointerCoords out) {
    coordinates(previous(position), index, out);
  }
  public float getAxisValue(int axis) { return getAxisValue(axis, 0); }
  public float getAxisValue(int axis, int index) {
    checkPointer(index);
    return axis(sample.point(index), axis, transform);
  }
  public float getRawX() { return getRawX(0); }
  public float getRawY() { return getRawY(0); }
  public float getRawX(int index) { checkPointer(index); return sample.point(index).x; }
  public float getRawY(int index) { checkPointer(index); return sample.point(index).y; }
  public int getHistorySize() { return historySize; }
  public long getHistoricalEventTime(int position) { return previous(position).time; }
  public long getHistoricalEventTimeNanos(int position) { return getHistoricalEventTime(position) * 1_000_000L; }
  public float getHistoricalAxisValue(int axis, int index, int position) {
    checkPointer(index);
    return axis(previous(position).point(index), axis, transform);
  }
  public float getHistoricalAxisValue(int axis, int position) { return getHistoricalAxisValue(axis, 0, position); }
  public float getX() { return getX(0); }
  public float getX(int index) { return getAxisValue(AXIS_X, index); }
  public float getHistoricalX(int position) { return getHistoricalX(0, position); }
  public float getHistoricalX(int index, int position) {
    return getHistoricalAxisValue(AXIS_X, index, position);
  }
  public float getY() { return getY(0); }
  public float getY(int index) { return getAxisValue(AXIS_Y, index); }
  public float getHistoricalY(int position) { return getHistoricalY(0, position); }
  public float getHistoricalY(int index, int position) {
    return getHistoricalAxisValue(AXIS_Y, index, position);
  }
  public float getPressure() { return getPressure(0); }
  public float getPressure(int index) { return getAxisValue(AXIS_PRESSURE, index); }
  public float getHistoricalPressure(int position) { return getHistoricalPressure(0, position); }
  public float getHistoricalPressure(int index, int position) {
    return getHistoricalAxisValue(AXIS_PRESSURE, index, position);
  }
  public float getSize() { return getSize(0); }
  public float getSize(int index) { return getAxisValue(AXIS_SIZE, index); }
  public float getHistoricalSize(int position) { return getHistoricalSize(0, position); }
  public float getHistoricalSize(int index, int position) {
    return getHistoricalAxisValue(AXIS_SIZE, index, position);
  }
  public float getTouchMajor() { return getTouchMajor(0); }
  public float getTouchMajor(int index) { return getAxisValue(AXIS_TOUCH_MAJOR, index); }
  public float getHistoricalTouchMajor(int position) { return getHistoricalTouchMajor(0, position); }
  public float getHistoricalTouchMajor(int index, int position) {
    return getHistoricalAxisValue(AXIS_TOUCH_MAJOR, index, position);
  }
  public float getTouchMinor() { return getTouchMinor(0); }
  public float getTouchMinor(int index) { return getAxisValue(AXIS_TOUCH_MINOR, index); }
  public float getHistoricalTouchMinor(int position) { return getHistoricalTouchMinor(0, position); }
  public float getHistoricalTouchMinor(int index, int position) {
    return getHistoricalAxisValue(AXIS_TOUCH_MINOR, index, position);
  }
  public float getToolMajor() { return getToolMajor(0); }
  public float getToolMajor(int index) { return getAxisValue(AXIS_TOOL_MAJOR, index); }
  public float getHistoricalToolMajor(int position) { return getHistoricalToolMajor(0, position); }
  public float getHistoricalToolMajor(int index, int position) {
    return getHistoricalAxisValue(AXIS_TOOL_MAJOR, index, position);
  }
  public float getToolMinor() { return getToolMinor(0); }
  public float getToolMinor(int index) { return getAxisValue(AXIS_TOOL_MINOR, index); }
  public float getHistoricalToolMinor(int position) { return getHistoricalToolMinor(0, position); }
  public float getHistoricalToolMinor(int index, int position) {
    return getHistoricalAxisValue(AXIS_TOOL_MINOR, index, position);
  }
  public float getOrientation() { return getOrientation(0); }
  public float getOrientation(int index) { return getAxisValue(AXIS_ORIENTATION, index); }
  public float getHistoricalOrientation(int position) { return getHistoricalOrientation(0, position); }
  public float getHistoricalOrientation(int index, int position) {
    return getHistoricalAxisValue(AXIS_ORIENTATION, index, position);
  }

  public void addBatch(long time, float x, float y, float pressure, float size, int meta) {
    if (properties.length != 1) throw new IllegalArgumentException("Expected one pointer");
    PointerCoords point = new PointerCoords();
    point.x = x;
    point.y = y;
    point.pressure = pressure;
    point.size = size;
    append(new Single(time, point), meta);
  }
  public void addBatch(long time, PointerCoords[] coords, int meta) {
    append(copy(time, coords, properties.length), meta);
  }
  private void append(Sample next, int meta) {
    int kind = getActionMasked();
    if (kind != ACTION_MOVE && kind != ACTION_HOVER_MOVE)
      throw new IllegalStateException("Only motion events can batch samples");
    if (transform != null && !ignoreTransform()) toRaw(next);
    remember(sample);
    sample = next;
    this.meta |= meta;
  }
  // Like nativeAddBatch, accept window coordinates and store raw samples.
  private void toRaw(Sample next) {
    if (inverse == null) {
      Matrix forward = new Matrix(), back = new Matrix();
      forward.setValues(transform);
      if (!forward.invert(back)) throw new IllegalArgumentException("Non-invertible motion matrix");
      inverse = new float[9];
      back.getValues(inverse);
    }
    for (int i = 0; i < properties.length; ++i) map(next.point(i), inverse);
  }
  public void recycle() {
    history = EMPTY_HISTORY;
    historySize = 0;
    sharedHistory = false;
  }

  public static final Creator<MotionEvent> CREATOR = new Creator<>() {
    @Override public MotionEvent createFromParcel(Parcel in) {
      return (MotionEvent) InputEvent.CREATOR.createFromParcel(in);
    }
    @Override public MotionEvent[] newArray(int size) { return new MotionEvent[size]; }
  };

  // Venture parcels are in-process. Store raw samples and the window transform
  // separately so raw coordinates survive a round trip through an InputEvent.
  @Override public void writeToParcel(Parcel out, int parcelFlags) {
    out.writeInt(MOTION);
    out.writeLong(downTime);
    out.writeInt(action);
    out.writeInt(actionButton);
    out.writeInt(meta);
    out.writeInt(buttons);
    out.writeInt(device);
    out.writeInt(edges);
    out.writeInt(source);
    out.writeInt(flags);
    out.writeInt(displayId);
    out.writeInt(classification);
    out.writeFloat(xPrecision);
    out.writeFloat(yPrecision);
    out.writeFloatArray(transform);
    out.writeBoolean(hasOrientation);
    out.writeInt(properties.length);
    for (PointerProperties p : properties) {
      out.writeInt(p.id);
      out.writeInt(p.toolType);
    }
    out.writeInt(historySize + 1);
    // Parcel snapshots each float array. Reuse the packing buffer when
    // consecutive points have the same number of axes.
    float[] packed = null;
    for (int i = 0; i <= historySize; ++i) {
      Sample s = i == historySize ? sample : history[i];
      out.writeLong(s.time);
      for (int j = 0; j < properties.length; ++j) {
        PointerCoords p = s.point(j);
        out.writeLong(p.axes);
        out.writeBoolean(p.resampled);
        int count = Long.bitCount(p.axes);
        if (packed == null || packed.length != 9 + count) packed = new float[9 + count];
        for (int axis = 0; axis <= AXIS_ORIENTATION; ++axis) packed[axis] = p.getAxisValue(axis);
        if (count != 0) System.arraycopy(p.values, 0, packed, 9, count);
        out.writeFloatArray(packed);
      }
    }
  }

  private static PointerCoords readPoint(Parcel in) {
    PointerCoords p = new PointerCoords();
    p.axes = in.readLong();
    p.resampled = in.readBoolean();
    float[] packed = in.createFloatArray();
    if ((p.axes & 0x1ff) != 0 || packed == null || packed.length != 9 + Long.bitCount(p.axes))
      throw new IllegalArgumentException("Invalid pointer axes");
    for (int axis = 0; axis <= AXIS_ORIENTATION; ++axis) p.setAxisValue(axis, packed[axis]);
    if (p.axes != 0) p.values = Arrays.copyOfRange(packed, 9, packed.length);
    return p;
  }

  static MotionEvent readBody(Parcel in) {
    MotionEvent event = new MotionEvent();
    event.downTime = in.readLong();
    event.action = in.readInt();
    event.actionButton = in.readInt();
    event.meta = in.readInt();
    event.buttons = in.readInt();
    event.device = in.readInt();
    event.edges = in.readInt();
    event.source = in.readInt();
    event.flags = in.readInt();
    event.displayId = in.readInt();
    event.classification = in.readInt();
    event.xPrecision = in.readFloat();
    event.yPrecision = in.readFloat();
    event.transform = in.createFloatArray();
    event.hasOrientation = in.readBoolean();
    if (event.transform != null && event.transform.length != 9)
      throw new IllegalArgumentException("Invalid motion transform");
    int count = in.readInt();
    if (count < 1 || count > 32) throw new IllegalArgumentException("Pointer count");
    event.properties = new PointerProperties[count];
    for (int i = 0; i < count; ++i) {
      PointerProperties p = new PointerProperties();
      p.id = in.readInt();
      p.toolType = in.readInt();
      event.properties[i] = p;
    }
    int samples = in.readInt();
    if (samples < 1 || samples > in.dataAvail() / (1 + 3 * count))
      throw new IllegalArgumentException("Invalid sample count");
    if (samples > 1) event.history = new Sample[samples - 1];
    for (int i = 0; i < samples; ++i) {
      long time = in.readLong();
      Sample sample;
      if (count == 1) sample = new Single(time, readPoint(in));
      else {
        PointerCoords[] points = new PointerCoords[count];
        for (int j = 0; j < count; ++j) points[j] = readPoint(in);
        sample = new Multiple(time, points);
      }
      if (i + 1 == samples) event.sample = sample;
      else event.history[event.historySize++] = sample;
    }
    return event;
  }

  @Override public String toString() {
    StringBuilder result = new StringBuilder("MotionEvent { action=").append(actionToString(action));
    for (int i = 0; i < properties.length; ++i)
      result.append(", id[").append(i).append("]=").append(getPointerId(i))
          .append(", x[").append(i).append("]=").append(getX(i))
          .append(", y[").append(i).append("]=").append(getY(i));
    return result.append(", pointerCount=").append(properties.length).append(", historySize=").append(historySize)
        .append(", eventTime=").append(getEventTime()).append(", downTime=").append(downTime)
        .append(", deviceId=").append(device).append(", source=0x").append(Integer.toHexString(source))
        .append(", displayId=").append(displayId).append(" }").toString();
  }
}
