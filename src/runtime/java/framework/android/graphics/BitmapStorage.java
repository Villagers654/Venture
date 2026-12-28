package android.graphics;

import java.awt.Transparency;
import java.awt.color.ColorSpace;
import java.awt.image.BufferedImage;
import java.awt.image.ColorModel;
import java.awt.image.ComponentColorModel;
import java.awt.image.DataBuffer;
import java.awt.image.DataBufferInt;
import java.awt.image.DirectColorModel;
import java.awt.image.IndexColorModel;
import java.awt.image.Raster;
import java.awt.image.WritableRaster;

/** Software pixel layouts other than the host's ordinary ARGB image. */
final class BitmapStorage {
  private BitmapStorage() {}

  // Carry optional grid metadata with decoded image storage. Ordinary
  // bitmaps do not need a field for nine-patch data.
  static class Decoded extends BufferedImage {
    final NinePatch.Grid patch;
    Decoded(BufferedImage image, NinePatch.Grid patch) {
      super(image.getColorModel(), image.getRaster(), image.isAlphaPremultiplied(), null);
      this.patch = patch;
    }
  }

  static BufferedImage forDrawing(BufferedImage image) {
    return image instanceof SystemImage system ? system.drawn() : image;
  }

  // Java2D converts grayscale + alpha PNGs into an ARGB image each time
  // it scales them. Keep that view only after the first draw. Reads still
  // use the original decoder output, and a write detaches the wrapper.
  static class SystemImage extends Decoded {
    private volatile BufferedImage drawing;
    private int[] colors;

    SystemImage(BufferedImage image, NinePatch.Grid patch) {
      super(image, patch);
      if (!grayAlpha(image)) drawing = this;
    }
    static boolean grayAlpha(BufferedImage image) {
      var model = image.getColorModel();
      return image.getType() == BufferedImage.TYPE_CUSTOM && model.hasAlpha()
          && model.getClass() == ComponentColorModel.class && !model.isAlphaPremultiplied()
          && model.getColorSpace() == ColorSpace.getInstance(ColorSpace.CS_GRAY)
          && model.getTransferType() == DataBuffer.TYPE_BYTE && image.getRaster().getNumDataElements() == 2
          && model.getComponentSize(0) == 8 && model.getComponentSize(1) == 8
          && (long) image.getWidth() * image.getHeight() <= 256 * 1024;
    }
    @Override public final int getRGB(int x, int y) {
      if (drawing == this) return super.getRGB(x, y);
      // Read the two bytes directly. A single getPixel needs neither a
      // temporary color array nor conversion of the entire image.
      return sample(getRaster(), x, y);
    }
    private static int sample(Raster raster, int x, int y) {
      return raster.getSample(x, y, 1) << 24 | Gray.RGB[raster.getSample(x, y, 0)];
    }
    @Override public final int[] getRGB(int x, int y, int w, int h, int[] dst, int offset, int stride) {
      var view = drawing;
      if (view == this || dst == null || (x | y | w | h) < 0 || w > getWidth() - x || h > getHeight() - y)
        return super.getRGB(x, y, w, h, dst, offset, stride);
      // getPixels may request a bottom-up subrectangle. Reuse converted
      // rows if available, otherwise sample only the requested region.
      if (view != null) {
        int[] pixels = argb(view);
        for (int i = 0; i < h; ++i)
          System.arraycopy(pixels, (y + i) * getWidth() + x, dst, offset + i * stride, w);
      } else {
        var raster = getRaster();
        for (int i = 0; i < h; ++i, offset += stride)
          for (int j = 0; j < w; ++j) dst[offset + j] = sample(raster, x + j, y + i);
      }
      return dst;
    }
    final BufferedImage drawn() {
      var result = drawing;
      return result != null ? result : packed();
    }
    private synchronized BufferedImage packed() {
      if (drawing == null) {
        int w = getWidth(), h = getHeight();
        var view = new BufferedImage(w, h, BufferedImage.TYPE_INT_ARGB);
        int[] pixels = argb(view);
        byte[] row = new byte[2 * w];
        for (int y = 0; y < h; ++y) {
          getRaster().getDataElements(0, y, w, 1, row);
          for (int x = 0; x < w; ++x)
            pixels[y * w + x] = row[2 * x + 1] << 24 | Gray.RGB[row[2 * x] & 255];
        }
        drawing = view;
      }
      return drawing;
    }
    private static int[] argb(BufferedImage view) {
      return ((DataBufferInt) view.getRaster().getDataBuffer()).getData();
    }
    // Preserve ImageIO's gray-to-sRGB conversion, including at alpha zero.
    private static final class Gray {
      static final int[] RGB = new int[256];
      static {
        var model = new ComponentColorModel(ColorSpace.getInstance(ColorSpace.CS_GRAY),
            true, false, Transparency.TRANSLUCENT, DataBuffer.TYPE_BYTE);
        byte[] sample = {0, -1};
        for (int i = 0; i < RGB.length; ++i) {
          sample[0] = (byte) i;
          RGB[i] = model.getRGB(sample) & 0xffffff;
        }
      }
    }
    synchronized Bitmap.PixelReader reader() {
      int width = getWidth();
      if (colors == null) {
        var view = drawn();
        colors = view == this ? getRGB(0, 0, width, getHeight(), null, 0, width) : argb(view);
      }
      int[] pixels = colors;
      return (x, y) -> pixels[y * width + x];
    }
  }

