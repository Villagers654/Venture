package android.app;

import android.content.Context;

/** App-op queries for the single installed game in this process. */
public final class AppOpsManager {
  public static final int MODE_ALLOWED = 0, MODE_IGNORED = 1, MODE_ERRORED = 2, MODE_DEFAULT = 3;
  private final Context context;

  public AppOpsManager(Context context) {
    this.context = context;
  }

  private boolean ownsPackage(int uid, String packageName) {
    return uid == android.os.Process.myUid() && context.getPackageName().equals(packageName);
  }

  public void checkPackage(int uid, String packageName) {
    if (!ownsPackage(uid, packageName))
      throw new SecurityException("Package " + packageName + " does not belong to uid " + uid);
  }

  public int checkOpNoThrow(String op, int uid, String packageName) {
    if (!ownsPackage(uid, packageName))
      return MODE_ERRORED;
    return MODE_DEFAULT;
  }

  public int unsafeCheckOpNoThrow(String op, int uid, String packageName) {
    return checkOpNoThrow(op, uid, packageName);
  }

  public int noteOpNoThrow(String op, int uid, String packageName) {
    return checkOpNoThrow(op, uid, packageName);
  }
}
