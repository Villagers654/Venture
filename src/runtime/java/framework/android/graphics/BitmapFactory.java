package android.graphics;
public final class BitmapFactory {
  public static class Options {
    public boolean inJustDecodeBounds, inScaled = true, inMutable, inPremultiplied = true, inDither,
        inPreferQualityOverSpeed, inPurgeable, inInputShareable, mCancel;
    public int outWidth = -1, outHeight = -1, inSampleSize = 1, inDensity, inTargetDensity, inScreenDensity;
    public Bitmap inBitmap;
    public Bitmap.Config inPreferredConfig = Bitmap.Config.ARGB_8888, outConfig;
    public String outMimeType;
    public byte[] inTempStorage;
    public void requestCancelDecode() { mCancel = true; }
  }
  public static Bitmap decodeByteArray(byte[] data, int offset, int length) {
    return decodeByteArray(data, offset, length, null);
  }
  public static Bitmap decodeByteArray(byte[] data, int offset, int length, Options options) {
    if ((offset | length) < 0 || offset > data.length - length) throw new ArrayIndexOutOfBoundsException();
    try {
      return decode(new Bytes(data, offset, length), null, options, null);
    } catch (java.io.IOException e) {
      android.util.Log.w("BitmapFactory", e);
      return null;
    }
  }
  public static Bitmap decodeStream(java.io.InputStream in) {
    return decodeStream(in, null, null);
  }
  public static Bitmap decodeStream(java.io.InputStream in, Rect padding, Options options) {
    try {
      return decode(javax.imageio.ImageIO.createImageInputStream(in), padding, options, null);
    } catch (java.io.IOException e) {
      android.util.Log.w("BitmapFactory", e);
      return null;
    }
  }

  // ImageIO probes the header several times. An existing array already
  // supports seeking without a second memory cache or a temporary file.
  private static final class Bytes extends javax.imageio.stream.ImageInputStreamImpl {
    private final byte[] data;
    private final int offset, length;
    Bytes(byte[] data, int offset, int length) {
      this.data = data;
      this.offset = offset;
      this.length = length;
    }
    @Override public long length() { return length; }
    @Override public int read() throws java.io.IOException {
      checkClosed();
      bitOffset = 0;
      return streamPos >= length ? -1 : data[offset + (int) streamPos++] & 255;
    }
    @Override public int read(byte[] buffer, int start, int count) throws java.io.IOException {
      checkClosed();
      java.util.Objects.checkFromIndexSize(start, count, buffer.length);
      bitOffset = 0;
      if (count == 0) return 0;
      if (streamPos >= length) return -1;
      count = Math.min(count, length - (int) streamPos);
      System.arraycopy(data, offset + (int) streamPos, buffer, start, count);
      streamPos += count;
      return count;
    }
  }

  // Dispose the reader and its ImageIO wrapper, leaving the caller's stream open.
  private static Bitmap decode(javax.imageio.stream.ImageInputStream input, Rect padding,
                               Options options, String path) throws java.io.IOException {
    try (input) {
      boolean bounds = options != null && options.inJustDecodeBounds;
      if (bounds) options.outWidth = options.outHeight = -1;
      if (input == null) return null;
      var readers = javax.imageio.ImageIO.getImageReaders(input);
      if (!readers.hasNext()) return null;
      var reader = readers.next();
      java.awt.image.BufferedImage image;
      NinePatch.Grid patch;
      try {
        patch = bounds ? null : NinePatch.read(input);
        reader.setInput(input, true, true);
        if (bounds) {
          int width = reader.getWidth(0);
          int height = reader.getHeight(0);
          options.outWidth = width;
          options.outHeight = height;
          return null;
        }
        image = reader.read(0);
      } finally {
        reader.dispose();
      }
      if (image == null) return null;
      if (patch != null) image = patchColors(image);
      return finish(image, patch, padding, options, path);
    }
  }

