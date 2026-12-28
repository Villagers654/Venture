package com.venture.runtime;

import android.content.res.XmlResourceParser;
import android.content.res.Resources;
import android.util.AttributeSet;
import android.util.TypedValue;
import java.io.IOException;
import java.io.Reader;
import java.util.*;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

/** KXml token stream over compiled XML with its original resource attribute IDs. */
public final class ResourceXmlParser extends org.kxml2.io.KXmlParser implements XmlResourceParser {
  private List<BinaryResources.Node> elements;
  private boolean shared;
  private int index, sourceId;
  public int sourceId() { return sourceId; }
  public BinaryResources.Node currentElement() {
    if (shared && index > 0 && index <= elements.size()) {
      // A node may be edited by the inflater. Detach the entire tree on
      // first exposure so a retained parent's children stay the same objects
      // as the elements returned by subsequent cursor positions.
      var root = elements.get(0).copy();
      elements.clear();
      collect(root, null, elements);
      shared = false;
    }
    return current();
  }
  private BinaryResources.Node current() {
    return elements != null && index > 0 && index <= elements.size() ? elements.get(index - 1) : null;
  }
  private int track(int token) {
    if (token == START_TAG && elements != null) ++index;
    return token;
  }
  @Override public int next() throws IOException, XmlPullParserException { return track(super.next()); }
  @Override public int nextToken() throws IOException, XmlPullParserException { return track(super.nextToken()); }
  @Override public void setInput(Reader input) throws XmlPullParserException {
    elements = null;
    shared = false;
    sourceId = index = 0;
    super.setInput(input);
  }
  public ResourceXmlParser(byte[] bytes) {
    this(bytes, null);
  }
  public ResourceXmlParser(byte[] bytes, Resources animationResources) {
    this(bytes, animationResources, 0);
  }
  public ResourceXmlParser(byte[] bytes, Resources animationResources, int sourceId) {
    this(bytes, animationResources, sourceId, null);
  }
  private ResourceXmlParser(byte[] bytes, Resources animationResources, int sourceId, BinaryResources.Node root) {
    try {
      setFeature(FEATURE_PROCESS_NAMESPACES, true);
      boolean cached = root != null;
      if (!cached && compiled(bytes)) root = BinaryResources.xml(bytes);
      if (root != null) {
        StringBuilder xml = new StringBuilder();
        Map<String, String> namespaces = new LinkedHashMap<>();
        List<BinaryResources.Node> tags = new ArrayList<>();
        collect(root, namespaces, tags);
        append(root, xml, namespaces, true, animationResources);
        setInput(new java.io.StringReader(xml.toString()));
        elements = tags;
        shared = cached;
      } else
        setInput(new java.io.ByteArrayInputStream(bytes), "UTF-8");
      this.sourceId = sourceId;
    } catch (XmlPullParserException e) {
      throw new IllegalArgumentException(e);
    }
  }
  private static boolean compiled(byte[] bytes) {
    return bytes.length >= 2 && bytes[0] == 3 && bytes[1] == 0;
  }

  /** Parsed once, kept private. Even currentElement() exposes an editable tree. */
  public static final class Document {
    private final BinaryResources.Node root;
    private final byte[] plain;
    private volatile BinaryResources.Node[] events;
    public Document(byte[] data, boolean parse) {
      root = parse && ResourceXmlParser.compiled(data) ? BinaryResources.xml(data) : null;
      plain = root == null ? data : null;
    }
    public boolean binary() { return root != null || compiled(plain); }
    public Document parsed() { return root != null ? this : new Document(plain, true); }
    public ResourceXmlParser parser(Resources resources, int id) {
      return new ResourceXmlParser(plain, resources, id, root);
    }
    public AnimationTags animation(Resources resources, int id) {
      if (root == null) return new AnimationTags(parser(resources, id));
      var tags = events;
      if (tags == null) {
        var flat = new ArrayList<BinaryResources.Node>();
        if (!visit(root, flat)) return new AnimationTags(parser(resources, id));
        events = tags = flat.toArray(BinaryResources.Node[]::new);
      }
      return new AnimationTags(tags, resources, id);
    }
    private static boolean visit(BinaryResources.Node node, List<BinaryResources.Node> tags) {
      // Leave mixed content and its diagnostics to the public XML parser.
      if (!node.text.isBlank()) return false;
      tags.add(node);
      for (var child : node.children)
        if (!visit(child, tags)) return false;
      tags.add(null);  // end tag
      return true;
    }
  }

