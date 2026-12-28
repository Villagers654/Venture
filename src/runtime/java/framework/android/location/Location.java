package android.location;

import android.os.Bundle;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.SystemClock;
import android.util.Printer;
import java.util.Locale;
import java.util.Objects;

/** Coordinates and metadata supplied by the caller. No sensor or provider access. */
public class Location implements Parcelable {
  public static final int FORMAT_DEGREES = 0, FORMAT_MINUTES = 1, FORMAT_SECONDS = 2;
  private static final int ALTITUDE = 1, SPEED = 2, BEARING = 4, ACCURACY = 8, MOCK = 16,
      VERTICAL = 32, SPEED_ACCURACY = 64, BEARING_ACCURACY = 128, UNCERTAINTY = 256,
      MSL_ALTITUDE = 512, MSL_ACCURACY = 1024;

  private int fields;
  private long time, elapsed;
  private double latitude, longitude, altitude;
  private float accuracy, speed, bearing;

  // Most points only need a provider name (String or null). Promote this
  // slot to a full metadata object on the first extended measurement or
  // extras write, leaving the common location the same size as before.
  private Object source;
  private static final class Metadata {
    String provider;
    Bundle extras;
    double uncertainty, mslAltitude;
    float verticalAccuracy, speedAccuracy, bearingAccuracy, mslAccuracy;

    Metadata(String provider) { this.provider = provider; }
    Metadata(Metadata other) {
      provider = other.provider;
      extras = other.extras == null ? null : new Bundle(other.extras);
      verticalAccuracy = other.verticalAccuracy;
      speedAccuracy = other.speedAccuracy;
      bearingAccuracy = other.bearingAccuracy;
      uncertainty = other.uncertainty;
      mslAltitude = other.mslAltitude;
      mslAccuracy = other.mslAccuracy;
    }
  }
  private Metadata metadata() {
    if (source instanceof Metadata existing) return existing;
    Metadata created = new Metadata((String) source);
    source = created;
    return created;
  }

  public Location(String provider) { source = provider; }
  public Location(Location other) { set(other); }

  public void set(Location other) {
    fields = other.fields;
    source = other.source instanceof Metadata data ? new Metadata(data) : other.source;
    time = other.time;
    elapsed = other.elapsed;
    latitude = other.latitude;
    longitude = other.longitude;
    altitude = other.altitude;
    speed = other.speed;
    bearing = other.bearing;
    accuracy = other.accuracy;
  }
  public void reset() {
    source = null;
    fields = 0;
    time = elapsed = 0;
    latitude = longitude = altitude = 0;
    speed = bearing = accuracy = 0;
  }
  public String getProvider() { return source instanceof Metadata data ? data.provider : (String) source; }
  public void setProvider(String value) {
    if (source instanceof Metadata data) data.provider = value;
    else source = value;
  }
  public double getLatitude() { return latitude; }
  public void setLatitude(double value) { latitude = value; }
  public double getLongitude() { return longitude; }
  public void setLongitude(double value) { longitude = value; }
  public long getTime() { return time; }
  public void setTime(long value) { time = value; }
  public long getElapsedRealtimeNanos() { return elapsed; }
  public void setElapsedRealtimeNanos(long value) { elapsed = value; }
  public long getElapsedRealtimeMillis() { return elapsed / 1_000_000; }
  public long getElapsedRealtimeAgeMillis(long now) { return now - getElapsedRealtimeMillis(); }
  public long getElapsedRealtimeAgeMillis() { return getElapsedRealtimeAgeMillis(SystemClock.elapsedRealtime()); }
  public boolean isComplete() { return getProvider() != null && hasAccuracy() && time != 0 && elapsed != 0; }
  public boolean isMock() { return (fields & MOCK) != 0; }
  public boolean isFromMockProvider() { return isMock(); }
  public void setMock(boolean value) { fields = value ? fields | MOCK : fields & ~MOCK; }
  public Bundle getExtras() { return source instanceof Metadata data ? data.extras : null; }
  public void setExtras(Bundle value) {
    if (value != null) metadata().extras = new Bundle(value);
    else if (source instanceof Metadata data) data.extras = null;
  }

