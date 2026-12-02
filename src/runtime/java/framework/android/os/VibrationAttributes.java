package android.os;

/** AOSP android.os.VibrationAttributes: what a vibration is for. */
public final class VibrationAttributes {
  public static final int USAGE_UNKNOWN = 0, USAGE_ALARM = 17, USAGE_RINGTONE = 33, USAGE_NOTIFICATION = 49,
      USAGE_COMMUNICATION_REQUEST = 65, USAGE_TOUCH = 18, USAGE_PHYSICAL_EMULATION = 34, USAGE_HARDWARE_FEEDBACK = 50,
      USAGE_MEDIA = 19, USAGE_ACCESSIBILITY = 66;
  private final int usage, flags;
  private VibrationAttributes(int usage, int flags) {
    this.usage = usage;
    this.flags = flags;
  }
  public static VibrationAttributes createForUsage(int usage) { return new VibrationAttributes(usage, 0); }
  public int getUsage() { return usage; }
  public int getFlags() { return flags; }
  public static final class Builder {
    private int usage, flags;
    public Builder() {}
    public Builder(VibrationAttributes attributes) {
      if (attributes != null) { usage = attributes.usage; flags = attributes.flags; }
    }
    public Builder setUsage(int usage) { this.usage = usage; return this; }
    public Builder setFlags(int flags, int mask) { this.flags = (this.flags & ~mask) | (flags & mask); return this; }
    public VibrationAttributes build() { return new VibrationAttributes(usage, flags); }
  }
}
