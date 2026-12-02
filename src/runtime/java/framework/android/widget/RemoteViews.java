package android.widget;

/**
 * A layout another process inflates (a notification's custom view, a widget). Venture shows no
 * system notification shade, so these are only held: NotificationCompat and other builders set a
 * notification's contentView, bigContentView and headsUpContentView fields with them.
 */
public class RemoteViews implements android.os.Parcelable {
  private final String packageName;
  private final int layoutId;
  public RemoteViews(String packageName, int layoutId) {
    this.packageName = packageName;
    this.layoutId = layoutId;
  }
  public String getPackage() { return packageName; }
  public int getLayoutId() { return layoutId; }
  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(android.os.Parcel out, int flags) {
    out.writeString(packageName);
    out.writeInt(layoutId);
  }
  public static final android.os.Parcelable.Creator<RemoteViews> CREATOR = new android.os.Parcelable.Creator<>() {
    @Override public RemoteViews createFromParcel(android.os.Parcel in) {
      return new RemoteViews(in.readString(), in.readInt());
    }
    @Override public RemoteViews[] newArray(int size) { return new RemoteViews[size]; }
  };
}