  // The system image cache owns this raster. Bitmap wrappers can draw
  // from it directly and copy it on first write.
  static final class Artwork extends SystemImage {
    final String path;

    Artwork(String path, BufferedImage image, NinePatch.Grid patch) {
      super(image, patch);
      this.path = path;
    }
  }

  static BufferedImage allocate(int width, int height, Bitmap.Config config) {
    return switch (config) {
      case ALPHA_8 -> new Mask(width, height);
      case RGB_565 -> new BufferedImage(width, height, BufferedImage.TYPE_USHORT_565_RGB);
      case RGBA_F16 -> image(HalfRgba.INSTANCE, width, height);
      case RGBA_1010102 -> image(new DirectColorModel(ColorSpace.getInstance(ColorSpace.CS_sRGB),
          32, 0x3ff, 0xffc00, 0x3ff00000, 0xc0000000, true, DataBuffer.TYPE_INT), width, height);
      default -> throw new IllegalArgumentException("Unsupported software config " + config);
    };
  }

  private static BufferedImage image(ColorModel model, int w, int h) {
    return new BufferedImage(model, model.createCompatibleWritableRaster(w, h), true, null);
  }

  // Palette quantization can discard coverage on a translucent draw. When
  // this raster is the target, store the composite's alpha directly.
  private static final class Coverage extends ColorModel {
    Coverage() {
      super(8, new int[]{0, 0, 0, 8}, ColorSpace.getInstance(ColorSpace.CS_sRGB),
          true, false, Transparency.TRANSLUCENT, DataBuffer.TYPE_BYTE);
    }
    @Override public WritableRaster createCompatibleWritableRaster(int w, int h) {
      return Raster.createInterleavedRaster(DataBuffer.TYPE_BYTE, w, h, 1, null);
    }
    @Override public boolean isCompatibleRaster(Raster raster) {
      return raster.getTransferType() == DataBuffer.TYPE_BYTE && raster.getNumBands() == 1;
    }
    @Override public int getRGB(int p) { return p << 24; }
    @Override public int getAlpha(int p) { return p & 255; }
    @Override public int getRed(int p) { return 0; }
    @Override public int getGreen(int p) { return 0; }
    @Override public int getBlue(int p) { return 0; }
    @Override public Object getDataElements(int rgb, Object target) {
      byte[] pixel = target == null ? new byte[1] : (byte[]) target;
      pixel[0] = (byte) (rgb >>> 24);
      return pixel;
    }
  }

