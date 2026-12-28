package android.view;

import android.os.Parcel;
import android.os.Parcelable;
import java.util.Objects;

public abstract class AbsSavedState implements Parcelable {
  public static final AbsSavedState EMPTY_STATE = new AbsSavedState() {};
  private final Parcelable parent;

  private AbsSavedState() { parent = null; }
  protected AbsSavedState(Parcelable superState) {
    parent = superState == EMPTY_STATE ? null : Objects.requireNonNull(superState);
  }
  protected AbsSavedState(Parcel source) { this(source, null); }
  protected AbsSavedState(Parcel source, ClassLoader loader) {
    Parcelable state = source.readParcelable(loader);
    parent = state == null ? EMPTY_STATE : state;
  }
  public final Parcelable getSuperState() { return parent; }
  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel dest, int flags) { dest.writeParcelable(parent, flags); }

  public static final Parcelable.Creator<AbsSavedState> CREATOR = new Parcelable.ClassLoaderCreator<>() {
    public AbsSavedState createFromParcel(Parcel source, ClassLoader loader) {
      if (source.readParcelable(loader) != null) throw new IllegalStateException("Expected an empty parent state");
      return EMPTY_STATE;
    }
    public AbsSavedState createFromParcel(Parcel source) { return createFromParcel(source, null); }
    public AbsSavedState[] newArray(int size) { return new AbsSavedState[size]; }
  };
}
