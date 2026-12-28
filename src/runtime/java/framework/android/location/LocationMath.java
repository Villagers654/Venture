package android.location;

import java.text.DecimalFormat;
import java.text.DecimalFormatSymbols;
import java.util.Locale;

/** Coordinate formatting and the Vincenty inverse solution on WGS84. */
final class LocationMath {
  private LocationMath() {}

  private static final class Formatter {
    final Locale locale = Locale.getDefault(Locale.Category.FORMAT);
    final DecimalFormat decimal = new DecimalFormat("###.#####", DecimalFormatSymbols.getInstance(locale));
  }
  private static final ThreadLocal<Formatter> FORMAT = ThreadLocal.withInitial(Formatter::new);

  static String format(double degrees, int format) {
    if (!(degrees >= -180 && degrees <= 180) || format < 0 || format > Location.FORMAT_SECONDS)
      throw new IllegalArgumentException("Invalid coordinate or format");
    Formatter formatter = FORMAT.get();
    if (!formatter.locale.equals(Locale.getDefault(Locale.Category.FORMAT))) {
      formatter = new Formatter();
      FORMAT.set(formatter);
    }
    StringBuilder result = new StringBuilder();
    if (degrees < 0) {
      result.append('-');
      degrees = -degrees;
    }
    for (int i = 0; i < format; i++) {
      int whole = (int) degrees;
      result.append(whole).append(':');
      degrees = (degrees - whole) * 60;
    }
    return result.append(formatter.decimal.format(degrees)).toString();
  }

  private static int skipSeparators(String text, int at) {
    while (at < text.length() && text.charAt(at) == ':') at++;
    return at;
  }
  private static int end(String text, int at) {
    int separator = text.indexOf(':', at);
    return separator < 0 ? text.length() : separator;
  }
  private static double decimal(String text, int start, int end) {
    // The numerator and decimal scale of a short unsigned decimal are
    // both exact binary64 integers. One division suffices. Keep the full
    // Java parser for longer values, exponents and other spellings.
    if (end - start <= 15) {
      long digits = 0, scale = 0;
      boolean any = false;
      int i = start;
      for (; i < end; i++) {
        char ch = text.charAt(i);
        if (ch == '.' && scale == 0) scale = 1;
        else if (ch >= '0' && ch <= '9') {
          digits = digits * 10 + (ch - '0');
          scale *= 10;
          any = true;
        } else break;
      }
      if (i == end && any) return scale == 0 ? digits : (double) digits / scale;
    }
    return Double.parseDouble(text.substring(start, end));
  }
  static double parse(String coordinate) {
    boolean negative = coordinate.startsWith("-");
    int start = skipSeparators(coordinate, negative ? 1 : 0);
    if (start == coordinate.length()) throw new IllegalArgumentException("coordinate=" + coordinate);
    int first = end(coordinate, start);
    int from = skipSeparators(coordinate, first);
    if (from == coordinate.length()) {
      double value = decimal(coordinate, start, first);
      return negative ? -value : value;
    }
    int degrees = Integer.parseInt(coordinate, start, first, 10);
    int middle = end(coordinate, from);
    int last = skipSeparators(coordinate, middle);
    boolean hasSeconds = last < coordinate.length();
    double minutes = hasSeconds ? Integer.parseInt(coordinate, from, middle, 10) : decimal(coordinate, from, middle);
    double seconds = hasSeconds ? decimal(coordinate, last, end(coordinate, last)) : 0;
    boolean west = negative && degrees == 180 && minutes == 0 && seconds == 0;
    if (degrees < 0 || (degrees >= 180 && !west) || minutes < 0 || minutes >= 60 || seconds < 0 || seconds >= 60)
      throw new IllegalArgumentException("coordinate=" + coordinate);
    double value = (degrees * 3600.0 + minutes * 60.0 + seconds) / 3600.0;
    return negative ? -value : value;
  }

