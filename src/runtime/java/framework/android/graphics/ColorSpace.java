/*
 * Copyright (C) 2016 The Android Open Source Project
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

// Adapted from AOSP android-16.0.0_r1, graphics/java/android/graphics/ColorSpace.java.
// The Java math keeps Android's column-major order, transfer curves and D50
// adaptation. Venture constructs profiles and conversion matrices on demand.
package android.graphics;

import android.hardware.DataSpace;
import java.util.Arrays;
import java.util.concurrent.atomic.AtomicReferenceArray;
import java.util.function.DoubleUnaryOperator;

/** Android named color spaces, custom RGB profiles and three-component conversions. */
public abstract class ColorSpace {
  public static final float[] ILLUMINANT_A   = { 0.44757f, 0.40745f };
  public static final float[] ILLUMINANT_B   = { 0.34842f, 0.35161f };
  public static final float[] ILLUMINANT_C   = { 0.31006f, 0.31616f };
  public static final float[] ILLUMINANT_D50 = { 0.34567f, 0.35850f };
  public static final float[] ILLUMINANT_D55 = { 0.33242f, 0.34743f };
  public static final float[] ILLUMINANT_D60 = { 0.32168f, 0.33767f };
  public static final float[] ILLUMINANT_D65 = { 0.31271f, 0.32902f };
  public static final float[] ILLUMINANT_D75 = { 0.29902f, 0.31485f };
  public static final float[] ILLUMINANT_E   = { 0.33333f, 0.33333f };
  public static final int MIN_ID = -1;
  public static final int MAX_ID = 63;

  // The low six bits of a packed color encode this ordinal.
  public enum Named {
    SRGB, LINEAR_SRGB, EXTENDED_SRGB, LINEAR_EXTENDED_SRGB, BT709, BT2020,
    DCI_P3, DISPLAY_P3, NTSC_1953, SMPTE_C, ADOBE_RGB, PRO_PHOTO_RGB, ACES,
    ACESCG, CIE_XYZ, CIE_LAB, BT2020_HLG, BT2020_PQ, OK_LAB, DISPLAY_BT2020
  }
  public enum RenderIntent { PERCEPTUAL, RELATIVE, SATURATION, ABSOLUTE }
  public enum Model {
    RGB(3), XYZ(3), LAB(3), CMYK(4);
    private final int count;
    Model(int count) { this.count = count; }
    public int getComponentCount() { return count; }
  }

  public enum Adaptation {
    BRADFORD(new float[] {
        0.8951f, -0.7502f,  0.0389f,
        0.2664f,  1.7135f, -0.0685f,
        -0.1614f,  0.0367f,  1.0296f
    }),
    VON_KRIES(new float[] {
        0.40024f, -0.22630f, 0.00000f,
        0.70760f,  1.16532f, 0.00000f,
        -0.08081f,  0.04570f, 0.91822f
    }),
    CIECAT02(new float[] {
        0.7328f, -0.7036f,  0.0030f,
        0.4296f,  1.6975f,  0.0136f,
        -0.1624f,  0.0061f,  0.9834f
    });
    final float[] mTransform;
    Adaptation(float[] transform) {
      mTransform = transform;
    }
  }

  private final String name;
  private final Model model;
  private final int id;

  private ColorSpace(String name, Model model, int id) {
    if (name == null || name.isEmpty()) throw new IllegalArgumentException("Empty color space name");
    this.name = name;
    this.model = model;
    this.id = id;
  }

  public String getName() { return name; }
  public int getId() { return id; }
  public Model getModel() { return model; }
  public int getComponentCount() { return model.getComponentCount(); }
  public boolean isSrgb() { return false; }
  public abstract boolean isWideGamut();
  public abstract float getMinValue(int component);
  public abstract float getMaxValue(int component);
  public float[] toXyz(float r, float g, float b) { return toXyz(new float[] {r, g, b}); }
  public float[] fromXyz(float x, float y, float z) { return fromXyz(new float[] {x, y, z}); }
  public abstract float[] toXyz(float[] v);
  public abstract float[] fromXyz(float[] v);

  @Override public String toString() { return name + " (id=" + id + ", model=" + model + ")"; }
  @Override public int hashCode() { return 31 * (31 * name.hashCode() + model.hashCode()) + id; }
  @Override public boolean equals(Object other) {
    return this == other || other instanceof ColorSpace cs && getClass() == other.getClass()
        && id == cs.id && model == cs.model && name.equals(cs.name);
  }

  // Keep the profiles independent of writes to the public illuminant arrays.
  private static final float[] D50 = ILLUMINANT_D50.clone(), D65 = ILLUMINANT_D65.clone(),
      D60 = ILLUMINANT_D60.clone(), C = ILLUMINANT_C.clone();
  private static final float[] SRGB_PRIMARIES = { 0.640f, 0.330f, 0.300f, 0.600f, 0.150f, 0.060f };
  private static final float[] NTSC_1953_PRIMARIES = { 0.67f, 0.33f, 0.21f, 0.71f, 0.14f, 0.08f };
  private static final float[] DCI_P3_PRIMARIES =
      { 0.680f, 0.320f, 0.265f, 0.690f, 0.150f, 0.060f };
  private static final float[] BT2020_PRIMARIES =
      { 0.708f, 0.292f, 0.170f, 0.797f, 0.131f, 0.046f };
  private static final float[] GRAY_PRIMARIES = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
  private static final float[] ILLUMINANT_D50_XYZ = { 0.964212f, 1.0f, 0.825188f };
  private static final Rgb.TransferParameters SRGB_TRANSFER_PARAMETERS =
      new Rgb.TransferParameters(1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045, 2.4);
  private static final Rgb.TransferParameters SMPTE_170M_TRANSFER_PARAMETERS =
      new Rgb.TransferParameters(1 / 1.099, 0.099 / 1.099, 1 / 4.5, 0.081, 1 / 0.45);
  private static final Rgb.TransferParameters BT2020_HLG_TRANSFER_PARAMETERS =
      new Rgb.TransferParameters(2.0, 2.0, 1 / 0.17883277, 0.28466892, 0.55991073,
          -0.685490157, Rgb.TransferParameters.HLG);
  private static final Rgb.TransferParameters BT2020_PQ_TRANSFER_PARAMETERS =
      new Rgb.TransferParameters(-1.555223, 1.860454, 32 / 2523.0, 2413 / 128.0,
          -2392 / 128.0, 8192 / 1305.0, Rgb.TransferParameters.PQ);

