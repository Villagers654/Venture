package com.venture.runtime;

import android.content.pm.*;
import android.content.*;
import android.os.Bundle;
import com.venture.runtime.ManifestProperties.Kind;
import java.util.*;

/**
 * Installed APK metadata, parsed from its original binary AndroidManifest.xml.
 */
public final class PackageModel {
  public final ManifestProperties properties = new ManifestProperties();
  public final PackageInfo info = new PackageInfo();
  public final List<ActivityInfo> activities = new ArrayList<>();
  private sealed interface DeclaredFilter {}
  public record ActivityFilter(ActivityInfo activity, Set<String> actions, Set<String> categories,
                               boolean hasData, int priority) implements DeclaredFilter {}
  public final List<ActivityFilter> activityFilters = new ArrayList<>();
  private final Map<ActivityFilter, IntentFilter> matchers = new IdentityHashMap<>();
  public final List<ProviderInfo> providers = new ArrayList<>();
  public final List<ServiceInfo> services = new ArrayList<>();
  // Declared receivers can be queried even without a live broadcast service.
  public final List<ActivityInfo> receivers = new ArrayList<>();
  public record ServiceFilter(ServiceInfo service, IntentFilter filter) implements DeclaredFilter {}
  public final List<ServiceFilter> serviceFilters = new ArrayList<>();
  private record ComponentFilter(ComponentInfo component, IntentFilter filter) implements DeclaredFilter {}
  private final List<ComponentFilter> receiverFilters = new ArrayList<>();
  private final List<ComponentFilter> providerFilters = new ArrayList<>();
  public final Set<String> permissions = new HashSet<>();
  // <permission> defines metadata. Only <uses-permission> adds a request.
  private final Map<String, PermissionInfo> definitions = new HashMap<>();
  public PermissionInfo definedPermission(String name) {
    var definition = definitions.get(name);
    if (definition == null) return null;
    var copy = new PermissionInfo(definition);
    copy.labelRes = definition.labelRes;
    return copy;
  }
  public String launcher;
  public PackageModel(byte[] binary) {
    this(BinaryResources.manifest(binary));
  }
  public PackageModel(byte[] binary, byte[] resources) {
    this(BinaryResources.manifest(binary), new java.util.function.IntFunction<BinaryResources.Value>() {
      private ResourceTable table;
      public BinaryResources.Value apply(int id) {
        if ((id >>> 24) == 1) return SystemAssets.table().nonConfigurationValue(id);
        if (table == null) table = new ResourceTable(resources);
        return table.nonConfigurationValue(id);
      }
    });
  }
  public PackageModel(BinaryResources.Node manifest) {
    this(manifest, id -> { throw new IllegalArgumentException("Manifest resources unavailable"); });
  }
  public PackageModel(BinaryResources.Node manifest, java.util.function.IntFunction<BinaryResources.Value> resources) {
    info.packageName = manifest.text("package", "");
    info.versionCode = manifest.integer("versionCode", 0);
    info.versionName = manifest.text("versionName", "");
    ApplicationInfo app = new ApplicationInfo();
    info.applicationInfo = app;
    app.packageName = info.packageName;
    BinaryResources.Node sdk = manifest.child("uses-sdk");
    app.targetSdkVersion = sdk == null ? 1 : sdk.integer("targetSdkVersion", 1);
    app.minSdkVersion = sdk == null ? 1 : sdk.integer("minSdkVersion", 1);
    var features = new java.util.ArrayList<android.content.pm.FeatureInfo>();
    for (var n : manifest.children)
      if (n.name.equals("uses-permission"))
        permissions.add(n.text("name", ""));
      else if (n.name.equals("permission")) {
        String name = n.text("name", "");
        if (name.isEmpty() || name.startsWith("android.permission.")) continue;
        var declared = new PermissionInfo();
        declared.name = name;
        declared.packageName = info.packageName;
        declared.group = n.text("permissionGroup", null);
        declared.protectionLevel = n.integer("protectionLevel", PermissionInfo.PROTECTION_NORMAL);
        label(declared, n);
        definitions.putIfAbsent(name, declared);
      } else if (n.name.equals("uses-feature")) {
        // Unity reads these (GET_CONFIGURATIONS) to enable the Quest system keyboard
        // (oculus.software.overlay_keyboard); without them it reported the keyboard
        // disabled and name entry never opened (Pinball Universe, #160).
        var feature = new android.content.pm.FeatureInfo();
        feature.name = n.text("name", null);
        feature.version = n.integer("version", 0);
        if (feature.name == null) feature.reqGlEsVersion = n.integer("glEsVersion", 0);
        if (n.integer("required", 1) != 0) feature.flags = android.content.pm.FeatureInfo.FLAG_REQUIRED;
        features.add(feature);
      }
    info.reqFeatures = features.isEmpty() ? null : features.toArray(android.content.pm.FeatureInfo[] ::new);
    // Android's split permission (platform.xml <split-permission>, no target SDK limit): an app
    // that declares WRITE_EXTERNAL_STORAGE also holds READ_EXTERNAL_STORAGE. Skybox VR declares
    // only WRITE, requests READ, and quit on the denial (#198).
    if (permissions.contains("android.permission.WRITE_EXTERNAL_STORAGE"))
      permissions.add("android.permission.READ_EXTERNAL_STORAGE");
    BinaryResources.Node application = manifest.child("application");
    if (application == null)
      throw new IllegalArgumentException("Manifest has no application");
    app.className = qualified(application.text("name", "android.app.Application"));
    app.name = app.className;
    app.enabled = application.integer("enabled", 1) != 0;
    app.processName = processName(application.text("process", info.packageName));
    app.metaData = metadata(application, resources, Kind.APPLICATION, null);
    label(app, application);
    app.theme = application.integer("theme", 0);
    app.flags = application.integer("debuggable", 0) != 0 ? ApplicationInfo.FLAG_DEBUGGABLE : 0;
    // The manifest flags framework code reads (a view's RTL and text alignment
    // resolution needs supportsRtl; AOSP's defaults otherwise).
    if (application.integer("hasCode", 1) != 0) app.flags |= ApplicationInfo.FLAG_HAS_CODE;
    if (application.integer("allowBackup", 1) != 0) app.flags |= ApplicationInfo.FLAG_ALLOW_BACKUP;
    if (application.integer("largeHeap", 0) != 0) app.flags |= ApplicationInfo.FLAG_LARGE_HEAP;
    if (application.integer("supportsRtl", 0) != 0) app.flags |= ApplicationInfo.FLAG_SUPPORTS_RTL;
    if (application.integer("hardwareAccelerated", app.targetSdkVersion >= 14 ? 1 : 0) != 0)
      app.flags |= ApplicationInfo.FLAG_HARDWARE_ACCELERATED;
    for (var n : application.children) {
      if (n.name.equals("activity") || n.name.equals("activity-alias")) {
        ActivityInfo a = new ActivityInfo();
        a.packageName = info.packageName;
        a.name = qualified(n.text("name", ""));
        String target = n.text("targetActivity", null);
        a.targetActivity = target == null ? null : qualified(target);
        a.applicationInfo = app;
        a.metaData = metadata(n, resources, Kind.ACTIVITY, a.name);
        label(a, n);
        a.theme = n.integer("theme", app.theme);
        a.screenOrientation = n.integer("screenOrientation", -1);
        a.configChanges = n.integer("configChanges", 0);
        String parent = n.text("parentActivityName", "");
        a.parentActivityName = parent.isEmpty() ? null : qualified(parent);
        // AOSP 12L ParsedActivity.makeAlias copies these target properties;
        // activity-alias has no theme/orientation/configChanges attributes.
        if (n.name.equals("activity-alias")) for (var targetInfo : activities)
          if (targetInfo.targetActivity == null && targetInfo.name.equals(a.targetActivity)) {
            a.theme = targetInfo.theme;
            a.screenOrientation = targetInfo.screenOrientation;
            a.configChanges = targetInfo.configChanges;
            if (a.parentActivityName == null) a.parentActivityName = targetInfo.parentActivityName;
            break;
          }
        a.exported = n.integer("exported", 1) != 0;
        a.enabled = n.integer("enabled", 1) != 0 && application.integer("enabled", 1) != 0;
        activities.add(a);
        readFilters(n, a, Kind.ACTIVITY, resources);
      } else if (n.name.equals("service")) {
        ServiceInfo s = new ServiceInfo();
        s.name = qualified(n.text("name", ""));
        s.packageName = info.packageName;
        s.applicationInfo = app;
        s.metaData = metadata(n, resources, Kind.SERVICE, s.name);
        s.permission = n.text("permission", null);
        s.processName = processName(n.text("process", app.processName));
        s.enabled = n.integer("enabled", 1) != 0 && app.enabled;
        s.exported = n.integer("exported", 0) != 0;
        s.mForegroundServiceType = n.integer("foregroundServiceType", 0);
        services.add(s);
        readFilters(n, s, Kind.SERVICE, resources);
      } else if (n.name.equals("receiver")) {
        ActivityInfo r = new ActivityInfo();
        r.name = qualified(n.text("name", ""));
        r.packageName = info.packageName;
        r.applicationInfo = app;
        r.metaData = metadata(n, resources, Kind.RECEIVER, r.name);
        r.processName = processName(n.text("process", app.processName));
        r.enabled = n.integer("enabled", 1) != 0 && app.enabled;
        r.exported = n.integer("exported", 0) != 0;
        receivers.add(r);
        readFilters(n, r, Kind.RECEIVER, resources);
      } else if (n.name.equals("provider")) {
        ProviderInfo p = new ProviderInfo();
        p.name = qualified(n.text("name", ""));
        p.packageName = info.packageName;
        p.applicationInfo = app;
        p.authority = n.text("authorities", "");
        p.metaData = metadata(n, resources, Kind.PROVIDER, p.name);
        p.processName = processName(n.text("process", app.processName));
        p.enabled = n.integer("enabled", 1) != 0 && app.enabled;
        // targetSdk 17+ default; androidx FileProvider rejects an exported provider.
        p.exported = n.integer("exported", 0) != 0;
        p.grantUriPermissions = n.integer("grantUriPermissions", 0) != 0;
        p.multiprocess = n.integer("multiprocess", 0) != 0;
        p.isSyncable = n.integer("syncable", 0) != 0;
        String permission = n.text("permission", null);
        p.readPermission = n.text("readPermission", permission);
        p.writePermission = n.text("writePermission", permission);
        p.initOrder = n.integer("initOrder", 0);
        providers.add(p);
        readFilters(n, p, Kind.PROVIDER, resources);
      }
    }
    providers.sort(Comparator.comparingInt((ProviderInfo p) -> p.initOrder).reversed());
    info.activities = activities.toArray(ActivityInfo[] ::new);
    info.providers = providers.toArray(ProviderInfo[] ::new);
    info.services = services.toArray(ServiceInfo[] ::new);
    info.receivers = receivers.toArray(ActivityInfo[] ::new);
    info.requestedPermissions = permissions.toArray(String[] ::new);
    Intent launch = launchIntent();
    if (launch != null) {
      String name = launch.getComponent().getClassName();
      var activity = activities.stream().filter(a -> a.name.equals(name)).findFirst().orElseThrow();
      launcher = activity.targetActivity == null ? activity.name : activity.targetActivity;
    }
  }
  private void readFilters(BinaryResources.Node node, ComponentInfo component, Kind kind,
      java.util.function.IntFunction<BinaryResources.Value> resources) {
    for (var filter : node.children) {
      if (!filter.name.equals("intent-filter")) continue;
      var matcher = new IntentFilter();
      int priority = filter.integer("priority", 0);
      // ComponentResolver caps positive activity priorities for ordinary applications.
      matcher.setPriority(kind == Kind.ACTIVITY ? Math.min(priority, 0) : priority);
      boolean hasData = false;
      try {
        for (var child : filter.children) {
          switch (child.name) {
            case "action" -> matcher.addAction(child.text("name", ""));
            case "category" -> matcher.addCategory(child.text("name", ""));
            case "data" -> {
              hasData = true;
              addData(matcher, child, resources);
            }
          }
        }
      } catch (RuntimeException invalid) {
        // A partial filter may match too broadly. Do not log the data attributes.
        android.util.Log.w("PackageModel", "Skipping unresolved intent-filter for " + component.name
            + " (" + invalid.getClass().getSimpleName() + ")");
        continue;
      }
      switch (kind) {
        case ACTIVITY -> {
          var entry = new ActivityFilter((ActivityInfo) component,
              names(matcher.countActions(), matcher::getAction),
              names(matcher.countCategories(), matcher::getCategory), hasData, matcher.getPriority());
          activityFilters.add(entry);
          matchers.put(entry, matcher);
        }
        case SERVICE -> serviceFilters.add(new ServiceFilter((ServiceInfo) component, matcher));
        case RECEIVER -> receiverFilters.add(new ComponentFilter(component, matcher));
        case PROVIDER -> providerFilters.add(new ComponentFilter(component, matcher));
        default -> throw new AssertionError(kind);
      }
    }
  }

