package android.print;

/**
 * AOSP android.print.PrintAttributes: the page a document is laid out for. Web
 * view plugins build one to print a page to PDF; the values are kept as given.
 */
public final class PrintAttributes {
  public static final int COLOR_MODE_MONOCHROME = 1, COLOR_MODE_COLOR = 2;
  public static final int DUPLEX_MODE_NONE = 1, DUPLEX_MODE_LONG_EDGE = 2, DUPLEX_MODE_SHORT_EDGE = 4;
  private MediaSize mediaSize;
  private Resolution resolution;
  private Margins minMargins;
  private int colorMode, duplexMode;
  PrintAttributes() {}
  public MediaSize getMediaSize() { return mediaSize; }
  public Resolution getResolution() { return resolution; }
  public Margins getMinMargins() { return minMargins; }
  public int getColorMode() { return colorMode; }
  public int getDuplexMode() { return duplexMode; }

  public static final class MediaSize {
    public static final MediaSize UNKNOWN_PORTRAIT = new MediaSize("UNKNOWN_PORTRAIT", "Unknown portrait", 1, Integer.MAX_VALUE);
    public static final MediaSize UNKNOWN_LANDSCAPE = new MediaSize("UNKNOWN_LANDSCAPE", "Unknown landscape", Integer.MAX_VALUE, 1);
    public static final MediaSize ISO_A3 = new MediaSize("ISO_A3", "ISO A3", 11690, 16540);
    public static final MediaSize ISO_A4 = new MediaSize("ISO_A4", "ISO A4", 8270, 11690);
    public static final MediaSize ISO_A5 = new MediaSize("ISO_A5", "ISO A5", 5830, 8270);
    public static final MediaSize NA_LETTER = new MediaSize("NA_LETTER", "Letter", 8500, 11000);
    public static final MediaSize NA_LEGAL = new MediaSize("NA_LEGAL", "Legal", 8500, 14000);
    public static final MediaSize NA_TABLOID = new MediaSize("NA_TABLOID", "Tabloid", 11000, 17000);
    private final String id, label;
    private final int widthMils, heightMils;
    public MediaSize(String id, String label, int widthMils, int heightMils) {
      if (id == null || id.isEmpty()) throw new IllegalArgumentException("id cannot be empty.");
      if (label == null || label.isEmpty()) throw new IllegalArgumentException("label cannot be empty.");
      if (widthMils <= 0) throw new IllegalArgumentException("widthMils cannot be less than or equal to zero.");
      if (heightMils <= 0) throw new IllegalArgumentException("heightMils cannot be less than or equal to zero.");
      this.id = id;
      this.label = label;
      this.widthMils = widthMils;
      this.heightMils = heightMils;
    }
    public String getId() { return id; }
    public String getLabel(android.content.pm.PackageManager packageManager) { return label; }
    public int getWidthMils() { return widthMils; }
    public int getHeightMils() { return heightMils; }
    public boolean isPortrait() { return heightMils >= widthMils; }
    public MediaSize asPortrait() {
      return isPortrait() ? this : new MediaSize(id, label, Math.min(widthMils, heightMils), Math.max(widthMils, heightMils));
    }
    public MediaSize asLandscape() {
      return !isPortrait() ? this : new MediaSize(id, label, Math.max(widthMils, heightMils), Math.min(widthMils, heightMils));
    }
    @Override public boolean equals(Object o) {
      return o instanceof MediaSize other && widthMils == other.widthMils && heightMils == other.heightMils;
    }
    @Override public int hashCode() { return 31 * (31 + widthMils) + heightMils; }
  }

  public static final class Resolution {
    private final String id, label;
    private final int horizontalDpi, verticalDpi;
    public Resolution(String id, String label, int horizontalDpi, int verticalDpi) {
      if (id == null || id.isEmpty()) throw new IllegalArgumentException("id cannot be empty.");
      if (label == null || label.isEmpty()) throw new IllegalArgumentException("label cannot be empty.");
      if (horizontalDpi <= 0) throw new IllegalArgumentException("horizontalDpi cannot be less than or equal to zero.");
      if (verticalDpi <= 0) throw new IllegalArgumentException("verticalDpi cannot be less than or equal to zero.");
      this.id = id;
      this.label = label;
      this.horizontalDpi = horizontalDpi;
      this.verticalDpi = verticalDpi;
    }
    public String getId() { return id; }
    public String getLabel() { return label; }
    public int getHorizontalDpi() { return horizontalDpi; }
    public int getVerticalDpi() { return verticalDpi; }
    @Override public boolean equals(Object o) {
      return o instanceof Resolution other && horizontalDpi == other.horizontalDpi && verticalDpi == other.verticalDpi;
    }
    @Override public int hashCode() { return 31 * (31 + horizontalDpi) + verticalDpi; }
  }

  public static final class Margins {
    public static final Margins NO_MARGINS = new Margins(0, 0, 0, 0);
    private final int leftMils, topMils, rightMils, bottomMils;
    public Margins(int leftMils, int topMils, int rightMils, int bottomMils) {
      this.leftMils = leftMils;
      this.topMils = topMils;
      this.rightMils = rightMils;
      this.bottomMils = bottomMils;
    }
    public int getLeftMils() { return leftMils; }
    public int getTopMils() { return topMils; }
    public int getRightMils() { return rightMils; }
    public int getBottomMils() { return bottomMils; }
    @Override public boolean equals(Object o) {
      return o instanceof Margins other && leftMils == other.leftMils && topMils == other.topMils
          && rightMils == other.rightMils && bottomMils == other.bottomMils;
    }
    @Override public int hashCode() { return 31 * (31 * (31 * (31 + bottomMils) + leftMils) + rightMils) + topMils; }
  }

  public static final class Builder {
    private final PrintAttributes attributes = new PrintAttributes();
    public Builder setMediaSize(MediaSize mediaSize) {
      attributes.mediaSize = mediaSize;
      return this;
    }
    public Builder setResolution(Resolution resolution) {
      attributes.resolution = resolution;
      return this;
    }
    public Builder setMinMargins(Margins margins) {
      attributes.minMargins = margins;
      return this;
    }
    public Builder setColorMode(int colorMode) {
      if (colorMode != COLOR_MODE_MONOCHROME && colorMode != COLOR_MODE_COLOR)
        throw new IllegalArgumentException("invalid color mode: " + colorMode);
      attributes.colorMode = colorMode;
      return this;
    }
    public Builder setDuplexMode(int duplexMode) {
      if (duplexMode != DUPLEX_MODE_NONE && duplexMode != DUPLEX_MODE_LONG_EDGE && duplexMode != DUPLEX_MODE_SHORT_EDGE)
        throw new IllegalArgumentException("invalid duplex mode: " + duplexMode);
      attributes.duplexMode = duplexMode;
      return this;
    }
    public PrintAttributes build() { return attributes; }
  }
}
