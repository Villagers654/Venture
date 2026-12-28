package com.venture.runtime;

import android.content.pm.PackageManager.Property;
import java.util.ArrayList;
import java.util.EnumMap;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/** The installed package's &lt;property&gt; entries, populated only during manifest parsing. */
public final class ManifestProperties {
  public enum Kind { APPLICATION, ACTIVITY, PROVIDER, RECEIVER, SERVICE }

  // Android's lookup order when one class is used for multiple component types.
  private static final Kind[] COMPONENTS = {Kind.ACTIVITY, Kind.PROVIDER, Kind.RECEIVER, Kind.SERVICE};

  // No maps for manifests without properties. Each name maps to its owners
  // in declaration order. A later declaration on the same owner replaces it.
  private EnumMap<Kind, Map<String, Map<String, Property>>> groups;

  void add(Kind kind, Property property) {
    if (groups == null) groups = new EnumMap<>(Kind.class);
    groups.computeIfAbsent(kind, k -> new HashMap<>())
        .computeIfAbsent(property.getName(), n -> new LinkedHashMap<>())
        .put(property.getClassName(), property);
  }

  private Map<String, Property> owners(Kind kind, String name) {
    var names = groups == null ? null : groups.get(kind);
    return names == null ? null : names.get(name);
  }

  public Property get(String name, String className) {
    if (groups == null) return null;
    if (className == null) {
      var values = owners(Kind.APPLICATION, name);
      return values == null ? null : values.get(null);
    }
    for (Kind kind : COMPONENTS) {
      var values = owners(kind, name);
      if (values == null) continue;
      Property property = values.get(className);
      if (property != null) return property;
    }
    return null;
  }

  public List<Property> query(Kind kind, String name) {
    var values = owners(kind, java.util.Objects.requireNonNull(name));
    return values == null ? List.of() : new ArrayList<>(values.values());
  }
}
