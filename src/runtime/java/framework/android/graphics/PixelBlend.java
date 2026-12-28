package android.graphics;

/**
 * Pixel operations on straight sRGB colors. Keep opacity weights at their
 * full precision until converting the premultiplied result back to a bitmap.
 * Blend functions follow the W3C Compositing and Blending specification.
 */
final class PixelBlend {
  private PixelBlend() {}

  static int apply(BlendMode mode, int src, int dst) {
    int a = src >>> 24, b = dst >>> 24;
    return switch (mode) {
      case CLEAR -> 0;
      case SRC -> src;
      case DST -> dst;
      case SRC_OVER -> a == 255 ? src : a == 0 ? dst : combine(src, dst, 255 * a, (255 - a) * b);
      case DST_OVER -> b == 255 ? dst : b == 0 ? src : combine(src, dst, (255 - b) * a, 255 * b);
      case SRC_IN -> opacity(src, a * b);
      case DST_IN -> opacity(dst, a * b);
      case SRC_OUT -> opacity(src, a * (255 - b));
      case DST_OUT -> opacity(dst, b * (255 - a));
      case SRC_ATOP -> combine(src, dst, a * b, (255 - a) * b);
      case DST_ATOP -> combine(src, dst, (255 - b) * a, a * b);
      case XOR -> combine(src, dst, (255 - b) * a, (255 - a) * b);
      case PLUS -> plus(src, dst, a, b);
      case MODULATE -> opacity(blend(BlendMode.MULTIPLY, src, dst), a * b);
      default -> {
        if (a == 0 || b == 0) yield a == 0 ? dst : src;
        yield cover(src, dst, blend(mode, src, dst));
      }
    };
  }

  // Near gray, unpremultiplying a channel before calculating hue can
  // change its direction. Uniform scaling leaves the original hue intact.
  static int saturate(int src, int dst, int premultiplied) {
    if (src >>> 24 == 0) return dst;
    if (dst >>> 24 == 0) return src;
    return cover(src, dst, components(premultiplied, src, dst));
  }

  private static int cover(int src, int dst, int color) {
    int a = src >>> 24, b = dst >>> 24;
    if (a == 255 && b == 255) return 0xff000000 | color;
    // Outside the overlap each layer contributes its original color.
    int both = a * b, s = a * 255 - both, d = b * 255 - both;
    int scale = both + s + d;
    int result = ((scale + 127) / 255) << 24;
    for (int shift = 0; shift <= 16; shift += 8) {
      int sum = s * (src >> shift & 255) + d * (dst >> shift & 255) + both * (color >> shift & 255);
      result |= ((sum + scale / 2) / scale) << shift;
    }
    return result;
  }

