package android.graphics;
import android.util.DisplayMetrics;
public final class Bitmap implements android.os.Parcelable {
  public static final int DENSITY_NONE = 0;
  public enum Config {
    ALPHA_8(1), RGB_565(2), ARGB_4444(4), ARGB_8888(4), RGBA_F16(8), HARDWARE(4), RGBA_1010102(4);
    private final int bytes;
    Config(int bytes) { this.bytes = bytes; }
  }
  // Width, height and density remain queryable after recycle. Only a call
  // already using the image should keep its backing pixels alive.
  private final int width, height;
  private final boolean mutable;
  private final Config config;
  private boolean hasAlpha;
  NinePatch.Grid patch() {
    return image instanceof BitmapStorage.Decoded decoded ? decoded.patch : null;
  }
  public byte[] getNinePatchChunk() {
    NinePatch.Grid grid = patch();
    return grid == null ? null : grid.bytes.clone();
  }
  private final int stride, origin, opaque;
  private volatile java.awt.image.BufferedImage image;
  public Bitmap(java.awt.image.BufferedImage i) {
    this(i, true, Config.ARGB_8888);
  }
  private Bitmap(java.awt.image.BufferedImage i, boolean mutable, Config config) {
    width = i.getWidth();
    height = i.getHeight();
    this.mutable = mutable;
    this.config = config == Config.ARGB_4444 ? Config.ARGB_8888 : config;
    hasAlpha = i.getColorModel().hasAlpha();
    // Standard straight ARGB and RGB pixels are already in Android color
    // order. Remember the layout, not the data buffer, so recycle releases it.
    var raster = i.getRaster();
    int type = i.getType();
    if (i.getClass() == java.awt.image.BufferedImage.class
        && (type == java.awt.image.BufferedImage.TYPE_INT_ARGB || type == java.awt.image.BufferedImage.TYPE_INT_RGB)
        && raster.getSampleModel() instanceof java.awt.image.SinglePixelPackedSampleModel packed
        && raster.getDataBuffer() instanceof java.awt.image.DataBufferInt) {
      stride = packed.getScanlineStride();
      origin = packed.getOffset(-raster.getSampleModelTranslateX(), -raster.getSampleModelTranslateY());
      opaque = type == java.awt.image.BufferedImage.TYPE_INT_RGB ? 0xff000000 : 0;
    } else {
      stride = origin = opaque = 0;
    }
    image = i;
  }
  public int getWidth() {
    return width;
  }
  public int getHeight() {
    return height;
  }
  public Config getConfig() { return config; }
  public int getRowBytes() { return Math.multiplyExact(width, config.bytes); }
  public int getByteCount() { return isRecycled() ? 0 : Math.multiplyExact(getRowBytes(), height); }
  public int getAllocationByteCount() { return getByteCount(); }
  public boolean hasAlpha() { return hasAlpha; }
  public void setHasAlpha(boolean alpha) {
    if (config != Config.RGB_565) hasAlpha = alpha;
  }
  public boolean isRecycled() {
    return image == null;
  }
  public boolean isMutable() {
    return mutable;
  }
  public synchronized void recycle() {
    var previous = image;
    if (previous == null) return;
    image = null;
    if (!(previous instanceof BitmapStorage.Artwork)) previous.flush();
  }
  // Take one strong reference per operation, including drawing on a Canvas.
  java.awt.image.BufferedImage source() {
    var current = image;
    if (current == null) throw new IllegalStateException("Bitmap recycled");
    return current;
  }
  // Writable pixels are also used by Canvas and its clip compositor.
  java.awt.image.BufferedImage pixels() {
    var current = source();
    return current instanceof BitmapStorage.SystemImage ? detach() : current;
  }
  private synchronized java.awt.image.BufferedImage detach() {
    var original = source();
    if (!(original instanceof BitmapStorage.SystemImage cached)) return original;
    // Preserve the decoder's color model, including palettes and alpha.
    // Only small cached images share their raster with other bitmaps.
    var raster = original instanceof BitmapStorage.Artwork ? original.copyData(null) : original.getRaster();
    var copy = new java.awt.image.BufferedImage(original.getColorModel(), raster,
        original.isAlphaPremultiplied(), null);
    image = cached.patch == null ? copy : new BitmapStorage.Decoded(copy, cached.patch);
    return image;
  }
  java.awt.image.BufferedImage drawn(Paint paint) {
    var current = source();
    if (current instanceof BitmapStorage.Mask mask && paint != null) return mask.tinted(paint.getColor());
    return BitmapStorage.forDrawing(current);
  }
  private boolean packed(java.awt.image.BufferedImage image, int x, int y) {
    return stride != 0 && (x | y) >= 0 && x < width && y < height && !image.isAlphaPremultiplied();
  }
  private int color(java.awt.image.BufferedImage image, int x, int y) {
    if (packed(image, x, y))
      return image.getRaster().getDataBuffer().getElem(origin + y * stride + x) | opaque;
    if ((x | y) >= 0 && x < width && y < height) {
      if (config == Config.RGB_565)
        return BitmapStorage.unpack565(image.getRaster().getDataBuffer().getElem(y * width + x));
      if (config == Config.ALPHA_8)
        return image.getRaster().getDataBuffer().getElem(y * width + x) << 24;
    }
    return image.getRGB(x, y);
  }
  public int getPixel(int x, int y) { return color(source(), x, y); }