  private static final Named[] NAMES = Named.values();
  private static final AtomicReferenceArray<ColorSpace> PROFILES = new AtomicReferenceArray<>(NAMES.length);

  public static ColorSpace get(Named name) { return get(name.ordinal()); }

  static ColorSpace get(int id) {
    if (id < 0 || id >= NAMES.length) throw new IllegalArgumentException("Invalid color space ID " + id);
    ColorSpace value = PROFILES.get(id);
    if (value != null) return value;
    value = create(NAMES[id]);
    return PROFILES.compareAndSet(id, null, value) ? value : PROFILES.get(id);
  }

  private static ColorSpace create(Named name) {
    int id = name.ordinal();
    return switch (name) {
      case SRGB -> new Rgb("sRGB IEC61966-2.1", SRGB_PRIMARIES, D65, null, SRGB_TRANSFER_PARAMETERS, id);
      case LINEAR_SRGB -> new Rgb("sRGB IEC61966-2.1 (Linear)", SRGB_PRIMARIES, D65, 1, 0, 1, id);
      case EXTENDED_SRGB -> new Rgb("scRGB-nl IEC 61966-2-2:2003", SRGB_PRIMARIES, D65, null,
          x -> Math.copySign(SRGB_TRANSFER_PARAMETERS.encode(Math.abs(x)), x),
          x -> Math.copySign(SRGB_TRANSFER_PARAMETERS.decode(Math.abs(x)), x),
          -0.799f, 2.399f, SRGB_TRANSFER_PARAMETERS, id);
      case LINEAR_EXTENDED_SRGB -> new Rgb("scRGB IEC 61966-2-2:2003", SRGB_PRIMARIES, D65, 1, -0.5f, 7.499f, id);
      case BT709 -> new Rgb("Rec. ITU-R BT.709-5", SRGB_PRIMARIES, D65, null, SMPTE_170M_TRANSFER_PARAMETERS, id);
      case BT2020 -> new Rgb("Rec. ITU-R BT.2020-1", BT2020_PRIMARIES, D65, null,
          new Rgb.TransferParameters(1 / 1.0993, 0.0993 / 1.0993, 1 / 4.5, 0.08145, 1 / 0.45), id);
      case DCI_P3 -> new Rgb("SMPTE RP 431-2-2007 DCI (P3)", DCI_P3_PRIMARIES,
          new float[] {0.314f, 0.351f}, 2.6, 0, 1, id);
      case DISPLAY_P3 -> new Rgb("Display P3", DCI_P3_PRIMARIES, D65, null, SRGB_TRANSFER_PARAMETERS, id);
      case NTSC_1953 -> new Rgb("NTSC (1953)", NTSC_1953_PRIMARIES, C, null, SMPTE_170M_TRANSFER_PARAMETERS, id);
      case SMPTE_C -> new Rgb("SMPTE-C RGB", new float[] {0.63f, 0.34f, 0.31f, 0.595f, 0.155f, 0.07f},
          D65, null, SMPTE_170M_TRANSFER_PARAMETERS, id);
      case ADOBE_RGB -> new Rgb("Adobe RGB (1998)", new float[] {0.64f, 0.33f, 0.21f, 0.71f, 0.15f, 0.06f},
          D65, 2.2, 0, 1, id);
      case PRO_PHOTO_RGB -> new Rgb("ROMM RGB ISO 22028-2:2013",
          new float[] {0.7347f, 0.2653f, 0.1596f, 0.8404f, 0.0366f, 0.0001f}, D50, null,
          new Rgb.TransferParameters(1, 0, 1 / 16.0, 0.031248, 1.8), id);
      case ACES -> new Rgb("SMPTE ST 2065-1:2012 ACES", new float[] {0.73470f, 0.26530f, 0, 1, 0.00010f, -0.0770f},
          D60, 1, -65504, 65504, id);
      case ACESCG -> new Rgb("Academy S-2014-004 ACEScg", new float[] {0.713f, 0.293f, 0.165f, 0.830f, 0.128f, 0.044f},
          D60, 1, -65504, 65504, id);
      case CIE_XYZ -> new Xyz("Generic XYZ", id);
      case CIE_LAB -> new Lab("Generic L*a*b*", id);
      case BT2020_HLG -> new Rgb("Hybrid Log Gamma encoding", BT2020_PRIMARIES, D65, null,
          BT2020_HLG_TRANSFER_PARAMETERS, id);
      case BT2020_PQ -> new Rgb("Perceptual Quantizer encoding", BT2020_PRIMARIES, D65, null,
          BT2020_PQ_TRANSFER_PARAMETERS, id);
      case DISPLAY_BT2020 -> new Rgb("Display BT. 2020", BT2020_PRIMARIES, D65, null,
          SRGB_TRANSFER_PARAMETERS, id);
      case OK_LAB -> new OkLab("Oklab", id);
    };
  }

  public int getDataSpace() {
    if (id < 0) return DataSpace.DATASPACE_UNKNOWN;
    return switch (NAMES[id]) {
      case SRGB -> DataSpace.DATASPACE_SRGB;
      case LINEAR_SRGB -> DataSpace.DATASPACE_SRGB_LINEAR;
      case EXTENDED_SRGB -> DataSpace.DATASPACE_SCRGB;
      case LINEAR_EXTENDED_SRGB -> DataSpace.DATASPACE_SCRGB_LINEAR;
      case BT709 -> DataSpace.DATASPACE_BT709;
      case DISPLAY_BT2020 -> DataSpace.DATASPACE_DISPLAY_BT2020;
      case BT2020 -> DataSpace.DATASPACE_BT2020;
      case DCI_P3 -> DataSpace.DATASPACE_DCI_P3;
      case DISPLAY_P3 -> DataSpace.DATASPACE_DISPLAY_P3;
      case ADOBE_RGB -> DataSpace.DATASPACE_ADOBE_RGB;
      case BT2020_HLG -> DataSpace.DATASPACE_BT2020_HLG;
      case BT2020_PQ -> DataSpace.DATASPACE_BT2020_PQ;
      default -> DataSpace.DATASPACE_UNKNOWN;
    };
  }

