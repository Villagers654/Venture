package org.apache.http.message;
public class BasicNameValuePair implements org.apache.http.NameValuePair, Cloneable, java.io.Serializable {
  private final String name, value;
  public BasicNameValuePair(String name, String value) {
    if (name == null) throw new IllegalArgumentException("Name may not be null");
    this.name = name;
    this.value = value;
  }
  public String getName() { return name; }
  public String getValue() { return value; }
  @Override public String toString() { return value == null ? name : name + "=" + value; }
  @Override public boolean equals(Object o) {
    return o instanceof BasicNameValuePair p && name.equals(p.name) && java.util.Objects.equals(value, p.value);
  }
  @Override public int hashCode() { return java.util.Objects.hash(name, value); }
  @Override public Object clone() throws CloneNotSupportedException { return super.clone(); }
}