  // Animation loaders consume only start and end tags. Keep their cursor
  // separate from the public XML parser and its full token semantics.
  public static final class AnimationTags implements AutoCloseable {
    private final XmlResourceParser xml;
    private final BinaryResources.Node[] events;
    private final Resources resources;
    private final int sourceId;
    private int index;
    private BinaryResources.Node element;
    private AnimationAttributes attributes;
    public AnimationTags(XmlResourceParser xml) {
      this.xml = xml;
      events = null;
      resources = null;
      sourceId = 0;
    }
    private AnimationTags(BinaryResources.Node[] events, Resources resources, int id) {
      xml = null;
      this.events = events;
      this.resources = resources;
      sourceId = id;
    }
    public int nextTag() throws XmlPullParserException, IOException {
      if (xml != null) return xml.nextTag();
      if (index >= events.length) throw new XmlPullParserException("No more animation tags");
      element = events[index++];
      attributes = null;
      return element == null ? END_TAG : START_TAG;
    }
    public String getName() { return xml != null ? xml.getName() : element.name; }
    public AttributeSet attributes() {
      if (xml != null) return xml;
      if (attributes == null) attributes = new AnimationAttributes(element, resources, sourceId);
      return attributes;
    }
    @Override public void close() {
      if (xml != null) xml.close();
    }
  }

  // TypedArray reads the compiled values by resource ID. Tween animations
  // and interpolators read text, including references and dimension units.
  private static final class AnimationAttributes extends LayoutAttributes {
    private final Resources resources;
    AnimationAttributes(BinaryResources.Node original, Resources resources, int id) {
      super(new BinaryResources.Node(original.name), id);
      this.resources = resources;
      // The app can keep an AttributeSet. Its writable node and attribute
      // lookup positions must never be shared with another inflation.
      for (var attr : original.orderedAttributes) {
        node.orderedAttributes.add(attr);
        if (attr.name().equals("style")) node.attributes.put("style", attr.value());
      }
    }
    @Override public String getAttributeValue(int i) {
      return i < 0 ? null : attributeText(node.orderedAttributes.get(i), resources);
    }
    @Override public boolean getAttributeBooleanValue(int i, boolean def) {
      if (i < 0) return def;
      var value = node.orderedAttributes.get(i).value();
      if (value.type() == TypedValue.TYPE_INT_BOOLEAN) return value.data() != 0;
      String s = getAttributeValue(i);
      return s == null ? def : Boolean.parseBoolean(s);
    }
    @Override public int getAttributeResourceValue(int i, int def) {
      String s = getAttributeValue(i);
      return s != null && s.startsWith("@") ? integer(s, def) : def;
    }
    @Override public int getAttributeIntValue(int i, int def) {
      if (i < 0) return def;
      var value = node.orderedAttributes.get(i).value();
      if (value.type() == TypedValue.TYPE_INT_DEC || value.type() == TypedValue.TYPE_INT_HEX) return value.data();
      return integer(getAttributeValue(i), def);
    }
    @Override public float getAttributeFloatValue(int i, float def) {
      if (i < 0) return def;
      var value = node.orderedAttributes.get(i).value();
      if (value.type() == TypedValue.TYPE_FLOAT) return Float.intBitsToFloat(value.data());
      String s = getAttributeValue(i);
      if (s == null) return def;
      try {
        return Float.parseFloat(s);
      } catch (NumberFormatException e) {
        return def;
      }
    }
  }