  @FunctionalInterface
  interface PixelReader { int read(int x, int y); }

  // A single draw uses one image, including when the bitmap is recycled
  // between tiles. Only the sampler captures the storage, never the shader.
  PixelReader reader() {
    var current = source();
    if (current instanceof BitmapStorage.SystemImage system) return system.reader();
    if (packed(current, 0, 0)) {
      var buffer = current.getRaster().getDataBuffer();
      return (x, y) -> buffer.getElem(origin + y * stride + x) | opaque;
    }
    return (x, y) -> color(current, x, y);
  }

  private void putColor(java.awt.image.BufferedImage image, int x, int y, int color) {
    if (packed(image, x, y))
      image.getRaster().getDataBuffer().setElem(origin + y * stride + x, color & ~opaque);
    else if (config == Config.ALPHA_8)
      image.getRaster().setSample(x, y, 0, color >>> 24);
    else if (config == Config.RGB_565 && (x | y) >= 0 && x < width && y < height)
      image.getRaster().getDataBuffer().setElem(y * width + x, BitmapStorage.pack565(color));
    else
      image.setRGB(x, y, color);
  }
  public void setPixel(int x, int y, int color) {
    var image = pixels();
    if (!mutable) throw new IllegalStateException("Bitmap immutable");
    putColor(image, x, y, color);
  }
  private void checkBlock(int[] colors, int offset, int step, int x, int y, int w, int h) {
    if ((x | y | w | h) < 0 || w > width - x || h > height - y || Math.abs((long) step) < w)
      throw new IllegalArgumentException("Invalid bitmap region or stride");
    long last = offset + (h - 1L) * step;
    if (offset < 0 || offset > colors.length - w || last < 0 || last > colors.length - w)
      throw new ArrayIndexOutOfBoundsException("Bitmap colors exceed array");
  }
  public void getPixels(int[] dst, int offset, int step, int x, int y, int w, int h) {
    var image = source();
    if (w == 0 || h == 0) return;
    checkBlock(dst, offset, step, x, y, w, h);
    getColors(image, dst, offset, step, x, y, w, h);
  }
  private void getColors(java.awt.image.BufferedImage image, int[] dst, int offset, int step,
                         int x, int y, int w, int h) {
    if (config != Config.RGB_565) {
      image.getRGB(x, y, w, h, dst, offset, step);
      return;
    }
    short[] row = new short[w];
    for (int i = 0; i < h; ++i) {
      image.getRaster().getDataElements(x, y + i, w, 1, row);
      for (int j = 0; j < w; ++j) dst[offset + i * step + j] = BitmapStorage.unpack565(row[j] & 0xffff);
    }
  }
  public void setPixels(int[] src, int offset, int step, int x, int y, int w, int h) {
    var image = pixels();
    if (!mutable) throw new IllegalStateException("Bitmap immutable");
    if (w == 0 || h == 0) return;
    checkBlock(src, offset, step, x, y, w, h);
    setColors(image, src, offset, step, x, y, w, h);
  }
  private void setColors(java.awt.image.BufferedImage image, int[] src, int offset, int step,
                         int x, int y, int w, int h) {
    if (config == Config.ALPHA_8) {
      byte[] row = new byte[w];
      for (int i = 0; i < h; ++i) {
        for (int j = 0; j < w; ++j) row[j] = (byte) (src[offset + i * step + j] >>> 24);
        image.getRaster().setDataElements(x, y + i, w, 1, row);
      }
    } else if (config == Config.RGB_565) {
      short[] row = new short[w];
      for (int i = 0; i < h; ++i) {
        for (int j = 0; j < w; ++j) row[j] = (short) BitmapStorage.pack565(src[offset + i * step + j]);
        image.getRaster().setDataElements(x, y + i, w, 1, row);
      }
    } else image.setRGB(x, y, w, h, src, offset, step);
  }
  // Only ordinary, privately writable BufferedImages get a nonzero stride
  // in the constructor. Check it before exposing storage to a fast fill.
  private java.awt.image.DataBufferInt packedPixels(boolean requireAlpha) {
    var current = source();
    if (stride == 0 || (requireAlpha && opaque != 0) || current.isAlphaPremultiplied()) return null;
    return (java.awt.image.DataBufferInt) current.getRaster().getDataBuffer();
  }
  boolean shade(ShaderPaint paint, int x, int y, int w, int h) {
    var buffer = packedPixels(true);
    if (buffer == null) return false;
    paint.fill(buffer.getData(), buffer.getOffset() + origin + y * stride + x, stride, x, y, w, h);
    return true;
  }

