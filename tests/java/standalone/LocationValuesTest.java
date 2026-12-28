import android.location.Location;
import android.location.LocationListener;
import android.os.Bundle;
import android.os.Parcel;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

public final class LocationValuesTest {
  private static void check(boolean ok, String message) {
    if (!ok) throw new AssertionError(message);
  }
  private static void invalid(Runnable action) {
    try { action.run(); } catch (IllegalArgumentException expected) { return; }
    throw new AssertionError("invalid input accepted");
  }

  private static void set(Location value, int mask) {
    value.setMock((mask & 16) != 0);
    if ((mask & 1) != 0) value.setAltitude(0.125f);
    if ((mask & 2) != 0) value.setSpeed(1.125f);
    if ((mask & 4) != 0) value.setBearing(314.75f);
    if ((mask & 8) != 0) value.setAccuracy(3.125f);
    if ((mask & 32) != 0) value.setVerticalAccuracyMeters(4.125f);
    if ((mask & 64) != 0) value.setSpeedAccuracyMetersPerSecond(5.125f);
    if ((mask & 128) != 0) value.setBearingAccuracyDegrees(6.125f);
    if ((mask & 256) != 0) value.setElapsedRealtimeUncertaintyNanos(7.125f);
    if ((mask & 512) != 0) value.setMslAltitudeMeters(8.125f);
    if ((mask & 1024) != 0) value.setMslAltitudeAccuracyMeters(9.125f);
  }

  private static void expect(Location value, int mask) {
    check(value.isMock() == ((mask & 16) != 0) && value.isFromMockProvider() == value.isMock(), "mock");
    check(value.hasAltitude() == ((mask & 1) != 0)
        && (!value.hasAltitude() || value.getAltitude() == 0.125f), "Altitude");
    check(value.hasSpeed() == ((mask & 2) != 0)
        && (!value.hasSpeed() || value.getSpeed() == 1.125f), "Speed");
    check(value.hasBearing() == ((mask & 4) != 0)
        && (!value.hasBearing() || value.getBearing() == 314.75f), "Bearing");
    check(value.hasAccuracy() == ((mask & 8) != 0)
        && (!value.hasAccuracy() || value.getAccuracy() == 3.125f), "Accuracy");
    check(value.hasVerticalAccuracy() == ((mask & 32) != 0)
        && (!value.hasVerticalAccuracy() || value.getVerticalAccuracyMeters() == 4.125f), "VerticalAccuracy");
    check(value.hasSpeedAccuracy() == ((mask & 64) != 0)
        && (!value.hasSpeedAccuracy() || value.getSpeedAccuracyMetersPerSecond() == 5.125f), "SpeedAccuracy");
    check(value.hasBearingAccuracy() == ((mask & 128) != 0)
        && (!value.hasBearingAccuracy() || value.getBearingAccuracyDegrees() == 6.125f), "BearingAccuracy");
    check(value.hasElapsedRealtimeUncertaintyNanos() == ((mask & 256) != 0)
        && (!value.hasElapsedRealtimeUncertaintyNanos() || value.getElapsedRealtimeUncertaintyNanos() == 7.125f), "ElapsedRealtimeUncertaintyNanos");
    check(value.hasMslAltitude() == ((mask & 512) != 0)
        && (!value.hasMslAltitude() || value.getMslAltitudeMeters() == 8.125f), "MslAltitude");
    check(value.hasMslAltitudeAccuracy() == ((mask & 1024) != 0)
        && (!value.hasMslAltitudeAccuracy() || value.getMslAltitudeAccuracyMeters() == 9.125f), "MslAltitudeAccuracy");
  }
  private static void clear(Location value) {
    value.removeAltitude();
    value.removeSpeed();
    value.removeBearing();
    value.removeAccuracy();
    value.removeVerticalAccuracy();
    value.removeSpeedAccuracy();
    value.removeBearingAccuracy();
    value.removeElapsedRealtimeUncertaintyNanos();
    value.removeMslAltitude();
    value.removeMslAltitudeAccuracy();
  }

  private static void metadata() {
    var point = new Location("first");
    point.setProvider("second");
    point.setSpeedAccuracyMetersPerSecond(7);
    check(point.getProvider().equals("second"), "provider survives adding metadata");
    var copy = new Location(point);
    point.setProvider("third");
    point.setSpeedAccuracyMetersPerSecond(11);
    check(copy.getProvider().equals("second") && copy.getSpeedAccuracyMetersPerSecond() == 7,
        "metadata has independent ownership");
    point.set(new Location((String) null));
    check(point.getProvider() == null && !point.hasSpeedAccuracy(), "return to basic point");
  }

