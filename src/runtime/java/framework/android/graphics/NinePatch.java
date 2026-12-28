package android.graphics;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Objects;
import javax.imageio.stream.ImageInputStream;

/** A compiled PNG grid of fixed and stretchable runs, in source pixels. */
public class NinePatch {
  private final Bitmap bitmap;
  private final String name;
  private final Grid grid;
  private Paint paint;

  public NinePatch(Bitmap bitmap, byte[] chunk) { this(bitmap, chunk, null); }
  public NinePatch(Bitmap bitmap, byte[] chunk, String srcName) {
    this.bitmap = Objects.requireNonNull(bitmap);
    name = srcName;
    Grid decoded = bitmap.patch();
    grid = decoded != null && java.util.Arrays.equals(decoded.bytes, chunk) ? decoded
        : new Grid(chunk.clone(), bitmap.getWidth(), bitmap.getHeight(), null, null);
  }
  public Bitmap getBitmap() { return bitmap; }
  public int getDensity() { return bitmap.getDensity(); }
  public int getWidth() { return bitmap.getWidth(); }
  public int getHeight() { return bitmap.getHeight(); }
  public final boolean hasAlpha() { return bitmap.hasAlpha(); }
  public String getName() { return name; }
  public Paint getPaint() { return paint; }
  public void setPaint(Paint value) { paint = value; }

  public static boolean isNinePatchChunk(byte[] data) {
    if (data == null || data.length < 32 || data[0] == -1) return false;
    int x = data[1] & 255, y = data[2] & 255, colors = data[3] & 255;
    return x != 0 && y != 0 && colors != 0 && ((x | y) & 1) == 0
        && data.length == 32 + 4 * (x + y + colors);
  }

  // Insets and padding are immutable and can be shared by density-specific
  // instances of the drawable. The public bitmap chunk is always a copy.
  public Insets getPadding() { return grid.padding; }
  public Insets getOpticalInsets() { return grid.optical; }
  public Insets getOutlineInsets() { return grid.outline; }
  public float getOutlineRadius() { return grid.radius; }
  public float getOutlineAlpha() { return grid.alpha; }

  static final class Grid {
    final byte[] bytes;
    final Axis x, y;
    final Insets padding, optical, outline;
    final float radius, alpha;
    final int colors;

    Grid(byte[] chunk, int width, int height, byte[] layout, byte[] edge) {
      if (!isNinePatchChunk(chunk)) throw new IllegalArgumentException("Invalid nine-patch chunk");
      bytes = chunk;
      ByteBuffer values = ByteBuffer.wrap(bytes).order(ByteOrder.nativeOrder());
      padding = Insets.of(values.getInt(12), values.getInt(20), values.getInt(16), values.getInt(24));
      values.position(32);
      x = new Axis(values, chunk[1] & 255, width);
      y = new Axis(values, chunk[2] & 255, height);
      if (x.count() * y.count() != (chunk[3] & 255))
        throw new IllegalArgumentException("Nine-patch colors do not match the image grid");
      colors = values.position();
      optical = layout == null ? Insets.NONE : insets(ByteBuffer.wrap(layout).order(ByteOrder.LITTLE_ENDIAN));
      if (edge != null) {
        ByteBuffer b = ByteBuffer.wrap(edge).order(ByteOrder.LITTLE_ENDIAN);
        outline = insets(b);
        radius = b.getFloat();
        alpha = (b.getInt() & 255) / 255f;
      } else {
        outline = null;
        radius = alpha = 0;
      }
    }
    // A sampled or density-adjusted bitmap must expose divisions in the new
    // pixel coordinates. Very small outputs may have fewer cells.
    Grid(Grid grid, java.awt.image.BufferedImage image) {
      int width = image.getWidth(), height = image.getHeight();
      float sx = (float) width / (grid.x.fixed + grid.x.stretch);
      float sy = (float) height / (grid.y.fixed + grid.y.stretch);
      padding = resize(grid.padding, sx, sy);
      optical = resize(grid.optical, sx, sy);
      outline = grid.outline == null ? null : resize(grid.outline, sx, sy);
      radius = grid.radius * Math.min(sx, sy);
      alpha = grid.alpha;
      byte[] data = grid.bytes.clone();
      ByteBuffer values = ByteBuffer.wrap(data).order(ByteOrder.nativeOrder());
      values.position(12);
      values.putInt(padding.left).putInt(padding.right).putInt(padding.top).putInt(padding.bottom);
      values.position(32);
      x = grid.x.resize(values, data[1] & 255, width, sx);
      int yStart = values.position();
      y = grid.y.resize(values, data[2] & 255, height, sy);
      colors = values.position();
      data[1] = (byte) ((yStart - 32) / 4);
      data[2] = (byte) ((colors - yStart) / 4);
      data[3] = (byte) (x.count() * y.count());
      values.putInt(8, yStart).putInt(28, colors);
      if (width < grid.x.count() || height < grid.y.count()) {
        for (int j = 0; j < y.count(); ++j)
          for (int i = 0; i < x.count(); ++i)
            values.putInt(color(image, x.points[i], y.points[j], x.points[i + 1], y.points[j + 1]));
        data = java.util.Arrays.copyOf(data, values.position());
      }
      bytes = data;
    }
    // A compiled cell stores zero for transparent, one for varying colors.
    private static int color(java.awt.image.BufferedImage image, int l, int t, int r, int b) {
      int color = image.getRGB(l, t);
      for (int y = t; y < b; ++y)
        for (int x = l; x < r; ++x)
          if (image.getRGB(x, y) != color) return 1;
      return (color >>> 24) == 0 ? 0 : color;
    }
    private static Insets resize(Insets p, float sx, float sy) {
      return Insets.of(Math.round(p.left * sx), Math.round(p.top * sy),
          Math.round(p.right * sx), Math.round(p.bottom * sy));
    }
    private static Insets insets(ByteBuffer values) {
      return Insets.of(values.getInt(), values.getInt(), values.getInt(), values.getInt());
    }
    boolean transparent(int index) {
      int i = colors + index * 4;
      return (bytes[i] | bytes[i + 1] | bytes[i + 2] | bytes[i + 3]) == 0;
    }
  }