  // Java2D's straight ARGB compositor rounds each premultiplied layer
  // independently and uses a 24-bit reciprocal to restore straight RGB.
  private static final class AlphaScale {
    static final int[] inverse = new int[256];
    static {
      for (int a = 1; a < 256; ++a) inverse[a] = (int) (((255L << 24) + a / 2) / a);
    }
  }
  private static int scaledRgb(int color, int alpha) {
    // Each lane holds one product and enough room for a rounded / 255.
    long rgb = (color & 0x00ff00ffL) | (long) (color & 0xff00) << 24;
    long product = rgb * alpha + 0x008000800080L;
    long result = (product + (product >>> 8 & 0x00ff00ff00ffL)) >>> 8;
    return ((int) result & 0xff00ff) | ((int) (result >>> 24) & 0xff00);
  }
  private static int restoreRgb(int rgb, int alpha) {
    // All three products fit in an unsigned 32-bit word.
    int scale = AlphaScale.inverse[alpha];
    int r = ((rgb >> 16) * scale + 0x800000) >>> 24;
    int g = ((rgb >> 8 & 255) * scale + 0x800000) >>> 24;
    int b = ((rgb & 255) * scale + 0x800000) >>> 24;
    return alpha << 24 | r << 16 | g << 8 | b;
  }
  // Antialiased stroke coverage over straight ARGB. The caller has checked
  // that the entire source fits, so the inner loop needs no clip tests.
  boolean overlay(int x, int y, int[] coverage, int length, int color) {
    var image = pixels();
    if (stride == 0 || opaque != 0 || image.isAlphaPremultiplied()
        || !(image.getRaster().getDataBuffer() instanceof java.awt.image.DataBufferInt buffer)) return false;
    int[] target = buffer.getData();
    int start = buffer.getOffset() + origin + y * stride + x;
    for (int i = 0; i < length; ++i) {
      int pixel = coverage[i];
      int j = start + ((pixel >> 12) & 4095) * stride + (pixel & 4095);
      int a = pixel >>> 24;
      if (a == 255) {
        target[j] = color;
      } else {
        int dst = target[j];
        // For an identical opaque destination the two rounded channel
        // products sum to the original channel for every coverage value.
        if (dst == color) continue;
        int rgb = scaledRgb(color, a);
        if (dst >>> 24 == 255) target[j] = 0xff000000 | rgb + scaledRgb(dst, 255 - a);
        else {
          int n = (dst >>> 24) * (255 - a) + 128;
          int remaining = (n + (n >> 8)) >> 8;
          target[j] = restoreRgb(rgb + scaledRgb(dst, remaining), a + remaining);
        }
      }
    }
    return true;
  }
  boolean overlay(int left, int top, int right, int bottom, int color) {
    var buffer = packedPixels(true);
    if (buffer == null) return false;
    int alpha = color >>> 24;
    if (alpha == 0) return true;
    int[] pixels = buffer.getData();
    int row = buffer.getOffset() + origin + top * stride + left;
    int count = right - left, source = scaledRgb(color, alpha), inverse = 255 - alpha;
    // On larger mixed-alpha fills the native compositor recovers its setup
    // cost. Check the destination before writing any pixels.
    if ((long) count * (bottom - top) > 1536) {
      for (int y = top, start = row; y < bottom; ++y, start += stride) {
        if (pixels[start] >>> 24 != 255) return false;
        int mask = -1;
        for (int i = start, end = start + count; i < end; ++i) mask &= pixels[i];
        if (mask >>> 24 != 255) return false;
      }
    }
    for (int y = top; y < bottom; ++y, row += stride) {
      for (int i = row, end = row + count; i < end; ++i) {
        int dst = pixels[i];
        if (dst >>> 24 == 255) {
          pixels[i] = 0xff000000 | source + scaledRgb(dst, inverse);
        } else {
          int n = (dst >>> 24) * inverse + 128;
          int remaining = (n + (n >> 8)) >> 8;
          pixels[i] = restoreRgb(source + scaledRgb(dst, remaining), alpha + remaining);
        }
      }
    }
    return true;
  }

