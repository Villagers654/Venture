package android.content.pm;

/** Installed manifest component matched by PackageManager. */
public class ResolveInfo {
  public ActivityInfo activityInfo;
  public ServiceInfo serviceInfo;
  public ProviderInfo providerInfo;
  public int specificIndex = -1;
  public int priority;
  public int match;
  public boolean isDefault;
}
