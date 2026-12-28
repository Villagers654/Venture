package android.graphics;

import java.awt.AlphaComposite;
import java.awt.Composite;
import java.awt.CompositeContext;
import java.awt.RenderingHints;
import java.awt.image.ColorModel;
import java.awt.image.DataBufferInt;
import java.awt.image.DirectColorModel;
import java.awt.image.Raster;
import java.awt.image.SinglePixelPackedSampleModel;
import java.awt.image.WritableRaster;

/** Let Java2D handle ordinary Porter-Duff draws. Java2D also supplies the
 *  transformed source pixels and coverage when a custom blend is needed. */
record BitmapComposite(BlendMode mode, int alpha, ColorFilter filter) implements Composite {
  static Composite of(BlendMode mode, int alpha, ColorFilter filter) {
    if (mode == null) mode = BlendMode.SRC_OVER;
    if (filter == null) {
      int rule = switch (mode) {
        case CLEAR -> AlphaComposite.CLEAR;
        case SRC -> AlphaComposite.SRC;
        case DST -> AlphaComposite.DST;
        case SRC_OVER -> AlphaComposite.SRC_OVER;
        case DST_OVER -> AlphaComposite.DST_OVER;
        case SRC_IN -> AlphaComposite.SRC_IN;
        case DST_IN -> AlphaComposite.DST_IN;
        case SRC_OUT -> AlphaComposite.SRC_OUT;
        case DST_OUT -> AlphaComposite.DST_OUT;
        case SRC_ATOP -> AlphaComposite.SRC_ATOP;
        case DST_ATOP -> AlphaComposite.DST_ATOP;
        case XOR -> AlphaComposite.XOR;
        default -> 0;
      };
      if (rule != 0) return AlphaComposite.getInstance(rule, alpha / 255f);
    }
    return new BitmapComposite(mode, alpha, filter);
  }