  private void collect(BinaryResources.Node n, Map<String, String> namespaces, List<BinaryResources.Node> tags) {
    tags.add(n);
    if (namespaces != null) {
      for (var a : n.orderedAttributes) {
        if (!a.namespace().isEmpty())
          namespaces.computeIfAbsent(a.namespace(), k -> "ns" + namespaces.size());
      }
    }
    for (var c : n.children) collect(c, namespaces, tags);
  }
  private static String escape(String value) {
    return value.replace("&", "&amp;")
        .replace("<", "&lt;")
        .replace("\"", "&quot;")
        .replace("\r", "&#13;")
        .replace("\n", "&#10;");
  }
  // Preserve float, dimension and fraction units when inflating compiled animations.
  private static String attributeText(BinaryResources.Attribute attr, Resources resources) {
    var v = attr.value();
    if (resources == null) return v.encoded();
    if (v.type() == TypedValue.TYPE_REFERENCE && v.data() != 0 && !attr.name().equals("interpolator")) {
      var value = new TypedValue();
      resources.getValue(v.data(), value, true);
      v = new BinaryResources.Value(value.type, value.data,
          value.string == null ? null : value.string.toString());
    }
    return switch (v.type()) {
      case TypedValue.TYPE_FLOAT -> Float.toString(Float.intBitsToFloat(v.data()));
      case TypedValue.TYPE_DIMENSION ->
          Float.toString(TypedValue.complexToDimension(v.data(), resources.getDisplayMetrics()));
      case TypedValue.TYPE_FRACTION -> TypedValue.complexToFloat(v.data()) * 100
          + ((v.data() & 15) == 1 ? "%p" : "%");
      default -> v.encoded();
    };
  }
  private static void append(
      BinaryResources.Node n, StringBuilder xml, Map<String, String> namespaces, boolean root, Resources resources) {
    xml.append('<').append(n.name);
    if (root)
      for (var e : namespaces.entrySet())
        xml.append(" xmlns:")
            .append(e.getValue())
            .append("=\"")
            .append(escape(e.getKey()))
            .append('"');
    for (var a : n.orderedAttributes) {
      xml.append(' ');
      if (!a.namespace().isEmpty())
        xml.append(namespaces.get(a.namespace())).append(':');
      xml.append(a.name()).append("=\"").append(escape(attributeText(a, resources))).append('"');
    }
    xml.append('>').append(escape(n.text));
    for (var child : n.children) append(child, xml, namespaces, false, resources);
    xml.append("</").append(n.name).append('>');
  }
  public void close() {
    try {
      setInput((Reader) null);
    } catch (XmlPullParserException e) {
      throw new IllegalStateException(e);
    }
  }
  public int getAttributeNameResource(int i) {
    var node = current();
    return node != null && i >= 0 && i < getAttributeCount() && i < node.orderedAttributes.size()
        ? node.orderedAttributes.get(i).resourceId() : 0;
  }
  private static int integer(String s, int def) {
    if (s == null)
      return def;
    try {
      if (s.startsWith("@") || s.startsWith("?"))
        s = s.substring(1);
      return (int) Long.decode(s).longValue();
    } catch (NumberFormatException e) {
      return def;
    }
  }
  private static int option(String value, String[] options, int def) {
    for (int i = 0; i < options.length; i++)
      if (options[i].equals(value))
        return i;
    return def;
  }
  public int getAttributeListValue(String ns, String name, String[] options, int def) {
    return option(getAttributeValue(ns, name), options, def);
  }
  public boolean getAttributeBooleanValue(String ns, String name, boolean def) {
    String s = getAttributeValue(ns, name);
    return s == null ? def : Boolean.parseBoolean(s);
  }
  public int getAttributeResourceValue(String ns, String name, int def) {
    String s = getAttributeValue(ns, name);
    return s != null && s.startsWith("@") ? integer(s, def) : def;
  }
  public int getAttributeIntValue(String ns, String name, int def) {
    return integer(getAttributeValue(ns, name), def);
  }
  public int getAttributeUnsignedIntValue(String ns, String name, int def) {
    int v = getAttributeIntValue(ns, name, def);
    return v < 0 ? def : v;
  }
  public float getAttributeFloatValue(String ns, String name, float def) {
    try {
      return Float.parseFloat(getAttributeValue(ns, name));
    } catch (NullPointerException | NumberFormatException e) {
      return def;
    }
  }
  public int getAttributeListValue(int i, String[] options, int def) {
    return option(getAttributeValue(i), options, def);
  }
  public boolean getAttributeBooleanValue(int i, boolean def) {
    String s = getAttributeValue(i);
    return s == null ? def : Boolean.parseBoolean(s);
  }
  public int getAttributeResourceValue(int i, int def) {
    String s = getAttributeValue(i);
    return s != null && s.startsWith("@") ? integer(s, def) : def;
  }
  public int getAttributeIntValue(int i, int def) {
    return integer(getAttributeValue(i), def);
  }
  public int getAttributeUnsignedIntValue(int i, int def) {
    int v = getAttributeIntValue(i, def);
    return v < 0 ? def : v;
  }
  public float getAttributeFloatValue(int i, float def) {
    try {
      return Float.parseFloat(getAttributeValue(i));
    } catch (NullPointerException | NumberFormatException e) {
      return def;
    }
  }
  public String getIdAttribute() {
    return getAttributeValue("http://schemas.android.com/apk/res/android", "id");
  }
  public String getClassAttribute() {
    return getAttributeValue(null, "class");
  }
  public int getIdAttributeResourceValue(int def) {
    return integer(getIdAttribute(), def);
  }
  public int getStyleAttribute() {
    String value = getAttributeValue(null, "style");
    return value != null && (value.startsWith("@") || value.startsWith("?")) ? integer(value, 0) : 0;
  }
}