  // The PNG uses network order for padding, division points and colors. The
  // byte array exposed by Android uses native order and offsets from its start.
  private static void nativeChunk(byte[] bytes) {
    ByteBuffer src = ByteBuffer.wrap(bytes);
    ByteBuffer dst = ByteBuffer.wrap(bytes).order(ByteOrder.nativeOrder());
    int y = 32 + 4 * (bytes[1] & 255);
    bytes[0] = 1;
    dst.putInt(4, 32).putInt(8, y).putInt(28, y + 4 * (bytes[2] & 255));
    for (int i = 12; i < bytes.length; i += 4)
      if (i != 28) dst.putInt(i, src.getInt(i));
  }

  // aapt writes the auxiliary chunks before the image data. Read only the
  // header through ImageIO's existing buffer, then let the decoder read it.
  static Grid read(ImageInputStream in) throws IOException {
    long start = in.getStreamPosition();
    try {
      if (in.readLong() != 0x89504e470d0a1a0aL) return null;
      int width = 0, height = 0;
      byte[] data = null, layout = null, outline = null;
      while (in.getStreamPosition() - start < 65536) {
        int count = in.readInt(), type = in.readInt();
        if (type == 0x49444154 || type == 0x49454e44 || count < 0 || count > 65536) break;
        if (type == 0x49484452 && count == 13) { // IHDR
          width = in.readInt();
          height = in.readInt();
          in.skipBytes(5);
        } else if (type == 0x6e705463 && count >= 32 && count <= 32 + 3 * 255 * 4) { // npTc
          data = new byte[count];
          in.readFully(data);
        } else if (type == 0x6e704c62 && count == 16) { // npLb
          layout = new byte[16];
          in.readFully(layout);
        } else if (type == 0x6e704f6c && count == 24) { // npOl
          outline = new byte[24];
          in.readFully(outline);
        } else in.skipBytes(count);
        in.skipBytes(4); // PNG checksum
      }
      if (!isNinePatchChunk(data)) return null;
      nativeChunk(data);
      return new Grid(data, width, height, layout, outline);
    } catch (java.io.EOFException | IllegalArgumentException ignored) {
      // Invalid optional metadata does not invalidate otherwise readable pixels.
      return null;
    } finally {
      in.seek(start);
    }
  }

