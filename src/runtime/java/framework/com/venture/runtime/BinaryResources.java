package com.venture.runtime;

import java.io.IOException;
import java.nio.*;
import java.nio.charset.StandardCharsets;
import java.util.*;
import org.xmlpull.v1.XmlPullParser;
import org.xmlpull.v1.XmlPullParserException;

/**
 * Android ResChunk_header / ResStringPool_header, ResourceTypes.h (AOSP android-12.1).
 * Bounds are checked before following offsets: APK content is not trusted memory.
 */
public final class BinaryResources {
  final ByteBuffer bytes;
  public BinaryResources(byte[] data) {
    bytes = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN);
  }
  int u16(int p) {
    check(p, 2);
    return Short.toUnsignedInt(bytes.getShort(p));
  }
  int i32(int p) {
    check(p, 4);
    return bytes.getInt(p);
  }
  int u8(int p) {
    check(p, 1);
    return Byte.toUnsignedInt(bytes.get(p));
  }
  void check(int p, int n) {
    if (p < 0 || n < 0 || p > bytes.limit() - n)
      throw new IllegalArgumentException("Truncated Android resource at " + p);
  }
  int end(int p) {
    int size = i32(p + 4);
    if (size < 8 || u16(p + 2) < 8 || u16(p + 2) > size)
      throw new IllegalArgumentException("Invalid resource chunk");
    check(p, size);
    return p + size;
  }
  String[] strings(int p) {
    int end = end(p), count = i32(p + 8), flags = i32(p + 16), start = i32(p + 20),
        header = u16(p + 2);
    if (count < 0 || count > (end - p - header) / 4)
      throw new IllegalArgumentException("Invalid string pool count");
    String[] out = new String[count];
    for (int i = 0; i < count; i++) {
      int at = p + start + i32(p + header + 4 * i);
      int[] cursor = {at};
      if ((flags & 256) != 0) {
        length8(cursor);
        int n = length8(cursor);
        check(cursor[0], n);
        if (cursor[0] + n >= end)
          throw new IllegalArgumentException("String outside pool");
        out[i] = new String(bytes.array(), cursor[0], n, StandardCharsets.UTF_8);
      } else {
        int n = u16(cursor[0]);
        cursor[0] += 2;
        if ((n & 0x8000) != 0) {
          n = ((n & 0x7fff) << 16) | u16(cursor[0]);
          cursor[0] += 2;
        }
        if (n < 0 || n > (end - cursor[0]) / 2)
          throw new IllegalArgumentException("String outside pool");
        out[i] = new String(bytes.array(), cursor[0], n * 2, StandardCharsets.UTF_16LE);
      }
    }
    return out;
  }
  int length8(int[] at) {
    int n = u8(at[0]++);
    if ((n & 128) != 0)
      n = ((n & 127) << 8) | u8(at[0]++);
    return n;
  }
  static String string(String[] pool, int index) {
    if (index == -1)
      return "";
    if (index < 0 || index >= pool.length)
      throw new IllegalArgumentException("Bad string index");
    return pool[index];
  }
  public record Value(int type, int data, String text) {
    public Object object() {
      return switch (type) {
        case 3 -> text;
        case 18 -> data != 0;
        default -> data;
      };
    }
    public String encoded() {
      return switch (type) {
        case 1 -> "@0x" + Integer.toHexString(data);
        case 2 -> "?0x" + Integer.toHexString(data);
        case 3 -> text;
        case 18 -> String.valueOf(data != 0);
        default -> String.valueOf(data);
      };
    }
  }
  public static final class Node {
    public final String name;
    public final Map<String, Value> attributes = new LinkedHashMap<>();
    public final List<Node> children = new ArrayList<>();
    public final List<Attribute> orderedAttributes = new ArrayList<>();
    public String text = "";
    Node(String name) {
      this.name = name;
    }
    // Do not expose a cached XML tree through an editable placeholder.
    // Attribute records and their strings are immutable.
    public Node copy() {
      var copy = new Node(name);
      copy.text = text;
      copy.attributes.putAll(attributes);
      copy.orderedAttributes.addAll(orderedAttributes);
      for (Node child : children) copy.children.add(child.copy());
      return copy;
    }
    public String text(String key, String fallback) {
      Value v = attributes.get(key);
      return v == null ? fallback : v.encoded();
    }
    public int integer(String key, int fallback) {
      Value v = attributes.get(key);
      return v == null ? fallback : v.data;
    }
    public Node child(String tag) {
      for (var child : children) if (child.name.equals(tag)) return child;
      return null;
    }
  }
  public record Attribute(String namespace, String name, int resourceId, Value value) {}
  /** Read exactly one element and leave the parser on its matching end tag.
   *  A ResourceXmlParser already has the original typed attributes. */
  public static Node readElement(XmlPullParser parser)
      throws IOException, XmlPullParserException {
    if (parser.getEventType() != XmlPullParser.START_TAG)
      throw new XmlPullParserException("Expected a start tag", parser, null);
    Node compiled = parser instanceof ResourceXmlParser xml ? xml.currentElement() : null;
    int depth = parser.getDepth();
    Node root = compiled != null ? compiled : plainTag(parser);
    ArrayDeque<Node> parents = compiled == null ? new ArrayDeque<>() : null;
    Node current = root;
    for (;;) {
      int token = parser.next();
      if (token == XmlPullParser.END_DOCUMENT)
        throw new XmlPullParserException("Missing end tag for " + root.name);
      if (token == XmlPullParser.END_TAG && parser.getDepth() == depth) return root;
      if (compiled != null) continue;
      if (token == XmlPullParser.START_TAG) {
        parents.push(current);
        current = plainTag(parser);
        parents.peek().children.add(current);
      } else if (token == XmlPullParser.END_TAG) {
        current = parents.pop();
      } else if (token == XmlPullParser.TEXT && !parser.isWhitespace()) {
        current.text += parser.getText();
      }
    }
  }
  private static Node plainTag(XmlPullParser parser) {
    Node node = new Node(parser.getName());
    for (int i = 0; i < parser.getAttributeCount(); ++i) {
      String name = parser.getAttributeName(i);
      String namespace = parser.getAttributeNamespace(i);
      if (name.startsWith("xmlns:") || name.equals("xmlns")) continue;
      if (name.startsWith("android:")) {
        name = name.substring(8);
        namespace = "http://schemas.android.com/apk/res/android";
      }
      if (namespace == null) namespace = "";
      int id = parser instanceof android.util.AttributeSet set ? set.getAttributeNameResource(i) : 0;
      Value value = new Value(3, 0, parser.getAttributeValue(i));
      node.orderedAttributes.add(new Attribute(namespace, name, id, value));
      if (namespace.isEmpty() || namespace.equals("http://schemas.android.com/apk/res/android"))
        node.attributes.put(name, value);
    }
    return node;
  }
  // Both the packaged-color translation and the parser use ResXMLTree_attrExt.
  private int attributeStart(int ext, int end) {
    int count = u16(ext + 12), size = u16(ext + 10), start = ext + u16(ext + 8);
    if (size < 20 || start < ext || count > (end - start) / size)
      throw new IllegalArgumentException("Bad XML attributes");
    return start;
  }

  // Each SystemAssets read returns its own byte array. Keep framework XML,
  // including raw reads and layouts, consistent with its rebased color IDs.
  static void rebaseFrameworkColors(byte[] data) {
    BinaryResources r = new BinaryResources(data);
    if (data.length < 8 || r.u16(0) != 3) return;
    for (int p = r.u16(2), end = r.end(0); p < end; p = r.end(p)) {
      if (r.u16(p) != 0x102) continue;
      int ext = p + r.u16(p + 2);
      int start = r.attributeStart(ext, r.end(p)), size = r.u16(ext + 10), count = r.u16(ext + 12);
      for (int i = 0; i < count; i++) {
        int at = start + i * size, type = r.u8(at + 15);
        if (type == 1 || type == 7) r.bytes.putInt(at + 16, SystemAssets.packagedId(r.i32(at + 16)));
      }
    }
  }

  public static Node xml(byte[] data) {
    return xml(data, true);
  }
  // PackageModel only looks up attributes by name. Keep XML validation
  // identical, without building a second ordered list for every element.
  static Node manifest(byte[] data) {
    return xml(data, false);
  }
  private static Node xml(byte[] data, boolean ordered) {
    BinaryResources r = new BinaryResources(data);
    if (r.u16(0) != 3)
      throw new IllegalArgumentException("Not Android binary XML");
    String[] pool = {};
    int[] resourceIds = {};
    Deque<Node> stack = new ArrayDeque<>();
    Node root = null;
    for (int p = r.u16(2), end = r.end(0); p < end;) {
      int next = r.end(p), type = r.u16(p);
      if (type == 1)
        pool = r.strings(p);
      else if (type == 0x180) {
        int count = (next - p - r.u16(p + 2)) / 4;
        resourceIds = new int[count];
        for (int i = 0; i < count; i++) resourceIds[i] = r.i32(p + r.u16(p + 2) + i * 4);
      } else if (type == 0x102) {
        int ext = p + r.u16(p + 2);
        Node node = new Node(string(pool, r.i32(ext + 4)));
        int start = r.attributeStart(ext, next), size = r.u16(ext + 10), count = r.u16(ext + 12);
        for (int i = 0; i < count; i++) {
          int a = start + i * size, t = r.u8(a + 15), v = r.i32(a + 16);
          String raw = string(pool, r.i32(a + 8));
          int nameIndex = r.i32(a + 4);
          String name = string(pool, nameIndex);
          Value value = new Value(t, v, t == 3 ? string(pool, v) : raw);
          node.attributes.put(name, value);
          String namespace = string(pool, r.i32(a));
          if (ordered) node.orderedAttributes.add(new Attribute(namespace, name,
              nameIndex < resourceIds.length ? resourceIds[nameIndex] : 0, value));
        }
        if (stack.isEmpty()) {
          if (root != null)
            throw new IllegalArgumentException("Multiple XML roots");
          root = node;
        } else
          stack.peek().children.add(node);
        stack.push(node);
      } else if (type == 0x103) {
        if (stack.isEmpty())
          throw new IllegalArgumentException("Unbalanced XML");
        stack.pop();
      } else if (type == 0x104 && !stack.isEmpty())
        stack.peek().text += string(pool, r.i32(p + r.u16(p + 2)));
      p = next;
    }
    if (root == null || !stack.isEmpty())
      throw new IllegalArgumentException("Unclosed XML");
    return root;
  }
}
