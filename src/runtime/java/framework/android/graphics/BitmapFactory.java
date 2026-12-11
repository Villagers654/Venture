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
  public static Bitmap decodeStream(java.io.InputStream in, Rect padding, Options options) {
    try {
      var image = javax.imageio.ImageIO.read(in);
      if (image == null)
        return null;
      if (options != null) {
        options.outWidth = image.getWidth();
        options.outHeight = image.getHeight();
        if (options.inJustDecodeBounds)
          return null;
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
