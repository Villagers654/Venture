/*
 * Copyright (C) 2006 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Adapted from AOSP android-16.0.0_r1, graphics/java/android/graphics/Color.java.
// Store components directly. Packed wide-gamut colors use the JDK 21
// binary16 conversions with Android's NaN behavior.
package android.graphics;

import java.util.HashMap;
import java.util.Locale;

public class Color {
  public static final int BLACK = 0xFF000000;
  public static final int DKGRAY = 0xFF444444;
  public static final int GRAY = 0xFF888888;
  public static final int LTGRAY = 0xFFCCCCCC;
  public static final int WHITE = 0xFFFFFFFF;
  public static final int RED = 0xFFFF0000;
  public static final int GREEN = 0xFF00FF00;
  public static final int BLUE = 0xFF0000FF;
  public static final int YELLOW = 0xFFFFFF00;
  public static final int CYAN = 0xFF00FFFF;
  public static final int MAGENTA = 0xFFFF00FF;
  public static final int TRANSPARENT = 0;

  private final float r, g, b, a;
  // Ordinary sRGB values do not need to initialize the color space registry.
  private final ColorSpace space;

  public Color() { this(0, 0, 0, 1, null); }
  private Color(float r, float g, float b, float a, ColorSpace space) {
    this.r = r;
    this.g = g;
    this.b = b;
    this.a = a;
    this.space = space;
  }

  private static class Unorm {
    static final float[] VALUES = new float[256];
    static {
      for (int i = 0; i < VALUES.length; i++) VALUES[i] = i / 255f;
    }
  }

  public static Color valueOf(int color) {
    float[] v = Unorm.VALUES;
    return new Color(v[red(color)], v[green(color)], v[blue(color)], v[alpha(color)], null);
  }
  public static Color valueOf(long color) {
    if ((color & 63) == 0) return valueOf((int) (color >>> 32));
    return new Color(red(color), green(color), blue(color), alpha(color), colorSpace(color));
  }
  public static Color valueOf(float r, float g, float b) { return new Color(r, g, b, 1, null); }
  public static Color valueOf(float r, float g, float b, float a) {
    return new Color(saturate(r), saturate(g), saturate(b), saturate(a), null);
  }
  public static Color valueOf(float r, float g, float b, float a, ColorSpace space) {
    if (space.getComponentCount() > 3) throw new IllegalArgumentException("Too many color components");
    return new Color(r, g, b, a, space);
  }
  public static Color valueOf(float[] components, ColorSpace space) {
    if (components.length < space.getComponentCount() + 1)
      throw new IllegalArgumentException("Missing components or alpha");
    return valueOf(components[0], components[1], components[2], components[3], space);
  }

  public float red() { return r; }
  public float green() { return g; }
  public float blue() { return b; }
  public float alpha() { return a; }
  public int getComponentCount() { return 4; }
  public float[] getComponents() { return new float[] {r, g, b, a}; }
  public float[] getComponents(float[] out) {
    if (out == null) return getComponents();
    if (out.length < 4) throw new IllegalArgumentException("Expected at least four components");
    out[0] = r;
    out[1] = g;
    out[2] = b;
    out[3] = a;
    return out;
  }
  public float getComponent(int index) {
    return switch (index) {
      case 0 -> r;
      case 1 -> g;
      case 2 -> b;
      case 3 -> a;
      default -> throw new ArrayIndexOutOfBoundsException(index);
    };
  }
  public ColorSpace getColorSpace() { return space == null ? ColorSpace.get(ColorSpace.Named.SRGB) : space; }
  public ColorSpace.Model getModel() { return getColorSpace().getModel(); }
  public boolean isSrgb() { return space == null || space.isSrgb(); }
  public boolean isWideGamut() { return space != null && space.isWideGamut(); }
  public float luminance() { return luminance(getColorSpace(), r, g, b); }
  public int toArgb() {
    return space == null || space.isSrgb() ? argb(a, r, g, b) : toArgb(r, g, b, a, space);
  }
  public long pack() { return space == null ? pack(r, g, b, a) : pack(r, g, b, a, space); }
  public Color convert(ColorSpace destination) {
    float[] v = ColorSpace.connect(getColorSpace(), destination).transform(r, g, b);
    return new Color(v[0], v[1], v[2], a, destination);
  }

  // sRGB uses an ARGB int in the high word. Other profiles use three
  // binary16 components, ten bits of alpha and the six-bit profile ID.
  public static long pack(int color) { return (long) color << 32; }
  public static long pack(float r, float g, float b) { return pack(rgb(r, g, b)); }
  public static long pack(float r, float g, float b, float a) { return pack(argb(a, r, g, b)); }
  public static long pack(float r, float g, float b, float a, ColorSpace space) {
    if (space.isSrgb()) return pack(r, g, b, a);
    int id = space.getId();
    if (id == ColorSpace.MIN_ID) throw new IllegalArgumentException("Packing requires a named color space");
    if (space.getComponentCount() > 3) throw new IllegalArgumentException("Too many color components");
    int alpha = (int) (saturate(a) * 1023f + 0.5f);
    return half(r) << 48 | half(g) << 32 | half(b) << 16 | alpha << 6 | (id & 63L);
  }

  private static long half(float value) {
    if (Float.isNaN(value)) return 0x7e00 | ((Float.floatToRawIntBits(value) >>> 16) & 0x8000);
    return Float.floatToFloat16(value) & 0xffffL;
  }
  private static float unpack(short bits) {
    if ((bits & 0x7fff) > 0x7c00)
      return Float.intBitsToFloat(0x7fc00000 | (bits & 0x8000) << 16 | (bits & 0x3ff) << 13);
    return Float.float16ToFloat(bits);
  }

  public static float red(long color) {
    return (color & 63) == 0 ? ((color >>> 48) & 255) / 255f : unpack((short) (color >>> 48));
  }
  public static float green(long color) {
    return (color & 63) == 0 ? ((color >>> 40) & 255) / 255f : unpack((short) (color >>> 32));
  }
  public static float blue(long color) {
    return (color & 63) == 0 ? ((color >>> 32) & 255) / 255f : unpack((short) (color >>> 16));
  }
  public static float alpha(long color) {
    return (color & 63) == 0 ? (color >>> 56) / 255f : ((color >>> 6) & 1023) / 1023f;
  }
  public static ColorSpace colorSpace(long color) { return ColorSpace.get((int) (color & 63)); }
  public static boolean isSrgb(long color) { return (color & 63) == 0 || colorSpace(color).isSrgb(); }
  public static boolean isWideGamut(long color) { return (color & 63) != 0 && colorSpace(color).isWideGamut(); }
  public static boolean isInColorSpace(long color, ColorSpace space) { return (color & 63) == space.getId(); }
  public static int toArgb(long color) {
    if ((color & 63) == 0) return (int) (color >>> 32);
    return wideToArgb(color, false);
  }
  static int toPaintArgb(long color) {
    if ((color & 63) == 0) return (int) (color >>> 32);
    return wideToArgb(color, true);
  }
  private static int wideToArgb(long color, boolean requireRgb) {
    ColorSpace space = colorSpace(color);
    if (requireRgb && !(space instanceof ColorSpace.Rgb)) throw new IllegalArgumentException("Paint requires RGB");
    return toArgb(unpack((short) (color >>> 48)), unpack((short) (color >>> 32)),
        unpack((short) (color >>> 16)), ((color >>> 6) & 1023) / 1023f, space);
  }

  // Only the ten alpha bits change. Preserve the original binary16 channels.
  static long withAlpha(long color, int alpha) {
    if ((color & 63) == 0) return (color & 0x00ffffff00000000L) | ((long) alpha << 56);
    int scaled = (alpha * 1023 + 127) / 255;
    return (color & ~0xffc0L) | (scaled << 6);
  }

  private static int toArgb(float r, float g, float b, float a, ColorSpace source) {
    float[] c = ColorSpace.connect(source).transform(r, g, b);
    return argb(a, c[0], c[1], c[2]);
  }

  public static long convert(int color, ColorSpace destination) {
    ColorSpace srgb = ColorSpace.get(ColorSpace.Named.SRGB);
    if (destination == srgb) return pack(color);
    float[] v = ColorSpace.connect(srgb, destination).transformSrgb(color);
    return pack(v[0], v[1], v[2], Unorm.VALUES[alpha(color)], destination);
  }
  public static long convert(long color, ColorSpace destination) {
    if ((color & 63) == 0) return convert((int) (color >>> 32), destination);
    return convert(red(color), green(color), blue(color), alpha(color), colorSpace(color), destination);
  }
  public static long convert(float r, float g, float b, float a, ColorSpace source, ColorSpace destination) {
    float[] v = ColorSpace.connect(source, destination).transform(r, g, b);
    return pack(v[0], v[1], v[2], a, destination);
  }
  public static long convert(long color, ColorSpace.Connector connector) {
    return convert(red(color), green(color), blue(color), alpha(color), connector);
  }
  public static long convert(float r, float g, float b, float a, ColorSpace.Connector connector) {
    float[] v = connector.transform(r, g, b);
    return pack(v[0], v[1], v[2], a, connector.getDestination());
  }

  public static int alpha(int color) { return color >>> 24; }
  public static int red(int color) { return (color >> 16) & 0xFF; }
  public static int green(int color) { return (color >> 8) & 0xFF; }
  public static int blue(int color) { return color & 0xFF; }

  public static int rgb(int red, int green, int blue) { return 0xff000000 | (red << 16) | (green << 8) | blue; }
  public static int rgb(float red, float green, float blue) { return argb(1f, red, green, blue); }
  public static int argb(int alpha, int red, int green, int blue) {
    return (alpha << 24) | (red << 16) | (green << 8) | blue;
  }
  public static int argb(float alpha, float red, float green, float blue) {
    return ((int) (alpha * 255.0f + 0.5f) << 24) | ((int) (red * 255.0f + 0.5f) << 16)
        | ((int) (green * 255.0f + 0.5f) << 8) | (int) (blue * 255.0f + 0.5f);
  }

  private static float saturate(float c) { return c <= 0 ? 0 : c >= 1 ? 1 : c; }
  private static float luminance(ColorSpace space, float r, float g, float b) {
    if (!(space instanceof ColorSpace.Rgb rgb)) throw new IllegalArgumentException("Expected an RGB color");
    var linear = rgb.getEotf();
    return saturate((float) (0.2126 * linear.applyAsDouble(r) + 0.7152 * linear.applyAsDouble(g)
        + 0.0722 * linear.applyAsDouble(b)));
  }
  // Packed components are normalized in float before decoding. Android's
  // integer luminance overload instead divides in double precision.
  private static class PackedLinear {
    static final double[] CHANNEL = new double[256];
    static {
      var decode = ((ColorSpace.Rgb) ColorSpace.get(ColorSpace.Named.SRGB)).getEotf();
      for (int i = 0; i < CHANNEL.length; ++i) CHANNEL[i] = decode.applyAsDouble(Unorm.VALUES[i]);
    }
  }

  static float linearChannel(int component) { return (float) PackedLinear.CHANNEL[component]; }

  public static float luminance(long color) {
    if ((color & 63) == 0) return luminance((int) (color >>> 32), PackedLinear.CHANNEL);
    return luminance(colorSpace(color), red(color), green(color), blue(color));
  }

  // Only 256 input levels are possible for an 8-bit channel. Delay building
  // the table until the first luminance calculation.
  private static class Linear {
    static final double[] CHANNEL = new double[256];
    static {
      for (int i = 0; i < CHANNEL.length; ++i) {
        double c = i / 255.0;
        CHANNEL[i] = c < 0.04045 ? c * (1 / 12.92) : Math.pow(c * (1 / 1.055) + 0.055 / 1.055, 2.4);
      }
    }
  }
  public static float luminance(int color) {
    return luminance(color, Linear.CHANNEL);
  }
  private static float luminance(int color, double[] c) {
    return (float) (0.2126 * c[red(color)] + 0.7152 * c[green(color)] + 0.0722 * c[blue(color)]);
  }

  public static int parseColor(String colorString) {
    if (colorString.charAt(0) == '#') {
      long color = Long.parseLong(colorString, 1, colorString.length(), 16);
      if (colorString.length() == 7) color |= 0x00000000ff000000L;
      else if (colorString.length() != 9) throw new IllegalArgumentException("Unknown color");
      return (int) color;
    }
    Integer color = NamedColors.NAMES.get(colorString.toLowerCase(Locale.ROOT));
    if (color != null) return color;
    throw new IllegalArgumentException("Unknown color");
  }

  // Android computes hue and saturation from the byte differences. Dividing
  // each channel first introduces visible rounding near primary colors.
  public static void RGBToHSV(int red, int green, int blue, float[] hsv) {
    if (hsv.length < 3) throw new RuntimeException("3 components required for hsv");
    int max = Math.max(red, Math.max(green, blue));
    int range = max - Math.min(red, Math.min(green, blue));
    float hue = 0;
    if (range != 0) {
      if (red == max) hue = (green - blue) / (float) range;
      else if (green == max) hue = 2 + (blue - red) / (float) range;
      else hue = 4 + (red - green) / (float) range;
      hue *= 60;
      if (hue < 0) hue += 360;
    }
    hsv[0] = hue;
    hsv[1] = range == 0 ? 0 : range / (float) max;
    hsv[2] = max / 255f;
  }
  public static void colorToHSV(int color, float[] hsv) { RGBToHSV(red(color), green(color), blue(color), hsv); }
  public static int HSVToColor(float[] hsv) { return HSVToColor(0xff, hsv); }
  public static int HSVToColor(int alpha, float[] hsv) {
    if (hsv.length < 3) throw new RuntimeException("3 components required for hsv");
    float saturation = saturate(hsv[1]), value = saturate(hsv[2]);
    int high = Math.round(value * 255);
    // Skia treats very small saturation as gray and invalid hue as zero.
    if (saturation <= 1f / 4096) return argb(alpha, high, high, high);
    float hue = hsv[0] >= 0 && hsv[0] < 360 ? hsv[0] / 60 : 0;
    int sector = (int) hue;
    float fraction = hue - sector;
    int low = Math.round(value * (1 - saturation) * 255);
    float blend = (sector & 1) == 0 ? 1 - fraction : fraction;
    int mid = Math.round(value * (1 - saturation * blend) * 255);
    return switch (sector) {
      case 0 -> argb(alpha, high, mid, low);
      case 1 -> argb(alpha, mid, high, low);
      case 2 -> argb(alpha, low, high, mid);
      case 3 -> argb(alpha, low, mid, high);
      case 4 -> argb(alpha, mid, low, high);
      default -> argb(alpha, high, low, mid);
    };
  }

  @Override public boolean equals(Object other) {
    return this == other || other instanceof Color c && getClass() == c.getClass()
        && Float.compare(r, c.r) == 0 && Float.compare(g, c.g) == 0
        && Float.compare(b, c.b) == 0 && Float.compare(a, c.a) == 0
        && (space == c.space || getColorSpace().equals(c.getColorSpace()));
  }
  @Override public int hashCode() {
    int h = 31 + Float.hashCode(r);
    h = 31 * h + Float.hashCode(g);
    h = 31 * h + Float.hashCode(b);
    h = 31 * h + Float.hashCode(a);
    return 31 * h + getColorSpace().hashCode();
  }
  @Override public String toString() {
    return "Color(" + r + ", " + g + ", " + b + ", " + a + ", " + getColorSpace().getName() + ")";
  }

  private static class NamedColors {
    static final HashMap<String, Integer> NAMES = new HashMap<>();
    static {
      NAMES.put("black", BLACK); NAMES.put("darkgray", DKGRAY); NAMES.put("gray", GRAY);
      NAMES.put("lightgray", LTGRAY); NAMES.put("white", WHITE); NAMES.put("red", RED);
      NAMES.put("green", GREEN); NAMES.put("blue", BLUE); NAMES.put("yellow", YELLOW);
      NAMES.put("cyan", CYAN); NAMES.put("magenta", MAGENTA); NAMES.put("aqua", 0xFF00FFFF);
      NAMES.put("fuchsia", 0xFFFF00FF); NAMES.put("darkgrey", DKGRAY); NAMES.put("grey", GRAY);
      NAMES.put("lightgrey", LTGRAY); NAMES.put("lime", 0xFF00FF00); NAMES.put("maroon", 0xFF800000);
      NAMES.put("navy", 0xFF000080); NAMES.put("olive", 0xFF808000); NAMES.put("purple", 0xFF800080);
      NAMES.put("silver", 0xFFC0C0C0); NAMES.put("teal", 0xFF008080);
    }
  }
}