  public static ColorSpace getFromDataSpace(int dataSpace) {
    return switch (dataSpace) {
      case DataSpace.DATASPACE_SRGB -> get(Named.SRGB);
      case DataSpace.DATASPACE_SRGB_LINEAR -> get(Named.LINEAR_SRGB);
      case DataSpace.DATASPACE_SCRGB -> get(Named.EXTENDED_SRGB);
      case DataSpace.DATASPACE_SCRGB_LINEAR -> get(Named.LINEAR_EXTENDED_SRGB);
      case DataSpace.DATASPACE_BT709 -> get(Named.BT709);
      case DataSpace.DATASPACE_DISPLAY_BT2020 -> get(Named.DISPLAY_BT2020);
      case DataSpace.DATASPACE_BT2020 -> get(Named.BT2020);
      case DataSpace.DATASPACE_DCI_P3 -> get(Named.DCI_P3);
      case DataSpace.DATASPACE_DISPLAY_P3 -> get(Named.DISPLAY_P3);
      case DataSpace.DATASPACE_ADOBE_RGB -> get(Named.ADOBE_RGB);
      case DataSpace.DATASPACE_BT2020_HLG -> get(Named.BT2020_HLG);
      case DataSpace.DATASPACE_BT2020_PQ -> get(Named.BT2020_PQ);
      default -> null;
    };
  }

  // Match against the transform in the ICC profile connection space. Adapt
  // each named RGB profile at most once, never caching user-supplied data.
  private static final class D50Profiles {
    static final AtomicReferenceArray<Rgb> VALUES = new AtomicReferenceArray<>(NAMES.length);
  }

  private static ColorSpace toD50(ColorSpace source) {
    if (!(source instanceof Rgb)) return source;
    if (source.id < 0) return adapt(source, ILLUMINANT_D50_XYZ);
    var cache = D50Profiles.VALUES;
    Rgb rgb = cache.get(source.id);
    if (rgb == null) {
      rgb = (Rgb) adapt(source, ILLUMINANT_D50_XYZ);
      cache.compareAndSet(source.id, null, rgb);
    }
    return rgb;
  }

  public static ColorSpace match(float[] toXYZD50, Rgb.TransferParameters function) {
    for (Named name : NAMES) {
      ColorSpace space = get(name);
      if (space instanceof Rgb rgb && compare(function, rgb.mTransferParameters)
          && compare(toXYZD50, ((Rgb) toD50(rgb)).mTransform)) return space;
    }
    return null;
  }

  public static ColorSpace adapt(ColorSpace source, float[] whitePoint) {
    return adapt(source, whitePoint, Adaptation.BRADFORD);
  }

  public static ColorSpace adapt(ColorSpace source, float[] whitePoint, Adaptation adaptation) {
    if (!(source instanceof Rgb rgb)) return source;
    if (whitePoint.length != 2 && whitePoint.length != 3)
      throw new IllegalArgumentException("A white point must have 2 or 3 values");
    if (compare(rgb.mWhitePoint, whitePoint)) return source;
    float[] xyz = whitePoint.length == 3 ? whitePoint.clone() : xyYToXyz(whitePoint);
    float[] matrix = chromaticAdaptation(adaptation.mTransform, xyYToXyz(rgb.mWhitePoint), xyz);
    return new Rgb(rgb, mul3x3(matrix, rgb.mTransform), whitePoint);
  }

  // Use the same tolerances as Android's ICC profile comparison.
  private static boolean compare(
      Rgb.TransferParameters a,
      Rgb.TransferParameters b) {
    if (a == null && b == null) return true;
    return a != null && b != null &&
        Math.abs(a.a - b.a) < 1e-3 &&
        Math.abs(a.b - b.b) < 1e-3 &&
        Math.abs(a.c - b.c) < 1e-3 &&
        Math.abs(a.d - b.d) < 2e-3 &&
        Math.abs(a.e - b.e) < 1e-3 &&
        Math.abs(a.f - b.f) < 1e-3 &&
        Math.abs(a.g - b.g) < 1e-3;
  }
  private static boolean compare(float[] a, float[] b) {
    if (a == b) return true;
    for (int i = 0; i < a.length; i++) {
      if (Float.compare(a[i], b[i]) != 0 && Math.abs(a[i] - b[i]) > 1e-3f) return false;
    }
    return true;
  }

  // Matrices are column-major. Only the first three vector components are
  // changed, so callers can convert RGBA arrays without moving the alpha.
  private static float[] inverse3x3(float[] m) {
    float a = m[0], b = m[3], c = m[6];
    float d = m[1], e = m[4], f = m[7];
    float g = m[2], h = m[5], i = m[8];
    float A = e * i - f * h, B = f * g - d * i, C = d * h - e * g;
    float det = a * A + b * B + c * C;
    return new float[] {
        A / det, B / det, C / det,
        (c * h - b * i) / det, (a * i - c * g) / det, (b * g - a * h) / det,
        (b * f - c * e) / det, (c * d - a * f) / det, (a * e - b * d) / det
    };
  }

  private static float[] mul3x3(float[] lhs, float[] rhs) {
    float[] out = new float[9];
    for (int i = 0; i < 9; i += 3) {
      for (int j = 0; j < 3; ++j)
        out[i + j] = lhs[j] * rhs[i] + lhs[3 + j] * rhs[i + 1] + lhs[6 + j] * rhs[i + 2];
    }
    return out;
  }

