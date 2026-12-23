package android.content.pm;
import android.content.*;
import com.venture.runtime.*;
public class PackageManager {
  public static final String FEATURE_BLUETOOTH = "android.hardware.bluetooth";
  public static final String FEATURE_BLUETOOTH_LE = "android.hardware.bluetooth_le";
  public static final String FEATURE_MICROPHONE = "android.hardware.microphone";
  // No Android USB host, accessory port or MIDI service is exposed.
  public static final String FEATURE_USB_HOST = "android.hardware.usb.host",
      FEATURE_USB_ACCESSORY = "android.hardware.usb.accessory", FEATURE_MIDI = "android.software.midi";
  public static final String FEATURE_AUDIO_LOW_LATENCY = "android.hardware.audio.low_latency";
  public static final int GET_ACTIVITIES = 1, GET_INTENT_FILTERS = 32, GET_META_DATA = 128, GET_SIGNATURES = 64, GET_PERMISSIONS = 4096,
                          GET_SIGNING_CERTIFICATES = 0x08000000, PERMISSION_GRANTED = 0,
                          PERMISSION_DENIED = -1;
  public static final String FEATURE_VR_MODE_HIGH_PERFORMANCE =
      "android.hardware.vr.high_performance";
  // AOSP's other feature names (PackageManager.FEATURE_*), which apps read as fields.
  public static final String FEATURE_AUDIO_OUTPUT = "android.hardware.audio.output";
  public static final String FEATURE_AUDIO_PRO = "android.hardware.audio.pro";
  public static final String FEATURE_AUDIO_SPATIAL_HEADTRACKING_LOW_LATENCY = "android.hardware.audio.spatial.headtracking.low_latency";
  public static final String FEATURE_BLUETOOTH_LE_CHANNEL_SOUNDING = "android.hardware.bluetooth_le.channel_sounding";
  public static final String FEATURE_CAMERA = "android.hardware.camera";
  public static final String FEATURE_CAMERA_AUTOFOCUS = "android.hardware.camera.autofocus";
  public static final String FEATURE_CAMERA_ANY = "android.hardware.camera.any";
  public static final String FEATURE_CAMERA_EXTERNAL = "android.hardware.camera.external";
  public static final String FEATURE_CAMERA_FLASH = "android.hardware.camera.flash";
  public static final String FEATURE_CAMERA_FRONT = "android.hardware.camera.front";
  public static final String FEATURE_CAMERA_LEVEL_FULL = "android.hardware.camera.level.full";
  public static final String FEATURE_CAMERA_CAPABILITY_MANUAL_SENSOR = "android.hardware.camera.capability.manual_sensor";
  public static final String FEATURE_CAMERA_CAPABILITY_MANUAL_POST_PROCESSING = "android.hardware.camera.capability.manual_post_processing";
  public static final String FEATURE_CAMERA_CAPABILITY_RAW = "android.hardware.camera.capability.raw";
  public static final String FEATURE_CAMERA_AR = "android.hardware.camera.ar";
  public static final String FEATURE_CAMERA_CONCURRENT = "android.hardware.camera.concurrent";
  public static final String FEATURE_CONSUMER_IR = "android.hardware.consumerir";
  public static final String FEATURE_CONTEXT_HUB = "android.hardware.context_hub";
  public static final String FEATURE_CTS = "android.software.cts";
  public static final String FEATURE_CAR_TEMPLATES_HOST = "android.software.car.templates_host";
  public static final String FEATURE_CAR_TEMPLATES_HOST_MEDIA = "android.software.car.templates_host.media";
  public static final String FEATURE_CAR_SPLITSCREEN_MULTITASKING = "android.software.car.splitscreen_multitasking";
  public static final String FEATURE_CAR_DISPLAY_COMPATIBILITY = "android.software.car.display_compatibility";
  public static final String FEATURE_IDENTITY_CREDENTIAL_HARDWARE = "android.hardware.identity_credential";
  public static final String FEATURE_IDENTITY_CREDENTIAL_HARDWARE_DIRECT_ACCESS = "android.hardware.identity_credential_direct_access";
  public static final String FEATURE_LOCATION = "android.hardware.location";
  public static final String FEATURE_LOCATION_GPS = "android.hardware.location.gps";
  public static final String FEATURE_LOCATION_NETWORK = "android.hardware.location.network";
  public static final String FEATURE_FELICA = "android.hardware.felica";
  public static final String FEATURE_RAM_LOW = "android.hardware.ram.low";
  public static final String FEATURE_RAM_NORMAL = "android.hardware.ram.normal";
  public static final String FEATURE_NFC = "android.hardware.nfc";
  public static final String FEATURE_NFC_HCE = "android.hardware.nfc.hce";
  public static final String FEATURE_NFC_HOST_CARD_EMULATION = "android.hardware.nfc.hce";
  public static final String FEATURE_NFC_HOST_CARD_EMULATION_NFCF = "android.hardware.nfc.hcef";
  public static final String FEATURE_NFC_OFF_HOST_CARD_EMULATION_UICC = "android.hardware.nfc.uicc";
  public static final String FEATURE_NFC_OFF_HOST_CARD_EMULATION_ESE = "android.hardware.nfc.ese";
  public static final String FEATURE_NFC_CHARGING = "android.hardware.nfc.charging";
  public static final String FEATURE_NFC_BEAM = "android.sofware.nfc.beam";
  public static final String FEATURE_NFC_ANY = "android.hardware.nfc.any";
  public static final String FEATURE_SDK_SANDBOX_WORK_PROFILE_INSTALL = "android.software.sdksandbox.sdk_install_work_profile";
  public static final String FEATURE_SE_OMAPI_UICC = "android.hardware.se.omapi.uicc";
  public static final String FEATURE_SE_OMAPI_ESE = "android.hardware.se.omapi.ese";
  public static final String FEATURE_SE_OMAPI_SD = "android.hardware.se.omapi.sd";
  public static final String FEATURE_SECURITY_MODEL_COMPATIBLE = "android.hardware.security.model.compatible";
  public static final String FEATURE_OPENGLES_EXTENSION_PACK = "android.hardware.opengles.aep";
  public static final String FEATURE_VIRTUALIZATION_FRAMEWORK = "android.software.virtualization_framework";
  public static final String FEATURE_VULKAN_HARDWARE_COMPUTE = "android.hardware.vulkan.compute";
  public static final String FEATURE_VULKAN_DEQP_LEVEL = "android.software.vulkan.deqp.level";
  public static final String FEATURE_OPENGLES_DEQP_LEVEL = "android.software.opengles.deqp.level";
  public static final String FEATURE_BROADCAST_RADIO = "android.hardware.broadcastradio";
  public static final String FEATURE_SECURE_LOCK_SCREEN = "android.software.secure_lock_screen";
  public static final String FEATURE_SENSOR_ACCELEROMETER = "android.hardware.sensor.accelerometer";
  public static final String FEATURE_SENSOR_BAROMETER = "android.hardware.sensor.barometer";
  public static final String FEATURE_SENSOR_COMPASS = "android.hardware.sensor.compass";
  public static final String FEATURE_SENSOR_GYROSCOPE = "android.hardware.sensor.gyroscope";
  public static final String FEATURE_SENSOR_ACCELEROMETER_LIMITED_AXES = "android.hardware.sensor.accelerometer_limited_axes";
  public static final String FEATURE_SENSOR_GYROSCOPE_LIMITED_AXES = "android.hardware.sensor.gyroscope_limited_axes";
  public static final String FEATURE_SENSOR_ACCELEROMETER_LIMITED_AXES_UNCALIBRATED = "android.hardware.sensor.accelerometer_limited_axes_uncalibrated";
  public static final String FEATURE_SENSOR_GYROSCOPE_LIMITED_AXES_UNCALIBRATED = "android.hardware.sensor.gyroscope_limited_axes_uncalibrated";
  public static final String FEATURE_SENSOR_LIGHT = "android.hardware.sensor.light";
  public static final String FEATURE_SENSOR_PROXIMITY = "android.hardware.sensor.proximity";
  public static final String FEATURE_SENSOR_STEP_COUNTER = "android.hardware.sensor.stepcounter";
  public static final String FEATURE_SENSOR_STEP_DETECTOR = "android.hardware.sensor.stepdetector";
  public static final String FEATURE_SENSOR_HEART_RATE = "android.hardware.sensor.heartrate";
  public static final String FEATURE_SENSOR_HEART_RATE_ECG = "android.hardware.sensor.heartrate.ecg";
  public static final String FEATURE_SENSOR_RELATIVE_HUMIDITY = "android.hardware.sensor.relative_humidity";
  public static final String FEATURE_SENSOR_AMBIENT_TEMPERATURE = "android.hardware.sensor.ambient_temperature";
  public static final String FEATURE_SENSOR_HINGE_ANGLE = "android.hardware.sensor.hinge_angle";
  public static final String FEATURE_SENSOR_HEADING = "android.hardware.sensor.heading";
  public static final String FEATURE_SENSOR_DYNAMIC_HEAD_TRACKER = "android.hardware.sensor.dynamic.head_tracker";
  public static final String FEATURE_HIFI_SENSORS = "android.hardware.sensor.hifi_sensors";
  public static final String FEATURE_ASSIST_GESTURE = "android.hardware.sensor.assist";
  public static final String FEATURE_TELEPHONY = "android.hardware.telephony";
  public static final String FEATURE_TELEPHONY_CDMA = "android.hardware.telephony.cdma";
  public static final String FEATURE_TELEPHONY_GSM = "android.hardware.telephony.gsm";
  public static final String FEATURE_TELEPHONY_CARRIERLOCK = "android.hardware.telephony.carrierlock";
  public static final String FEATURE_TELEPHONY_EUICC = "android.hardware.telephony.euicc";
  public static final String FEATURE_TELEPHONY_EUICC_MEP = "android.hardware.telephony.euicc.mep";
  public static final String FEATURE_TELEPHONY_MBMS = "android.hardware.telephony.mbms";
  public static final String FEATURE_TELEPHONY_IMS = "android.hardware.telephony.ims";
  public static final String FEATURE_TELEPHONY_IMS_SINGLE_REGISTRATION = "android.hardware.telephony.ims.singlereg";
  public static final String FEATURE_TELECOM = "android.software.telecom";
  public static final String FEATURE_TELEPHONY_CALLING = "android.hardware.telephony.calling";
  public static final String FEATURE_TELEPHONY_DATA = "android.hardware.telephony.data";
  public static final String FEATURE_TELEPHONY_MESSAGING = "android.hardware.telephony.messaging";
  public static final String FEATURE_TELEPHONY_RADIO_ACCESS = "android.hardware.telephony.radio.access";
  public static final String FEATURE_TELEPHONY_SATELLITE = "android.hardware.telephony.satellite";
  public static final String FEATURE_TELEPHONY_SUBSCRIPTION = "android.hardware.telephony.subscription";
  public static final String FEATURE_THREAD_NETWORK = "android.hardware.thread_network";
  public static final String FEATURE_UWB = "android.hardware.uwb";
  public static final String FEATURE_USB_DEVICE = "android.hardware.usb.device";
  public static final String FEATURE_SIP = "android.software.sip";
  public static final String FEATURE_SIP_VOIP = "android.software.sip.voip";
  public static final String FEATURE_CONNECTION_SERVICE = "android.software.connectionservice";
  public static final String FEATURE_TOUCHSCREEN = "android.hardware.touchscreen";
  public static final String FEATURE_TOUCHSCREEN_MULTITOUCH = "android.hardware.touchscreen.multitouch";
  public static final String FEATURE_TOUCHSCREEN_MULTITOUCH_DISTINCT = "android.hardware.touchscreen.multitouch.distinct";
  public static final String FEATURE_TOUCHSCREEN_MULTITOUCH_JAZZHAND = "android.hardware.touchscreen.multitouch.jazzhand";
  public static final String FEATURE_FAKETOUCH = "android.hardware.faketouch";
  public static final String FEATURE_FAKETOUCH_MULTITOUCH_DISTINCT = "android.hardware.faketouch.multitouch.distinct";
  public static final String FEATURE_FAKETOUCH_MULTITOUCH_JAZZHAND = "android.hardware.faketouch.multitouch.jazzhand";
  public static final String FEATURE_FINGERPRINT = "android.hardware.fingerprint";
  public static final String FEATURE_FACE = "android.hardware.biometrics.face";
  public static final String FEATURE_IRIS = "android.hardware.biometrics.iris";
  public static final String FEATURE_SCREEN_PORTRAIT = "android.hardware.screen.portrait";
  public static final String FEATURE_SCREEN_LANDSCAPE = "android.hardware.screen.landscape";
  public static final String FEATURE_LIVE_WALLPAPER = "android.software.live_wallpaper";
  public static final String FEATURE_APP_WIDGETS = "android.software.app_widgets";
  public static final String FEATURE_CANT_SAVE_STATE = "android.software.cant_save_state";
  public static final String FEATURE_GAME_SERVICE = "android.software.game_service";
  public static final String FEATURE_VOICE_RECOGNIZERS = "android.software.voice_recognizers";
  public static final String FEATURE_HOME_SCREEN = "android.software.home_screen";
  public static final String FEATURE_INPUT_METHODS = "android.software.input_methods";
  public static final String FEATURE_DEVICE_ADMIN = "android.software.device_admin";
  public static final String FEATURE_LEANBACK = "android.software.leanback";
  public static final String FEATURE_LEANBACK_ONLY = "android.software.leanback_only";
  public static final String FEATURE_LIVE_TV = "android.software.live_tv";
  public static final String FEATURE_WIFI = "android.hardware.wifi";
  public static final String FEATURE_WIFI_DIRECT = "android.hardware.wifi.direct";
  public static final String FEATURE_WIFI_AWARE = "android.hardware.wifi.aware";
  public static final String FEATURE_WIFI_PASSPOINT = "android.hardware.wifi.passpoint";
  public static final String FEATURE_WIFI_RTT = "android.hardware.wifi.rtt";
  public static final String FEATURE_LOWPAN = "android.hardware.lowpan";
  public static final String FEATURE_AUTOMOTIVE = "android.hardware.type.automotive";
  public static final String FEATURE_TELEVISION = "android.hardware.type.television";
  public static final String FEATURE_WATCH = "android.hardware.type.watch";
  public static final String FEATURE_EMBEDDED = "android.hardware.type.embedded";
  public static final String FEATURE_PC = "android.hardware.type.pc";
  public static final String FEATURE_XR_PERIPHERAL = "android.hardware.type.xr_peripheral";
  public static final String FEATURE_PRINTING = "android.software.print";
  public static final String FEATURE_COMPANION_DEVICE_SETUP = "android.software.companion_device_setup";
  public static final String FEATURE_BACKUP = "android.software.backup";
  public static final String FEATURE_FREEFORM_WINDOW_MANAGEMENT = "android.software.freeform_window_management";
  public static final String FEATURE_PICTURE_IN_PICTURE = "android.software.picture_in_picture";
  public static final String FEATURE_EXPANDED_PICTURE_IN_PICTURE = "android.software.expanded_picture_in_picture";
  public static final String FEATURE_ACTIVITIES_ON_SECONDARY_DISPLAYS = "android.software.activities_on_secondary_displays";
  public static final String FEATURE_MANAGED_USERS = "android.software.managed_users";
  public static final String FEATURE_MANAGED_PROFILES = "android.software.managed_users";
  public static final String FEATURE_VERIFIED_BOOT = "android.software.verified_boot";
  public static final String FEATURE_SECURELY_REMOVES_USERS = "android.software.securely_removes_users";
  public static final String FEATURE_FILE_BASED_ENCRYPTION = "android.software.file_based_encryption";
  public static final String FEATURE_ADOPTABLE_STORAGE = "android.software.adoptable_storage";
  public static final String FEATURE_WEBVIEW = "android.software.webview";
  public static final String FEATURE_ETHERNET = "android.hardware.ethernet";
  public static final String FEATURE_HDMI_CEC = "android.hardware.hdmi.cec";
  public static final String FEATURE_GAMEPAD = "android.hardware.gamepad";
  public static final String FEATURE_VR_MODE = "android.software.vr.mode";
  public static final String FEATURE_AUTOFILL = "android.software.autofill";
  public static final String FEATURE_VR_HEADTRACKING = "android.hardware.vr.headtracking";
  public static final String FEATURE_HARDWARE_KEYSTORE = "android.hardware.hardware_keystore";
  public static final String FEATURE_STRONGBOX_KEYSTORE = "android.hardware.strongbox_keystore";
  public static final String FEATURE_SLICES_DISABLED = "android.software.slices_disabled";
  public static final String FEATURE_DEVICE_UNIQUE_ATTESTATION = "android.hardware.device_unique_attestation";
  public static final String FEATURE_DEVICE_ID_ATTESTATION = "android.software.device_id_attestation";
  public static final String FEATURE_IPSEC_TUNNELS = "android.software.ipsec_tunnels";
  public static final String FEATURE_IPSEC_TUNNEL_MIGRATION = "android.software.ipsec_tunnel_migration";
  public static final String FEATURE_CONTROLS = "android.software.controls";
  public static final String FEATURE_REBOOT_ESCROW = "android.hardware.reboot_escrow";
  public static final String FEATURE_INCREMENTAL_DELIVERY = "android.software.incremental_delivery";
  public static final String FEATURE_EROFS_LEGACY = "android.software.erofs_legacy";
  public static final String FEATURE_EROFS = "android.software.erofs";
  public static final String FEATURE_TUNER = "android.hardware.tv.tuner";
  public static final String FEATURE_APP_ENUMERATION = "android.software.app_enumeration";
  public static final String FEATURE_KEYSTORE_SINGLE_USE_KEY = "android.hardware.keystore.single_use_key";
  public static final String FEATURE_KEYSTORE_LIMITED_USE_KEY = "android.hardware.keystore.limited_use_key";
  public static final String FEATURE_KEYSTORE_APP_ATTEST_KEY = "android.hardware.keystore.app_attest_key";
  public static final String FEATURE_APP_COMPAT_OVERRIDES = "android.software.app_compat_overrides";
  public static final String FEATURE_COMMUNAL_MODE = "android.software.communal_mode";
  public static final String FEATURE_DREAM_OVERLAY = "android.software.dream_overlay";
  public static final String FEATURE_WINDOW_MAGNIFICATION = "android.software.window_magnification";
  public static final String FEATURE_CREDENTIALS = "android.software.credentials";
  public static final String FEATURE_DEVICE_LOCK = "android.software.device_lock";
  public static final String FEATURE_WALLET_LOCATION_BASED_SUGGESTIONS = "android.software.wallet_location_based_suggestions";
  public static final String FEATURE_ROTARY_ENCODER_LOW_RES = "android.hardware.rotaryencoder.lowres";
  public static final String FEATURE_CONTEXTUAL_SEARCH_HELPER = "android.software.contextualsearch";
  public static final String FEATURE_XR_INPUT_CONTROLLER = "android.hardware.xr.input.controller";
  public static final String FEATURE_XR_INPUT_HAND_TRACKING = "android.hardware.xr.input.hand_tracking";
  public static final String FEATURE_XR_INPUT_EYE_TRACKING = "android.hardware.xr.input.eye_tracking";
  public static final String FEATURE_XR_API_OPENXR = "android.software.xr.api.openxr";
  public static final String FEATURE_XR_API_SPATIAL = "android.software.xr.api.spatial";
  public static final String FEATURE_AISEAL = "android.software.aiseal";
  public static final String FEATURE_NEURAL_PROCESSING_UNIT = "android.hardware.npu";
  public static final String FEATURE_VULKAN_HARDWARE_LEVEL = "android.hardware.vulkan.level",
      FEATURE_VULKAN_HARDWARE_VERSION = "android.hardware.vulkan.version";
  public static class NameNotFoundException extends Exception {
    public NameNotFoundException() {}
    public NameNotFoundException(String m) {
      super(m);
    }
  }
  private final PackageModel model;
  private final PackageInstaller installer = new PackageInstaller();
  public PackageManager(PackageModel m) {
    model = m;
  }
  public PackageInstaller getPackageInstaller() { return installer; }
  // The permission dialog's request, as AOSP's Activity.requestPermissions starts
  // it (values from AOSP PackageManager.java). Venture answers it in process.
  public static final String ACTION_REQUEST_PERMISSIONS = "android.content.pm.action.REQUEST_PERMISSIONS",
      EXTRA_REQUEST_PERMISSIONS_NAMES = "android.content.pm.extra.REQUEST_PERMISSIONS_NAMES",
      EXTRA_REQUEST_PERMISSIONS_RESULTS = "android.content.pm.extra.REQUEST_PERMISSIONS_RESULTS";
  public Intent buildRequestPermissionsIntent(String[] permissions) {
    if (permissions == null || permissions.length == 0)
      throw new IllegalArgumentException("permission cannot be null or empty");
    Intent intent = new Intent(ACTION_REQUEST_PERMISSIONS);
    intent.putExtra(EXTRA_REQUEST_PERMISSIONS_NAMES, permissions);
    intent.setPackage(getPermissionControllerPackageName());
    return intent;
  }
  public String getPermissionControllerPackageName() { return "com.android.permissioncontroller"; }
  // System packages a Quest has that games look up. Unity's built-in Oculus
  // provider checks com.oculus.systemactivities after reading the application's
  // vr_only/vr_dual metadata (Venture supplies that runtime through libvrapi HLE).
  // Meta's OpenXR loader loads com.oculus.systemdriver.DriverLoader through the
  // system driver's package context (Context.createPackageContext). Neither has a
  // launchable Activity or bindable service in this framework. Null for any
  // other package.
  public static ApplicationInfo systemApplicationInfo(String pkg) {
    ApplicationInfo info = new ApplicationInfo();
    switch (pkg == null ? "" : pkg) {
      case "com.oculus.systemactivities" -> info.nativeLibraryDir = "/system/lib64";
      case "com.oculus.systemdriver" -> {
        info.sourceDir = "/system/priv-app/VrDriver/VrDriver.apk";
        info.publicSourceDir = info.sourceDir;
        info.nativeLibraryDir = "/system/priv-app/VrDriver/lib/arm64";
        info.uid = 1000;
      }
      default -> { return null; }
    }
    info.packageName = pkg;
    info.processName = pkg;
    info.className = "android.app.Application";
    info.name = info.className;
    info.flags = ApplicationInfo.FLAG_SYSTEM;
    return info;
  }
  public ApplicationInfo getApplicationInfo(String pkg, int flags) throws NameNotFoundException {
    ApplicationInfo system = systemApplicationInfo(pkg);
    if (system != null) return system;
    check(pkg);
    return model.info.applicationInfo;
  }
  public PackageInfo getPackageInfo(String pkg, int flags) throws NameNotFoundException {
    ApplicationInfo system = systemApplicationInfo(pkg);
    if (system != null) {
      PackageInfo info = new PackageInfo();
      info.packageName = pkg;
      info.applicationInfo = system;
      return info;
    }
    check(pkg);
    int[] granted = new int[model.info.requestedPermissions.length];
    for (int i = 0; i < granted.length; ++i)
      granted[i] = checkPermission(model.info.requestedPermissions[i], pkg) == PERMISSION_GRANTED
          ? PackageInfo.REQUESTED_PERMISSION_GRANTED : 0;
    model.info.requestedPermissionsFlags = granted;
    if ((flags & (GET_SIGNATURES | GET_SIGNING_CERTIFICATES)) != 0) {
      try {
        var signing = ApkSignatures.details(RuntimeEnvironment.get().apk);
        model.info.signatures = signing.signers();
        var history = signing.history();
        model.info.signingInfo = new SigningInfo(3, java.util.List.of(signing.signers()), java.util.List.of(),
            history == null ? java.util.List.of() : java.util.List.of(history));
      } catch (java.io.IOException e) {
        throw new IllegalStateException("Cannot read APK signer certificates", e);
      }
    }
    return model.info;
  }
  public static final int VERSION_CODE_HIGHEST = -1;
  // The OpenXR loader's JNI wrappers (as bundled by Pico's plugin) resolve both
  // overloads before any call; a missing one left a pending NoSuchMethodError
  // where a Quest fails the runtime lookup cleanly.
  public PackageInfo getPackageInfo(VersionedPackage pkg, int flags) throws NameNotFoundException {
    PackageInfo info = getPackageInfo(pkg.getPackageName(), flags);
    long version = pkg.getLongVersionCode();
    if (version != VERSION_CODE_HIGHEST && version != info.getLongVersionCode())
      throw new NameNotFoundException(pkg.toString());
    return info;
  }
  public ProviderInfo getProviderInfo(ComponentName name, int flags) throws NameNotFoundException {
    check(name.getPackageName());
    return model.providers.stream()
        .filter(p -> p.name.equals(name.getClassName()))
        .findFirst()
        .orElseThrow(() -> new NameNotFoundException(name.toString()));
  }
  // The app's own provider for an authority (authorities are ';'-separated), or
  // null as for any other package: Quest has no Google Play services provider.
  public ProviderInfo resolveContentProvider(String authority, int flags) {
    if (authority == null) return null;
    for (ProviderInfo p : model.providers)
      if (p.authority != null && java.util.Arrays.asList(p.authority.split(";")).contains(authority)) return p;
    return null;
  }
  private void check(String pkg) throws NameNotFoundException {
    if (!model.info.packageName.equals(pkg))
      throw new NameNotFoundException(pkg);
  }
  public ActivityInfo getActivityInfo(ComponentName name, int flags) throws NameNotFoundException {
    check(name.getPackageName());
    return model.activities.stream()
        .filter(a -> a.name.equals(name.getClassName()))
        .findFirst()
        .orElseThrow(() -> new NameNotFoundException(name.toString()));
  }
  public ServiceInfo getServiceInfo(ComponentName name, int flags) throws NameNotFoundException {
    check(name.getPackageName());
    return model.services.stream()
        .filter(s -> s.name.equals(name.getClassName()))
        .findFirst()
        .orElseThrow(() -> new NameNotFoundException(name.toString()));
  }
  // A manifest receiver's information (Google measurement checks its AppMeasurementReceiver at start);
  // NameNotFoundException for another package or an undeclared class, as Android does.
  public ActivityInfo getReceiverInfo(ComponentName name, int flags) throws NameNotFoundException {
    check(name.getPackageName());
    return model.receivers.stream()
        .filter(r -> r.name.equals(name.getClassName()))
        .findFirst()
        .orElseThrow(() -> new NameNotFoundException(name.toString()));
  }
  public static final int COMPONENT_ENABLED_STATE_DEFAULT = 0, COMPONENT_ENABLED_STATE_ENABLED = 1,
                          COMPONENT_ENABLED_STATE_DISABLED = 2, COMPONENT_ENABLED_STATE_DISABLED_USER = 3,
                          COMPONENT_ENABLED_STATE_DISABLED_UNTIL_USED = 4, DONT_KILL_APP = 1;
  // Overrides made this process; DEFAULT keeps the manifest's own android:enabled.
  private static final java.util.Map<ComponentName, Integer> componentStates = new java.util.concurrent.ConcurrentHashMap<>();
  private static final java.util.Map<ComponentInfo, Boolean> manifestEnabled = new java.util.IdentityHashMap<>();
  public int getComponentEnabledSetting(ComponentName name) {
    if (!model.info.packageName.equals(name.getPackageName()) || component(name) == null)
      throw new IllegalArgumentException("Unknown component: " + name);
    return componentStates.getOrDefault(name, COMPONENT_ENABLED_STATE_DEFAULT);
  }
  public void setComponentEnabledSetting(ComponentName name, int state, int flags) {
    ComponentInfo info = model.info.packageName.equals(name.getPackageName()) ? component(name) : null;
    if (info == null) throw new IllegalArgumentException("Unknown component: " + name);
    if (state < COMPONENT_ENABLED_STATE_DEFAULT || state > COMPONENT_ENABLED_STATE_DISABLED_UNTIL_USED)
      throw new IllegalArgumentException("Invalid new component state: " + state);
    synchronized (manifestEnabled) {
      boolean declared = manifestEnabled.computeIfAbsent(info, i -> i.enabled);
      info.enabled = state == COMPONENT_ENABLED_STATE_DEFAULT ? declared : state == COMPONENT_ENABLED_STATE_ENABLED;
    }
    if (state == COMPONENT_ENABLED_STATE_DEFAULT) componentStates.remove(name);
    else componentStates.put(name, state);
  }
  private ComponentInfo component(ComponentName name) {
    String cls = name.getClassName();
    for (var list : java.util.List.<java.util.List<? extends ComponentInfo>>of(model.activities, model.services,
                                                                               model.providers, model.receivers))
      for (ComponentInfo info : list)
        if (info.name.equals(cls)) return info;
    return null;
  }
  public static final int CERT_INPUT_RAW_X509 = 0, CERT_INPUT_SHA256 = 1;
  // API 28: whether the package was signed with a certificate, by its DER bytes
  // or their SHA-256, answered from the APK's own signer and lineage.
  public boolean hasSigningCertificate(String pkg, byte[] certificate, int type) {
    if (certificate == null) throw new NullPointerException("certificate");
    if (type != CERT_INPUT_RAW_X509 && type != CERT_INPUT_SHA256)
      throw new IllegalArgumentException("Unknown certificate input type " + type);
    if (pkg == null || !pkg.equals(model.info.packageName)) return false;
    ApkSignatures.Details signing;
    try {
      signing = ApkSignatures.details(RuntimeEnvironment.get().apk);
    } catch (java.io.IOException e) {
      throw new IllegalStateException("Cannot read APK signer certificates", e);
    }
    for (Signature[] set : new Signature[][] {signing.signers(), signing.history()}) {
      if (set == null) continue;
      for (Signature s : set) {
        byte[] bytes = s.toByteArray();
        if (type == CERT_INPUT_SHA256) {
          try {
            bytes = java.security.MessageDigest.getInstance("SHA-256").digest(bytes);
          } catch (java.security.NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
          }
        }
        if (java.security.MessageDigest.isEqual(bytes, certificate)) return true;
      }
    }
    return false;
  }
  public boolean hasSigningCertificate(int uid, byte[] certificate, int type) {
    String[] packages = getPackagesForUid(uid);
    return packages != null && hasSigningCertificate(packages[0], certificate, type);
  }
  public String[] getPackagesForUid(int uid) {
    return uid == android.os.Process.myUid() ? new String[] {model.info.packageName} : null;
  }
  // Installing other packages is the launcher's job, never the game's.
  public boolean canRequestPackageInstalls() {
    return false;
  }
  // A game is an installed APK, never an instant app (Firebase Analytics asks
  // at start; Pickleball One stopped on the missing method).
  public boolean isInstantApp() {
    return false;
  }
  public boolean isInstantApp(String pkg) {
    return false;
  }
  public Intent getLaunchIntentForPackage(String pkg) {
    return model.info.packageName.equals(pkg) ? model.launchIntent() : null;
  }
  public static final int MATCH_DEFAULT_ONLY = 0x10000;
  public java.util.List<ResolveInfo> queryIntentActivities(Intent intent, int flags) {
    return new java.util.ArrayList<>(model.resolveActivities(intent, flags));
  }
  public java.util.List<ResolveInfo> queryIntentActivities(Intent intent, ResolveInfoFlags flags) {
    return queryIntentActivities(intent, (int) flags.getValue());
  }
  public java.util.List<ResolveInfo> queryIntentServices(Intent intent, int flags) {
    return new java.util.ArrayList<>(model.resolveServices(intent, flags));
  }
  /** Receivers registered in the manifest are not modelled; no broadcast reaches them. */
  public java.util.List<ResolveInfo> queryBroadcastReceivers(Intent intent, int flags) {
    return new java.util.ArrayList<>();
  }
  public ResolveInfo resolveService(Intent intent, ResolveInfoFlags flags) {
    return resolveService(intent, (int) flags.getValue());
  }
  public static final class ResolveInfoFlags {
    private final long value;
    private ResolveInfoFlags(long value) { this.value = value; }
    public static ResolveInfoFlags of(long value) { return new ResolveInfoFlags(value); }
    public long getValue() { return value; }
  }
  // API 33's long-flag forms of the int-flag queries. AndroidX ProfileInstaller
  // (built for minSdk 33 it calls them unconditionally) asks for its own
  // PackageInfo this way on a background thread; a missing class was an
  // uncaught NoClassDefFoundError that closed Pinball FX VR after its intro.
  public static final class PackageInfoFlags {
    private final long value;
    private PackageInfoFlags(long value) { this.value = value; }
    public static PackageInfoFlags of(long value) { return new PackageInfoFlags(value); }
    public long getValue() { return value; }
  }
  public static final class ApplicationInfoFlags {
    private final long value;
    private ApplicationInfoFlags(long value) { this.value = value; }
    public static ApplicationInfoFlags of(long value) { return new ApplicationInfoFlags(value); }
    public long getValue() { return value; }
  }
  public static final class ComponentInfoFlags {
    private final long value;
    private ComponentInfoFlags(long value) { this.value = value; }
    public static ComponentInfoFlags of(long value) { return new ComponentInfoFlags(value); }
    public long getValue() { return value; }
  }
  public PackageInfo getPackageInfo(String pkg, PackageInfoFlags flags) throws NameNotFoundException {
    return getPackageInfo(pkg, (int) flags.getValue());
  }
  public PackageInfo getPackageInfo(VersionedPackage pkg, PackageInfoFlags flags) throws NameNotFoundException {
    return getPackageInfo(pkg, (int) flags.getValue());
  }
  public ApplicationInfo getApplicationInfo(String pkg, ApplicationInfoFlags flags) throws NameNotFoundException {
    return getApplicationInfo(pkg, (int) flags.getValue());
  }
  public ActivityInfo getActivityInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
    return getActivityInfo(name, (int) flags.getValue());
  }
  public ServiceInfo getServiceInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
    return getServiceInfo(name, (int) flags.getValue());
  }
  public ActivityInfo getReceiverInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
    return getReceiverInfo(name, (int) flags.getValue());
  }
  public ProviderInfo getProviderInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
    return getProviderInfo(name, (int) flags.getValue());
  }
  public java.util.List<PackageInfo> getInstalledPackages(PackageInfoFlags flags) {
    return getInstalledPackages((int) flags.getValue());
  }
  public java.util.List<ResolveInfo> queryIntentServices(Intent intent, ResolveInfoFlags flags) {
    return queryIntentServices(intent, (int) flags.getValue());
  }
  public java.util.List<ResolveInfo> queryBroadcastReceivers(Intent intent, ResolveInfoFlags flags) {
    return queryBroadcastReceivers(intent, (int) flags.getValue());
  }
  public ResolveInfo resolveActivity(Intent intent, ResolveInfoFlags flags) {
    return resolveActivity(intent, (int) flags.getValue());
  }
  public ProviderInfo resolveContentProvider(String authority, ComponentInfoFlags flags) {
    return resolveContentProvider(authority, (int) flags.getValue());
  }
  /** Installed packages visible to the app: with package visibility (API 30), its own. */
  public java.util.List<PackageInfo> getInstalledPackages(int flags) {
    try {
      return new java.util.ArrayList<>(java.util.List.of(getPackageInfo(model.info.packageName, flags)));
    } catch (NameNotFoundException e) {
      throw new IllegalStateException(e);
    }
  }
  public java.util.List<ApplicationInfo> getInstalledApplications(int flags) {
    var list = new java.util.ArrayList<ApplicationInfo>();
    for (var info : getInstalledPackages(flags)) list.add(info.applicationInfo);
    return list;
  }
  /** Services are matched by explicit component; this framework records no service intent filters. */
  public ResolveInfo resolveService(Intent intent, int flags) {
    var matches = model.resolveServices(intent, flags);
    return matches.isEmpty() ? null : matches.get(0);
  }
  public ResolveInfo resolveActivity(Intent intent, int flags) {
    var matches = queryIntentActivities(intent, flags);
    return matches.isEmpty() ? null : matches.get(0);
  }
  public boolean hasSystemFeature(String name) {
    return hasSystemFeature(name, 0);
  }
  // XR supplies these features; optional Quest sensors are not exposed by Java.
  private static final java.util.Set<String> FEATURES =
      java.util.Set.of("android.hardware.vr.headtracking", "android.hardware.vr.high_performance",
          "android.software.vr.mode", FEATURE_BLUETOOTH, FEATURE_BLUETOOTH_LE, FEATURE_MICROPHONE);
  public FeatureInfo[] getSystemAvailableFeatures() {
    var features = new java.util.ArrayList<FeatureInfo>();
    FEATURES.stream()
        .sorted()
        .map(name -> {
          FeatureInfo feature = new FeatureInfo();
          feature.name = name;
          feature.version = 1;
          return feature;
        })
        .forEach(features::add);
    if (android.webkit.WebComponent.supported()) {
      FeatureInfo webView = new FeatureInfo();
      webView.name = FEATURE_WEBVIEW;
      features.add(webView);
    }
    int version = RuntimeEnvironment.host().vulkanHardwareVersion();
    if (version != 0) {
      FeatureInfo level = new FeatureInfo();
      level.name = FEATURE_VULKAN_HARDWARE_LEVEL;
      level.version = 0;
      features.add(level);
      FeatureInfo api = new FeatureInfo();
      api.name = FEATURE_VULKAN_HARDWARE_VERSION;
      api.version = version;
      features.add(api);
    }
    return features.toArray(FeatureInfo[]::new);
  }
  public boolean hasSystemFeature(String name, int version) {
    if (FEATURE_WEBVIEW.equals(name)) return version <= 0 && android.webkit.WebComponent.supported();
    if (FEATURES.contains(name)) return version <= 1;
    if (FEATURE_VULKAN_HARDWARE_LEVEL.equals(name))
      return version <= 0 && RuntimeEnvironment.host().vulkanHardwareVersion() != 0;
    if (FEATURE_VULKAN_HARDWARE_VERSION.equals(name)) {
      int available = RuntimeEnvironment.host().vulkanHardwareVersion();
      return available != 0 && version <= available;
    }
    return false;
  }
  public int checkPermission(String permission, String pkg) {
    // A declared permission is granted when a PC app would have it by default: install-time ones,
    // and runtime ones for the microphone, camera, storage, location, Bluetooth and the headset's
    // tracking (the computer's OS keeps its own consent for those). Personal data a phone holds
    // (contacts, calendar, calls, messages, phone identity, body sensors, activity) stays denied.
    if (!model.info.packageName.equals(pkg) || !model.permissions.contains(permission)) return -1;
    final String platform = "android.permission.";
    return permission.startsWith(platform) && PHONE_ONLY.contains(permission.substring(platform.length())) ? -1 : 0;
  }
  // Runtime permissions to data a PC app never gets by default.
  private static final java.util.Set<String> PHONE_ONLY = java.util.Set.of(
      "READ_CALENDAR", "WRITE_CALENDAR", "READ_CONTACTS", "WRITE_CONTACTS", "GET_ACCOUNTS",
      "READ_PHONE_STATE", "READ_PHONE_NUMBERS", "CALL_PHONE", "ANSWER_PHONE_CALLS", "READ_CALL_LOG",
      "WRITE_CALL_LOG", "ADD_VOICEMAIL", "USE_SIP", "PROCESS_OUTGOING_CALLS", "ACCEPT_HANDOVER", "BODY_SENSORS",
      "BODY_SENSORS_BACKGROUND", "ACTIVITY_RECOGNITION", "SEND_SMS", "RECEIVE_SMS", "READ_SMS", "RECEIVE_WAP_PUSH",
      "RECEIVE_MMS");
  // Android 12L's runtime ("dangerous") platform permissions; other platform permissions
  // are install-time. Unity reads each requested permission's level to pick what to request.
  private static final java.util.Set<String> DANGEROUS = java.util.Set.of(
      "READ_CALENDAR", "WRITE_CALENDAR", "CAMERA", "READ_CONTACTS", "WRITE_CONTACTS", "GET_ACCOUNTS",
      "ACCESS_FINE_LOCATION", "ACCESS_COARSE_LOCATION", "ACCESS_BACKGROUND_LOCATION", "RECORD_AUDIO",
      "READ_PHONE_STATE", "READ_PHONE_NUMBERS", "CALL_PHONE", "ANSWER_PHONE_CALLS", "READ_CALL_LOG",
      "WRITE_CALL_LOG", "ADD_VOICEMAIL", "USE_SIP", "PROCESS_OUTGOING_CALLS", "ACCEPT_HANDOVER", "BODY_SENSORS",
      "ACTIVITY_RECOGNITION", "SEND_SMS", "RECEIVE_SMS", "READ_SMS", "RECEIVE_WAP_PUSH", "RECEIVE_MMS",
      "READ_EXTERNAL_STORAGE", "WRITE_EXTERNAL_STORAGE", "ACCESS_MEDIA_LOCATION", "BLUETOOTH_SCAN",
      "BLUETOOTH_CONNECT", "BLUETOOTH_ADVERTISE", "UWB_RANGING");
  public PermissionInfo getPermissionInfo(String permission, int flags) throws NameNotFoundException {
    final String platform = "android.permission.";
    if (permission == null || !permission.startsWith(platform) || permission.length() == platform.length()) {
      var declared = model == null ? null : model.definedPermission(permission);
      if (declared != null) return declared;
      throw new NameNotFoundException(permission);
    }
    var info = new PermissionInfo();
    info.name = permission;
    info.packageName = "android";
    info.protectionLevel = DANGEROUS.contains(permission.substring(platform.length()))
        ? PermissionInfo.PROTECTION_DANGEROUS : PermissionInfo.PROTECTION_NORMAL;
    return info;
  }
  public CharSequence getApplicationLabel(ApplicationInfo info) {
    return info.nonLocalizedLabel != null ? info.nonLocalizedLabel : info.packageName;
  }
  public android.content.res.Resources getResourcesForApplication(ApplicationInfo info) {
    return RuntimeEnvironment.resources();
  }
  // AOSP returns null when the package or the resource is missing.
  public android.content.res.XmlResourceParser getXml(String pkg, int id, ApplicationInfo info) {
    try {
      return getResourcesForApplication(info).getXml(id);
    } catch (RuntimeException missing) {
      return null;
    }
  }
  // A Quest installs store apps through Oculus Core Mobile Services, so that is
  // the installer a game sees for itself. Other packages (a Quest's system
  // apps) answer null, as preinstalled packages do.
  public static final String STORE_INSTALLER = "com.oculus.ocms";
  public String getInstallerPackageName(String pkg) {
    return model.info.packageName.equals(pkg) ? STORE_INSTALLER : null;
  }
  // Talsec's start asks this (API 30); the same installer answer, or NameNotFound for other packages.
  public InstallSourceInfo getInstallSourceInfo(String pkg) throws NameNotFoundException {
    check(pkg);
    String installer = getInstallerPackageName(pkg);
    return new InstallSourceInfo(installer, null, null, installer);
  }
  // Framework code (views, widgets, resources) asks these of every app.
  // Application properties (<property> in the manifest) are not modelled; a
  // query finds none, as for an app that declares none.
  public java.util.List<?> queryApplicationProperty(String name) {
    return java.util.Collections.emptyList();
  }
  public int getUserId() {
    return android.os.UserHandle.myUserId();
  }
  public int getPackageUid(String pkg, int flags) throws NameNotFoundException {
    check(pkg);
    return android.os.Process.myUid();
  }
  public ApplicationInfo getApplicationInfoAsUser(String pkg, int flags, int user) throws NameNotFoundException {
    return getApplicationInfo(pkg, flags);
  }
  public ApplicationInfo getApplicationInfoAsUser(String pkg, int flags, android.os.UserHandle user)
      throws NameNotFoundException {
    return getApplicationInfo(pkg, flags);
  }
  public ApplicationInfo getApplicationInfoAsUser(String pkg, ApplicationInfoFlags flags, int user)
      throws NameNotFoundException {
    return getApplicationInfo(pkg, (int) flags.getValue());
  }
  public PackageInfo getPackageInfoAsUser(String pkg, int flags, int user) throws NameNotFoundException {
    return getPackageInfo(pkg, flags);
  }
  public java.util.List<ApplicationInfo> getInstalledApplications(ApplicationInfoFlags flags) {
    return getInstalledApplications((int) flags.getValue());
  }
  public java.util.List<ResolveInfo> queryIntentActivitiesAsUser(Intent intent, int flags, int user) {
    return queryIntentActivities(intent, flags);
  }
  public java.util.List<ResolveInfo> queryIntentActivitiesAsUser(Intent intent, int flags,
                                                                 android.os.UserHandle user) {
    return queryIntentActivities(intent, flags);
  }
  public java.util.List<ResolveInfo> queryIntentServicesAsUser(Intent intent, int flags, int user) {
    return queryIntentServices(intent, flags);
  }
  public java.util.List<ResolveInfo> queryIntentServicesAsUser(Intent intent, ResolveInfoFlags flags, int user) {
    return queryIntentServices(intent, (int) flags.getValue());
  }
  public java.util.List<ResolveInfo> queryIntentContentProviders(Intent intent, int flags) {
    return new java.util.ArrayList<>();
  }
  public ResolveInfo resolveActivityAsUser(Intent intent, int flags, int user) {
    return resolveActivity(intent, flags);
  }
  public ResolveInfo resolveActivityAsUser(Intent intent, String type, int flags, int user) {
    return resolveActivity(intent, flags);
  }
  public static final int SIGNATURE_MATCH = 0, SIGNATURE_NO_MATCH = -3, SIGNATURE_UNKNOWN_PACKAGE = -4;
  public int checkSignatures(String first, String second) {
    String own = model.info.packageName;
    if (!own.equals(first) || !own.equals(second)) return SIGNATURE_UNKNOWN_PACKAGE;
    return SIGNATURE_MATCH;
  }
  public boolean shouldShowRequestPermissionRationale(String permission) {
    return false;
  }
  public android.content.res.Resources getResourcesForApplication(String pkg) throws NameNotFoundException {
    check(pkg);
    return RuntimeEnvironment.resources();
  }
  public android.content.res.Resources getResourcesForActivity(ComponentName name) throws NameNotFoundException {
    return getResourcesForApplication(name.getPackageName());
  }
  // AOSP returns null when the package or the resource is missing.
  public CharSequence getText(String pkg, int id, ApplicationInfo info) {
    try {
      return getResourcesForApplication(info).getText(id);
    } catch (RuntimeException missing) {
      return null;
    }
  }
  public android.graphics.drawable.Drawable getDrawable(String pkg, int id, ApplicationInfo info) {
    if (id == 0) return null;
    try {
      return getResourcesForApplication(info).getDrawable(id, null);
    } catch (RuntimeException missing) {
      return null;
    }
  }
  public android.graphics.drawable.Drawable getDefaultActivityIcon() {
    return android.content.res.Resources.getSystem().getDrawable(android.R.drawable.sym_def_app_icon, null);
  }
  public android.graphics.drawable.Drawable getApplicationIcon(ApplicationInfo info) {
    android.graphics.drawable.Drawable icon = getDrawable(info.packageName, info.icon, info);
    return icon != null ? icon : getDefaultActivityIcon();
  }
  public android.graphics.drawable.Drawable loadUnbadgedItemIcon(PackageItemInfo item, ApplicationInfo info) {
    android.graphics.drawable.Drawable icon = getDrawable(item.packageName, item.icon, info);
    return icon != null ? icon : getDefaultActivityIcon();
  }
  public android.graphics.drawable.Drawable loadItemIcon(PackageItemInfo item, ApplicationInfo info) {
    return loadUnbadgedItemIcon(item, info);
  }
  public android.graphics.drawable.Drawable getUserBadgedIcon(android.graphics.drawable.Drawable icon,
                                                              android.os.UserHandle user) {
    return icon;
  }
  // Menu.addIntentOptions: the specific intents first, then the general one.
  public java.util.List<ResolveInfo> queryIntentActivityOptions(ComponentName caller, Intent[] specifics,
                                                                Intent intent, int flags) {
    java.util.List<ResolveInfo> results = new java.util.ArrayList<>();
    if (specifics != null)
      for (Intent specific : specifics)
        if (specific != null) results.addAll(queryIntentActivities(specific, flags));
    for (ResolveInfo info : queryIntentActivities(intent, flags))
      if (!results.contains(info)) results.add(info);
    return results;
  }
}
