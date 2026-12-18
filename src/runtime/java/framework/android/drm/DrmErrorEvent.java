package android.drm;

/** Event type of the legacy DrmManagerClient error callback. */
@Deprecated
public class DrmErrorEvent {
  private final int id, type;
  private final String message;
  public DrmErrorEvent(int uniqueId, int type, String message) {
    this.id = uniqueId;
    this.type = type;
    this.message = message;
  }
  public int getUniqueId() { return id; }
  public int getType() { return type; }
  public String getMessage() { return message; }
}