  public boolean hasAltitude() { return (fields & ALTITUDE) != 0; }
  public double getAltitude() { return altitude; }
  public void setAltitude(double value) { altitude = value; fields |= ALTITUDE; }
  public void removeAltitude() { fields &= ~ALTITUDE; altitude = 0; }

  public boolean hasSpeed() { return (fields & SPEED) != 0; }
  public float getSpeed() { return speed; }
  public void setSpeed(float value) { speed = value; fields |= SPEED; }
  public void removeSpeed() { fields &= ~SPEED; speed = 0; }

  public boolean hasBearing() { return (fields & BEARING) != 0; }
  public float getBearing() { return bearing; }
  public void setBearing(float value) {
    if (!Float.isFinite(value)) throw new IllegalArgumentException("Bearing must be finite");
    float degrees = value % 360f + 0f; // Normalize negative zero too.
    bearing = degrees < 0 ? degrees + 360f : degrees;
    fields |= BEARING;
  }
  public void removeBearing() { fields &= ~BEARING; bearing = 0; }

  public boolean hasAccuracy() { return (fields & ACCURACY) != 0; }
  public float getAccuracy() { return accuracy; }
  public void setAccuracy(float value) { accuracy = value; fields |= ACCURACY; }
  public void removeAccuracy() { fields &= ~ACCURACY; accuracy = 0; }

  public boolean hasVerticalAccuracy() { return (fields & VERTICAL) != 0; }
  public float getVerticalAccuracyMeters() {
    return source instanceof Metadata data && hasVerticalAccuracy() ? data.verticalAccuracy : 0;
  }
  public void setVerticalAccuracyMeters(float value) {
    metadata().verticalAccuracy = value;
    fields |= VERTICAL;
  }
  public void removeVerticalAccuracy() { fields &= ~VERTICAL; }

  public boolean hasSpeedAccuracy() { return (fields & SPEED_ACCURACY) != 0; }
  public float getSpeedAccuracyMetersPerSecond() {
    return source instanceof Metadata data && hasSpeedAccuracy() ? data.speedAccuracy : 0;
  }
  public void setSpeedAccuracyMetersPerSecond(float value) {
    metadata().speedAccuracy = value;
    fields |= SPEED_ACCURACY;
  }
  public void removeSpeedAccuracy() { fields &= ~SPEED_ACCURACY; }

  public boolean hasBearingAccuracy() { return (fields & BEARING_ACCURACY) != 0; }
  public float getBearingAccuracyDegrees() {
    return source instanceof Metadata data && hasBearingAccuracy() ? data.bearingAccuracy : 0;
  }
  public void setBearingAccuracyDegrees(float value) {
    metadata().bearingAccuracy = value;
    fields |= BEARING_ACCURACY;
  }
  public void removeBearingAccuracy() { fields &= ~BEARING_ACCURACY; }

  public boolean hasElapsedRealtimeUncertaintyNanos() { return (fields & UNCERTAINTY) != 0; }
  public double getElapsedRealtimeUncertaintyNanos() {
    return source instanceof Metadata data && hasElapsedRealtimeUncertaintyNanos() ? data.uncertainty : 0;
  }
  public void setElapsedRealtimeUncertaintyNanos(double value) {
    metadata().uncertainty = value;
    fields |= UNCERTAINTY;
  }
  public void removeElapsedRealtimeUncertaintyNanos() { fields &= ~UNCERTAINTY; }

  public boolean hasMslAltitude() { return (fields & MSL_ALTITUDE) != 0; }
  public double getMslAltitudeMeters() {
    return source instanceof Metadata data && hasMslAltitude() ? data.mslAltitude : 0;
  }
  public void setMslAltitudeMeters(double value) {
    metadata().mslAltitude = value;
    fields |= MSL_ALTITUDE;
  }
  public void removeMslAltitude() { fields &= ~MSL_ALTITUDE; }

