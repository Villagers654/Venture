package android.view;

import android.os.Parcel;
import android.os.Parcelable;

public abstract class InputEvent implements Parcelable {
  static final int MOTION = 1, KEY = 2;
  public static final Creator<InputEvent> CREATOR = new Creator<>() {
    @Override public InputEvent createFromParcel(Parcel in) {
      return switch (in.readInt()) {
        case MOTION -> MotionEvent.readBody(in);
        case KEY -> KeyEvent.readBody(in);
        default -> throw new IllegalArgumentException("Unknown input event type");
      };
    }
    @Override public InputEvent[] newArray(int size) { return new InputEvent[size]; }
  };
  @Override public int describeContents() { return 0; }
  public final InputDevice getDevice() { return InputDevice.getDevice(getDeviceId()); }
  public boolean isFromSource(int source) { return (getSource() & source) == source; }
  public abstract int getSource();
  public abstract int getDeviceId();
  public abstract long getEventTime();
}
