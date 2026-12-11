package org.apache.http.message;
public class BasicHeader implements org.apache.http.Header, Cloneable, java.io.Serializable {
  private final String name, value;
  public BasicHeader(String name, String value) {
    if (name == null) throw new IllegalArgumentException("Name may not be null");
    this.name = name;
    this.value = value;
  }
  public String getName() { return name; }
  public String getValue() { return value; }
  @Override public String toString() { return name + ": " + (value == null ? "" : value); }
  @Override public Object clone() throws CloneNotSupportedException { return super.clone(); }
}