  private static int opacity(int color, int product) {
    int alpha = (product + 127) / 255;
    return alpha == 0 ? 0 : alpha << 24 | (color & 0xffffff);
  }
  private static int combine(int src, int dst, int s, int d) {
    if (s == 0) return opacity(dst, d);
    if (d == 0) return opacity(src, s);
    int scale = s + d;
    int result = ((scale + 127) / 255) << 24;
    for (int shift = 0; shift <= 16; shift += 8) {
      int sum = s * (src >> shift & 255) + d * (dst >> shift & 255);
      result |= ((sum + scale / 2) / scale) << shift;
    }
    return result;
  }
  private static int plus(int src, int dst, int a, int b) {
    int alpha = Math.min(255, a + b);
    if (alpha == 0) return 0;
    int result = alpha << 24;
    for (int shift = 0; shift <= 16; shift += 8) {
      int sum = a * (src >> shift & 255) + b * (dst >> shift & 255);
      result |= Math.min(255, (sum + alpha / 2) / alpha) << shift;
    }
    return result;
  }
  private static int blend(BlendMode mode, int src, int dst) {
    return switch (mode) {
      case HUE -> components(src, dst, dst);
      case SATURATION -> components(dst, src, dst);
      case COLOR -> components(src, src, dst);
      case LUMINOSITY -> components(dst, dst, src);
      default -> channel(mode, src >> 16 & 255, dst >> 16 & 255) << 16
          | channel(mode, src >> 8 & 255, dst >> 8 & 255) << 8 | channel(mode, src & 255, dst & 255);
    };
  }
  private static int channel(BlendMode mode, int s, int d) {
    return switch (mode) {
      case MULTIPLY -> (s * d + 127) / 255;
      case SCREEN -> s + d - (s * d + 127) / 255;
      case DARKEN -> Math.min(s, d);
      case LIGHTEN -> Math.max(s, d);
      case DIFFERENCE -> Math.abs(s - d);
      case EXCLUSION -> s + d - (2 * s * d + 127) / 255;
      case HARD_LIGHT -> hardLight(s, d);
      case OVERLAY -> hardLight(d, s);
      case COLOR_DODGE -> dodge(s, d);
      case COLOR_BURN -> 255 - dodge(255 - s, 255 - d);
      case SOFT_LIGHT -> {
        double x = d / 255.0;
        double delta = s < 128 ? x * (1 - x)
            : (x <= .25 ? ((16 * x - 12) * x + 4) * x : Math.sqrt(x)) - x;
        yield (int) Math.round(d + (2 * s - 255) * delta);
      }
      default -> throw new AssertionError(mode);
    };
  }
  private static int dodge(int s, int d) {
    return (int) Math.round(dodge(s, d, 255));
  }
  private static double dodge(int s, int d, int limit) {
    if (d == 0) return 0;
    return s == 255 ? limit : Math.min(limit, 255.0 * d / (255 - s));
  }
  // A one-unit error in d can become a whole channel at s = 254.
  // On ARGB_PRE surfaces evaluate dodge and burn in the stored units.
  static int dodgePremultiplied(BlendMode mode, int src, int dst) {
    int a = src >>> 24, b = dst >>> 24;
    int result = (a + b - (a * b + 127) / 255) << 24;
    for (int i = 0; i <= 16; i += 8) {
      int s = src >> i & 255, d = dst >> i & 255;
      double overlap = mode == BlendMode.COLOR_DODGE ? dodge(s, d, b) : b - dodge(255 - s, b - d, b);
      double sum = s * a * (255 - b) / 255.0 + d * (255 - a) + a * overlap;
      result |= (int) Math.round(sum / 255.0) << i;
    }
    return result;
  }
  private static int hardLight(int s, int d) {
    return s < 128 ? (2 * s * d + 127) / 255 : 255 - (2 * (255 - s) * (255 - d) + 127) / 255;
  }

  // SetSat and SetLum are affine along the hue direction. Clamp that
  // direction once at the target luminance, without sorting RGB or allocating.
  private static int components(int hue, int saturation, int light) {
    int r = hue >> 16 & 255, g = hue >> 8 & 255, b = hue & 255;
    int min = Math.min(r, Math.min(g, b)), max = Math.max(r, Math.max(g, b));
    double y = luminance(light);
    if (min == max) return (int) Math.round(y) * 0x010101;
    int sr = saturation >> 16 & 255, sg = saturation >> 8 & 255, sb = saturation & 255;
    int span = Math.max(sr, Math.max(sg, sb)) - Math.min(sr, Math.min(sg, sb));
    double mid = luminance(hue);
    double factor = Math.min((double) span / (max - min), Math.min(y / (mid - min), (255 - y) / (max - mid)));
    return (int) Math.round(y + factor * (r - mid)) << 16
        | (int) Math.round(y + factor * (g - mid)) << 8 | (int) Math.round(y + factor * (b - mid));
  }
  private static double luminance(int color) {
    return (30 * (color >> 16 & 255) + 59 * (color >> 8 & 255) + 11 * (color & 255)) / 100.0;
  }
}
