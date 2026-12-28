import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.ColorSpace;
import android.graphics.ColorSpace.Named;
import android.graphics.ColorSpace.Rgb;
import android.hardware.DataSpace;
import java.util.Arrays;

public final class ColorSpacesTest {
  private static void check(boolean ok, String reason) {
    if (!ok) throw new AssertionError(reason);
  }
  private static void close(float actual, float expected, float error) {
    if (!(Math.abs(actual - expected) <= error)) throw new AssertionError(actual + " vs " + expected);
  }
  private static void reject(Runnable op) {
    try { op.run(); }
    catch (IllegalArgumentException expected) { return; }
    throw new AssertionError("expected invalid argument");
  }

  private static void srgb() {
    int argb = 0x8c4aff31;
    long packed = Color.pack(argb);
    check(packed == 0x8c4aff3100000000L && Color.toArgb(packed) == argb, "sRGB high word");
    Color c = Color.valueOf(packed);
    check(c.equals(Color.valueOf(argb)) && c.hashCode() == Color.valueOf(argb).hashCode(), "value semantics");
    check(c.getModel() == ColorSpace.Model.RGB && c.isSrgb() && !c.isWideGamut(), "sRGB profile");
    check(c.getComponentCount() == 4 && c.getComponent(1) == 1 && c.alpha() == 140 / 255f, "channels");
    float[] out = {0, 0, 0, 0, 15};
    check(c.getComponents(out) == out && out[4] == 15 && out[0] == c.red(), "caller buffer");
    out[0] = 0;
    check(c.red() != 0 && Arrays.equals(c.getComponents(null), c.getComponents()), "defensive copy");
    reject(() -> c.getComponents(new float[3]));
    reject(() -> Color.valueOf(new float[3], c.getColorSpace()));
    check(Color.valueOf(2, -1, 0, 3).equals(Color.valueOf(Color.RED)), "float clamping");
    check(Color.parseColor("#8C4aff31") == argb && Color.parseColor("aQUa") == Color.CYAN, "parsing");
    close(Color.luminance(Color.GRAY), 0.24620132f, 1e-6f);
    close(Color.luminance(Color.pack(Color.BLUE)), 0.0722f, 1e-6f);
    close(Color.valueOf(0.001f, 0f, 0f).luminance(), 0.2126f * 0.001f / 12.92f, 1e-9f);
    check(!Color.valueOf(-0f, 0, 0).equals(Color.valueOf(0f, 0, 0)), "signed zero");
    float[] hsv = {0, 0, 0, 45};
    for (int i = 0; i < 65536; i++) {
      int sample = i | (i * 113 & 255) << 16;
      Color.colorToHSV(sample, hsv);
      check(Color.HSVToColor(0, hsv) == sample && hsv[3] == 45, "HSV round trip");
    }
    for (float hue : new float[] {-1, -120, 361, 450})
      check(Color.HSVToColor(new float[] {hue, 2, 1}) == Color.RED, "invalid hue");
  }

  private static void profiles() {
    var names = Named.values();
    check(names.length == 20 && Named.OK_LAB.ordinal() == 18
        && names[19].name().equals("DISPLAY_BT2020"), "Android 16 IDs");
    for (Named name : names) {
      var cs = ColorSpace.get(name);
      for (int i = 0; i < 256; ++i) {
        int argb = Color.argb(i, i, (i * 37) & 255, 255 - i);
        long expected = Color.valueOf(argb).convert(cs).pack();
        check(Color.convert(argb, cs) == expected && Color.convert(Color.pack(argb), cs) == expected,
            "sRGB matrix and alpha precision");
        check(Color.luminance(Color.pack(argb)) == Color.valueOf(argb).luminance(), "packed luminance");
      }
      check(cs.getId() == name.ordinal() && cs == ColorSpace.get(name), "stable ID");
      check(cs.getComponentCount() == 3 && cs.isSrgb() == (name == Named.SRGB), "profile");
      if (cs.getDataSpace() != DataSpace.DATASPACE_UNKNOWN)
        check(ColorSpace.getFromDataSpace(cs.getDataSpace()) == cs, "data space mapping");
      float[] a = {0.25f, 0.5f, 0, 0.35f, 31};
      Color c = Color.valueOf(a, cs);
      a[0] = 0;
      long packed = c.pack();
      check(Color.colorSpace(packed) == cs && Color.isInColorSpace(packed, cs), "packed profile");
      check(Color.isWideGamut(packed) == cs.isWideGamut() && c.red() == 0.25f, "profile properties");
      check(Color.valueOf(packed).pack() == packed, "repack");
      if (name != Named.SRGB) {
        check(packed >>> 48 == 0x3400 && (packed >>> 32 & 65535) == 0x3800, "binary16");
        check((packed >>> 6 & 1023) == 358, "ten-bit alpha");
      }
      if (cs.getModel() != ColorSpace.Model.RGB) {
        reject(c::luminance);
        reject(() -> Color.luminance(packed));
      }
      for (Named target : names) {
        ColorSpace dest = ColorSpace.get(target);
        var connector = ColorSpace.connect(cs, dest);
        check(connector.getSource() == cs && connector.getDestination() == dest, "connector ends");
        float[] v = {0.42f, 0.46f, 0.31f, 0.9f, 13};
        check(connector.transform(v) == v && v[3] == 0.9f && v[4] == 13, "alpha and tail");
        check(Float.isFinite(v[0]) && Float.isFinite(v[1]) && Float.isFinite(v[2]), "finite transform");
        Color converted = c.convert(dest);
        check(converted.getColorSpace() == dest && converted.alpha() == c.alpha(), "destination and alpha");
        check(Color.convert(packed, connector) == Color.convert(packed, dest), "connector overload");
      }
    }
    check(ColorSpace.getFromDataSpace(DataSpace.DATASPACE_UNKNOWN) == null, "unmapped data space");
    check(DataSpace.pack(DataSpace.STANDARD_DCI_P3, DataSpace.TRANSFER_SRGB, DataSpace.RANGE_FULL)
        == DataSpace.DATASPACE_DISPLAY_P3, "display P3 data space");
    reject(() -> DataSpace.pack(1, 0, 0));
    reject(() -> DataSpace.pack(0, 0, DataSpace.STANDARD_BT709));
    reject(() -> Color.colorSpace(63L));
  }

