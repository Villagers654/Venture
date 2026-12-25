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
    if ((offset | length) < 0 || data.length < offset + length) throw new ArrayIndexOutOfBoundsException();
    return decodeStream(new java.io.ByteArrayInputStream(data, offset, length), null, options);
  }
  public static Bitmap decodeStream(java.io.InputStream in) {
    return decodeStream(in, null, null);
  }
  // loadThumbnail probes dimensions before reopening the stream for the sampled decode.
  // Close our ImageIO wrapper, leaving the caller's stream open.
  private static void readBounds(java.io.InputStream in, Options options) throws java.io.IOException {
    options.outWidth = options.outHeight = -1;
    try (var input = javax.imageio.ImageIO.createImageInputStream(in)) {
      if (input == null) return;
      var readers = javax.imageio.ImageIO.getImageReaders(input);
      if (!readers.hasNext()) return;
      var reader = readers.next();
      try {
        reader.setInput(input, true, true);
        int width = reader.getWidth(0);
        int height = reader.getHeight(0);
        options.outWidth = width;
        options.outHeight = height;
      } finally {
        reader.dispose();
      }
    }
  }
  public static Bitmap decodeStream(java.io.InputStream in, Rect padding, Options options) {
    try {
      if (options != null && options.inJustDecodeBounds) {
        readBounds(in, options);
        return null;
      }
      var image = javax.imageio.ImageIO.read(in);
      if (image == null)
        return null;
      if (options != null) {
        options.outWidth = image.getWidth();
        options.outHeight = image.getHeight();
        if (options.inSampleSize > 1) {
          var scaled =
              new java.awt.image.BufferedImage(Math.max(1, image.getWidth() / options.inSampleSize),
                  Math.max(1, image.getHeight() / options.inSampleSize),
                  java.awt.image.BufferedImage.TYPE_INT_ARGB);
          var g = scaled.createGraphics();
          try {
            g.drawImage(image, 0, 0, scaled.getWidth(), scaled.getHeight(), null);
          } finally {
            g.dispose();
          }
          image = scaled;
        }
      }
      return new Bitmap(image);
    } catch (java.io.IOException e) {
      android.util.Log.w("BitmapFactory", e);
      return null;
    }
  }
  public static Bitmap decodeResource(android.content.res.Resources r, int id) {
    try (var in = r.openRawResource(id)) {
      return decodeStream(in);
    } catch (java.io.IOException e) {
      return null;
    }
  }
  public static Bitmap decodeResource(android.content.res.Resources r, int id, Options options) {
    try (var in = r.openRawResource(id)) {
      return decodeStream(in, null, options);
    } catch (java.io.IOException e) {
      return null;
    }
  }
}