  private static final class Axis {
    final int[] points;
    final int firstStretch, fixed, stretch;
    Axis(ByteBuffer values, int n, int length) {
      int first = values.getInt(values.position());
      int last = values.getInt(values.position() + (n - 1) * 4);
      firstStretch = first == 0 ? 0 : 1;
      points = new int[n + firstStretch + (last == length ? 0 : 1)];
      int previous = -1, total = 0;
      for (int i = 0; i < n; ++i) {
        int v = values.getInt();
        if (v <= previous || v > length) throw new IllegalArgumentException("Invalid nine-patch division");
        if ((i & 1) != 0) total += v - previous;
        points[firstStretch + i] = v;
        previous = v;
      }
      points[points.length - 1] = length;
      stretch = total;
      fixed = length - total;
    }
    int count() { return points.length - 1; }

    Axis resize(ByteBuffer values, int divisions, int length, float scale) {
      int start = values.position();
      if (length >= count()) {
        // Reserve one pixel for every run, including the fixed ends.
        int previous = firstStretch - 1;
        for (int i = firstStretch; i < firstStretch + divisions; ++i) {
          int limit = length - (count() - i);
          previous = Math.max(previous + 1, Math.min(limit, Math.round(points[i] * scale)));
          values.putInt(previous);
        }
      } else {
        // Remove collapsed bands and combine stretches whose separating
        // fixed run disappeared. Preserve a stretch even in a 1px bitmap.
        for (int i = firstStretch; i < count(); i += 2) {
          int lo = Math.round(points[i] * scale), hi = Math.round(points[i + 1] * scale);
          if (lo == hi) continue;
          int pos = values.position();
          if (pos > start && values.getInt(pos - 4) == lo) values.putInt(pos - 4, hi);
          else values.putInt(lo).putInt(hi);
        }
        if (values.position() == start) {
          int first = Math.min(length - 1, Math.round(points[firstStretch] * scale));
          values.putInt(first).putInt(first + 1);
        }
      }
      int n = (values.position() - start) / 4;
      values.position(start);
      return new Axis(values, n, length);
    }

    // Fixed runs keep their size unless they alone exceed the destination.
    // In that case collapse the flexible runs and shrink the others together.
    float[] scale(float from, float to, float density) {
      float length = to - from;
      float kept = Math.min(length, fixed * density);
      float rigid = fixed == 0 ? 0 : kept / fixed;
      float elastic = (length - kept) / stretch;
      boolean snap = from == (int) from && to == (int) to;
      float[] out = new float[points.length];
      out[0] = from;
      int flexible = 0;
      for (int i = 1; i < points.length - 1; ++i) {
        if (((i - 1) & 1) == firstStretch) flexible += points[i] - points[i - 1];
        float p = from + flexible * elastic + (points[i] - flexible) * rigid;
        out[i] = snap ? Math.round(p) : p;
      }
      out[points.length - 1] = to;
      return out;
    }
  }

  public void draw(Canvas canvas, Rect bounds) { canvas.drawPatch(this, bounds, paint); }
  public void draw(Canvas canvas, RectF bounds) { canvas.drawPatch(this, bounds, paint); }
  public void draw(Canvas canvas, Rect bounds, Paint paint) { canvas.drawPatch(this, bounds, paint); }

  void render(Canvas canvas, float left, float top, float right, float bottom, Paint paint) {
    if (!(right > left && bottom > top)) return;
    int source = getDensity(), target = canvas.getDensity();
    float density = source <= 0 || target <= 0 ? 1 : (float) target / source;
    if (right - left == getWidth() * density && bottom - top == getHeight() * density) {
      if (density == 1) canvas.drawBitmap(bitmap, left, top, paint);
      else canvas.drawBitmap(bitmap, null, new RectF(left, top, right, bottom), paint);
      return;
    }
    Axis x = grid.x, y = grid.y;
    float[] dx = x.scale(left, right, density), dy = y.scale(top, bottom, density);
    canvas.drawGrid(bitmap, x.points, y.points, dx, dy, paint);
  }

  public final Region getTransparentRegion(Rect bounds) {
    if (bounds.isEmpty()) return null;
    Axis x = grid.x, y = grid.y;
    float[] dx = x.scale(bounds.left, bounds.right, 1), dy = y.scale(bounds.top, bounds.bottom, 1);
    Region result = null;
    for (int j = 0; j < y.count(); ++j) {
      for (int i = 0; i < x.count(); ++i) {
        if (!grid.transparent(j * x.count() + i) || dx[i] == dx[i + 1] || dy[j] == dy[j + 1]) continue;
        if (result == null) result = new Region();
        result.op((int) dx[i], (int) dy[j], (int) dx[i + 1], (int) dy[j + 1], Region.Op.UNION);
      }
    }
    return result;
  }
}