  private static float[] mul3x3Float3(
      float[] lhs, float[] rhs) {
    float r0 = rhs[0];
    float r1 = rhs[1];
    float r2 = rhs[2];
    rhs[0] = lhs[0] * r0 + lhs[3] * r1 + lhs[6] * r2;
    rhs[1] = lhs[1] * r0 + lhs[4] * r1 + lhs[7] * r2;
    rhs[2] = lhs[2] * r0 + lhs[5] * r1 + lhs[8] * r2;
    return rhs;
  }
  private static float[] mul3x3Diag(
      float[] lhs, float[] rhs) {
    return new float[] {
        lhs[0] * rhs[0], lhs[1] * rhs[1], lhs[2] * rhs[2],
        lhs[0] * rhs[3], lhs[1] * rhs[4], lhs[2] * rhs[5],
        lhs[0] * rhs[6], lhs[1] * rhs[7], lhs[2] * rhs[8]
    };
  }
  private static float[] xyYToXyz(float[] xyY) {
    return new float[] { xyY[0] / xyY[1], 1.0f, (1 - xyY[0] - xyY[1]) / xyY[1] };
  }
  private static float[] chromaticAdaptation(float[] matrix,
      float[] srcWhitePoint, float[] dstWhitePoint) {
    float[] srcLMS = mul3x3Float3(matrix, srcWhitePoint);
    float[] dstLMS = mul3x3Float3(matrix, dstWhitePoint);
    float[] LMS = { dstLMS[0] / srcLMS[0], dstLMS[1] / srcLMS[1], dstLMS[2] / srcLMS[2] };
    return mul3x3(inverse3x3(matrix), mul3x3Diag(LMS, matrix));
  }

  public static float[] cctToXyz(int cct) {
    if (cct < 1) {
      throw new IllegalArgumentException("Temperature must be greater than 0");
    }
    final float icct = 1e3f / cct;
    final float icct2 = icct * icct;
    final float x = cct <= 4000.0f ?
      0.179910f + 0.8776956f * icct - 0.2343589f * icct2 - 0.2661239f * icct2 * icct :
      0.240390f + 0.2226347f * icct + 2.1070379f * icct2 - 3.0258469f * icct2 * icct;
    final float x2 = x * x;
    final float y = cct <= 2222.0f ?
      -0.20219683f + 2.18555832f * x - 1.34811020f * x2 - 1.1063814f * x2 * x :
      cct <= 4000.0f ?
      -0.16748867f + 2.09137015f * x - 1.37418593f * x2 - 0.9549476f * x2 * x :
      -0.37001483f + 3.75112997f * x - 5.8733867f * x2 + 3.0817580f * x2 * x;
    return xyYToXyz(new float[] {x, y});
  }
  public static float[] chromaticAdaptation(Adaptation adaptation,
      float[] srcWhitePoint,
      float[] dstWhitePoint) {
    if ((srcWhitePoint.length != 2 && srcWhitePoint.length != 3)
        || (dstWhitePoint.length != 2 && dstWhitePoint.length != 3)) {
      throw new IllegalArgumentException("A white point array must have 2 or 3 floats");
    }
    float[] srcXyz = srcWhitePoint.length == 3 ?
      Arrays.copyOf(srcWhitePoint, 3) : xyYToXyz(srcWhitePoint);
    float[] dstXyz = dstWhitePoint.length == 3 ?
      Arrays.copyOf(dstWhitePoint, 3) : xyYToXyz(dstWhitePoint);
    if (compare(srcXyz, dstXyz)) {
      return new float[] {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f
      };
    }
    return chromaticAdaptation(adaptation.mTransform, srcXyz, dstXyz);
  }

  private static final class Xyz extends ColorSpace {
    Xyz(String name, int id) { super(name, Model.XYZ, id); }
    @Override public boolean isWideGamut() { return true; }
    @Override public float getMinValue(int component) { return -2; }
    @Override public float getMaxValue(int component) { return 2; }
    @Override public float[] toXyz(float[] v) {
      for (int i = 0; i < 3; i++) v[i] = clamp(v[i], -2, 2);
      return v;
    }
    @Override public float[] fromXyz(float[] v) { return toXyz(v); }
  }

  private static final class Lab extends ColorSpace {
    private static final float A = 216.0f / 24389.0f;
    private static final float B = 841.0f / 108.0f;
    private static final float C = 4.0f / 29.0f;
    private static final float D = 6.0f / 29.0f;
    private Lab(String name, int id) {
      super(name, Model.LAB, id);
    }
    @Override public boolean isWideGamut() {
      return true;
    }
    @Override public float getMinValue(int component) {
      return component == 0 ? 0.0f : -128.0f;
    }
    @Override public float getMaxValue(int component) {
      return component == 0 ? 100.0f : 128.0f;
    }
    @Override public float[] toXyz(float[] v) {
      v[0] = clamp(v[0], 0.0f, 100.0f);
      v[1] = clamp(v[1], -128.0f, 128.0f);
      v[2] = clamp(v[2], -128.0f, 128.0f);
      float fy = (v[0] + 16.0f) / 116.0f;
      float fx = fy + (v[1] * 0.002f);
      float fz = fy - (v[2] * 0.005f);
      float X = fx > D ? fx * fx * fx : (1.0f / B) * (fx - C);
      float Y = fy > D ? fy * fy * fy : (1.0f / B) * (fy - C);
      float Z = fz > D ? fz * fz * fz : (1.0f / B) * (fz - C);
      v[0] = X * ILLUMINANT_D50_XYZ[0];
      v[1] = Y * ILLUMINANT_D50_XYZ[1];
      v[2] = Z * ILLUMINANT_D50_XYZ[2];
      return v;
    }
    @Override public float[] fromXyz(float[] v) {
      float X = v[0] / ILLUMINANT_D50_XYZ[0];
      float Y = v[1] / ILLUMINANT_D50_XYZ[1];
      float Z = v[2] / ILLUMINANT_D50_XYZ[2];
      float fx = X > A ? (float) Math.pow(X, 1.0 / 3.0) : B * X + C;
      float fy = Y > A ? (float) Math.pow(Y, 1.0 / 3.0) : B * Y + C;
      float fz = Z > A ? (float) Math.pow(Z, 1.0 / 3.0) : B * Z + C;
      float L = 116.0f * fy - 16.0f;
      float a = 500.0f * (fx - fy);
      float b = 200.0f * (fy - fz);
      v[0] = clamp(L, 0.0f, 100.0f);
      v[1] = clamp(a, -128.0f, 128.0f);
      v[2] = clamp(b, -128.0f, 128.0f);
      return v;
    }
  }
  private static float clamp(float x, float min, float max) {
    return x < min ? min : x > max ? max : x;
  }

