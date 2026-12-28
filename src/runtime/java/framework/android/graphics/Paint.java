package android.graphics;

import java.awt.BasicStroke;
import java.awt.font.FontRenderContext;

public class Paint {
  public static final int ANTI_ALIAS_FLAG = 1, FILTER_BITMAP_FLAG = 2, DITHER_FLAG = 4,
      UNDERLINE_TEXT_FLAG = 8, STRIKE_THRU_TEXT_FLAG = 16, FAKE_BOLD_TEXT_FLAG = 32,
      LINEAR_TEXT_FLAG = 64, SUBPIXEL_TEXT_FLAG = 128;
  public enum Style { FILL, STROKE, FILL_AND_STROKE }
  public enum Align { LEFT, CENTER, RIGHT }
  public enum Cap { BUTT, ROUND, SQUARE }
  public enum Join { MITER, ROUND, BEVEL }
  // Keep the source profile and a ready-to-draw sRGB value for Java2D.
  private long packedColor;
  private int color;
  private int flags;
  private Typeface typeface;
  // Paint is also used for bitmaps and geometric shapes. Only a text
  // operation, size or typeface change needs to initialize host fonts.
  static final float DEFAULT_SIZE = 16;
  private float textSize;
  private Typeface.Scaled scaled;
  // A copy of a measured Paint can answer the common height, spacing
  // and baseline queries without looking up the shared table again.
  private Metrics measured;
  // Layout can try a range of sizes without asking for any advances.
  // After selecting the initial face, resolve only the last resize.
  Typeface.Scaled scaled() {
    Typeface.Scaled value = scaled;
    if (value != null) return value;
    return scaled = TextWidths.font(typeface, textSize);
  }
  private Style style;
  private Align align;
  private Cap cap;
  private Join join;
  private void defaults() {
    packedColor = 0xff00000000000000L;
    color = 0xff000000;
    style = Style.FILL;
    align = Align.LEFT;
    cap = Cap.BUTT;
    join = Join.MITER;
    textSize = DEFAULT_SIZE;
    strokeMiter = 4;
  }
  public Paint() { defaults(); }
  public Paint(int flags) {
    defaults();
    this.flags = flags;
  }
  public Paint(Paint source) {
    // An override of set() may inspect the initial values.
    if (getClass() != Paint.class) defaults();
    set(source);
  }
  public void reset() { set(new Paint()); }
  public void set(Paint source) {
    color = source.color;
    packedColor = source.packedColor;
    flags = source.flags;
    typeface = source.typeface;
    scaled = source.scaled;
    measured = source.measured;
    textSize = source.textSize;
    style = source.style;
    align = source.align;
    cap = source.cap;
    join = source.join;
    strokeWidth = source.strokeWidth;
    strokeMiter = source.strokeMiter;
    pathEffect = source.pathEffect;
    stroke = source.stroke;
    shader = source.shader;
    colorFilter = source.colorFilter;
    xfermode = source.xfermode;
  }
  public int getFlags() {
    return flags;
  }
  public void setFlags(int flags) {
    this.flags = flags;
    measured = null;
  }
  public boolean isAntiAlias() { return (flags & ANTI_ALIAS_FLAG) != 0; }
  public void setAntiAlias(boolean on) {
    flags = on ? flags | ANTI_ALIAS_FLAG : flags & ~ANTI_ALIAS_FLAG;
    measured = null;
  }
  public boolean isDither() { return (flags & DITHER_FLAG) != 0; }
  public void setDither(boolean on) { flags = on ? flags | DITHER_FLAG : flags & ~DITHER_FLAG; }
  public boolean isFilterBitmap() { return (flags & FILTER_BITMAP_FLAG) != 0; }
  public void setFilterBitmap(boolean on) { flags = on ? flags | FILTER_BITMAP_FLAG : flags & ~FILTER_BITMAP_FLAG; }
  private Xfermode xfermode;
  private Shader shader;
  private ColorFilter colorFilter;
  public Shader getShader() { return shader; }
  public Shader setShader(Shader shader) { this.shader = shader; return shader; }
  public ColorFilter getColorFilter() { return colorFilter; }
  public ColorFilter setColorFilter(ColorFilter filter) { colorFilter = filter; return filter; }
  public Xfermode getXfermode() { return xfermode; }
  public Xfermode setXfermode(Xfermode mode) { return xfermode = mode; }
  public BlendMode getBlendMode() {
    return xfermode instanceof PorterDuffXfermode xfer ? xfer.mode : null;
  }
  public void setBlendMode(BlendMode mode) {
    xfermode = mode == null ? null : mode.xfermode;
  }
  public void setColor(int c) {
    color = c;
    packedColor = Color.pack(c);
  }
  public void setColor(long color) {
    this.color = Color.toPaintArgb(color);
    packedColor = color;
  }
  public long getColorLong() { return packedColor; }
  public int getColor() {
    return color;
  }
  public int getAlpha() { return color >>> 24; }
  public void setAlpha(int a) {
    if ((packedColor & 63) != 0) a = Math.clamp(a, 0, 255);
    packedColor = Color.withAlpha(packedColor, a);
    color = (color & 0xffffff) | (a << 24);
  }
  public void setTextSize(float size) {
    if (Float.floatToRawIntBits(size) == Float.floatToRawIntBits(textSize)) return;
    scaled = scaled == null && textSize == DEFAULT_SIZE && typeface == null
        ? TextWidths.DEFAULT_FACE.font(size) : null;
    textSize = size;
    measured = null;
  }
  public float getTextSize() { return textSize; }
  public Typeface getTypeface() { return typeface; }
  public Typeface setTypeface(Typeface typeface) {
    if (this.typeface == typeface) return typeface;
    this.typeface = typeface;
    measured = null;
    scaled = TextWidths.font(typeface, textSize);
    return typeface;
  }
  public Style getStyle() { return style; }
  public void setStyle(Style style) { this.style = style; }
  public Align getTextAlign() { return align; }
  public void setTextAlign(Align align) { this.align = align; }
  public Cap getStrokeCap() { return cap; }
  public void setStrokeCap(Cap cap) {
    if (this.cap == cap) return;
    this.cap = cap;
    stroke = null;
  }
  public Join getStrokeJoin() { return join; }
  public void setStrokeJoin(Join join) {
    if (this.join == join) return;
    this.join = join;
    stroke = null;
  }
  public float getTextScaleX() { return 1; }
  public float getTextSkewX() { return 0; }
  public float getLetterSpacing() { return 0; }
  public boolean isElegantTextHeight() { return false; }
  public String getFontFeatureSettings() { return null; }
  public String getFontVariationSettings() { return null; }
  java.awt.Font font() { return scaled().host; }
  private float size() { return font().getSize2D(); }

