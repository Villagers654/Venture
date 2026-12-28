package android.location;
public interface LocationListener {
  void onLocationChanged(Location location);
  default void onLocationChanged(java.util.List<Location> locations) {
    for (Location location : locations) onLocationChanged(location);
  }
  default void onFlushComplete(int requestCode) {}
  default void onStatusChanged(String provider, int status, android.os.Bundle extras) {}
  default void onProviderEnabled(String provider) {}
  default void onProviderDisabled(String provider) {}
}
