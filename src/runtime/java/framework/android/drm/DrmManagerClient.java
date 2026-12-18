package android.drm;

/**
 * Legacy listener types referenced by players even for unprotected local
 * files. Venture has no Android DRM engines or device provisioning.
 */
@Deprecated
public class DrmManagerClient implements AutoCloseable {
  public interface OnErrorListener {
    void onError(DrmManagerClient client, DrmErrorEvent event);
  }
  public DrmManagerClient(android.content.Context context) {}
  public String[] getAvailableDrmEngines() { return new String[0]; }
  public void setOnErrorListener(OnErrorListener listener) {}
  public void release() { close(); }
  @Override public void close() {}
}