  // Oklab is defined relative to D65. M1 includes the D50 to D65 adaptation.
  private static final class OkLab extends ColorSpace {
    private OkLab(String name, int id) {
      super(name, Model.LAB, id);
    }
    @Override public boolean isWideGamut() {
      return true;
    }
    @Override public float getMinValue(int component) {
      return component == 0 ? 0.0f : -0.5f;
    }
    @Override public float getMaxValue(int component) {
      return component == 0 ? 1.0f : 0.5f;
    }
    @Override public float[] toXyz(float[] v) {
      v[0] = clamp(v[0], 0.0f, 1.0f);
      v[1] = clamp(v[1], -0.5f, 0.5f);
      v[2] = clamp(v[2], -0.5f, 0.5f);
      mul3x3Float3(INVERSE_M2, v);
      v[0] = v[0] * v[0] * v[0];
      v[1] = v[1] * v[1] * v[1];
      v[2] = v[2] * v[2] * v[2];
      mul3x3Float3(INVERSE_M1, v);
      return v;
    }
    @Override public float[] fromXyz(float[] v) {
      mul3x3Float3(M1, v);
      v[0] = (float) Math.cbrt(v[0]);
      v[1] = (float) Math.cbrt(v[1]);
      v[2] = (float) Math.cbrt(v[2]);
      mul3x3Float3(M2, v);
      return v;
    }
    private static final float[] M1TMP = {
        0.8189330101f, 0.0329845436f, 0.0482003018f,
        0.3618667424f, 0.9293118715f, 0.2643662691f,
        -0.1288597137f, 0.0361456387f, 0.6338517070f
    };
    private static final float[] M1 = mul3x3(
        M1TMP,
        chromaticAdaptation(Adaptation.BRADFORD, D50, D65)
    );
    private static final float[] M2 = {
        0.2104542553f, 1.9779984951f, 0.0259040371f,
        0.7936177850f, -2.4285922050f, 0.7827717662f,
        -0.0040720468f, 0.4505937099f, -0.8086757660f
    };
    private static final float[] INVERSE_M1 = inverse3x3(M1);
    private static final float[] INVERSE_M2 = inverse3x3(M2);
  }

  /** Three primaries in xy or XYZ and an encoding/decoding transfer curve. */
  public static class Rgb extends ColorSpace {
    public static class TransferParameters {
      // Android uses negative exponents to distinguish the two HDR functions.
      private static final double PQ = -2, HLG = -3;
      public final double a, b, c, d, e, f, g;

      public TransferParameters(double a, double b, double c, double d, double g) {
        this(a, b, c, d, 0, 0, g);
      }
      public TransferParameters(double a, double b, double c, double d, double e, double f, double g) {
        if (Double.isNaN(a) || Double.isNaN(b) || Double.isNaN(c) || Double.isNaN(d)
            || Double.isNaN(e) || Double.isNaN(f) || Double.isNaN(g))
          throw new IllegalArgumentException("Parameters cannot be NaN");
        if (g != PQ && g != HLG) {
          if (d < 0 || d > 1f + Math.ulp(1f)) throw new IllegalArgumentException("Invalid cutoff");
          if ((a == 0 || g == 0) && (d == 0 || c == 0) || d >= 1 && c == 0)
            throw new IllegalArgumentException("Constant transfer function");
          if (c < 0 || a < 0 || g < 0) throw new IllegalArgumentException("Decreasing transfer function");
        }
        this.a = a;
        this.b = b;
        this.c = c;
        this.d = d;
        this.e = e;
        this.f = f;
        this.g = g;
      }

      // EOTF converts encoded component values to linear light.
      private double decode(double x) {
        if (g == HLG || g == PQ) {
          double sign = x < 0 ? -1 : 1;
          x *= sign;
          if (g == HLG)
            return (f + 1) * sign * (x * a <= 1 ? Math.pow(x * a, b) : Math.exp((x - e) * c) + d);
          double power = Math.pow(x, c);
          return sign * Math.pow(Math.max(a + b * power, 0) / (d + e * power), f);
        }
        double y = x >= d ? Math.pow(a * x + b, g) : c * x;
        if (e == 0 && f == 0) return y;
        return y + (x >= d ? e : f);
      }

      private double encode(double x) {
        if (g == HLG || g == PQ) {
          double sign = x < 0 ? -1 : 1;
          x *= sign;
          if (g == HLG) {
            x /= f + 1;
            return sign * (x <= 1 ? (1 / a) * Math.pow(x, 1 / b) : (1 / c) * Math.log(x - d) + e);
          }
          double power = Math.pow(x, 1 / f);
          return sign * Math.pow(Math.max(-a + d * power, 0) / (b - e * power), 1 / c);
        }
        return x >= d * c ? (Math.pow(x - e, 1 / g) - b) / a : (x - f) / c;
      }

      @Override public boolean equals(Object other) {
        return this == other || other instanceof TransferParameters t && getClass() == t.getClass()
            && Double.compare(a, t.a) == 0 && Double.compare(b, t.b) == 0
            && Double.compare(c, t.c) == 0 && Double.compare(d, t.d) == 0
            && Double.compare(e, t.e) == 0 && Double.compare(f, t.f) == 0 && Double.compare(g, t.g) == 0;
      }

      @Override public int hashCode() {
        int h = Double.hashCode(a);
        h = 31 * h + Double.hashCode(b);
        h = 31 * h + Double.hashCode(c);
        h = 31 * h + Double.hashCode(d);
        h = 31 * h + Double.hashCode(e);
        h = 31 * h + Double.hashCode(f);
        return 31 * h + Double.hashCode(g);
      }
    }

    private final float[] mWhitePoint, mPrimaries, mTransform;
    private volatile float[] mInverseTransform;
    private final DoubleUnaryOperator mOetf, mEotf, mClampedOetf, mClampedEotf;
    private final float mMin, mMax;
    private final boolean mIsWideGamut, mIsSrgb;
    private final TransferParameters mTransferParameters;