  private static void conversions() {
    var srgb = (Rgb) ColorSpace.get(Named.SRGB);
    var p3 = (Rgb) ColorSpace.get(Named.DISPLAY_P3);
    check(p3.isWideGamut() && p3.getDataSpace() == DataSpace.DATASPACE_DISPLAY_P3, "P3");
    float[] red = ColorSpace.connect(srgb, p3).transform(1, 0, 0);
    close(red[0], 0.9175f, 0.0003f);
    close(red[1], 0.2003f, 0.0003f);
    close(red[2], 0.1386f, 0.0003f);
    check(Color.toArgb(Color.convert(Color.RED, p3)) == Color.RED, "P3 round trip");
    float[] white = ColorSpace.connect(srgb, ColorSpace.get(Named.CIE_LAB)).transform(1, 1, 1);
    close(white[0], 100, 0.002f);
    close(white[1], 0, 0.002f);
    close(white[2], 0, 0.002f);
    float[] ok = ColorSpace.connect(srgb, ColorSpace.get(Named.OK_LAB)).transform(1, 0, 0);
    close(ok[0], 0.628f, 0.001f);
    close(ok[1], 0.225f, 0.001f);
    close(ok[2], 0.126f, 0.001f);
    var linear = ColorSpace.get(Named.LINEAR_EXTENDED_SRGB);
    long wide = Color.pack(-0.5f, 2.5f, 0.25f, 1.5f, linear);
    check(Color.red(wide) == -0.5f && Color.green(wide) == 2.5f && Color.alpha(wide) == 1, "extended sRGB");
    for (Named hdr : new Named[] {Named.BT2020_HLG, Named.BT2020_PQ}) {
      Rgb space = (Rgb) ColorSpace.get(hdr);
      check(space.getTransferParameters() == null && space.getEotf().applyAsDouble(1) > 1, "HDR transfer");
      close(space.fromLinear(space.toLinear(.4f, .5f, .6f))[0], .4f, 0.0001f);
    }
    var d50 = (Rgb) ColorSpace.adapt(p3, ColorSpace.ILLUMINANT_D50);
    check(d50.getId() == ColorSpace.MIN_ID && ColorSpace.match(d50.getTransform(), d50.getTransferParameters()) == p3,
        "ICC match");
    var point = ColorSpace.cctToXyz(6500);
    close(point[0], .96858f, .001f);
    close(point[1], 1, 0);
    close(point[2], 1.12105f, .001f);
    reject(() -> ColorSpace.cctToXyz(0));
    reject(() -> ColorSpace.chromaticAdaptation(ColorSpace.Adaptation.BRADFORD, new float[1], point));
    float[] primaries = p3.getPrimaries();
    Rgb custom = new Rgb("App", primaries, p3.getWhitePoint(), 2.2);
    Arrays.fill(primaries, 0);
    Arrays.fill(custom.getTransform(), 0);
    check(Arrays.equals(custom.getPrimaries(), p3.getPrimaries()) && custom.getTransform()[0] != 0, "owned arrays");
    close(custom.toLinear(.5f, .2f, .9f)[0], .21763764f, 1e-7f);
    reject(() -> Color.pack(.5f, .2f, .9f, 1f, custom));
    reject(() -> new Rgb("bad", new float[5], point, 2.2));
    reject(() -> new Rgb.TransferParameters(1, 0, 0, -1, 1));
  }

  private static void drawing() {
    Paint paint = new Paint();
    check(paint.getColorLong() == Color.pack(Color.BLACK), "default paint");
    var bitmap = Bitmap.createBitmap(2, 2, Bitmap.Config.ARGB_8888);
    var canvas = new Canvas(bitmap);
    for (Named name : Named.values()) {
      var profile = ColorSpace.get(name);
      long packed = Color.pack(0.8125f, 0.25f, 0.5f, 1, profile);
      if (!(profile instanceof Rgb)) {
        long before = paint.getColorLong();
        reject(() -> paint.setColor(packed));
        reject(() -> canvas.drawColor(packed));
        check(paint.getColorLong() == before, "unchanged on invalid color");
        continue;
      }
      paint.setColor(packed);
      Paint copy = new Paint(paint);
      check(copy.getColorLong() == packed && copy.getColor() == Color.toArgb(packed), "copy");
      canvas.drawColor(packed);
      check(bitmap.getPixel(1, 1) == copy.getColor(), "draw sRGB");
      for (int a = 0; a < 256; a++) {
        paint.setAlpha(a);
        long expected = Color.pack(Color.red(packed), Color.green(packed), Color.blue(packed),
            a * (1f / 255), profile);
        check(paint.getColorLong() == expected && paint.getAlpha() == a, "packed alpha");
        check(paint.getColor() == Color.toArgb(expected), "draw alpha");
      }
      check(copy.getColorLong() == packed, "independent copy");
    }
    paint.setColor(0x9f10cc30);
    check(paint.getColorLong() == 0x9f10cc3000000000L, "replace wide with sRGB");
    paint.reset();
    check(paint.getColorLong() == Color.pack(Color.BLACK), "reset");
  }

  public static void main(String[] args) {
    srgb();
    profiles();
    conversions();
    drawing();
  }
}
