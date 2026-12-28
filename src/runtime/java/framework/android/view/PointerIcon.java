package android.view;

import android.content.Context;
import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.AnimationDrawable;
import android.graphics.drawable.BitmapDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.VectorDrawable;
import android.os.Parcel;
import android.os.Parcelable;
import java.io.IOException;
import java.util.concurrent.atomic.AtomicReferenceArray;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

/** System icons can retain just their resource ID. Custom icons own their hotspot and bitmap reference. */
public final class PointerIcon implements Parcelable {
  public static final int TYPE_CUSTOM = -1;
  public static final int TYPE_ALIAS = 1010;
  public static final int TYPE_ALL_SCROLL = 1013;
  public static final int TYPE_ARROW = 1000;
  public static final int TYPE_CELL = 1006;
  public static final int TYPE_CONTEXT_MENU = 1001;
  public static final int TYPE_COPY = 1011;
  public static final int TYPE_CROSSHAIR = 1007;
  public static final int TYPE_DEFAULT = 1000;
  public static final int TYPE_GRAB = 1020;
  public static final int TYPE_GRABBING = 1021;
  public static final int TYPE_HAND = 1002;
  public static final int TYPE_HANDWRITING = 1022;
  public static final int TYPE_HELP = 1003;
  public static final int TYPE_HORIZONTAL_DOUBLE_ARROW = 1014;
  public static final int TYPE_NO_DROP = 1012;
  public static final int TYPE_NULL = 0;
  public static final int TYPE_TEXT = 1008;
  public static final int TYPE_TOP_LEFT_DIAGONAL_DOUBLE_ARROW = 1017;
  public static final int TYPE_TOP_RIGHT_DIAGONAL_DOUBLE_ARROW = 1016;
  public static final int TYPE_VERTICAL_DOUBLE_ARROW = 1015;
  public static final int TYPE_VERTICAL_TEXT = 1009;
  public static final int TYPE_WAIT = 1004;
  public static final int TYPE_ZOOM_IN = 1018;
  public static final int TYPE_ZOOM_OUT = 1019;
  // A custom still image needs just its bitmap and hotspot. Only system
  // descriptors and multi-frame images need the extra fields.
  private record Artwork(int type, int resource, Bitmap bitmap, Bitmap[] frames, int duration) {}
  private final Object source; // Bitmap or Artwork
  final float hotSpotX, hotSpotY;

  private PointerIcon(int type, int resource) {
    this(new Artwork(type, resource, null, null, 0), 0, 0);
  }
  private PointerIcon(Object source, float x, float y) {
    this.source = source;
    hotSpotX = x;
    hotSpotY = y;
  }
  public int getType() { return source instanceof Artwork a ? a.type : TYPE_CUSTOM; }
  private int resource() { return source instanceof Artwork a ? a.resource : 0; }
  Bitmap bitmap() { return source instanceof Artwork a ? a.bitmap : (Bitmap) source; }
  Bitmap[] frames() { return source instanceof Artwork a ? a.frames : null; }
  int frameDuration() { return source instanceof Artwork a ? a.duration : 0; }

  private static final PointerIcon NONE = new PointerIcon(TYPE_NULL, 0);
  private static final class SystemIcons {
    // The platform style uses these drawable names. 1005 is unused.
    static final String[] names = {
      "arrow", "context_menu", "hand", "help", "wait", null, "cell", "crosshair", "text", "vertical_text",
      "alias", "copy", "nodrop", "all_scroll", "horizontal_double_arrow", "vertical_double_arrow",
      "top_right_diagonal_double_arrow", "top_left_diagonal_double_arrow", "zoom_in", "zoom_out",
      "grab", "grabbing", "handwriting"
    };
    static final AtomicReferenceArray<PointerIcon> icons = new AtomicReferenceArray<>(names.length);
  }
  public static PointerIcon getSystemIcon(Context context, int type) {
    if (context == null) throw new IllegalArgumentException("Missing pointer context");
    if (type == TYPE_NULL) return NONE;
    int index = type - TYPE_ARROW;
    if (index < 0 || index >= SystemIcons.names.length || SystemIcons.names[index] == null)
      return getSystemIcon(context, TYPE_DEFAULT);
    var cache = SystemIcons.icons;
    PointerIcon icon = cache.get(index);
    if (icon != null) return icon;
    String name = "pointer_" + SystemIcons.names[index] + "_icon";
    int id = Resources.getSystem().getIdentifier(name, "drawable", "android");
    icon = id != 0 ? new PointerIcon(type, id)
        : type == TYPE_DEFAULT ? NONE : getSystemIcon(context, TYPE_DEFAULT);
    if (cache.compareAndSet(index, null, icon)) return icon;
    return cache.get(index);
  }
  /** @hide Resolve a system descriptor at the caller's current density. */
  public PointerIcon load(Context context) {
    if (!(source instanceof Artwork a) || a.resource == 0 || a.bitmap != null) return this;
    return read(context.getResources(), a.resource, a.type, a.resource);
  }
  public static PointerIcon create(Bitmap bitmap, float hotSpotX, float hotSpotY) {
    validate(bitmap, hotSpotX, hotSpotY);
    return new PointerIcon(bitmap, hotSpotX, hotSpotY);
  }
  private static void validate(Bitmap bitmap, float x, float y) {
    if (bitmap == null) throw new IllegalArgumentException("bitmap must not be null");
    if (!(x >= 0 && x < bitmap.getWidth() && y >= 0 && y < bitmap.getHeight()))
      throw new IllegalArgumentException("Pointer hotspot outside bitmap");
  }