  private static final class Buffers {
    static float slice(Paint paint, CharSequence text, int start, int end) {
      // The cell cache can borrow slot zero while measuring this range.
      int count = end - start;
      if (count >= TextWidths.MAX_BUFFER)
        return paint.measureText(android.text.TextUtils.substring(text, start, end));
      char[] chars = TextWidths.scratch(count + 1);
      try {
        android.text.TextUtils.getChars(text, start, end, chars, 1);
        return paint.measureText(chars, 1, count);
      } finally {
        java.util.Arrays.fill(chars, 1, count + 1, (char) 0);
      }
    }
    static boolean plainBuffer(CharSequence text) {
      return text instanceof StringBuilder || text.getClass() == android.text.SpannableStringBuilder.class
          || text instanceof android.text.SpannedString || text.getClass() == android.text.SpannableString.class;
    }
  }
  int textFlags() {
    return (flags & ANTI_ALIAS_FLAG) | ((flags & SUBPIXEL_TEXT_FLAG) != 0 ? 2 : 0);
  }
  FontRenderContext renderContext() {
    return TextWidths.CONTEXTS[textFlags()];
  }
  // TextPaint inherits the platform measurement behavior. A subclass
  // may override the String overload, even for empty or sliced text.
  final boolean usesPlatformText() {
    return getClass() == Paint.class || getClass() == android.text.TextPaint.class;
  }
  public float measureText(String text) {
    if (text.isEmpty()) return 0;
    return TextWidths.measure(scaled(), textFlags(), text);
  }
  public float measureText(String text, int start, int end) {
    if (!usesPlatformText()) return measureText(text.substring(start, end));
    if (start < 0 || end < start || end > text.length()) {
      // Preserve the original overload's exception for an invalid slice.
      if (getClass() == Paint.class && TextWidths.HOST_FONTS)
        java.util.Objects.checkFromToIndex(start, end, text.length());
      return measureText(text.substring(start, end));
    }
    if (start == end) return 0;
    if (start == 0 && end == text.length()) return measureText(text);
    if (!TextWidths.HOST_FONTS) return 0.55f * size() * (end - start);
    Typeface.Scaled scaled = scaled();
    return TextWidths.range(scaled, textFlags(), text, start, end);
  }
  public float measureText(CharSequence text, int start, int end) {
    if (text instanceof String s && usesPlatformText()) return measureText(s, start, end);
    if (usesPlatformText() && Buffers.plainBuffer(text) && start >= 0 && start <= end && end <= text.length()) {
      if (start == end) return 0;
      return Buffers.slice(this, text, start, end);
    }
    return measureText(android.text.TextUtils.substring(text, start, end));
  }
  public float measureText(char[] text, int index, int count) {
    if (!usesPlatformText() || index < 0 || count < 0 || index > text.length - count)
      return measureText(new String(text, index, count));
    if (count == 0) return 0;
    if (!TextWidths.HOST_FONTS) return 0.55f * size() * count;
    Typeface.Scaled scaled = scaled();
    return TextWidths.array(scaled, textFlags(), text, index, count);
  }
  public void getTextBounds(char[] text, int index, int count, Rect bounds) {
    getTextBounds(new String(text, index, count), 0, count, bounds);
  }
  public void getTextBounds(CharSequence text, int start, int end, Rect bounds) {
    getTextBounds(android.text.TextUtils.substring(text, start, end), 0, end - start, bounds);
  }
  // Printable ASCII uses the font's direct glyph mapping. Joined
  // characters and directional text stay on the host layout path.
  static boolean simpleText(String text) {
    for (int i = 0; i < text.length(); ++i)
      if (text.charAt(i) < ' ' || text.charAt(i) > '~') return false;
    return true;
  }
  public void getTextBounds(String text, int start, int end, Rect bounds) {
    Metrics.bounds(this, text, start, end, bounds);
  }
  public static final int CURSOR_AFTER = 0, CURSOR_AT_OR_AFTER = 1, CURSOR_BEFORE = 2,
      CURSOR_AT_OR_BEFORE = 3, CURSOR_AT = 4;