  private static Set<String> names(int count, java.util.function.IntFunction<String> get) {
    if (count == 0) return Set.of();
    if (count == 1) return Set.of(get.apply(0));
    String[] names = new String[count];
    Arrays.setAll(names, get);
    return Set.of(names);
  }

  private static String dataString(BinaryResources.Node data, String name,
      java.util.function.IntFunction<BinaryResources.Value> resources) {
    var value = data.attributes.get(name);
    Set<Integer> seen = null;
    // ParsedIntentInfoUtils uses TypedArray.getNonConfigurationString(..., 0).
    while (value != null && value.type() == 1 && value.data() != 0) {
      if (seen == null) seen = new HashSet<>();
      if (!seen.add(value.data())) throw new IllegalArgumentException("Cyclic manifest resource");
      value = Objects.requireNonNull(resources.apply(value.data()));
    }
    if (value == null || value.type() == 0 || value.type() == 1) return null;
    if (value.type() == 2) throw new IllegalArgumentException("Unresolved manifest attribute");
    return value.encoded();
  }
  private static void addData(IntentFilter filter, BinaryResources.Node data,
      java.util.function.IntFunction<BinaryResources.Value> resources) {
    String type = dataString(data, "mimeType", resources), scheme = dataString(data, "scheme", resources),
        host = dataString(data, "host", resources);
    try { if (type != null) filter.addDataType(type); }
    catch (IntentFilter.MalformedMimeTypeException invalid) { throw new IllegalArgumentException("Invalid manifest MIME type", invalid); }
    if (scheme != null) filter.addDataScheme(scheme);
    if (host != null) filter.addDataAuthority(host, dataString(data, "port", resources));
    for (var prefix : List.of("path", "ssp")) {
      String[] names = {prefix, prefix + "Prefix", prefix + "Pattern", prefix + "AdvancedPattern", prefix + "Suffix"};
      for (int i = 0; i < names.length; i++) {
        String pattern = dataString(data, names[i], resources);
        if (pattern != null) {
          if (prefix.equals("path")) filter.addDataPath(pattern, i);
          else filter.addDataSchemeSpecificPart(pattern, i);
        }
      }
    }
  }
  public List<ResolveInfo> resolveActivities(Intent intent, int flags) {
    return resolve(intent, flags, activities, activityFilters);
  }
  private IntentFilter activityMatcher(ActivityFilter entry) {
    var filter = matchers.get(entry);
    if (filter != null || entry.hasData()) return filter;
    // Retain the public ActivityFilter construction API used by host clients.
    filter = new IntentFilter();
    entry.actions().forEach(filter::addAction);
    entry.categories().forEach(filter::addCategory);
    filter.setPriority(entry.priority());
    return filter;
  }
  public List<ResolveInfo> resolveServices(Intent intent, int flags) {
    return resolve(intent, flags, services, serviceFilters);
  }
  public List<ResolveInfo> resolveReceivers(Intent intent, int flags) {
    return resolve(intent, flags, receivers, receiverFilters);
  }
  public List<ResolveInfo> resolveProviders(Intent intent, int flags) {
    return resolve(intent, flags, providers, providerFilters);
  }