  // Clipped replacement of straight ARGB rows, including cropped host images.
  boolean replace(int left, int top, int right, int bottom, int color, int[] spans) {
    var buffer = packedPixels(false);
    if (buffer == null) return false;
    int[] pixels = buffer.getData();
    int start = buffer.getOffset() + origin;
    color &= ~opaque;
    if (spans == null) {
      fill(pixels, start, left, top, right, bottom, color);
    } else {
      for (int i = 0; i < spans.length; i += 4)
        fill(pixels, start, Math.max(left, spans[i]), Math.max(top, spans[i + 1]),
            Math.min(right, spans[i + 2]), Math.min(bottom, spans[i + 3]), color);
    }
    return true;
  }
  private void fill(int[] pixels, int start, int left, int top, int right, int bottom, int color) {
    if (left >= right || top >= bottom) return;
    int row = start + top * stride + left, n = right - left;
    if (n == stride) {
      java.util.Arrays.fill(pixels, row, row + n * (bottom - top), color);
    } else {
      for (int y = top; y < bottom; ++y, row += stride)
        java.util.Arrays.fill(pixels, row, row + n, color);
    }
  }
  public void eraseColor(int color) {
    var image = pixels();
    if (!mutable) throw new IllegalStateException("Bitmap immutable");
    if (replace(0, 0, width, height, color, null)) return;
    int[] row = new int[width];
    java.util.Arrays.fill(row, color);
    setColors(image, row, 0, 0, 0, 0, width, height);
  }
  public static Bitmap createBitmap(int[] colors, int width, int height, Config config) {
    return createBitmap(colors, 0, width, width, height, config);
  }
  public static Bitmap createBitmap(
      int[] colors, int offset, int stride, int width, int height, Config config) {
    // AOSP graphics/java/android/graphics/Bitmap.java: color-array factories
    // copy into an immutable bitmap and allow a negative source row stride.
    if (width <= 0 || height <= 0 || Math.abs((long) stride) < width)
      throw new IllegalArgumentException("Invalid bitmap dimensions or stride");
    java.util.Objects.requireNonNull(colors);
    long lastRow = (long) offset + (long) (height - 1) * stride;
    if (offset < 0 || (long) offset + width > colors.length || lastRow < 0
        || lastRow + width > colors.length)
      throw new ArrayIndexOutOfBoundsException("Bitmap colors exceed array");
    var image = newImage(width, height, config);
    var bitmap = new Bitmap(image, false, config);
    bitmap.setColors(image, colors, offset, stride, 0, 0, width, height);
    return bitmap;
  }
  public static Bitmap createBitmap(int width, int height, Config config) {
    return new Bitmap(newImage(width, height, config), true, config);
  }
  private static Bitmap withMetrics(DisplayMetrics metrics, Bitmap bitmap) {
    if (metrics != null) bitmap.setDensity(metrics.densityDpi);
    return bitmap;
  }
  public static Bitmap createBitmap(DisplayMetrics metrics, int[] colors, int width, int height, Config config) {
    return withMetrics(metrics, createBitmap(colors, width, height, config));
  }
  public static Bitmap createBitmap(DisplayMetrics metrics, int[] colors, int offset, int stride,
                                    int width, int height, Config config) {
    return withMetrics(metrics, createBitmap(colors, offset, stride, width, height, config));
  }
  public static Bitmap createBitmap(DisplayMetrics metrics, int width, int height, Config config) {
    return withMetrics(metrics, createBitmap(width, height, config));
  }
  public static Bitmap createBitmap(int width, int height, Config config, boolean hasAlpha) {
    return createBitmap(null, width, height, config, hasAlpha);
  }
  public static Bitmap createBitmap(DisplayMetrics metrics, int width, int height, Config config, boolean hasAlpha) {
    Bitmap bitmap = createBitmap(metrics, width, height, config);
    if (!hasAlpha && config != Config.ALPHA_8) {
      bitmap.setHasAlpha(false);
      if (config != Config.RGB_565) bitmap.eraseColor(0xff000000);
    }
    return bitmap;
  }
  private static java.awt.image.BufferedImage newImage(int width, int height, Config config) {
    if (width <= 0 || height <= 0 || (long) width * height > Integer.MAX_VALUE / config.bytes)
      throw new IllegalArgumentException("Invalid bitmap dimensions");
    if (config != Config.ARGB_8888 && config != Config.ARGB_4444)
      return BitmapStorage.allocate(width, height, config);
    return new java.awt.image.BufferedImage(width, height, java.awt.image.BufferedImage.TYPE_INT_ARGB);
  }
  public enum CompressFormat { JPEG, PNG, WEBP, WEBP_LOSSY, WEBP_LOSSLESS }
  // Host image writers: PNG and JPEG (quality applied). Java has no WebP writer,
  // so WebP requests write PNG rather than nothing.
  public boolean compress(CompressFormat format, int quality, java.io.OutputStream stream) {
    var image = source();
    if (quality < 0 || quality > 100) throw new IllegalArgumentException("quality must be 0..100");
    java.util.Objects.requireNonNull(stream);
    if (config == Config.ALPHA_8) return false;
    try {
      if (format != CompressFormat.JPEG) return javax.imageio.ImageIO.write(image, "png", stream);
      // JPEG has no alpha: Android composites onto black.
      var rgb = new java.awt.image.BufferedImage(getWidth(), getHeight(), java.awt.image.BufferedImage.TYPE_INT_RGB);
      var g = rgb.createGraphics();
      try { g.drawImage(image, 0, 0, null); } finally { g.dispose(); }
      var writer = javax.imageio.ImageIO.getImageWritersByFormatName("jpeg").next();
      var params = writer.getDefaultWriteParam();
      params.setCompressionMode(javax.imageio.ImageWriteParam.MODE_EXPLICIT);
      params.setCompressionQuality(quality / 100f);
      try (var out = javax.imageio.ImageIO.createImageOutputStream(stream)) {
        writer.setOutput(out);
        writer.write(null, new javax.imageio.IIOImage(rgb, null, null), params);
      } finally {
        writer.dispose();
      }
      return true;
    } catch (java.io.IOException e) {
      return false;
    }
  }
  // Newly created bitmaps and their canvases share the display's native
  // density. A resource decode can supply a different source density.
  private int density = DisplayMetrics.DENSITY_DEVICE_STABLE;
  public void setDensity(int density) { this.density = density; }
  public int getDensity() { return density; }
  public int getScaledWidth(Canvas canvas) { return getScaledWidth(canvas.getDensity()); }
  public int getScaledHeight(Canvas canvas) { return getScaledHeight(canvas.getDensity()); }
  public int getScaledWidth(DisplayMetrics metrics) { return getScaledWidth(metrics.densityDpi); }
  public int getScaledHeight(DisplayMetrics metrics) { return getScaledHeight(metrics.densityDpi); }
  public int getScaledWidth(int targetDensity) { return scaleFromDensity(width, density, targetDensity); }
  public int getScaledHeight(int targetDensity) { return scaleFromDensity(height, density, targetDensity); }
  static int scaleFromDensity(int size, int source, int target) {
    if (source == target || source <= 0 || target <= 0) return size;
    return (int) Math.min(Integer.MAX_VALUE, ((long) size * target + source / 2) / source);
  }
  public Bitmap copy(Config target, boolean writable) {
    return region(0, 0, width, height, target, writable);
  }
  private Bitmap region(int x, int y, int w, int h, Config target, boolean writable) {
    var source = source();
    var result = new Bitmap(newImage(w, h, target), writable, target);
    result.density = density;
    result.setHasAlpha(hasAlpha);
    if (config == result.config && (config != Config.ARGB_8888
        || source.getType() == java.awt.image.BufferedImage.TYPE_INT_ARGB && !source.isAlphaPremultiplied())) {
      // A crop of a half-float image must preserve the original components.
      result.image.getRaster().setRect(source.getRaster().createChild(x, y, w, h, 0, 0, null));
    } else {
      int[] row = new int[w];
      for (int i = 0; i < h; ++i) {
        getColors(source, row, 0, w, x, y + i, w, 1);
        if (target == Config.RGB_565) {
          // Copying to an opaque bitmap composites the source over black.
          for (int j = 0; j < w; ++j) row[j] = rgba(row[j]) >>> 8;
        }
        result.setColors(result.image, row, 0, w, 0, i, w, 1);
      }
    }
    return result;
  }