  public final boolean isSubpixelText() { return (flags & SUBPIXEL_TEXT_FLAG) != 0; }
  public void setSubpixelText(boolean on) {
    flags = on ? flags | SUBPIXEL_TEXT_FLAG : flags & ~SUBPIXEL_TEXT_FLAG;
    measured = null;
  }

  public int getTextWidths(String text, float[] widths) {
    return getTextWidths(text, 0, text.length(), widths);
  }
  public int getTextWidths(String text, int start, int end, float[] widths) {
    return getTextWidths((CharSequence) text, start, end, widths);
  }
  public int getTextWidths(char[] text, int index, int count, float[] widths) {
    if (text != null && usesPlatformText()) return TextAdvances.getWidths(this, text, index, index + count, widths);
    return getTextWidths(java.nio.CharBuffer.wrap(text), index, index + count, widths);
  }
  public int getTextWidths(CharSequence text, int start, int end, float[] widths) {
    return TextAdvances.getWidths(this, text, start, end, widths);
  }

  public int breakText(String text, boolean forward, float maxWidth, float[] measuredWidth) {
    return breakText(text, 0, text.length(), forward, maxWidth, measuredWidth);
  }
  public int breakText(char[] text, int index, int count, float maxWidth, float[] measuredWidth) {
    if (text != null && usesPlatformText())
      return TextAdvances.fit(this, text, index, index + Math.abs(count), count >= 0, maxWidth, measuredWidth);
    return breakText(java.nio.CharBuffer.wrap(text), index, index + Math.abs(count),
        count >= 0, maxWidth, measuredWidth);
  }
  public int breakText(CharSequence text, int start, int end, boolean forward, float maxWidth, float[] measuredWidth) {
    return TextAdvances.fit(this, text, start, end, forward, maxWidth, measuredWidth);
  }