  public static PointerIcon load(Resources resources, int resourceId) {
    if (resources == null) throw new IllegalArgumentException("Missing pointer resources");
    return read(resources, resourceId, TYPE_CUSTOM, 0);
  }
  private static final int[] ATTRIBUTES = {android.R.attr.bitmap, android.R.attr.hotSpotX, android.R.attr.hotSpotY};
  private static PointerIcon read(Resources r, int id, int type, int systemId) {
    int image;
    float x, y;
    try (var xml = r.getXml(id)) {
      if (xml.nextTag() != XmlPullParser.START_TAG || !"pointer-icon".equals(xml.getName()))
        throw new IllegalArgumentException("Expected <pointer-icon>");
      var values = r.obtainAttributes(xml, ATTRIBUTES);
      try {
        image = values.getResourceId(0, 0);
        x = values.getDimension(1, 0);
        y = values.getDimension(2, 0);
      } finally {
        values.recycle();
      }
    } catch (IOException | XmlPullParserException e) {
      throw new IllegalArgumentException("Unable to parse pointer icon", e);
    }
    if (image == 0) throw new IllegalArgumentException("Missing pointer bitmap");
    Drawable drawable = r.getDrawable(image, null);
    AnimationDrawable animation = drawable instanceof AnimationDrawable a ? a : null;
    int count = animation == null ? 1 : animation.getNumberOfFrames();
    if (count == 0) throw new IllegalArgumentException("Empty pointer animation");
    Bitmap first = pixels(r, animation == null ? drawable : animation.getFrame(0));
    validate(first, x, y);
    Bitmap[] frames = count > 1 ? new Bitmap[count - 1] : null;
    for (int i = 1; i < count; ++i) {
      Bitmap frame = pixels(r, animation.getFrame(i));
      if (frame.getWidth() != first.getWidth() || frame.getHeight() != first.getHeight())
        throw new IllegalArgumentException("Mismatched pointer frame size");
      frames[i - 1] = frame;
    }
    if (systemId == 0 && frames == null) return new PointerIcon(first, x, y);
    int duration = frames == null ? 0 : animation.getDuration(0);
    return new PointerIcon(new Artwork(type, systemId, first, frames, duration), x, y);
  }
  private static Bitmap pixels(Resources resources, Drawable drawable) {
    if (drawable instanceof BitmapDrawable image) {
      Bitmap bitmap = image.getBitmap();
      if (bitmap == null) throw new IllegalArgumentException("Missing pointer pixels");
      // Hotspots use display pixels. Scale each bitmap to the dimensions
      // it would have when drawn, including every frame of a wait cursor.
      int width = Math.max(1, image.getIntrinsicWidth()), height = Math.max(1, image.getIntrinsicHeight());
      if (bitmap.getWidth() == width && bitmap.getHeight() == height) return bitmap;
      Bitmap scaled = Bitmap.createScaledBitmap(bitmap, width, height, true);
      scaled.setDensity(resources.getDisplayMetrics().densityDpi);
      return scaled;
    }
    if (!(drawable instanceof VectorDrawable vector))
      throw new IllegalArgumentException("Expected pointer bitmap or vector");
    int w = vector.getIntrinsicWidth(), h = vector.getIntrinsicHeight();
    Bitmap bitmap = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
    bitmap.setDensity(resources.getDisplayMetrics().densityDpi);
    var previous = vector.copyBounds();
    try {
      vector.setBounds(0, 0, w, h);
      vector.draw(new Canvas(bitmap));
    } finally {
      vector.setBounds(previous);
    }
    return bitmap;
  }

  @Override public boolean equals(Object other) {
    return this == other || other instanceof PointerIcon p && getType() == p.getType()
        && resource() == p.resource()
        && (resource() != 0 || bitmap() == p.bitmap() && hotSpotX == p.hotSpotX && hotSpotY == p.hotSpotY);
  }
  @Override public int hashCode() {
    return 31 * getType() + (resource() != 0 ? resource() : System.identityHashCode(bitmap()));
  }
  @Override public String toString() {
    return "PointerIcon{type=" + getType() + ", hotSpotX=" + hotSpotX + ", hotSpotY=" + hotSpotY + "}";
  }
  @Override public int describeContents() { return 0; }
  @Override public void writeToParcel(Parcel out, int flags) {
    int type = getType(), resource = resource();
    out.writeInt(type);
    if (type == TYPE_NULL) return;
    out.writeInt(resource);
    if (resource == 0) {
      bitmap().writeToParcel(out, flags);
      out.writeFloat(hotSpotX);
      out.writeFloat(hotSpotY);
    }
  }
  public static final Creator<PointerIcon> CREATOR = new Creator<>() {
    @Override public PointerIcon createFromParcel(Parcel in) {
      int type = in.readInt();
      if (type == TYPE_NULL) return NONE;
      int resource = in.readInt();
      if (resource != 0) return new PointerIcon(type, resource);
      return create(Bitmap.CREATOR.createFromParcel(in), in.readFloat(), in.readFloat());
    }
    @Override public PointerIcon[] newArray(int size) { return new PointerIcon[size]; }
  };
}