  public Bitmap extractAlpha() { return extractAlpha(null, null); }
  public Bitmap extractAlpha(Paint paint, int[] offset) {
    if (offset != null && offset.length >= 2) offset[0] = offset[1] = 0;
    var mask = copy(Config.ALPHA_8, true);
    mask.hasAlpha = true;
    return mask;
  }

  public boolean sameAs(Bitmap other) {
    var a = source();
    if (this == other) return true;
    if (other == null || width != other.width || height != other.height || config != other.config) return false;
    var b = other.source();
    if (config == Config.ARGB_8888) {
      int[] left = new int[width], right = new int[width];
      for (int y = 0; y < height; ++y) {
        a.getRGB(0, y, width, 1, left, 0, width);
        b.getRGB(0, y, width, 1, right, 0, width);
        for (int x = 0; x < width; ++x) if (rgba(left[x]) != rgba(right[x])) return false;
      }
    } else {
      Object left = null, right = null;
      for (int y = 0; y < height; ++y) {
        left = a.getRaster().getDataElements(0, y, width, 1, left);
        right = b.getRaster().getDataElements(0, y, width, 1, right);
        if (!java.util.Objects.deepEquals(left, right)) return false;
      }
    }
    return true;
  }

  public static Bitmap createBitmap(Bitmap src) {
    return createBitmap(src, 0, 0, src.width, src.height);
  }
  public static Bitmap createBitmap(Bitmap src, int x, int y, int w, int h) {
    return createBitmap(src, x, y, w, h, null, false);
  }
  public static Bitmap createBitmap(Bitmap src, int x, int y, int w, int h, Matrix matrix, boolean filter) {
    if (src.isRecycled() || x < 0 || y < 0 || w <= 0 || h <= 0 || w > src.width - x || h > src.height - y)
      throw new IllegalArgumentException("Invalid bitmap region");
    if (matrix == null || matrix.isIdentity()) {
      if (!src.isMutable() && w == src.width && h == src.height) return src;
      return src.region(x, y, w, h, src.config, true);
    }
    var bounds = new RectF(0, 0, w, h);
    matrix.mapRect(bounds);
    Config target = src.config;
    if (!matrix.rectStaysRect() && target != Config.RGBA_F16) target = Config.ARGB_8888;
    var result = createBitmap(Math.round(bounds.width()), Math.round(bounds.height()), target);
    result.density = src.density;
    // A small crop should not convert the entire source.
    var image = src.source();
    if (w == src.width && h == src.height) image = BitmapStorage.forDrawing(image);
    var source = image.getSubimage(x, y, w, h);
    var g = result.image.createGraphics();
    try {
      g.setRenderingHint(java.awt.RenderingHints.KEY_INTERPOLATION, filter
          ? java.awt.RenderingHints.VALUE_INTERPOLATION_BILINEAR : java.awt.RenderingHints.VALUE_INTERPOLATION_NEAREST_NEIGHBOR);
      g.translate(-bounds.left, -bounds.top);
      g.drawImage(source, matrix.transform(), null);
    } finally { g.dispose(); }
    return result;
  }