  public int getTextRunCursor(char[] text, int contextStart, int contextLength, boolean rtl,
                              int offset, int cursorOpt) {
    return getTextRunCursor(java.nio.CharBuffer.wrap(text), contextStart, contextStart + contextLength,
        rtl, offset, cursorOpt);
  }
  public int getTextRunCursor(CharSequence text, int contextStart, int contextEnd, boolean rtl,
                              int offset, int cursorOpt) {
    TextAdvances.check(text, contextStart, contextEnd, contextStart, contextEnd, offset);
    return TextAdvances.cursor(text, contextStart, contextEnd, offset, cursorOpt);
  }

  public float getTextRunAdvances(char[] text, int index, int count, int contextIndex, int contextCount,
                                  boolean rtl, float[] advances, int advancesIndex) {
    return getRunCharacterAdvance(text, index, index + count, contextIndex, contextIndex + contextCount,
        rtl, index + count, advances, advancesIndex);
  }
  public float getRunAdvance(char[] text, int start, int end, int contextStart, int contextEnd,
                             boolean rtl, int offset) {
    if (text != null && usesPlatformText())
      return TextAdvances.run(this, text, start, end, contextStart, contextEnd, rtl, offset, null, 0);
    return getRunAdvance(java.nio.CharBuffer.wrap(text), start, end, contextStart, contextEnd, rtl, offset);
  }
  public float getRunAdvance(CharSequence text, int start, int end, int contextStart, int contextEnd,
                             boolean rtl, int offset) {
    return getRunCharacterAdvance(text, start, end, contextStart, contextEnd, rtl, offset, null, 0);
  }
  public float getRunCharacterAdvance(char[] text, int start, int end, int contextStart, int contextEnd,
                                      boolean rtl, int offset, float[] advances, int advancesIndex) {
    if (text != null && usesPlatformText())
      return TextAdvances.run(this, text, start, end, contextStart, contextEnd, rtl, offset, advances, advancesIndex);
    return getRunCharacterAdvance(java.nio.CharBuffer.wrap(text), start, end, contextStart, contextEnd, rtl,
        offset, advances, advancesIndex);
  }
  public float getRunCharacterAdvance(CharSequence text, int start, int end, int contextStart, int contextEnd,
                                      boolean rtl, int offset, float[] advances, int advancesIndex) {
    return TextAdvances.run(this, text, start, end, contextStart, contextEnd, rtl, offset, advances, advancesIndex);
  }
  public int getOffsetForAdvance(char[] text, int start, int end, int contextStart, int contextEnd,
                                 boolean rtl, float advance) {
    if (text != null && usesPlatformText())
      return TextAdvances.offset(this, text, start, end, contextStart, contextEnd, rtl, advance);
    return getOffsetForAdvance(java.nio.CharBuffer.wrap(text), start, end, contextStart, contextEnd, rtl, advance);
  }
  public int getOffsetForAdvance(CharSequence text, int start, int end, int contextStart, int contextEnd,
                                 boolean rtl, float advance) {
    return TextAdvances.offset(this, text, start, end, contextStart, contextEnd, rtl, advance);
  }