    public Rgb(String name, float[] toXYZ, DoubleUnaryOperator oetf, DoubleUnaryOperator eotf) {
      this(name, computePrimaries(toXYZ), computeWhitePoint(toXYZ), null, oetf, eotf, 0, 1, null, MIN_ID);
    }

    public Rgb(String name, float[] primaries, float[] whitePoint, DoubleUnaryOperator oetf,
        DoubleUnaryOperator eotf, float min, float max) {
      this(name, primaries, whitePoint, null, oetf, eotf, min, max, null, MIN_ID);
    }

    public Rgb(String name, float[] toXYZ, TransferParameters function) {
      this(name, isGray(toXYZ) ? GRAY_PRIMARIES : computePrimaries(toXYZ), computeWhitePoint(toXYZ),
          isGray(toXYZ) ? toXYZ : null, function, MIN_ID);
    }

    public Rgb(String name, float[] primaries, float[] whitePoint, TransferParameters function) {
      this(name, primaries, whitePoint, null, function, MIN_ID);
    }

    private Rgb(String name, float[] primaries, float[] whitePoint, float[] transform,
        TransferParameters function, int id) {
      this(name, primaries, whitePoint, transform, function::encode, function::decode, 0, 1, function, id);
    }

    public Rgb(String name, float[] toXYZ, double gamma) {
      this(name, computePrimaries(toXYZ), computeWhitePoint(toXYZ), gamma, 0, 1, MIN_ID);
    }

    public Rgb(String name, float[] primaries, float[] whitePoint, double gamma) {
      this(name, primaries, whitePoint, gamma, 0, 1, MIN_ID);
    }

    private Rgb(String name, float[] primaries, float[] whitePoint, double gamma, float min, float max, int id) {
      this(name, primaries, whitePoint, null,
          gamma == 1 ? DoubleUnaryOperator.identity() : x -> Math.pow(x < 0 ? 0 : x, 1 / gamma),
          gamma == 1 ? DoubleUnaryOperator.identity() : x -> Math.pow(x < 0 ? 0 : x, gamma),
          min, max, new TransferParameters(1, 0, 0, 0, gamma), id);
    }

    private Rgb(Rgb source, float[] transform, float[] whitePoint) {
      this(source.getName(), source.mPrimaries, whitePoint, transform, source.mOetf, source.mEotf,
          source.mMin, source.mMax, source.mTransferParameters, MIN_ID);
    }

    private Rgb(String name, float[] primaries, float[] whitePoint, float[] transform,
        DoubleUnaryOperator oetf, DoubleUnaryOperator eotf, float min, float max,
        TransferParameters parameters, int id) {
      super(name, Model.RGB, id);
      if (primaries == null || primaries.length != 6 && primaries.length != 9)
        throw new IllegalArgumentException("Expected 6 xy or 9 XYZ primary values");
      if (whitePoint == null || whitePoint.length != 2 && whitePoint.length != 3)
        throw new IllegalArgumentException("Expected an xy or XYZ white point");
      if (oetf == null || eotf == null) throw new IllegalArgumentException("Missing transfer function");
      if (min >= max) throw new IllegalArgumentException("Invalid component range");
      mWhitePoint = whitePoint.length == 2 ? whitePoint.clone() : xy(whitePoint);
      mPrimaries = primaries.length == 6 ? primaries.clone() : computePrimaries(primaries);
      mTransform = transform == null ? computeXYZMatrix(mPrimaries, mWhitePoint) : transform.clone();
      mOetf = oetf;
      mEotf = eotf;
      mMin = min;
      mMax = max;
      mClampedOetf = x -> clamp(oetf.applyAsDouble(x));
      mClampedEotf = x -> eotf.applyAsDouble(clamp(x));
      mTransferParameters = parameters;
      mIsWideGamut = isWideGamut(mPrimaries, min, max);
      mIsSrgb = id == 0 || id == MIN_ID && isSrgb(mPrimaries, mWhitePoint, oetf, eotf, min, max);
    }

    private static float[] copy(float[] source, float[] out) {
      System.arraycopy(source, 0, out, 0, source.length);
      return out;
    }
    public float[] getWhitePoint(float[] out) { return copy(mWhitePoint, out); }
    public float[] getWhitePoint() { return mWhitePoint.clone(); }
    public float[] getPrimaries(float[] out) { return copy(mPrimaries, out); }
    public float[] getPrimaries() { return mPrimaries.clone(); }
    public float[] getTransform(float[] out) { return copy(mTransform, out); }
    public float[] getTransform() { return mTransform.clone(); }
    // A source profile only needs its forward transform. A concurrent first
    // read may compute the same inverse twice. Never expose the cached array.
    private float[] inverse() {
      float[] matrix = mInverseTransform;
      if (matrix == null) mInverseTransform = matrix = inverse3x3(mTransform);
      return matrix;
    }
    public float[] getInverseTransform(float[] out) { return copy(inverse(), out); }
    public float[] getInverseTransform() { return inverse().clone(); }
    public DoubleUnaryOperator getOetf() { return mClampedOetf; }
    public DoubleUnaryOperator getEotf() { return mClampedEotf; }
    public TransferParameters getTransferParameters() {
      if (BT2020_PQ_TRANSFER_PARAMETERS.equals(mTransferParameters)
          || BT2020_HLG_TRANSFER_PARAMETERS.equals(mTransferParameters)) return null;
      return mTransferParameters;
    }
    @Override public boolean isSrgb() { return mIsSrgb; }
    @Override public boolean isWideGamut() { return mIsWideGamut; }
    @Override public float getMinValue(int component) { return mMin; }
    @Override public float getMaxValue(int component) { return mMax; }
    private double clamp(double x) { return x < mMin ? mMin : x > mMax ? mMax : x; }

