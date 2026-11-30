package android.graphics;

// AOSP graphics/java/android/graphics/BitmapShader.java: a paint shader that
// tiles a bitmap. Unity's GameActivity builds one while it is constructed
// (Lethal Ape). Canvas does not sample shaders, so this holds the state only.
public class BitmapShader extends Shader {
  public static final int FILTER_MODE_DEFAULT = 0;
  public static final int FILTER_MODE_NEAREST = 1;
  public static final int FILTER_MODE_LINEAR = 2;
  private final Bitmap bitmap;
  private final TileMode tileX, tileY;
  private int filterMode = FILTER_MODE_DEFAULT;
  private int maxAnisotropy;
  public BitmapShader(Bitmap bitmap, TileMode tileX, TileMode tileY) {
    if (bitmap == null) throw new IllegalArgumentException("Bitmap must be non-null");
    this.bitmap = bitmap;
    this.tileX = tileX;
    this.tileY = tileY;
  }
  public int getFilterMode() { return filterMode; }
  public void setFilterMode(int mode) { filterMode = mode; }
  public int getMaxAnisotropy() { return maxAnisotropy; }
  public void setMaxAnisotropy(int max) {
    if (max < 0) throw new IllegalArgumentException("maxAnisotropy must be >= 0");
    maxAnisotropy = max;
  }
}
