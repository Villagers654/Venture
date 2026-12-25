package android.graphics;
public final class Bitmap implements android.os.Parcelable {
  public enum Config { ALPHA_8, RGB_565, ARGB_4444, ARGB_8888, RGBA_F16, HARDWARE }
  // Width, height and density remain queryable after recycle. Only a call
  // already using the image should keep its backing pixels alive.
  private final int width, height;
  private final boolean mutable;
  private final int stride, origin, opaque;
  private volatile java.awt.image.BufferedImage image;
  public Bitmap(java.awt.image.BufferedImage i) {
    this(i, true);
  }
  private Bitmap(java.awt.image.BufferedImage i, boolean mutable) {
    width = i.getWidth();
    height = i.getHeight();
    this.mutable = mutable;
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
    previous.flush();
  }
  // Take one strong reference per operation, including drawing on a Canvas.
  java.awt.image.BufferedImage pixels() {
    var current = image;
    if (current == null) throw new IllegalStateException("Bitmap recycled");
    return current;
  }
  private boolean packed(java.awt.image.BufferedImage image, int x, int y) {
    return stride != 0 && (x | y) >= 0 && x < width && y < height && !image.isAlphaPremultiplied();
  }
  public int getPixel(int x, int y) {
    var image = pixels();
    if (packed(image, x, y))
      return image.getRaster().getDataBuffer().getElem(origin + y * stride + x) | opaque;
    return image.getRGB(x, y);
  }
  public void setPixel(int x, int y, int color) {
    var image = pixels();
    if (!mutable)
      throw new IllegalStateException("Bitmap immutable");
    if (packed(image, x, y))
      image.getRaster().getDataBuffer().setElem(origin + y * stride + x, color & ~opaque);
    else
      image.setRGB(x, y, color);
  }
  public void setPixels(int[] pixels, int offset, int stride, int x, int y, int width, int height) {
    var image = pixels();
    if (!mutable) throw new IllegalStateException("Bitmap immutable");
    image.setRGB(x, y, width, height, pixels, offset, stride);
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
    image.setRGB(0, 0, width, height, colors, offset, stride);
    return new Bitmap(image, false);
  }
  public static Bitmap createBitmap(int width, int height, Config config) {
    return new Bitmap(newImage(width, height, config));
  }
  private static java.awt.image.BufferedImage newImage(int width, int height, Config config) {
    if (config != Config.ARGB_8888)
      throw new UnsupportedOperationException("Bitmap config " + config);
    return new java.awt.image.BufferedImage(width, height, java.awt.image.BufferedImage.TYPE_INT_ARGB);
  }
  public enum CompressFormat { JPEG, PNG, WEBP, WEBP_LOSSY, WEBP_LOSSLESS }
  // Host image writers: PNG and JPEG (quality applied). Java has no WebP writer,
  // so WebP requests write PNG rather than nothing.
  public boolean compress(CompressFormat format, int quality, java.io.OutputStream stream) {
    var image = pixels();
    if (quality < 0 || quality > 100) throw new IllegalArgumentException("quality must be 0..100");
    java.util.Objects.requireNonNull(stream);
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
  private int density = 160;
  public void setDensity(int density) { this.density = density; }
  public int getDensity() { return density; }
  public static Bitmap createScaledBitmap(Bitmap src, int width, int height, boolean filter) {
    if (width <= 0 || height <= 0) throw new IllegalArgumentException("width and height must be > 0");
    var original = src.image;
    if (original == null) throw new IllegalArgumentException("Cannot scale a recycled bitmap");
    var scaled = new java.awt.image.BufferedImage(width, height, java.awt.image.BufferedImage.TYPE_INT_ARGB);
    var g = scaled.createGraphics();
    try {
      g.setRenderingHint(java.awt.RenderingHints.KEY_INTERPOLATION, filter
          ? java.awt.RenderingHints.VALUE_INTERPOLATION_BILINEAR : java.awt.RenderingHints.VALUE_INTERPOLATION_NEAREST_NEIGHBOR);
      g.drawImage(original, 0, 0, width, height, null);
    } finally {
      g.dispose();
    }
    var result = new Bitmap(scaled);
    result.density = src.density;
    return result;
  }
  // ARGB_8888 pixels in Android's memory order: R, G, B, A bytes, premultiplied.
  public void copyPixelsFromBuffer(java.nio.Buffer src) {
    var image = pixels();
    if (!mutable) throw new IllegalStateException("Bitmap is immutable");
    int w = getWidth(), h = getHeight();
    if (!(src instanceof java.nio.ByteBuffer bytes)) throw new RuntimeException("unsupported Buffer subclass");
    if (bytes.remaining() < (long) w * h * 4) throw new RuntimeException("Buffer not large enough for pixels");
    int[] row = new int[w];
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        int r = bytes.get() & 255, g = bytes.get() & 255, b = bytes.get() & 255, a = bytes.get() & 255;
        if (a != 0 && a != 255) {
          r = Math.min(255, (r * 255 + a / 2) / a);
          g = Math.min(255, (g * 255 + a / 2) / a);
          b = Math.min(255, (b * 255 + a / 2) / a);
        }
        row[x] = (a << 24) | (r << 16) | (g << 8) | b;
      }
      image.setRGB(0, y, w, 1, row, 0, w);
    }
  }
  public void copyPixelsToBuffer(java.nio.Buffer dst) {
    var image = pixels();
    int w = getWidth(), h = getHeight();
    if (!(dst instanceof java.nio.ByteBuffer bytes)) throw new RuntimeException("unsupported Buffer subclass");
    if (bytes.remaining() < w * h * 4) throw new RuntimeException("Buffer not large enough for pixels");
    int[] row = new int[w];
    for (int y = 0; y < h; ++y) {
      image.getRGB(0, y, w, 1, row, 0, w);
      for (int p : row) {
        int a = p >>> 24;
        bytes.put((byte) (((p >> 16) & 255) * a / 255)).put((byte) (((p >> 8) & 255) * a / 255))
            .put((byte) ((p & 255) * a / 255)).put((byte) a);
      }
    }
  }
  // AOSP Bitmap is Parcelable (shared-element snapshots carry one in a Bundle). The
  // in-process Parcel carries the size, mutability, density and ARGB pixels.
  public int describeContents() { return 0; }
  public void writeToParcel(android.os.Parcel out, int flags) {
    var image = pixels();
    int w = getWidth(), h = getHeight();
    int[] pixels = image.getRGB(0, 0, w, h, null, 0, w);
    var bytes = java.nio.ByteBuffer.allocate(pixels.length * 4);
    bytes.asIntBuffer().put(pixels);
    out.writeInt(w);
    out.writeInt(h);
    out.writeInt(mutable ? 1 : 0);
    out.writeInt(density);
    out.writeByteArray(bytes.array());
  }
  public static final android.os.Parcelable.Creator<Bitmap> CREATOR = new android.os.Parcelable.Creator<>() {
    public Bitmap createFromParcel(android.os.Parcel in) {
      int w = in.readInt(), h = in.readInt();
      boolean mutable = in.readInt() != 0;
      int density = in.readInt();
      int[] pixels = new int[w * h];
      java.nio.ByteBuffer.wrap(in.createByteArray()).asIntBuffer().get(pixels);
      var image = new java.awt.image.BufferedImage(w, h, java.awt.image.BufferedImage.TYPE_INT_ARGB);
      image.setRGB(0, 0, w, h, pixels, 0, w);
      var bitmap = new Bitmap(image, mutable);
      bitmap.density = density;
      return bitmap;
    }
    public Bitmap[] newArray(int size) { return new Bitmap[size]; }
  };
}