  public static Bitmap createScaledBitmap(Bitmap src, int width, int height, boolean filter) {
    if (width <= 0 || height <= 0) throw new IllegalArgumentException("width and height must be > 0");
    var original = src.image;
    if (original == null) throw new IllegalArgumentException("Cannot scale a recycled bitmap");
    var scaled = newImage(width, height, src.config);
    var g = scaled.createGraphics();
    try {
      g.setRenderingHint(java.awt.RenderingHints.KEY_INTERPOLATION, filter
          ? java.awt.RenderingHints.VALUE_INTERPOLATION_BILINEAR : java.awt.RenderingHints.VALUE_INTERPOLATION_NEAREST_NEIGHBOR);
      g.drawImage(BitmapStorage.forDrawing(original), 0, 0, width, height, null);
    } finally {
      g.dispose();
    }
    var result = new Bitmap(scaled, true, src.config);
    result.setHasAlpha(src.hasAlpha);
    result.density = src.density;
    return result;
  }
  // ARGB_8888 pixels in Android's memory order: R, G, B, A bytes, premultiplied.
  private static int rgba(int argb) {
    int a = argb >>> 24;
    // Red and blue fit in separate 16-bit products. For 0..255*255,
    // floor(x / 255) == (x + 1 + (x >>> 8)) >>> 8, including 255*255.
    int rb = (argb & 0xff00ff) * a;
    int g = ((argb >>> 8) & 255) * a;
    rb += 0x10001 + ((rb >>> 8) & 0xff00ff);
    g += 1 + (g >>> 8);
    return (rb & 0xff00ff00) | ((g & 0xff00) << 8) | a;
  }
  private static final class Straight {
    // Byte LUT is only needed for mixed-alpha imports. Retain the previous
    // rounding rule, including color values stored under zero alpha.
    static final byte[] channel = new byte[256 * 256];
    static {
      for (int a = 0; a < 256; ++a)
        for (int c = 0; c < 256; ++c)
          channel[a * 256 + c] = (byte) (a == 0 ? c : Math.min(255, (c * 255 + a / 2) / a));
    }
  }