  private static ResolveInfo resolved(ComponentInfo component) {
    var result = new ResolveInfo();
    if (component instanceof ActivityInfo activity) result.activityInfo = activity;
    else if (component instanceof ServiceInfo service) result.serviceInfo = service;
    else result.providerInfo = (ProviderInfo) component;
    return result;
  }

  // Every query returns its own mutable list. Most have zero or one matching
  // component, so defer building the deduplication map until a second match.
  private List<ResolveInfo> resolve(Intent intent, int flags, List<? extends ComponentInfo> components,
      List<? extends DeclaredFilter> filters) {
    ComponentName component = intent.getComponent();
    String pkg = component == null ? intent.getPackage() : component.getPackageName();
    boolean disabled = (flags & PackageManager.MATCH_DISABLED_COMPONENTS) != 0;
    if (pkg != null && !info.packageName.equals(pkg) || !disabled && !info.applicationInfo.enabled)
      return new ArrayList<>();
    if (component != null) {
      String cls = component.getClassName();
      for (int i = 0; i < components.size(); ++i) {
        var candidate = components.get(i);
        if ((disabled || candidate.enabled) && cls.equals(candidate.name)) {
          var result = new ArrayList<ResolveInfo>(1);
          result.add(resolved(candidate));
          return result;
        }
      }
      return new ArrayList<>();
    }
    if (filters.isEmpty()) return new ArrayList<>();
    String action = intent.getAction(), scheme = intent.getScheme(), type = intent.getType();
    // With no action, MIME type or scheme a global implicit query has no
    // candidate cut. A package query may still match a null action.
    if (pkg == null && action == null && type == null && scheme == null) return new ArrayList<>();
    if (type == null && "content".equals(scheme)) type = intent.resolveType(new ContentResolver());
    boolean defaultOnly = (flags & PackageManager.MATCH_DEFAULT_ONLY) != 0;
    var categories = intent.getCategories();
    var data = intent.getData();
    LinkedHashMap<String, ResolveInfo> matches = null;
    ResolveInfo first = null;
    String firstName = null;
    for (int i = 0; i < filters.size(); ++i) {
      ComponentInfo candidate;
      IntentFilter filter;
      switch (filters.get(i)) {
        case ActivityFilter entry -> {
          if (action != null && !entry.actions().contains(action)) continue;
          candidate = entry.activity();
          filter = activityMatcher(entry);
          if (filter == null) continue;
        }
        case ServiceFilter entry -> {
          candidate = entry.service();
          filter = entry.filter();
        }
        case ComponentFilter entry -> {
          candidate = entry.component();
          filter = entry.filter();
        }
      }
      if (!disabled && !candidate.enabled) continue;
      int match = filter.match(action, type, scheme, data, categories, "PackageModel");
      if (match < 0) continue;
      boolean isDefault = filter.hasCategory("android.intent.category.DEFAULT");
      if (defaultOnly && !isDefault) continue;
      var result = resolved(candidate);
      result.priority = filter.getPriority();
      result.match = match;
      result.isDefault = isDefault;
      if (first == null) {
        firstName = candidate.name;
        first = result;
        continue;
      }
      if (matches == null) {
        if (firstName.equals(candidate.name)) {
          if (RESOLVE_ORDER.compare(first, result) > 0) first = result;
          continue;
        }
        matches = new LinkedHashMap<>();
        matches.put(firstName, first);
      }
      var previous = matches.get(candidate.name);
      if (previous == null || RESOLVE_ORDER.compare(previous, result) > 0) matches.put(candidate.name, result);
    }
    if (matches == null) {
      var results = new ArrayList<ResolveInfo>(first == null ? 0 : 1);
      if (first != null) results.add(first);
      return results;
    }
    var results = new ArrayList<>(matches.values());
    results.sort(RESOLVE_ORDER);
    return results;
  }
  private static final Comparator<ResolveInfo> RESOLVE_ORDER =
      Comparator.comparingInt((ResolveInfo r) -> r.priority).reversed()
          .thenComparing((ResolveInfo r) -> !r.isDefault)
          .thenComparing(Comparator.comparingInt((ResolveInfo r) -> r.match).reversed());
  public Intent launchIntent() {
    // AOSP PackageManager prefers INFO, then LAUNCHER; Quest additionally has VR.
    for (String category : List.of("android.intent.category.INFO", Intent.CATEGORY_LAUNCHER, "com.oculus.intent.category.VR")) {
      Intent intent = new Intent(Intent.ACTION_MAIN).setPackage(info.packageName).addCategory(category);
      var matches = resolveActivities(intent, 0);
      if (!matches.isEmpty()) return intent.setComponent(new ComponentName(info.packageName, matches.get(0).activityInfo.name))
          .setFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
    }
    return null;
  }
  private String processName(String name) {
    return name.startsWith(":") ? info.packageName + name : name;
  }
  private String qualified(String name) {
    return name.startsWith(".") ? info.packageName + name
        : name.contains(".")    ? name
                                : info.packageName + "." + name;
  }
  /**
   * android:label, as PackageItemInfo.loadLabel and an activity's title read it:
   * a string resource, or literal text.
   */
  private static void label(android.content.pm.PackageItemInfo info, BinaryResources.Node n) {
    BinaryResources.Value label = n.attributes.get("label");
    if (label != null) {
      if (label.type() == 1) info.labelRes = label.data();
      else if (label.type() == 3) info.nonLocalizedLabel = label.text();
    }
  }