  // An alpha mask is one byte per pixel. Changing the paint only needs a new
  // 256-entry palette. Every view shares the raster and observes later writes.
  static final class Mask extends BufferedImage {
    private static IndexColorModel palette(int rgb) {
      int[] table = new int[256];
      for (int i = 1; i < table.length; ++i) table[i] = i << 24 | rgb;
      return new IndexColorModel(8, table.length, table, 0, true, 0, DataBuffer.TYPE_BYTE);
    }
    private static final Coverage COVERAGE = new Coverage();
    private int tint;
    private BufferedImage view;

    Mask(int w, int h) { super(COVERAGE, COVERAGE.createCompatibleWritableRaster(w, h), false, null); }

    synchronized BufferedImage tinted(int color) {
      int rgb = color & 0xffffff;
      if (rgb == 0) return this;
      if (view == null || tint != rgb) {
        view = new BufferedImage(palette(rgb), getRaster(), false, null);
        tint = rgb;
      }
      return view;
    }
  }

  static int pack565(int color) {
    return ((color >>> 8) & 0xf800) | ((color >>> 5) & 0x07e0) | ((color >>> 3) & 31);
  }

  static int unpack565(int word) {
    int r = word >>> 11, g = (word >>> 5) & 63, b = word & 31;
    return 0xff000000 | ((r << 3 | r >>> 2) << 16) | ((g << 2 | g >>> 4) << 8) | (b << 3 | b >>> 2);
  }

  // Keep four actual half-floats in raster order. Only the Java2D color
  // boundary projects them to 8-bit sRGB. Buffer copies preserve every bit.
  private static final class HalfRgba extends ColorModel {
    static final HalfRgba INSTANCE = new HalfRgba();

    HalfRgba() {
      super(64, new int[]{16, 16, 16, 16}, ColorSpace.getInstance(ColorSpace.CS_sRGB),
          true, true, Transparency.TRANSLUCENT, DataBuffer.TYPE_USHORT);
    }

    @Override public WritableRaster createCompatibleWritableRaster(int w, int h) {
      return Raster.createInterleavedRaster(DataBuffer.TYPE_USHORT, w, h, 4, null);
    }
    @Override public boolean isCompatibleRaster(Raster raster) {
      return raster.getTransferType() == DataBuffer.TYPE_USHORT && raster.getNumBands() == 4;
    }
    @Override public Object getDataElements(int rgb, Object target) {
      short[] pixel = target == null ? new short[4] : (short[]) target;
      float alpha = (rgb >>> 24) / 255f;
      pixel[0] = Float.floatToFloat16(((rgb >>> 16) & 255) * (alpha / 255));
      pixel[1] = Float.floatToFloat16(((rgb >>> 8) & 255) * (alpha / 255));
      pixel[2] = Float.floatToFloat16((rgb & 255) * (alpha / 255));
      pixel[3] = Float.floatToFloat16(alpha);
      return pixel;
    }

    private static int channel(float value) {
      return Math.min(255, Math.max(0, Math.round(value * 255)));
    }
    @Override public int getRGB(Object data) {
      short[] pixel = (short[]) data;
      float alpha = Float.float16ToFloat(pixel[3]);
      if (!(alpha > 0)) return 0;
      return (channel(alpha) << 24) | (channel(Float.float16ToFloat(pixel[0]) / alpha) << 16)
          | (channel(Float.float16ToFloat(pixel[1]) / alpha) << 8) | channel(Float.float16ToFloat(pixel[2]) / alpha);
    }
    @Override public int getAlpha(Object data) { return channel(Float.float16ToFloat(((short[]) data)[3])); }
    @Override public int getRed(Object data) { return (getRGB(data) >>> 16) & 255; }
    @Override public int getGreen(Object data) { return (getRGB(data) >>> 8) & 255; }
    @Override public int getBlue(Object data) { return getRGB(data) & 255; }

    // The single-int overloads cannot describe a 64-bit pixel.
    @Override public int getAlpha(int p) { throw new UnsupportedOperationException(); }
    @Override public int getRed(int p) { throw new UnsupportedOperationException(); }
    @Override public int getGreen(int p) { throw new UnsupportedOperationException(); }
    @Override public int getBlue(int p) { throw new UnsupportedOperationException(); }
  }
}