  private static void parcel() {
    for (int mask = 0; mask < 2048; mask++) {
      Location value = new Location("synthetic");
      value.setLatitude(12.34);
      value.setLongitude(-56.78);
      value.setTime(1234567890123L);
      value.setElapsedRealtimeNanos(12345678901L);
      set(value, mask);
      check(value.isComplete() == value.hasAccuracy(), "completeness");
      check(value.getElapsedRealtimeMillis() == 12345 && value.getElapsedRealtimeAgeMillis(12349) == 4,
          "age uses elapsed time");
      Bundle extras = new Bundle();
      extras.putInt("index", mask);
      value.setExtras(extras);
      extras.clear();
      Location copy = new Location(value);
      expect(copy, mask);
      check(copy.equals(value) && copy.hashCode() == value.hashCode() && copy.getExtras() != value.getExtras(),
          "copy owns extras");
      Parcel p = Parcel.obtain();
      try {
        value.writeToParcel(p, 0);
        p.writeInt(771);
        value.getExtras().clear();
        value.reset();
        check(!value.isComplete() && value.getExtras() == null && value.getProvider() == null, "reset");
        expect(value, 0);
        p.setDataPosition(0);
        Location restored = Location.CREATOR.createFromParcel(p);
        check(restored.equals(copy) && restored.getExtras().getInt("index", -1) == mask && p.readInt() == 771,
            "parcel owns values and preserves following field");
        value.set(restored);
        expect(value, mask);
        clear(value);
        expect(value, mask & 16);
      } finally { p.recycle(); }
    }
  }

  private static void routes() {
    var a = new Location("a");
    var b = new Location("b");
    b.setLongitude(1);
    float[] result = {0, 0, 0, 42};
    Location.distanceBetween(0, 0, 0, 1, result);
    check(Math.abs(result[0] - 111319.49f) < 0.5f && result[1] == 90 && result[2] == 90 && result[3] == 42,
        "one equatorial degree");
    check(a.distanceTo(b) == result[0] && a.bearingTo(b) == result[1], "paired lookups");
    b.setLongitude(0);
    b.setLatitude(1);
    check(Math.abs(a.distanceTo(b) - 110574.39f) < 0.5f && a.bearingTo(b) == 0, "mutated endpoint");
    check(b.distanceTo(b) == 0, "coincident points");
    Location.distanceBetween(-90, +0.0, -90, -0.0, result);
    check(Float.floatToIntBits(result[1]) == 0 && Float.floatToIntBits(result[2]) == 0,
        "coincident bearing retains Android zero signs");
    Location.distanceBetween(0, 179.5, 0, -179.5, result);
    check(Math.abs(result[0] - 111319.49f) < 0.5f && result[1] == 90, "date line");
    invalid(() -> Location.distanceBetween(0, 0, 0, 0, new float[0]));
    a.setBearing(-1.25f);
    check(a.getBearing() == 358.75f, "negative bearing");
    a.setBearing(-720);
    check(Float.floatToIntBits(a.getBearing()) == 0, "positive zero");
    invalid(() -> a.setBearing(Float.NaN));
    invalid(() -> a.setBearing(Float.POSITIVE_INFINITY));
    a.setAccuracy(0);
    check(a.hasAccuracy(), "zero is present");
    var message = new StringBuilder();
    a.dump(message::append, "item ");
    check(message.toString().startsWith("item Location[a "), "printer");
    var list = new ArrayList<Location>();
    LocationListener listener = list::add;
    listener.onLocationChanged(List.of(b, a));
    listener.onFlushComplete(3);
    check(list.equals(List.of(b, a)), "batch callback order");
  }

  private static void coordinates() {
    Locale before = Locale.getDefault(Locale.Category.FORMAT);
    try {
      Locale.setDefault(Locale.Category.FORMAT, Locale.US);
      check(Location.convert(-12.375, Location.FORMAT_SECONDS).equals("-12:22:30"), "degrees minutes seconds");
      check(Location.convert("12:22.5") == 12.375 && Location.convert("-12:22:30") == -12.375
          && Location.convert("-180:0") == -180, "parse degrees");
      check(Location.convert(1.25, Location.FORMAT_DEGREES).equals("1.25"), "format degrees");
      Locale.setDefault(Locale.Category.FORMAT, Locale.GERMANY);
      check(Location.convert(1.25, Location.FORMAT_DEGREES).equals("1,25"), "format locale changed");
      invalid(() -> Location.convert(Double.NaN, 1));
      invalid(() -> Location.convert(181, 0));
      invalid(() -> Location.convert(0, 3));
      invalid(() -> Location.convert("1:60:0"));
      invalid(() -> Location.convert("0:0:60"));
    } finally { Locale.setDefault(Locale.Category.FORMAT, before); }
  }
  public static void main(String[] args) {
    metadata();
    parcel();
    routes();
    coordinates();
  }
}