  // Transformed images arrive as premultiplied rows. SRC_IN tints and
  // opaque SRC_ATOP tints only need coverage. Read that byte in place,
  // leaving color-sensitive filters on the normal conversion path.
  private boolean tintMask(Raster from, WritableRaster to, ColorModel model, int w, int h) {
    int tint;
    if (filter instanceof BlendModeColorFilter blend) {
      tint = blend.getColor();
      if (blend.getMode() != BlendMode.SRC_IN && !(blend.getMode() == BlendMode.SRC_ATOP && tint >>> 24 == 255))
        return false;
    } else if (filter.getClass() == PorterDuffColorFilter.class) {
      var legacy = (PorterDuffColorFilter) filter;
      tint = legacy.color;
      if (legacy.mode != PorterDuff.Mode.SRC_IN && !(legacy.mode == PorterDuff.Mode.SRC_ATOP && tint >>> 24 == 255))
        return false;
    } else return false;
    if (from.getDataBuffer() == to.getDataBuffer()
        || !(from.getSampleModel() instanceof SinglePixelPackedSampleModel s)
        || !(to.getSampleModel() instanceof SinglePixelPackedSampleModel d)
        || !(from.getDataBuffer() instanceof DataBufferInt source)
        || !(to.getDataBuffer() instanceof DataBufferInt target)) return false;
    int[] in = source.getData(), out = target.getData();
    if (in == out) return false;
    int start = source.getOffset() + s.getOffset(from.getMinX() - from.getSampleModelTranslateX(),
                                                 from.getMinY() - from.getSampleModelTranslateY());
    int dest = target.getOffset() + d.getOffset(to.getMinX() - to.getSampleModelTranslateX(),
                                                to.getMinY() - to.getSampleModelTranslateY());
    int rgb = tint & 0xffffff, tintAlpha = tint >>> 24;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        int src = in[start + x];
        int a = src >>> 24;
        if (a == 0) continue;
        // An invalid premultiplied channel can overflow during conversion.
        // Preserve Java2D's result for these samples.
        if (a != 255 && ((src & 255) > a || (src >> 8 & 255) > a || (src >> 16 & 255) > a))
          a = model.getRGB(src) >>> 24;
        // Match the separate paint and filter rounding steps.
        if (alpha != 255) a = (a * alpha + 127) / 255;
        if (tintAlpha != 255) a = (a * tintAlpha + 127) / 255;
        if (a == 0) continue;
        int color = a << 24 | rgb, under = out[dest + x];
        out[dest + x] = a == 255 || under >>> 24 == 0 ? color : PixelBlend.apply(BlendMode.SRC_OVER, color, under);
      }
      start += s.getScanlineStride();
      dest += d.getScanlineStride();
    }
    return true;
  }
  private static boolean isArgbPre(ColorModel model) {
    return model instanceof DirectColorModel m && m.isAlphaPremultiplied()
        && m.getColorSpace().isCS_sRGB() && m.getAlphaMask() == 0xff000000
        && m.getRedMask() == 0xff0000 && m.getGreenMask() == 0xff00 && m.getBlueMask() == 0xff;
  }
  private int prepare(int src) {
    if (alpha != 255)
      src = (((src >>> 24) * alpha + 127) / 255) << 24 | (src & 0xffffff);
    return filter == null ? src : filter.filter(src);
  }

  @Override public CompositeContext createContext(ColorModel source, ColorModel destination,
                                                   RenderingHints hints) {
    return new CompositeContext() {
      private int[] input, output;
      private final boolean argb = ColorModel.getRGBdefault().equals(source)
          && ColorModel.getRGBdefault().equals(destination);

      private final boolean mask = mode == BlendMode.SRC_OVER && filter != null
          && source.getClass() == DirectColorModel.class && isArgbPre(source)
          && ColorModel.getRGBdefault().equals(destination);
      private final boolean argbPre = isArgbPre(destination);

      @Override public void dispose() {}
      @Override public void compose(Raster src, Raster dst, WritableRaster out) {
        int w = Math.min(out.getWidth(), Math.min(src.getWidth(), dst.getWidth()));
        int h = Math.min(out.getHeight(), Math.min(src.getHeight(), dst.getHeight()));
        if (mask && dst == out && tintMask(src, out, source, w, h)) return;
        if (argb) {
          if (input == null || input.length < w) {
            input = new int[w];
            output = new int[w];
          }
          for (int y = 0; y < h; ++y) {
            src.getDataElements(src.getMinX(), src.getMinY() + y, w, 1, input);
            dst.getDataElements(dst.getMinX(), dst.getMinY() + y, w, 1, output);
            for (int x = 0; x < w; ++x) output[x] = PixelBlend.apply(mode, prepare(input[x]), output[x]);
            out.setDataElements(out.getMinX(), out.getMinY() + y, w, 1, output);
          }
          return;
        }
        // Premultiplied, mask and reduced precision images each own their
        // representation. Reuse the native pixel containers for the whole tile.
        Object a = null, b = null;
        for (int y = 0; y < h; ++y) {
          for (int x = 0; x < w; ++x) {
            a = src.getDataElements(src.getMinX() + x, src.getMinY() + y, a);
            b = dst.getDataElements(dst.getMinX() + x, dst.getMinY() + y, b);
            int color = prepare(source.getRGB(a));
            if (argbPre && (mode == BlendMode.COLOR_DODGE || mode == BlendMode.COLOR_BURN)) {
              int[] pixel = (int[]) b;
              pixel[0] = PixelBlend.dodgePremultiplied(mode, color, pixel[0]);
            } else {
              int pixel = destination.getRGB(b);
              int result = argbPre && mode == BlendMode.SATURATION
                  ? PixelBlend.saturate(color, pixel, ((int[]) b)[0]) : PixelBlend.apply(mode, color, pixel);
              b = destination.getDataElements(result, b);
            }
            out.setDataElements(out.getMinX() + x, out.getMinY() + y, b);
          }
        }
      }
    };
  }
}
