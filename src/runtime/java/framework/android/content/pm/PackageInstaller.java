package android.content.pm;
import java.util.ArrayList;
import java.util.List;
/** PackageManager.getPackageInstaller() (API 21). Nothing installs packages in a Venture
 *  process, so no install session ever exists. Google VR's VrCoreUtils lists the sessions
 *  to tell "VR Services is being installed" from "not installed". */
public class PackageInstaller {
  public static final String EXTRA_STATUS = "android.content.pm.extra.STATUS",
      EXTRA_STATUS_MESSAGE = "android.content.pm.extra.STATUS_MESSAGE",
      EXTRA_SESSION_ID = "android.content.pm.extra.SESSION_ID",
      EXTRA_PACKAGE_NAME = "android.content.pm.extra.PACKAGE_NAME";
  public static final int STATUS_SUCCESS = 0, STATUS_FAILURE = 1, STATUS_FAILURE_ABORTED = 3,
      STATUS_FAILURE_INCOMPATIBLE = 7;
  // Read by layoutlib's PackageInstaller.Session in a 2D process.
  public static final boolean ENABLE_REVOCABLE_FD = false;
  PackageInstaller() {}
  public List<SessionInfo> getAllSessions() { return new ArrayList<>(); }
  public List<SessionInfo> getMySessions() { return new ArrayList<>(); }
  public SessionInfo getSessionInfo(int sessionId) { return null; }
  public void registerSessionCallback(SessionCallback callback) {}
  public void registerSessionCallback(SessionCallback callback, android.os.Handler handler) {}
  public void unregisterSessionCallback(SessionCallback callback) {}
  public static class SessionInfo implements android.os.Parcelable {
    public static final android.os.Parcelable.Creator<SessionInfo> CREATOR =
        new android.os.Parcelable.Creator<SessionInfo>() {
          public SessionInfo createFromParcel(android.os.Parcel in) { return new SessionInfo(); }
          public SessionInfo[] newArray(int size) { return new SessionInfo[size]; }
        };
    SessionInfo() {}
    public static String userActionToString(int action) { return Integer.toString(action); }
    public android.os.UserHandle getUser() { return android.os.Process.myUserHandle(); }
    public int getSessionId() { return 0; }
    public String getAppPackageName() { return null; }
    public String getInstallerPackageName() { return null; }
    public float getProgress() { return 0f; }
    public boolean isActive() { return false; }
    public boolean isSealed() { return false; }
    public int describeContents() { return 0; }
    public void writeToParcel(android.os.Parcel out, int flags) {}
  }
  public abstract static class SessionCallback {
    public abstract void onCreated(int sessionId);
    public abstract void onBadgingChanged(int sessionId);
    public abstract void onActiveChanged(int sessionId, boolean active);
    public abstract void onProgressChanged(int sessionId, float progress);
    public abstract void onFinished(int sessionId, boolean success);
  }
}