  // A full row of opaque pixels needs only channel shifts. Check the
  // first pixel before scanning so translucent rows usually skip the pass.
  private static boolean opaqueRow(int[] row, int mask) {
    if ((row[0] & mask) != mask) return false;
    int common = -1;
    for (int pixel : row) common &= pixel;
    return (common & mask) == mask;
  }

  public void copyPixelsFromBuffer(java.nio.Buffer src) {
    var image = pixels();
    if (!mutable) throw new IllegalStateException("Bitmap is immutable");
    BitmapBuffers.copy(this, image, src, false);
  }
  void readRgba(java.awt.image.BufferedImage image, java.nio.ByteBuffer bytes, int top, int count) {
    int w = getWidth();
    // A slice is big endian regardless of the caller's byte order. Read a
    // whole row of RGBA words without changing the original buffer's order.
    var input = bytes.slice().asIntBuffer();
    boolean direct = packed(image, 0, 0);
    int[] row = new int[w];
    for (int y = top; y < top + count; ++y) {
      input.get(row);
      if (opaqueRow(row, 255)) {
        int alpha = 0xff000000 & ~opaque;
        for (int x = 0; x < w; ++x) row[x] = (row[x] >>> 8) | alpha;
      } else {
        byte[] channel = Straight.channel;
        for (int x = 0; x < w; ++x) {
          int p = row[x], a = p & 255, offset = a << 8;
          int r = channel[offset | (p >>> 24)] & 255;
          int g = channel[offset | ((p >>> 16) & 255)] & 255;
          int b = channel[offset | ((p >>> 8) & 255)] & 255;
          row[x] = ((a << 24) | (r << 16) | (g << 8) | b) & ~opaque;
        }
      }
      if (direct) image.getRaster().setDataElements(0, y, w, 1, row);
      else image.setRGB(0, y, w, 1, row, 0, w);
    }
  }
  public void copyPixelsToBuffer(java.nio.Buffer dst) {
    BitmapBuffers.copy(this, source(), dst, true);
  }
  void writeRgba(java.awt.image.BufferedImage image, java.nio.ByteBuffer bytes, int top, int count) {
    int w = getWidth();
    var output = bytes.slice().asIntBuffer();
    boolean direct = packed(image, 0, 0);
    int[] row = new int[w];
    for (int y = top; y < top + count; ++y) {
      if (direct) image.getRaster().getDataElements(0, y, w, 1, row);
      else image.getRGB(0, y, w, 1, row, 0, w);
      // RGB rasters have no alpha bits to check.
      if (opaqueRow(row, 0xff000000 & ~opaque)) {
        for (int x = 0; x < w; ++x) row[x] = (row[x] << 8) | 255;
      } else {
        for (int x = 0; x < w; ++x) row[x] = rgba(row[x]);
      }
      output.put(row);
    }
  }
  // Preserve the existing parcel layout for ARGB. Other configs carry a tag
  // above the mutability bit and store their original, potentially wider bytes.
  public int describeContents() { return 0; }
  public void writeToParcel(android.os.Parcel out, int flags) {
    var image = source();
    int tag = switch (config) {
      case ALPHA_8 -> 1;
      case RGB_565 -> 2;
      case RGBA_F16 -> 3;
      case RGBA_1010102 -> 4;
      default -> 0;
    };
    var bytes = java.nio.ByteBuffer.allocate(Math.multiplyExact(getRowBytes(), height));
    if (tag == 0) bytes.asIntBuffer().put(image.getRGB(0, 0, width, height, null, 0, width));
    else BitmapBuffers.copy(this, image, bytes, true);
    out.writeInt(width);
    out.writeInt(height);
    out.writeInt((tag << 1) | (mutable ? 1 : 0));
    out.writeInt(density);
    out.writeByteArray(bytes.array());
  }
  public static final android.os.Parcelable.Creator<Bitmap> CREATOR = new android.os.Parcelable.Creator<>() {
    public Bitmap createFromParcel(android.os.Parcel in) {
      int w = in.readInt(), h = in.readInt(), flags = in.readInt(), density = in.readInt();
      Config config = switch (flags >>> 1) {
        case 0 -> Config.ARGB_8888;
        case 1 -> Config.ALPHA_8;
        case 2 -> Config.RGB_565;
        case 3 -> Config.RGBA_F16;
        case 4 -> Config.RGBA_1010102;
        default -> throw new IllegalArgumentException("Unknown bitmap config");
      };
      var bytes = java.nio.ByteBuffer.wrap(in.createByteArray());
      if (w <= 0 || h <= 0 || (long) w * h != bytes.remaining() / config.bytes || bytes.remaining() % config.bytes != 0)
        throw new IllegalArgumentException("Invalid bitmap byte count");
      var bitmap = new Bitmap(newImage(w, h, config), (flags & 1) != 0, config);
      if (config == Config.ARGB_8888) {
        int[] pixels = new int[w * h];
        bytes.asIntBuffer().get(pixels);
        bitmap.image.setRGB(0, 0, w, h, pixels, 0, w);
      } else BitmapBuffers.copy(bitmap, bitmap.image, bytes, false);
      bitmap.density = density;
      return bitmap;
    }
    public Bitmap[] newArray(int size) { return new Bitmap[size]; }
  };
}