  // Both tags resolve android:value through the resource table, while
  // android:resource keeps its id. Only <meta-data> belongs in the Bundle.
  private Bundle metadata(BinaryResources.Node node,
      java.util.function.IntFunction<BinaryResources.Value> resources, Kind kind, String owner) {
    Bundle out = new Bundle();
    for (var child : node.children) {
      boolean property = child.name.equals("property");
      if (!property && !child.name.equals("meta-data")) continue;
      String name = child.text("name", "");
      if (property && name.isEmpty()) continue;
      int resource = child.integer("resource", 0);
      if (resource != 0) {
        if (property) properties.add(kind, new PackageManager.Property(name, resource, true, info.packageName, owner));
        else out.putInt(name, resource);
        continue;
      }

      var value = resolveValue(child.attributes.get("value"), resources);
      if (value == null) continue;
      int type = value.type(), data = value.data();
      if (type == 3) {
        if (property) properties.add(kind, new PackageManager.Property(name, value.text(), info.packageName, owner));
        else out.putString(name, value.text());
      } else if (type == 18) {
        if (property) properties.add(kind, new PackageManager.Property(name, data != 0, info.packageName, owner));
        else out.putBoolean(name, data != 0);
      } else if (type == 4) {
        float f = Float.intBitsToFloat(data);
        if (property) properties.add(kind, new PackageManager.Property(name, f, info.packageName, owner));
        else out.putFloat(name, f);
      } else if (type >= 16 && type <= 31) {
        if (property) properties.add(kind, new PackageManager.Property(name, data, false, info.packageName, owner));
        else out.putInt(name, data);
      } else if (!property && type == 1) {
        // Preserve the previous metadata fallback on an unresolved reference.
        out.putInt(name, data);
      }
    }
    return out;
  }

  private static BinaryResources.Value resolveValue(BinaryResources.Value value,
      java.util.function.IntFunction<BinaryResources.Value> resources) {
    if (value == null || value.type() != 1 || value.data() == 0) return value;
    Set<Integer> seen = new HashSet<>();
    try {
      while (value != null && value.type() == 1 && value.data() != 0 && seen.add(value.data()))
        value = resources.apply(value.data());
    } catch (RuntimeException unavailable) {
      // Keep the unresolved reference if the resource table is missing.
    }
    return value;
  }
}