    public float[] toLinear(float r, float g, float b) { return toLinear(new float[] {r, g, b}); }
    public float[] fromLinear(float r, float g, float b) { return fromLinear(new float[] {r, g, b}); }
    public float[] toLinear(float[] v) { return apply(mClampedEotf, v); }
    public float[] fromLinear(float[] v) { return apply(mClampedOetf, v); }
    private static float[] apply(DoubleUnaryOperator curve, float[] v) {
      v[0] = (float) curve.applyAsDouble(v[0]);
      v[1] = (float) curve.applyAsDouble(v[1]);
      v[2] = (float) curve.applyAsDouble(v[2]);
      return v;
    }
    @Override public float[] toXyz(float[] v) { return mul3x3Float3(mTransform, toLinear(v)); }
    @Override public float[] fromXyz(float[] v) { return fromLinear(mul3x3Float3(inverse(), v)); }

    @Override public boolean equals(Object other) {
      if (this == other) return true;
      if (!super.equals(other)) return false;
      Rgb rgb = (Rgb) other;
      if (Float.compare(rgb.mMin, mMin) != 0 || Float.compare(rgb.mMax, mMax) != 0
          || !Arrays.equals(mWhitePoint, rgb.mWhitePoint) || !Arrays.equals(mPrimaries, rgb.mPrimaries))
        return false;
      if (mTransferParameters != null) return mTransferParameters.equals(rgb.mTransferParameters);
      return rgb.mTransferParameters == null && mOetf.equals(rgb.mOetf) && mEotf.equals(rgb.mEotf);
    }

    @Override public int hashCode() {
      int result = super.hashCode();
      result = 31 * result + Arrays.hashCode(mWhitePoint);
      result = 31 * result + Arrays.hashCode(mPrimaries);
      result = 31 * result + (mMin != +0.0f ? Float.floatToIntBits(mMin) : 0);
      result = 31 * result + (mMax != +0.0f ? Float.floatToIntBits(mMax) : 0);
      result = 31 * result +
          (mTransferParameters != null ? mTransferParameters.hashCode() : 0);
      if (mTransferParameters == null) {
        result = 31 * result + mOetf.hashCode();
        result = 31 * result + mEotf.hashCode();
      }
      return result;
    }

    private static boolean isSrgb(float[] primaries, float[] whitePoint, DoubleUnaryOperator oetf,
        DoubleUnaryOperator eotf, float min, float max) {
      if (min != 0 || max != 1 || !ColorSpace.compare(primaries, SRGB_PRIMARIES)
          || !ColorSpace.compare(whitePoint, D65)) return false;
      for (double x = 0; x <= 1; x += 1 / 255.0) {
        if (!(Math.abs(oetf.applyAsDouble(x) - SRGB_TRANSFER_PARAMETERS.encode(x)) <= 1e-3)
            || !(Math.abs(eotf.applyAsDouble(x) - SRGB_TRANSFER_PARAMETERS.decode(x)) <= 1e-3))
          return false;
      }
      return true;
    }

    private static boolean isGray(float[] toXYZ) {
      return toXYZ.length == 9 && toXYZ[1] == 0 && toXYZ[2] == 0 && toXYZ[3] == 0
          && toXYZ[5] == 0 && toXYZ[6] == 0 && toXYZ[7] == 0;
    }
    private static boolean isWideGamut(float[] primaries,
        float min, float max) {
      return (area(primaries) / area(NTSC_1953_PRIMARIES) > 0.9f &&
              contains(primaries, SRGB_PRIMARIES)) || (min < 0.0f && max > 1.0f);
    }
    private static float area(float[] primaries) {
      float Rx = primaries[0];
      float Ry = primaries[1];
      float Gx = primaries[2];
      float Gy = primaries[3];
      float Bx = primaries[4];
      float By = primaries[5];
      float det = Rx * Gy + Ry * Bx + Gx * By - Gy * Bx - Ry * Gx - Rx * By;
      float r = 0.5f * det;
      return r < 0.0f ? -r : r;
    }
    private static float cross(float ax, float ay, float bx, float by) {
      return ax * by - ay * bx;
    }

    private static boolean contains(float[] outer, float[] inner) {
      return outside(outer, inner, 0, 4, 2) && outside(outer, inner, 2, 0, 4) && outside(outer, inner, 4, 2, 0);
    }
    // The outer primary must lie beyond both edges at the inner vertex.
    private static boolean outside(float[] outer, float[] inner, int i, int prev, int next) {
      float x = outer[i] - inner[i], y = outer[i + 1] - inner[i + 1];
      return !(cross(x, y, inner[i] - inner[prev], inner[i + 1] - inner[prev + 1]) < 0
          || cross(inner[i] - inner[next], inner[i + 1] - inner[next + 1], x, y) < 0);
    }

    private static float[] computePrimaries(float[] toXYZ) {
      if (toXYZ.length != 9) throw new IllegalArgumentException("Expected a 3x3 matrix");
      float[] result = new float[6];
      for (int i = 0; i < 3; i++) {
        int n = 3 * i;
        float sum = toXYZ[n] + toXYZ[n + 1] + toXYZ[n + 2];
        result[2 * i] = toXYZ[n] / sum;
        result[2 * i + 1] = toXYZ[n + 1] / sum;
      }
      return result;
    }
    private static float[] computeWhitePoint(float[] toXYZ) {
      return xy(mul3x3Float3(toXYZ, new float[] {1, 1, 1}));
    }
    private static float[] xy(float[] xyz) {
      float sum = xyz[0] + xyz[1] + xyz[2];
      return new float[] {xyz[0] / sum, xyz[1] / sum};
    }

    // Solve for the three luminance weights that reproduce the white point.
    private static float[] computeXYZMatrix(
        float[] primaries,
        float[] whitePoint) {
      float Rx = primaries[0];
      float Ry = primaries[1];
      float Gx = primaries[2];
      float Gy = primaries[3];
      float Bx = primaries[4];
      float By = primaries[5];
      float Wx = whitePoint[0];
      float Wy = whitePoint[1];
      float oneRxRy = (1 - Rx) / Ry;
      float oneGxGy = (1 - Gx) / Gy;
      float oneBxBy = (1 - Bx) / By;
      float oneWxWy = (1 - Wx) / Wy;
      float RxRy = Rx / Ry;
      float GxGy = Gx / Gy;
      float BxBy = Bx / By;
      float WxWy = Wx / Wy;
      float BY =
          ((oneWxWy - oneRxRy) * (GxGy - RxRy) - (WxWy - RxRy) * (oneGxGy - oneRxRy)) /
          ((oneBxBy - oneRxRy) * (GxGy - RxRy) - (BxBy - RxRy) * (oneGxGy - oneRxRy));
      float GY = (WxWy - RxRy - BY * (BxBy - RxRy)) / (GxGy - RxRy);
      float RY = 1 - GY - BY;
      float RYRy = RY / Ry;
      float GYGy = GY / Gy;
      float BYBy = BY / By;
      return new float[] {
          RYRy * Rx, RY, RYRy * (1 - Rx - Ry),
          GYGy * Gx, GY, GYGy * (1 - Gx - Gy),
          BYBy * Bx, BY, BYBy * (1 - Bx - By)
      };
    }
  }