  public boolean hasGlyph(String text) {
    if (!TextWidths.HOST_FONTS) return true;
    var font = font();
    Typeface.Scaled.prepareGlyphs(font, text);
    return font.canDisplayUpTo(text) < 0;
  }
  // Android's metrics are y-down from the baseline: ascent and top are negative.
  public static class FontMetrics {
    public float top, ascent, descent, bottom, leading;
  }
  public static class FontMetricsInt {
    public int top, ascent, descent, bottom, leading;
    private static int write(Paint paint, FontMetricsInt out) {
      if (paint.usesPlatformText()) {
        if (TextWidths.HOST_FONTS) return paint.metrics().write(out);
        if (out == null) return Math.round(paint.getFontMetrics(null));
      }
      // Preserve application overrides of either getFontMetrics overload.
      FontMetrics m = paint.getFontMetrics();
      if (out != null) {
        out.top = (int) Math.floor(m.top);
        out.ascent = Math.round(m.ascent);
        out.descent = Math.round(m.descent);
        out.bottom = (int) Math.ceil(m.bottom);
        out.leading = Math.round(m.leading);
      }
      return Math.round(m.descent - m.ascent + m.leading);
    }
  }
  public FontMetrics getFontMetrics() {
    var metrics = new FontMetrics();
    getFontMetrics(metrics);
    return metrics;
  }

  // Widgets query ascent, spacing and the integer metrics separately.
  // Cache immutable values by scaled font and flags. Caller-owned output
  // objects can be changed freely between queries.
  static final class Metrics {
    final float top, ascent, descent, bottom, leading;
    final float spacing;
    final int intTop, intAscent, intDescent, intBottom, intLeading, height;
    Metrics(float top, float ascent, float descent, float bottom, float leading) {
      this.top = top;
      this.ascent = ascent;
      this.descent = descent;
      this.bottom = bottom;
      this.leading = leading;
      intTop = (int) Math.floor(top);
      intAscent = Math.round(ascent);
      intDescent = Math.round(descent);
      intBottom = (int) Math.ceil(bottom);
      intLeading = Math.round(leading);
      spacing = descent - ascent + leading;
      height = Math.round(spacing);
    }
    int write(FontMetricsInt out) {
      if (out != null) {
        out.top = intTop;
        out.ascent = intAscent;
        out.descent = intDescent;
        out.bottom = intBottom;
        out.leading = intLeading;
      }
      return height;
    }
    static void bounds(Paint p, String text, int start, int end, Rect bounds) {
      String part = text.substring(start, end);
      if (!TextWidths.HOST_FONTS) {
        bounds.set(0, (int) Math.floor(-0.72f * p.size()), (int) Math.ceil(p.measureText(part)), 0);
        return;
      }
      if (part.isEmpty()) part = " ";
      var context = p.renderContext();
      var font = p.font();
      Typeface.Scaled.prepareGlyphs(font, part);
      var r = simpleText(part) && !font.hasLayoutAttributes()
          ? font.createGlyphVector(context, part).getVisualBounds()
          : new java.awt.font.TextLayout(part, font, context).getBounds();
      bounds.set((int) Math.floor(r.getMinX()), (int) Math.floor(r.getMinY()),
          (int) Math.ceil(r.getMaxX()), (int) Math.ceil(r.getMaxY()));
    }
    static float fallback(Paint p, FontMetrics metrics) {
      float s = p.size(), ascent = -0.928f * s, descent = 0.244f * s;
      if (metrics != null) {
        metrics.ascent = ascent;
        metrics.descent = descent;
        metrics.leading = 0;
        metrics.top = -1.056f * s;
        metrics.bottom = 0.271f * s;
      }
      return descent - ascent;
    }
    void write(FontMetrics metrics) {
      metrics.ascent = ascent;
      metrics.descent = descent;
      metrics.leading = leading;
      metrics.top = top;
      metrics.bottom = bottom;
    }
    static Metrics get(Typeface.Scaled scaled, int flags) {
      // The metrics are immutable. A stale or missing entry only costs
      // a second check while holding the lock for this scaled font.
      Metrics[] metrics = scaled.metrics;
      Metrics result = metrics == null ? null : metrics[flags];
      return result == null ? remember(scaled, flags) : result;
    }
    private static Metrics remember(Typeface.Scaled scaled, int flags) {
      synchronized (scaled) {
        Metrics[] metrics = scaled.metrics;
        if (metrics == null) scaled.metrics = metrics = new Metrics[4];
        if (metrics[flags] == null) metrics[flags] = create(scaled.host, TextWidths.CONTEXTS[flags]);
        return metrics[flags];
      }
    }
    static Metrics create(java.awt.Font font, FontRenderContext context) {
      var line = font.getLineMetrics("Ag", context);
      var max = font.getMaxCharBounds(context);
      float ascent = -line.getAscent(), descent = line.getDescent();
      return new Metrics(Math.min(ascent, (float) max.getMinY()), ascent, descent,
          Math.max(descent, (float) max.getMaxY()), line.getLeading());
    }
  }