  private static Bitmap finish(java.awt.image.BufferedImage image, NinePatch.Grid patch, Rect padding,
                               Options options, String path) {
    int dpi = 0;
    if (options != null) {
      options.outWidth = image.getWidth();
      options.outHeight = image.getHeight();
      int sample = Math.max(1, options.inSampleSize);
      int w = Math.max(1, image.getWidth() / sample);
      int h = Math.max(1, image.getHeight() / sample);
      // Density scaling follows sampling. Nine-patches must keep their
      // fixed borders at the target density even when inScaled is false.
      dpi = options.inDensity;
      boolean scale = (options.inScaled || patch != null) && dpi > 0 && options.inTargetDensity > 0
          && dpi != options.inTargetDensity && dpi != options.inScreenDensity;
      if (scale) {
        w = Math.max(1, Bitmap.scaleFromDensity(w, dpi, options.inTargetDensity));
        h = Math.max(1, Bitmap.scaleFromDensity(h, dpi, options.inTargetDensity));
        dpi = options.inTargetDensity;
      }
      if (patch != null || scale) {
        options.outWidth = w;
        options.outHeight = h;
      }
      if (w != image.getWidth() || h != image.getHeight()) {
        image = BitmapStorage.forDrawing(image);
        var scaled = new java.awt.image.BufferedImage(w, h, java.awt.image.BufferedImage.TYPE_INT_ARGB);
        var g = scaled.createGraphics();
        try {
          if (scale && patch == null)
            g.setRenderingHint(java.awt.RenderingHints.KEY_INTERPOLATION,
                java.awt.RenderingHints.VALUE_INTERPOLATION_BILINEAR);
          g.drawImage(image, 0, 0, w, h, null);
        } finally {
          g.dispose();
        }
        image = scaled;
        if (patch != null) patch = new NinePatch.Grid(patch, scaled);
      }
    }
    if (path != null) {
      var data = image.getRaster().getDataBuffer();
      long bits = (long) data.getSize() * data.getNumBanks() * java.awt.image.DataBuffer.getDataTypeSize(data.getDataType());
      if (bits <= 65536 * 8 && (long) image.getWidth() * image.getHeight() <= 16384)
        image = new BitmapStorage.Artwork(path, image, patch);
      else if (BitmapStorage.SystemImage.grayAlpha(image))
        image = new BitmapStorage.SystemImage(image, patch);
    }
    if (patch != null && !(image instanceof BitmapStorage.Decoded))
      image = new BitmapStorage.Decoded(image, patch);
    var result = new Bitmap(image);
    if (dpi > 0) result.setDensity(dpi);
    if (patch != null && padding != null) {
      Insets p = patch.padding;
      padding.set(p.left, p.top, p.right, p.bottom);
    }
    return result;
  }
  // aapt often stores neutral artwork as gray or gray + alpha. ImageIO
  // interprets these samples as linear light on getRGB(), but Android's
  // UI colors use the original channel value for each of R, G and B.
  private static java.awt.image.BufferedImage patchColors(java.awt.image.BufferedImage image) {
    var raster = image.getRaster();
    int bands = raster.getNumBands();
    if (bands > 2 || image.getColorModel().getColorSpace().getType() != java.awt.color.ColorSpace.TYPE_GRAY
        || raster.getSampleModel().getSampleSize(0) != 8) return image;
    int w = image.getWidth(), h = image.getHeight();
    var copy = new java.awt.image.BufferedImage(w, h, java.awt.image.BufferedImage.TYPE_INT_ARGB);
    int[] pixels = ((java.awt.image.DataBufferInt) copy.getRaster().getDataBuffer()).getData();
    int[] row = new int[bands * w];
    for (int y = 0; y < h; ++y) {
      raster.getPixels(0, y, w, 1, row);
      for (int x = 0; x < w; ++x) {
        int i = x * bands;
        int alpha = bands == 2 ? row[i + 1] : 255;
        pixels[y * w + x] = alpha << 24 | row[i] * 0x010101;
      }
    }
    return copy;
  }