  public boolean hasMslAltitudeAccuracy() { return (fields & MSL_ACCURACY) != 0; }
  public float getMslAltitudeAccuracyMeters() {
    return source instanceof Metadata data && hasMslAltitudeAccuracy() ? data.mslAccuracy : 0;
  }
  public void setMslAltitudeAccuracyMeters(float value) {
    metadata().mslAccuracy = value;
    fields |= MSL_ACCURACY;
  }
  public void removeMslAltitudeAccuracy() { fields &= ~MSL_ACCURACY; }

  public static String convert(double coordinate, int format) { return LocationMath.format(coordinate, format); }
  public static double convert(String coordinate) { return LocationMath.parse(coordinate); }
  public static void distanceBetween(double lat1, double lon1, double lat2, double lon2, float[] results) {
    if (results == null || results.length == 0) throw new IllegalArgumentException("Missing distance output");
    var path = LocationMath.inverse(lat1, lon1, lat2, lon2);
    results[0] = path.distance;
    if (results.length >= 2) results[1] = path.start;
    if (results.length >= 3) results[2] = path.end;
  }
  public float distanceTo(Location dest) {
    return LocationMath.inverse(latitude, longitude, dest.latitude, dest.longitude).distance;
  }
  public float bearingTo(Location dest) {
    return LocationMath.inverse(latitude, longitude, dest.latitude, dest.longitude).start;
  }

