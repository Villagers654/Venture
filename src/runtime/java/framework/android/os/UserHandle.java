package android.os;

/** AOSP android.os.UserHandle: a Quest runs apps as its single owner user, id 0. */
public final class UserHandle implements Parcelable {
  private static final int USER_NULL = -10000;
  public static final int PER_USER_RANGE = 100000;
  public static final int USER_SYSTEM = 0;
  public static final UserHandle SYSTEM = new UserHandle(USER_SYSTEM);
  private final int handle;
  public UserHandle(int handle) { this.handle = handle; }
  public static UserHandle of(int userId) { return userId == USER_SYSTEM ? SYSTEM : new UserHandle(userId); }
  public static UserHandle getUserHandleForUid(int uid) { return of(getUserId(uid)); }
  public static int getUserId(int uid) { return uid / PER_USER_RANGE; }
  public static int getAppId(int uid) { return uid % PER_USER_RANGE; }
  public static int myUserId() { return getUserId(Process.myUid()); }
  public int getIdentifier() { return handle; }
  public boolean isSystem() { return handle == USER_SYSTEM; }
  @Override public boolean equals(Object o) { return o instanceof UserHandle other && other.handle == handle; }
  @Override public int hashCode() { return handle; }
  @Override public String toString() { return "UserHandle{" + handle + "}"; }

  public UserHandle(Parcel in) { this(in.readInt()); }
  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel out, int flags) { out.writeInt(handle); }
  public static void writeToParcel(UserHandle user, Parcel out) {
    out.writeInt(user == null ? USER_NULL : user.handle);
  }
  public static UserHandle readFromParcel(Parcel in) {
    int id = in.readInt();
    return id == USER_NULL ? null : of(id);
  }
  public static final Creator<UserHandle> CREATOR = new Creator<>() {
    @Override public UserHandle createFromParcel(Parcel in) { return of(in.readInt()); }
    @Override public UserHandle[] newArray(int size) { return new UserHandle[size]; }
  };
}