  // SystemAssets is the fixed resource archive shipped with the runtime.
  // Cache only its small decoded images. A selected path distinguishes
  // resolutions and day/night variants, including references from an app.
  private static final class Images {
    static final int SLOTS = 32;
    static final java.util.concurrent.atomic.AtomicReferenceArray<BitmapStorage.Artwork> cache =
        new java.util.concurrent.atomic.AtomicReferenceArray<>(SLOTS);
  }
  public static Bitmap ventureSystemImage(String path) throws java.io.IOException {
    int hash = path.hashCode();
    int index = (hash ^ (hash >>> 16)) & (Images.SLOTS - 1);
    var saved = Images.cache.get(index);
    if (saved != null && saved.path.equals(path)) return new Bitmap(saved);
    byte[] bytes = com.venture.runtime.SystemAssets.read(path);
    Bitmap bitmap = decode(new Bytes(bytes, 0, bytes.length), null, null, path);
    if (bitmap != null && bitmap.source() instanceof BitmapStorage.Artwork artwork) Images.cache.set(index, artwork);
    return bitmap;
  }
  private record Scaled(int source, int target, BitmapStorage.Artwork image) {}
  // Keep resized system artwork separate from the raw pixel cache. A path
  // can be selected for several display densities during configuration changes.
  private static final class ScaledImages {
    static final int SLOTS = 16;
    static final java.util.concurrent.atomic.AtomicInteger next = new java.util.concurrent.atomic.AtomicInteger();
    static final java.util.concurrent.atomic.AtomicReferenceArray<Scaled> cache =
        new java.util.concurrent.atomic.AtomicReferenceArray<>(SLOTS);
  }
  private static Bitmap systemBitmap(String path, int dpi, int target) throws java.io.IOException {
    if (dpi != 0 && target > 0 && target != dpi) return resizedSystemImage(path, dpi, target);
    Bitmap bitmap = ventureSystemImage(path);
    if (bitmap != null) bitmap.setDensity(dpi);
    return bitmap;
  }
  private static Bitmap resizedSystemImage(String path, int dpi, int target) throws java.io.IOException {
    // Densities often differ by multiples of 16. Spread their high bits
    // and probe on collisions so switching displays can keep both sizes.
    int hash = path.hashCode() + target * 0x9e3779b9;
    int slot = (hash ^ (hash >>> 16)) & (ScaledImages.SLOTS - 1);
    int probes = 0;
    for (; probes < ScaledImages.SLOTS; ++probes) {
      Scaled hit = ScaledImages.cache.get(slot);
      if (hit == null) break;
      if (hit.source == dpi && hit.target == target && hit.image.path.equals(path)) {
        Bitmap bitmap = new Bitmap(hit.image);
        bitmap.setDensity(target);
        return bitmap;
      }
      slot = (slot + 1) & (ScaledImages.SLOTS - 1);
    }
    Bitmap raw = ventureSystemImage(path);
    if (raw == null) return null;
    Options scale = new Options();
    scale.inDensity = dpi;
    scale.inTargetDensity = target;
    Bitmap result = finish(raw.source(), raw.patch(), null, scale, path);
    if (result.source() instanceof BitmapStorage.Artwork art) {
      // Occupied slots are only replaced, never emptied. Until full, the
      // first empty slot terminates a lookup. After a complete probe, mix
      // the key's starting slot into the eviction order. Strict FIFO loses
      // every hit when the same 17 or more icons are used in a loop.
      if (probes == ScaledImages.SLOTS)
        slot = (slot + ScaledImages.next.getAndIncrement()) & (ScaledImages.SLOTS - 1);
      ScaledImages.cache.set(slot, new Scaled(dpi, target, art));
    }
    return result;
  }
  public static Bitmap decodeResource(android.content.res.Resources r, int id) {
    return decodeResource(r, id, null);
  }
  public static Bitmap decodeResource(android.content.res.Resources r, int id, Options options) {
    var value = new android.util.TypedValue();
    boolean standard = r.getClass() == android.content.res.Resources.class;
    // The same fixed artwork backs getDrawable and decodeResource. The
    // bitmap wrapper detaches from shared pixels on the first write.
    if (standard && options == null && (id >>> 24) == 1) {
      r.getValue(id, value, true);
      if ((value.resourceId >>> 24) == 1 && value.type == android.util.TypedValue.TYPE_STRING
          && value.string instanceof String path && path.startsWith("res/")) {
        try {
          return systemBitmap(path, density(value.density), r.getDisplayMetrics().densityDpi);
        } catch (java.io.IOException missing) {
          // Let Resources supply the original file error below.
        }
      }
    }
    try (var in = standard ? r.openRawResource(id, value) : r.openRawResource(id)) {
      if (!standard) {
        // A custom provider can supply a stream without a resource table entry.
        try {
          r.getValue(id, value, true);
        } catch (android.content.res.Resources.NotFoundException missing) {
          value = null;
        }
      }
      return decodeResourceStream(r, value, in, null, options);
    } catch (java.io.IOException e) {
      return null;
    }
  }
  private static int density(int dpi) {
    if (dpi == android.util.TypedValue.DENSITY_NONE) return 0;
    return dpi == 0 ? android.util.DisplayMetrics.DENSITY_DEFAULT : dpi;
  }
  public static Bitmap decodeResourceStream(android.content.res.Resources resources, android.util.TypedValue value,
                                             java.io.InputStream stream, Rect padding, Options options) {
    if (options == null) options = new Options();
    if (options.inDensity == 0 && value != null) options.inDensity = density(value.density);
    if (options.inTargetDensity == 0 && resources != null)
      options.inTargetDensity = resources.getDisplayMetrics().densityDpi;
    Bitmap result = decodeStream(stream, padding, options);
    if (result != null && value != null && options.inDensity == 0
        && value.density == android.util.TypedValue.DENSITY_NONE) result.setDensity(Bitmap.DENSITY_NONE);
    return result;
  }
}