  private static boolean sameExtras(Bundle a, Bundle b) {
    if (a == b) return true;
    if (a == null || a.isEmpty()) return b == null || b.isEmpty();
    if (b == null || a.size() != b.size()) return false;
    for (String key : a.keySet()) {
      if (!b.containsKey(key) || !Objects.equals(a.get(key), b.get(key))) return false;
    }
    return true;
  }
  @Override public boolean equals(Object value) {
    if (this == value) return true;
    // Android compares the measured values. The mock flag is provenance.
    return value instanceof Location other && ((fields ^ other.fields) & ~MOCK) == 0
        && time == other.time && elapsed == other.elapsed && Objects.equals(getProvider(), other.getProvider())
        && Double.compare(latitude, other.latitude) == 0 && Double.compare(longitude, other.longitude) == 0
        && (!hasAltitude() || Double.compare(altitude, other.altitude) == 0)
        && (!hasSpeed() || Float.compare(speed, other.speed) == 0)
        && (!hasBearing() || Float.compare(bearing, other.bearing) == 0)
        && (!hasAccuracy() || Float.compare(accuracy, other.accuracy) == 0)
        && (!hasVerticalAccuracy() || Float.compare(getVerticalAccuracyMeters(), other.getVerticalAccuracyMeters()) == 0)
        && (!hasSpeedAccuracy() || Float.compare(getSpeedAccuracyMetersPerSecond(), other.getSpeedAccuracyMetersPerSecond()) == 0)
        && (!hasBearingAccuracy() || Float.compare(getBearingAccuracyDegrees(), other.getBearingAccuracyDegrees()) == 0)
        && (!hasElapsedRealtimeUncertaintyNanos() || Double.compare(getElapsedRealtimeUncertaintyNanos(), other.getElapsedRealtimeUncertaintyNanos()) == 0)
        && (!hasMslAltitude() || Double.compare(getMslAltitudeMeters(), other.getMslAltitudeMeters()) == 0)
        && (!hasMslAltitudeAccuracy() || Float.compare(getMslAltitudeAccuracyMeters(), other.getMslAltitudeAccuracyMeters()) == 0)
        && sameExtras(getExtras(), other.getExtras());
  }
  @Override public int hashCode() {
    int result = 31 + Objects.hashCode(getProvider());
    result = 31 * result + Long.hashCode(elapsed);
    result = 31 * result + Double.hashCode(latitude);
    return 31 * result + Double.hashCode(longitude);
  }
  @Override public String toString() {
    var s = new StringBuilder("Location[").append(getProvider()).append(' ')
        .append(String.format(Locale.ROOT, "%.6f,%.6f", latitude, longitude));
    if (hasAccuracy()) s.append(" hAcc=").append(accuracy);
    s.append(" et=").append(getElapsedRealtimeMillis()).append("ms");
    if (hasAltitude()) s.append(" alt=").append(altitude);
    if (hasAltitude() && hasVerticalAccuracy()) s.append(" vAcc=").append(getVerticalAccuracyMeters());
    if (hasMslAltitude()) s.append(" mslAlt=").append(getMslAltitudeMeters());
    if (hasMslAltitude() && hasMslAltitudeAccuracy()) s.append(" mslAltAcc=").append(getMslAltitudeAccuracyMeters());
    if (hasSpeed()) s.append(" vel=").append(speed);
    if (hasSpeed() && hasSpeedAccuracy()) s.append(" sAcc=").append(getSpeedAccuracyMetersPerSecond());
    if (hasBearing()) s.append(" bear=").append(bearing);
    if (hasBearing() && hasBearingAccuracy()) s.append(" bAcc=").append(getBearingAccuracyDegrees());
    if (isMock()) s.append(" mock");
    Bundle extras = getExtras();
    if (extras != null && !extras.isEmpty()) s.append(" {").append(extras).append('}');
    return s.append(']').toString();
  }
  public void dump(Printer printer, String prefix) { printer.println(prefix + this); }

  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel out, int flags) {
    out.writeString(getProvider());
    out.writeInt(fields);
    out.writeLong(time);
    out.writeLong(elapsed);
    if (hasElapsedRealtimeUncertaintyNanos()) out.writeDouble(getElapsedRealtimeUncertaintyNanos());
    out.writeDouble(latitude);
    out.writeDouble(longitude);
    if (hasAltitude()) out.writeDouble(altitude);
    if (hasSpeed()) out.writeFloat(speed);
    if (hasBearing()) out.writeFloat(bearing);
    if (hasAccuracy()) out.writeFloat(accuracy);
    if (hasVerticalAccuracy()) out.writeFloat(getVerticalAccuracyMeters());
    if (hasSpeedAccuracy()) out.writeFloat(getSpeedAccuracyMetersPerSecond());
    if (hasBearingAccuracy()) out.writeFloat(getBearingAccuracyDegrees());
    if (hasMslAltitude()) out.writeDouble(getMslAltitudeMeters());
    if (hasMslAltitudeAccuracy()) out.writeFloat(getMslAltitudeAccuracyMeters());
    out.writeBundle(getExtras());
  }
  public static final Parcelable.Creator<Location> CREATOR = new Parcelable.Creator<>() {
    public Location createFromParcel(Parcel in) {
      var v = new Location(in.readString());
      v.fields = in.readInt();
      v.time = in.readLong();
      v.elapsed = in.readLong();
      if (v.hasElapsedRealtimeUncertaintyNanos()) v.metadata().uncertainty = in.readDouble();
      v.latitude = in.readDouble();
      v.longitude = in.readDouble();
      if (v.hasAltitude()) v.altitude = in.readDouble();
      if (v.hasSpeed()) v.speed = in.readFloat();
      if (v.hasBearing()) v.bearing = in.readFloat();
      if (v.hasAccuracy()) v.accuracy = in.readFloat();
      if (v.hasVerticalAccuracy()) v.metadata().verticalAccuracy = in.readFloat();
      if (v.hasSpeedAccuracy()) v.metadata().speedAccuracy = in.readFloat();
      if (v.hasBearingAccuracy()) v.metadata().bearingAccuracy = in.readFloat();
      if (v.hasMslAltitude()) v.metadata().mslAltitude = in.readDouble();
      if (v.hasMslAltitudeAccuracy()) v.metadata().mslAccuracy = in.readFloat();
      Bundle extras = in.readBundle();
      if (extras != null) v.metadata().extras = extras;
      return v;
    }
    public Location[] newArray(int size) { return new Location[size]; }
  };
}