  public static Connector connect(ColorSpace source) {
    return connect(source, RenderIntent.PERCEPTUAL);
  }
  public static Connector connect(ColorSpace source, RenderIntent intent) {
    return connect(source, source.isSrgb() ? source : get(Named.SRGB), intent);
  }
  public static Connector connect(ColorSpace source, ColorSpace destination) {
    return connect(source, destination, RenderIntent.PERCEPTUAL);
  }

  // Only the bounded set of immutable named profiles can be reused globally.
  // Custom curves can capture arbitrary application state.
  private static final class Connections {
    static final AtomicReferenceArray<Connector> CACHE = new AtomicReferenceArray<>(
        NAMES.length * NAMES.length * RenderIntent.values().length);
  }

  public static Connector connect(ColorSpace source, ColorSpace destination, RenderIntent intent) {
    if (source.id < 0 || destination.id < 0 || intent == null)
      return new Connector(source, source.equals(destination) ? source : destination, intent);
    if (source == destination) intent = RenderIntent.RELATIVE;
    int slot = (intent.ordinal() * NAMES.length + source.id) * NAMES.length + destination.id;
    var cache = Connections.CACHE;
    Connector result = cache.get(slot);
    if (result != null) return result;
    result = new Connector(source, destination, intent);
    return cache.compareAndSet(slot, null, result) ? result : cache.get(slot);
  }

  /** Immutable conversion plan. Each transform may use a caller-owned buffer. */
  public static class Connector {
    private final ColorSpace source, destination;
    private final ColorSpace input, output;
    private final RenderIntent intent;
    private final float[] matrix, scale;

    private Connector(ColorSpace source, ColorSpace destination, RenderIntent intent) {
      this.source = source;
      this.destination = destination;
      this.intent = source == destination ? RenderIntent.RELATIVE : intent;
      if (source == destination || source instanceof Rgb && destination instanceof Rgb) {
        input = source;
        output = destination;
        matrix = source == destination ? null : computeTransform((Rgb) source, (Rgb) destination, intent);
        scale = null;
      } else {
        input = toD50(source);
        output = toD50(destination);
        matrix = null;
        scale = intent == RenderIntent.ABSOLUTE ? whiteScale(source, destination) : null;
      }
    }

    public ColorSpace getSource() { return source; }
    public ColorSpace getDestination() { return destination; }
    public RenderIntent getRenderIntent() { return intent; }
    // This overload receives 8-bit sRGB only. Reuse its 256 exact linear
    // values when the conversion starts with a fused RGB matrix.
    float[] transformSrgb(int color) {
      int r = Color.red(color), g = Color.green(color), b = Color.blue(color);
      if (matrix == null) return transform(r / 255f, g / 255f, b / 255f);
      return fromLinear(new float[] {Color.linearChannel(r), Color.linearChannel(g), Color.linearChannel(b)});
    }
    private float[] fromLinear(float[] v) {
      mul3x3Float3(matrix, v);
      return Rgb.apply(((Rgb) destination).mClampedOetf, v);
    }
    public float[] transform(float r, float g, float b) { return transform(new float[] {r, g, b}); }
    public float[] transform(float[] v) {
      if (source == destination) return v;
      if (matrix != null) {
        return fromLinear(Rgb.apply(((Rgb) source).mClampedEotf, v));
      }
      input.toXyz(v);
      if (scale != null) {
        v[0] *= scale[0];
        v[1] *= scale[1];
        v[2] *= scale[2];
      }
      return output.fromXyz(v);
    }

    private static float[] whiteScale(ColorSpace source, ColorSpace destination) {
      if (!(source instanceof Rgb) && !(destination instanceof Rgb)) return null;
      float[] a = source instanceof Rgb rgb ? xyYToXyz(rgb.mWhitePoint) : ILLUMINANT_D50_XYZ;
      float[] b = destination instanceof Rgb rgb ? xyYToXyz(rgb.mWhitePoint) : ILLUMINANT_D50_XYZ;
      return new float[] {a[0] / b[0], a[1] / b[1], a[2] / b[2]};
    }

    // Compose the linear RGB transforms once. For different white points
    // Android uses the same Bradford cone responses for absolute scaling.
    private static float[] computeTransform(Rgb source, Rgb destination, RenderIntent intent) {
      if (compare(source.mWhitePoint, destination.mWhitePoint))
        return mul3x3(destination.inverse(), source.mTransform);
      float[] transform = source.mTransform;
      float[] inverse;
      float[] src = xyYToXyz(source.mWhitePoint);
      float[] dst = xyYToXyz(destination.mWhitePoint);
      if (!compare(source.mWhitePoint, D50)) {
        float[] adapt = chromaticAdaptation(Adaptation.BRADFORD.mTransform, src, ILLUMINANT_D50_XYZ.clone());
        transform = mul3x3(adapt, source.mTransform);
      }
      if (!compare(destination.mWhitePoint, D50)) {
        float[] adapt = chromaticAdaptation(Adaptation.BRADFORD.mTransform, dst, ILLUMINANT_D50_XYZ.clone());
        inverse = inverse3x3(mul3x3(adapt, destination.mTransform));
      } else {
        inverse = destination.inverse();
      }
      if (intent == RenderIntent.ABSOLUTE)
        transform = mul3x3Diag(new float[] {src[0] / dst[0], src[1] / dst[1], src[2] / dst[2]}, transform);
      return mul3x3(inverse, transform);
    }
  }
}