  private Metrics metrics() {
    Metrics value = measured;
    if (value == null) measured = value = Metrics.get(scaled(), textFlags());
    return value;
  }

  public float getFontMetrics(FontMetrics metrics) {
    if (!TextWidths.HOST_FONTS) return Metrics.fallback(this, metrics);
    Metrics cached = metrics();
    if (metrics != null) cached.write(metrics);
    return cached.spacing;
  }
  public FontMetricsInt getFontMetricsInt() {
    var metrics = new FontMetricsInt();
    getFontMetricsInt(metrics);
    return metrics;
  }
  public int getFontMetricsInt(FontMetricsInt metrics) {
    return FontMetricsInt.write(this, metrics);
  }
  public float ascent() {
    return TextWidths.HOST_FONTS ? metrics().ascent : -0.928f * size();
  }
  public float descent() {
    return TextWidths.HOST_FONTS ? metrics().descent : 0.244f * size();
  }
  public float getFontSpacing() { return getFontMetrics(null); }
  private float strokeWidth, strokeMiter;
  private PathEffect pathEffect;
  private BasicStroke stroke;

  public void setStrokeWidth(float width) {
    if (!(width >= 0) || width == strokeWidth) return;
    strokeWidth = width;
    stroke = null;
  }
  public float getStrokeWidth() { return strokeWidth; }
  public void setStrokeMiter(float miter) {
    if (!(miter >= 0) || miter == strokeMiter) return;
    strokeMiter = miter;
    stroke = null;
  }
  public float getStrokeMiter() { return strokeMiter; }
  public PathEffect getPathEffect() { return pathEffect; }
  public PathEffect setPathEffect(PathEffect effect) {
    if (pathEffect != effect) {
      pathEffect = effect;
      stroke = null;
    }
    return effect;
  }
  // BasicStroke is immutable. A Paint copy can keep the same stroke until
  // either paint changes a geometric property, independently of its color.
  BasicStroke stroke() {
    if (stroke == null) stroke = Strokes.create(this);
    return stroke;
  }
  public boolean getFillPath(Path src, Path dst) { return Strokes.fill(this, src, dst); }

  private static final class Strokes {
    static BasicStroke create(Paint p) {
      int ends = switch (p.cap) {
        case ROUND -> BasicStroke.CAP_ROUND;
        case SQUARE -> BasicStroke.CAP_SQUARE;
        default -> BasicStroke.CAP_BUTT;
      };
      int corners = switch (p.join) {
        case ROUND -> BasicStroke.JOIN_ROUND;
        case BEVEL -> BasicStroke.JOIN_BEVEL;
        default -> p.strokeMiter <= 1 ? BasicStroke.JOIN_BEVEL : BasicStroke.JOIN_MITER;
      };
      DashPathEffect dash = p.pathEffect instanceof DashPathEffect d ? d : null;
      return new BasicStroke(p.strokeWidth, ends, corners, Math.max(1f, p.strokeMiter),
          dash == null ? null : dash.intervals, dash == null ? 0 : dash.phase);
    }
    static boolean fill(Paint p, Path src, Path dst) {
      if (p.style == Style.FILL || p.strokeWidth == 0) {
        dst.set(src);
        return p.style != Style.STROKE;
      }
      if (!src.data().finite()) {
        dst.rewind();
        return true;
      }
      java.awt.Shape shape = p.stroke().createStrokedShape(src.shape());
      if (p.style == Style.FILL_AND_STROKE) {
        Path border = new Path();
        PathGeometry.append(border, shape);
        dst.op(src, border, Path.Op.UNION);
      } else {
        dst.rewind();
        PathGeometry.append(dst, shape);
      }
      return true;
    }
  }
  public void setARGB(int a, int r, int g, int b) { setColor((a << 24) | (r << 16) | (g << 8) | b); }
}