  // A distance and its two bearings come from one solve. Keep coordinates
  // in the caller's units so a subsequent bearingTo can actually hit, even
  // after either Location has been reused. No Location objects are retained.
  static final class Path {
    private boolean valid;
    private double lat1, lon1, lat2, lon2;
    private double sinTo, cosTo;
    float distance, start, end;
  }
  private static final ThreadLocal<Path> LAST = ThreadLocal.withInitial(Path::new);
  private static final double A = 6378137.0, B = 6356752.3142;
  private static final double F = (A - B) / A, U = (A * A - B * B) / (B * B);
  private static final double RAD = Math.PI / 180.0;

  static Path inverse(double lat1, double lon1, double lat2, double lon2) {
    Path path = LAST.get();
    if (path.valid && Double.compare(lat1, path.lat1) == 0 && Double.compare(lon1, path.lon1) == 0
        && Double.compare(lat2, path.lat2) == 0 && Double.compare(lon2, path.lon2) == 0)
      return path;

    // Consecutive route segments share an endpoint. The reduced
    // latitude only depends on latitude, independent of longitude.
    double sf, cf;
    if (path.valid && Double.compare(path.lat2, lat1) == 0) {
      sf = path.sinTo;
      cf = path.cosTo;
    } else {
      double from = Math.atan((1 - F) * Math.tan(lat1 * RAD));
      sf = Math.sin(from);
      cf = Math.cos(from);
    }
    double to = Math.atan((1 - F) * Math.tan(lat2 * RAD));
    double st = Math.sin(to), ct = Math.cos(to);
    double diff = lon2 * RAD - lon1 * RAD;
    double lambda = diff, sn = 0, cs = 0, sinArc = 0, cosArc = 0, arc = 0, cosMid = 0, cosSq = 0;
    // Use Android's iteration bound and relative tolerance, including its
    // approximate answer for points very close to antipodal.
    for (int i = 0; i < 20; i++) {
      sn = Math.sin(lambda);
      cs = Math.cos(lambda);
      double east = ct * sn, north = cf * st - sf * ct * cs;
      sinArc = Math.sqrt(east * east + north * north);
      cosArc = sf * st + cf * ct * cs;
      arc = Math.atan2(sinArc, cosArc);
      double sinAlpha = sinArc == 0 ? 0 : cf * ct * sn / sinArc;
      cosSq = 1 - sinAlpha * sinAlpha;
      cosMid = cosSq == 0 ? 0 : cosArc - 2 * sf * st / cosSq;
      double correction = F / 16 * cosSq * (4 + F * (4 - 3 * cosSq));
      double next = diff + (1 - correction) * F * sinAlpha
          * (arc + correction * sinArc * (cosMid + correction * cosArc * (2 * cosMid * cosMid - 1)));
      // -0 and +0 feed different signs to atan2 at coincident points.
      if (next == 0 ? Double.compare(next, lambda) == 0
          : Math.abs(next - lambda) < Math.abs(next) * 1e-12) break;
      lambda = next;
    }
    // The distance series does not participate in the longitude iteration.
    double u = cosSq * U;
    double a = 1 + u / 16384 * (4096 + u * (-768 + u * (320 - 175 * u)));
    double b = u / 1024 * (256 + u * (-128 + u * (74 - 47 * u)));
    double square = cosMid * cosMid;
    double adjustment = b * sinArc * (cosMid + b / 4 * (cosArc * (2 * square - 1)
        - b / 6 * cosMid * (4 * sinArc * sinArc - 3) * (4 * square - 3)));
    path.distance = (float) (B * a * (arc - adjustment));
    path.start = angle(ct * sn, cf * st - sf * ct * cs);
    path.end = angle(cf * sn, cf * st * cs - sf * ct);
    path.lat1 = lat1;
    path.lon1 = lon1;
    path.lat2 = lat2;
    path.lon2 = lon2;
    path.sinTo = st;
    path.cosTo = ct;
    path.valid = true;
    return path;
  }
  private static float angle(double east, double north) {
    // Android rounds the azimuth in radians to binary32 before conversion.
    return (float) ((float) Math.atan2(east, north) * (180.0 / Math.PI));
  }
}
