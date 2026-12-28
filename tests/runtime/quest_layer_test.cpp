// The Quest compatibility layer between a Quest-style OpenXR 1.1 application
// and the mock runtime wearing one headset's capability profile
// (VENTURE_MOCK_HEADSET; each profile is its own ctest entry). The application
// goes through the real Khronos loader with the layer enabled from its
// manifest, as an adapted game does on the headset.
#define XR_USE_GRAPHICS_API_VULKAN
#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include "common/json.h"
#include "common/quest_xr_surface.h"
#include "headsets.h"
#include "quest_layer/haptics.h"
#include "quest_layer/layer.h"
#include "quest_layer/stereo_images.h"
#include "runtime/xr/layer_resolution.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

using namespace venture;

namespace {
// An elevated process (GitHub's Windows runners are) makes the OpenXR loader
// ignore XR_RUNTIME_JSON and XR_API_LAYER_PATH, so the mock runtime and the
// layer under test can't be selected there.
bool loader_ignores_test_environment() {
#ifdef _WIN32
  HANDLE token = nullptr;
  TOKEN_ELEVATION elevation{};
  DWORD size = 0;
  const bool elevated = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) &&
                        GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) &&
                        elevation.TokenIsElevated;
  if (token) CloseHandle(token);
  if (elevated) MESSAGE("skipped: the OpenXR loader ignores XR_RUNTIME_JSON in an elevated process");
  return elevated;
#else
  return false;
#endif
}
const mock::HeadsetProfile& profile() {
  const char* name = std::getenv("VENTURE_MOCK_HEADSET");
  const auto* found = name ? mock::headset_profile(name) : nullptr;
  REQUIRE_MESSAGE(found, "VENTURE_MOCK_HEADSET names no profile");
  return *found;
}
bool profile_has(std::string_view extension) {
  return std::ranges::find(profile().extensions, extension) != profile().extensions.end();
}
bool runtime_lacks_local_floor() {
  const char* absent = std::getenv("VENTURE_MOCK_NO_EXTENSIONS");
  return absent && std::string_view(absent).find("XR_EXT_local_floor") != std::string_view::npos;
}

// The layer library's report (export.cpp), from the copy the loader loaded.
std::string layer_report() {
  using Report = std::size_t (*)(char*, std::size_t);
#ifdef _WIN32
  auto* module = GetModuleHandleA(VENTURE_QUEST_LAYER_FILE);
  REQUIRE(module);
  auto report = reinterpret_cast<Report>(GetProcAddress(module, "ventureQuestLayerReport"));
#else
  void* module = dlopen(VENTURE_QUEST_LAYER_FILE, RTLD_NOW | RTLD_NOLOAD);
  REQUIRE(module);
  auto report = reinterpret_cast<Report>(dlsym(module, "ventureQuestLayerReport"));
  dlclose(module);
#endif
  REQUIRE(report);
  std::string text(report(nullptr, 0), '\0');
  report(text.data(), text.size() + 1);
  return text;
}

// The layer's records (quest_layer/records.h), at VENTURE_QUEST_LAYER_LOG.
std::string layer_records() {
  const char* path = std::getenv("VENTURE_QUEST_LAYER_LOG");
  REQUIRE_MESSAGE(path, "VENTURE_QUEST_LAYER_LOG is not set");
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}
bool recorded(std::string_view text) { return layer_records().find(text) != std::string::npos; }

template <typename F>
F function(XrInstance instance, const char* name) {
  PFN_xrVoidFunction pointer = nullptr;
  if (XR_FAILED(xrGetInstanceProcAddr(instance, name, &pointer))) return nullptr;
  return reinterpret_cast<F>(pointer);
}

bool same_pose(const XrPosef& a, const XrPosef& b) {
  const auto close = [](float x, float y) { return std::fabs(x - y) < 1e-5f; };
  return close(a.position.x, b.position.x) && close(a.position.y, b.position.y) && close(a.position.z, b.position.z) &&
         close(a.orientation.x, b.orientation.x) && close(a.orientation.y, b.orientation.y) &&
         close(a.orientation.z, b.orientation.z) && close(a.orientation.w, b.orientation.w);
}
}  // namespace

TEST_CASE("the layer answers Quest extensions at the versions Quest games are built against") {
  for (const auto& extension : quest_layer::emulated_extensions()) {
    CAPTURE(extension.name);
    const auto* quest = quest_xr::find(extension.name);
    REQUIRE(quest);
    CHECK(quest->kind == quest_xr::Kind::emulated);
    CHECK(quest->version == extension.version);
  }
}

TEST_CASE("the layer's manifests list exactly the extensions it answers") {
  for (const auto* path : {VENTURE_QUEST_LAYER_MANIFEST, VENTURE_QUEST_LAYER_IMPLICIT_MANIFEST}) {
    CAPTURE(path);
    std::ifstream in(path, std::ios::binary);
    REQUIRE(in);
    const auto manifest = parse_json(std::string(std::istreambuf_iterator<char>(in), {}));
    const auto& layer = manifest.at("api_layer");
    CHECK(layer.at("name") == VENTURE_QUEST_LAYER_NAME);
    std::set<std::pair<std::string, std::string>> listed, answered;
    for (const auto& extension : layer.at("instance_extensions"))
      listed.emplace(extension.at("name"), extension.at("extension_version"));
    for (const auto& extension : quest_layer::emulated_extensions())
      answered.emplace(extension.name, std::to_string(extension.version));
    CHECK(listed == answered);
  }
}

TEST_CASE("portable headset profiles expose no native Meta extensions") {
  if (loader_ignores_test_environment()) return;
  const auto name = profile().name;
  if (name != "pico" && name != "openxr-1.0") return;
  std::uint32_t count = 0;
  REQUIRE(xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr) == XR_SUCCESS);
  std::vector<XrExtensionProperties> list(count, {XR_TYPE_EXTENSION_PROPERTIES});
  REQUIRE(xrEnumerateInstanceExtensionProperties(nullptr, count, &count, list.data()) == XR_SUCCESS);
  for (const auto& extension : list) {
    const std::string_view ext = extension.extensionName;
    CAPTURE(ext);
    CHECK_FALSE(ext.starts_with("XR_FB_"));
    CHECK_FALSE(ext.starts_with("XR_META_"));
    CHECK_FALSE(ext.starts_with("XR_OCULUS_"));
  }
}

TEST_CASE("buffered vibrations preserve energy, limit the backlog and honor native errors") {
  struct Controller {
    XrHapticVibration pulse{};
    XrStructureType type{};
    XrResult result = XR_SUCCESS;
    static XrResult XRAPI_CALL apply(XrSession session, const XrHapticActionInfo*, const XrHapticBaseHeader* payload) {
      auto& self = *reinterpret_cast<Controller*>(session);
      self.type = payload->type;
      if (self.type == XR_TYPE_HAPTIC_VIBRATION) self.pulse = *reinterpret_cast<const XrHapticVibration*>(payload);
      return self.result;
    }
  } controller;
  auto session = reinterpret_cast<XrSession>(&controller);
  quest_layer::Haptics haptics;
  haptics.pcm = true;
  haptics.vibrate = &Controller::apply;
  XrHapticActionInfo action{XR_TYPE_HAPTIC_ACTION_INFO};
  auto apply = [&](const auto& payload) {
    return haptics.apply(session, &action, reinterpret_cast<const XrHapticBaseHeader*>(&payload));
  };
  std::uint32_t consumed{};
  float samples[] = {-1, 0, 1, 1};
  XrHapticPcmVibrationFB clip{XR_TYPE_HAPTIC_PCM_VIBRATION_FB, nullptr, 4, samples, 20, XR_FALSE, &consumed};
  REQUIRE(apply(clip) == XR_SUCCESS);
  CHECK(consumed == 2);
  CHECK(controller.type == XR_TYPE_HAPTIC_VIBRATION);
  CHECK(controller.pulse.duration == 100'000'000);
  CHECK(controller.pulse.amplitude == doctest::Approx(std::sqrt(0.5)));
  haptics.forget(session);
  clip.append = XR_TRUE;
  clip.sampleRate = 250;
  REQUIRE(apply(clip) == XR_SUCCESS);
  CHECK(consumed == 4);
  CHECK(controller.pulse.duration == 16'000'000);
  controller.result = XR_ERROR_ACTION_TYPE_MISMATCH;
  CHECK(apply(clip) == XR_ERROR_ACTION_TYPE_MISMATCH);
  CHECK(consumed == 0);
  controller.result = XR_SUCCESS;
  samples[0] = std::numeric_limits<float>::quiet_NaN();
  CHECK(apply(clip) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(consumed == 0);
  // The host supplies envelopes natively, even when PCM needs a fallback.
  XrHapticAmplitudeEnvelopeVibrationFB envelope{XR_TYPE_HAPTIC_AMPLITUDE_ENVELOPE_VIBRATION_FB, nullptr,
                                               25'000'000, 3, samples + 1};
  CHECK(apply(envelope) == XR_SUCCESS);
  CHECK(controller.type == XR_TYPE_HAPTIC_AMPLITUDE_ENVELOPE_VIBRATION_FB);
}

TEST_CASE("a game can require buffered haptics at startup on a core vibration controller") {
  if (loader_ignores_test_environment() || profile().name != "pico") return;
  // Request these by name, independently of the layer's advertised list.
  // A game can require them before asking for a system or submitting a frame.
  const char* extensions[] = {"XR_KHR_vulkan_enable2", "XR_FB_haptic_pcm", "XR_FB_haptic_amplitude_envelope"};
  const char* layer = VENTURE_QUEST_LAYER_NAME;
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  std::strcpy(create.applicationInfo.applicationName, "Buffered haptics");
  create.applicationInfo.apiVersion = XR_API_VERSION_1_1;
  create.enabledApiLayerCount = 1;
  create.enabledApiLayerNames = &layer;
  create.enabledExtensionCount = std::size(extensions);
  create.enabledExtensionNames = extensions;
  XrInstance instance{};
  REQUIRE(xrCreateInstance(&create, &instance) == XR_SUCCESS);
  const auto rate = function<PFN_xrGetDeviceSampleRateFB>(instance, "xrGetDeviceSampleRateFB");
  REQUIRE(rate);
  XrSystemGetInfo system_info{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
  XrSystemId system{};
  REQUIRE(xrGetSystem(instance, &system_info, &system) == XR_SUCCESS);
  XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
  binding.device = reinterpret_cast<VkDevice>(std::uintptr_t{1});
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, system};
  XrSession session{};
  REQUIRE(xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrActionSetCreateInfo set_info{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strcpy(set_info.actionSetName, "game");
  std::strcpy(set_info.localizedActionSetName, "Game");
  XrActionSet set{};
  REQUIRE(xrCreateActionSet(instance, &set_info, &set) == XR_SUCCESS);
  XrActionCreateInfo action_info{XR_TYPE_ACTION_CREATE_INFO};
  action_info.actionType = XR_ACTION_TYPE_VIBRATION_OUTPUT;
  std::strcpy(action_info.actionName, "rumble");
  std::strcpy(action_info.localizedActionName, "Rumble");
  XrActionSuggestedBinding rumble{};
  REQUIRE(xrCreateAction(set, &action_info, &rumble.action) == XR_SUCCESS);
  REQUIRE(xrStringToPath(instance, "/user/hand/right/output/haptic", &rumble.binding) == XR_SUCCESS);
  XrInteractionProfileSuggestedBinding touch{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr, 0, 1, &rumble};
  REQUIRE(xrStringToPath(instance, "/interaction_profiles/oculus/touch_controller", &touch.interactionProfile) ==
          XR_SUCCESS);
  REQUIRE(xrSuggestInteractionProfileBindings(instance, &touch) == XR_SUCCESS);
  XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1, &set};
  REQUIRE(xrAttachSessionActionSets(session, &attach) == XR_SUCCESS);
  const auto drain = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  drain();
  // The SDK can query the rate once and cache it before the session has focus.
  XrHapticActionInfo action{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, rumble.action};
  XrDevicePcmSampleRateStateFB device{XR_TYPE_DEVICE_PCM_SAMPLE_RATE_STATE_FB};
  REQUIRE(rate(session, &action, &device) == XR_SUCCESS);
  REQUIRE(device.sampleRate > 0);
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xrBeginSession(session, &begin) == XR_SUCCESS);
  drain();
  const float samples[] = {-0.5f, 0.5f, 1.0f};
  std::uint32_t consumed = 0;
  XrHapticPcmVibrationFB pcm{XR_TYPE_HAPTIC_PCM_VIBRATION_FB, nullptr, 3, samples, device.sampleRate, XR_FALSE, &consumed};
  const auto apply = [&](const auto& payload) {
    return xrApplyHapticFeedback(session, &action, reinterpret_cast<const XrHapticBaseHeader*>(&payload));
  };
  CHECK(apply(pcm) == XR_SUCCESS);
  CHECK(consumed == 3);
  pcm.sampleRate = 0;
  CHECK(apply(pcm) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(consumed == 0);
  XrHapticAmplitudeEnvelopeVibrationFB envelope{XR_TYPE_HAPTIC_AMPLITUDE_ENVELOPE_VIBRATION_FB, nullptr,
                                               40'000'000, 2, samples + 1};
  CHECK(apply(envelope) == XR_SUCCESS);
  envelope.amplitudes = samples;
  CHECK(apply(envelope) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(xrStopHapticFeedback(session, &action) == XR_SUCCESS);
  CHECK(xrDestroyActionSet(set) == XR_SUCCESS);
  CHECK(xrDestroySession(session) == XR_SUCCESS);
  CHECK(xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("OpenXR startup records distinguish a Vulkan probe from the game instance") {
  if (loader_ignores_test_environment()) return;
  const char* layer = VENTURE_QUEST_LAYER_NAME;
  const char* extension = XR_KHR_VULKAN_ENABLE_EXTENSION_NAME;
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  std::strcpy(create.applicationInfo.applicationName, "Two stage startup");
  create.applicationInfo.apiVersion = XR_API_VERSION_1_0;
  create.enabledApiLayerCount = create.enabledExtensionCount = 1;
  create.enabledApiLayerNames = &layer;
  create.enabledExtensionNames = &extension;
  for (int stage = 0; stage < 2; ++stage) {
    XrInstance instance{};
    REQUIRE(xrCreateInstance(&create, &instance) == XR_SUCCESS);
    XrSystemGetInfo info{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    XrSystemId system{};
    REQUIRE(xrGetSystem(instance, &info, &system) == XR_SUCCESS);
    REQUIRE(xrGetSystem(instance, &info, &system) == XR_SUCCESS);
    CHECK(xrDestroyInstance(instance) == XR_SUCCESS);
    const auto log = layer_records();
    const auto start = log.rfind("] instance: Two stage startup ");
    REQUIRE(start != log.npos);
    const auto first = log.find("] xrGetSystem completed", start);
    REQUIRE(first != log.npos);
    CHECK(log.find("] xrGetSystem completed", first + 1) == log.npos);
  }
}

TEST_CASE("a Quest OpenXR 1.1 game runs on this headset's runtime through the layer") {
  if (loader_ignores_test_environment()) return;
  const auto& headset = profile();
  CAPTURE(headset.name);
  const bool lowered = headset.api_minor == 0;

  // The game asks for 1.1 and every Quest extension the layer can answer.
  std::vector<const char*> extensions{XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME};
  std::set<std::string> expected_emulated;
  for (const auto& extension : quest_layer::emulated_extensions()) {
    extensions.push_back(extension.name);
    if (!profile_has(extension.name)) expected_emulated.emplace(extension.name);
  }
  const char* layers[] = {VENTURE_QUEST_LAYER_NAME};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  std::strcpy(create.applicationInfo.applicationName, "Quest layer test");
  create.applicationInfo.apiVersion = XR_API_VERSION_1_1;
  create.enabledApiLayerCount = 1;
  create.enabledApiLayerNames = layers;
  create.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
  create.enabledExtensionNames = extensions.data();
  XrInstance instance = XR_NULL_HANDLE;
  REQUIRE(xrCreateInstance(&create, &instance) == XR_SUCCESS);
  XrInstanceProperties guest{XR_TYPE_INSTANCE_PROPERTIES};
  REQUIRE(xrGetInstanceProperties(instance, &guest) == XR_SUCCESS);
  CHECK(std::string_view(guest.runtimeName) == "Oculus");
  CHECK(guest.runtimeVersion != 0);

  std::string emulated;
  for (const auto& name : expected_emulated) emulated += (emulated.empty() ? "" : ",") + name;
  const auto report = layer_report();
  CHECK(report == "lowered=" + std::string(lowered ? "1" : "0") + ";emulated=" + emulated + ";refresh_fallbacks=0");
  // The records name the game, what it asked for and what the layer did.
  CHECK(recorded("instance: Quest layer test 0, engine  0, OpenXR 1.1." +
                 std::to_string(XR_VERSION_PATCH(XR_API_VERSION_1_1)) + "; extensions: XR_KHR_vulkan_enable2, "));
  CHECK(recorded("created on "));
  std::string answered;
  for (const auto& name : expected_emulated) answered += (answered.empty() ? "" : ", ") + name;
  CHECK(recorded("; answered here: " + (answered.empty() ? std::string("none") : answered)));
  if (lowered) CHECK(recorded("; at OpenXR 1.0, the runtime's version"));

  XrSystemGetInfo system_info{XR_TYPE_SYSTEM_GET_INFO};
  system_info.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
  XrSystemId system = XR_NULL_SYSTEM_ID;
  REQUIRE(xrGetSystem(instance, &system_info, &system) == XR_SUCCESS);
  XrSystemProperties basic{XR_TYPE_SYSTEM_PROPERTIES};
  REQUIRE(xrGetSystemProperties(instance, system, &basic) == XR_SUCCESS);
  CHECK(recorded("xrGetSystem entered"));
  CHECK(recorded("xrGetSystem completed"));
  CHECK(recorded("xrGetSystemProperties completed"));
  CHECK(basic.vendorId == 0x2833);
  CHECK(std::string_view(basic.systemName) == "Oculus Quest 3");
  CHECK(basic.graphicsProperties.maxLayerCount > 0);
  if (expected_emulated.contains("XR_META_headset_id")) {
    XrSystemHeadsetIdPropertiesMETA model{XR_TYPE_SYSTEM_HEADSET_ID_PROPERTIES_META};
    XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES, &model};
    REQUIRE(xrGetSystemProperties(instance, system, &properties) == XR_SUCCESS);
    CHECK(std::ranges::any_of(model.id.data, [](auto b) { return b != 0; }));
    CHECK(properties.systemId == system);
  }
  // The mock binds no Vulkan objects without a Vulkan instance.
  XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
  binding.device = reinterpret_cast<VkDevice>(std::uintptr_t{1});
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, system};
  XrSession session = XR_NULL_HANDLE;
  REQUIRE(xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  const bool test_bindings = headset.name == "pico" || headset.name == "openxr-1.0" ||
                             headset.name == "android-xr" || headset.name == "frame";
  if (test_bindings) {
    XrActionSetCreateInfo set_info{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(set_info.actionSetName, "game");
    std::strcpy(set_info.localizedActionSetName, "Game");
    XrActionSet set{};
    REQUIRE(xrCreateActionSet(instance, &set_info, &set) == XR_SUCCESS);
    XrActionCreateInfo action_info{XR_TYPE_ACTION_CREATE_INFO};
    action_info.actionType = XR_ACTION_TYPE_POSE_INPUT;
    std::strcpy(action_info.actionName, "grip");
    std::strcpy(action_info.localizedActionName, "Grip");
    XrActionSuggestedBinding grip{};
    REQUIRE(xrCreateAction(set, &action_info, &grip.action) == XR_SUCCESS);
    REQUIRE(xrStringToPath(instance, "/user/hand/right/input/grip/pose", &grip.binding) == XR_SUCCESS);
    XrInteractionProfileSuggestedBinding touch{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    const char* requested = "/interaction_profiles/oculus/touch_controller";
    SUBCASE("Touch Plus bindings") { requested = "/interaction_profiles/meta/touch_controller_plus"; }
    SUBCASE("Touch Pro bindings") { requested = "/interaction_profiles/facebook/touch_controller_pro"; }
    REQUIRE(xrStringToPath(instance, requested, &touch.interactionProfile) == XR_SUCCESS);
    touch.countSuggestedBindings = 1;
    touch.suggestedBindings = &grip;
    REQUIRE(xrSuggestInteractionProfileBindings(instance, &touch) == XR_SUCCESS);
    const char* pico_profile = std::getenv("VENTURE_MOCK_PICO_PROFILE");
    if (headset.name == "pico") {
      REQUIRE(pico_profile);
      const bool ultra = std::string_view(pico_profile) == "/interaction_profiles/bytedance/pico_ultra_controller_bd";
      CHECK(recorded("mapped 1 bindings to /interaction_profiles/bytedance/pico4_controller"));
      CHECK(recorded("mapped 1 bindings to /interaction_profiles/bytedance/pico4s_controller"));
      CHECK(recorded("mapped 1 bindings to /interaction_profiles/bytedance/pico_ultra_controller_bd") == ultra);
      CHECK(recorded("mapped 1 bindings to /interaction_profiles/bytedance/pico_neo3_controller"));
    } else if (headset.name == "android-xr") {
      CHECK(recorded("mapped 1 bindings to /interaction_profiles/khr/generic_controller"));
    } else if (headset.name == "openxr-1.0") {
      CHECK(recorded("mapped 1 bindings to the simple controller"));
    } else if (std::string_view(requested) != "/interaction_profiles/oculus/touch_controller") {
      CHECK(recorded("mapped 1 bindings to /interaction_profiles/oculus/touch_controller"));
    }
    XrPath expected = touch.interactionProfile;
    if (headset.name != "frame") {
      SUBCASE("an explicit host binding has priority over later translated bindings") {
        XrInteractionProfileSuggestedBinding native = touch;
        const auto path = headset.name == "pico" ? pico_profile :
                          headset.name == "android-xr" ? "/interaction_profiles/khr/generic_controller" :
                                                        "/interaction_profiles/khr/simple_controller";
        REQUIRE(xrStringToPath(instance, path, &native.interactionProfile) == XR_SUCCESS);
        REQUIRE(xrSuggestInteractionProfileBindings(instance, &native) == XR_SUCCESS);
        REQUIRE(xrSuggestInteractionProfileBindings(instance, &touch) == XR_SUCCESS);
        expected = native.interactionProfile;
      }
    }
    XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1, &set};
    REQUIRE(xrAttachSessionActionSets(session, &attach) == XR_SUCCESS);
    XrPath right{};
    REQUIRE(xrStringToPath(instance, "/user/hand/right", &right) == XR_SUCCESS);
    XrInteractionProfileState active{XR_TYPE_INTERACTION_PROFILE_STATE};
    const auto before_query = layer_records().size();
    REQUIRE(xrGetCurrentInteractionProfile(session, right, &active) == XR_SUCCESS);
    CHECK(active.interactionProfile == expected);
    if (headset.name == "pico") {
      const auto marker = std::string("shim: active translated controller ") + pico_profile;
      REQUIRE(xrGetCurrentInteractionProfile(session, right, &active) == XR_SUCCESS);
      const auto log = layer_records().substr(before_query);
      if (expected == touch.interactionProfile) {
        CHECK(log.contains(marker));
        CHECK(log.find(marker) == log.rfind(marker));
      } else {
        CHECK_FALSE(log.contains(marker));
      }
      XrBoundSourcesForActionEnumerateInfo query{XR_TYPE_BOUND_SOURCES_FOR_ACTION_ENUMERATE_INFO, nullptr, grip.action};
      XrPath bound{};
      uint32_t count = 0;
      REQUIRE(xrEnumerateBoundSourcesForAction(session, &query, 1, &count, &bound) == XR_SUCCESS);
      CHECK(count == 1);
      CHECK(bound == grip.binding);
    }
    REQUIRE(xrDestroyActionSet(set) == XR_SUCCESS);
  }
  for (int i = 0; i < 100; ++i) {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    if (xrPollEvent(instance, &event) != XR_SUCCESS) continue;
    if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED &&
        reinterpret_cast<XrEventDataSessionStateChanged&>(event).state == XR_SESSION_STATE_READY)
      break;
  }
  if (expected_emulated.contains("XR_META_spatial_entity_discovery")) {
    XrSystemSpatialEntityPropertiesFB entities{XR_TYPE_SYSTEM_SPATIAL_ENTITY_PROPERTIES_FB};
    XrSystemSpaceDiscoveryPropertiesMETA capabilities{XR_TYPE_SYSTEM_SPACE_DISCOVERY_PROPERTIES_META, &entities};
    XrSystemProperties system_properties{XR_TYPE_SYSTEM_PROPERTIES, &capabilities};
    REQUIRE(xrGetSystemProperties(instance, system, &system_properties) == XR_SUCCESS);
    CHECK(capabilities.supportsSpaceDiscovery == XR_TRUE);
    if (expected_emulated.contains("XR_FB_spatial_entity")) CHECK(entities.supportsSpatialEntity == XR_TRUE);
    const auto discover = function<PFN_xrDiscoverSpacesMETA>(instance, "xrDiscoverSpacesMETA");
    const auto retrieve = function<PFN_xrRetrieveSpaceDiscoveryResultsMETA>(instance, "xrRetrieveSpaceDiscoveryResultsMETA");
    XrAsyncRequestIdFB request{};
    XrSpaceDiscoveryInfoMETA info{XR_TYPE_SPACE_DISCOVERY_INFO_META};
    info.filterCount = 1;
    CHECK(discover(session, &info, &request) == XR_ERROR_VALIDATION_FAILURE);
    info.filterCount = 0;
    REQUIRE(discover(session, &info, &request) == XR_SUCCESS);
    REQUIRE(request != 0);
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    REQUIRE(xrPollEvent(instance, &event) == XR_SUCCESS);
    // Deliver the action set's native interaction-profile change before
    // the local discovery result.
    if (test_bindings) {
      REQUIRE(event.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED);
      event = {XR_TYPE_EVENT_DATA_BUFFER};
      REQUIRE(xrPollEvent(instance, &event) == XR_SUCCESS);
    }
    REQUIRE(event.type == XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_RESULTS_AVAILABLE_META);
    CHECK(reinterpret_cast<XrEventDataSpaceDiscoveryResultsAvailableMETA&>(event).requestId == request);
    XrSpaceDiscoveryResultsMETA results{XR_TYPE_SPACE_DISCOVERY_RESULTS_META};
    results.resultCountOutput = 42;
    REQUIRE(retrieve(session, request, &results) == XR_SUCCESS);
    CHECK(results.resultCountOutput == 0);
    CHECK(retrieve(session, request + 1, &results) == XR_ERROR_VALIDATION_FAILURE);
    event = {XR_TYPE_EVENT_DATA_BUFFER};
    REQUIRE(xrPollEvent(instance, &event) == XR_SUCCESS);
    REQUIRE(event.type == XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_COMPLETE_META);
    const auto& done = reinterpret_cast<XrEventDataSpaceDiscoveryCompleteMETA&>(event);
    CHECK(done.requestId == request);
    CHECK(done.result == XR_SUCCESS);
  }
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xrBeginSession(session, &begin) == XR_SUCCESS);
  XrFrameState frame{XR_TYPE_FRAME_STATE};
  REQUIRE(xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
  REQUIRE(xrBeginFrame(session, nullptr) == XR_SUCCESS);
  XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, frame.predictedDisplayTime, XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
  REQUIRE(xrEndFrame(session, &end) == XR_SUCCESS);
  CHECK(recorded("xrWaitFrame entered"));
  CHECK(recorded("xrWaitFrame completed"));
  CHECK(recorded("xrBeginFrame completed"));
  CHECK(recorded("xrEndFrame completed"));
  // A rejected repeat is not an extra submission in the 21-frame report.
  CHECK(xrEndFrame(session, &end) == XR_ERROR_CALL_ORDER_INVALID);
  SUBCASE("an app's local anchors can be saved, queried and erased without a room scan") {
    const auto create_anchor = function<PFN_xrCreateSpatialAnchorFB>(instance, "xrCreateSpatialAnchorFB");
    const auto uuid = function<PFN_xrGetSpaceUuidFB>(instance, "xrGetSpaceUuidFB");
    const auto components = function<PFN_xrEnumerateSpaceSupportedComponentsFB>(
        instance, "xrEnumerateSpaceSupportedComponentsFB");
    const auto set = function<PFN_xrSetSpaceComponentStatusFB>(instance, "xrSetSpaceComponentStatusFB");
    const auto get = function<PFN_xrGetSpaceComponentStatusFB>(instance, "xrGetSpaceComponentStatusFB");
    const auto save = function<PFN_xrSaveSpaceFB>(instance, "xrSaveSpaceFB");
    const auto erase = function<PFN_xrEraseSpaceFB>(instance, "xrEraseSpaceFB");
    const auto query = function<PFN_xrQuerySpacesFB>(instance, "xrQuerySpacesFB");
    const auto retrieve = function<PFN_xrRetrieveSpaceQueryResultsFB>(instance, "xrRetrieveSpaceQueryResultsFB");
    const auto discover = function<PFN_xrDiscoverSpacesMETA>(instance, "xrDiscoverSpacesMETA");
    const auto discovery = function<PFN_xrRetrieveSpaceDiscoveryResultsMETA>(
        instance, "xrRetrieveSpaceDiscoveryResultsMETA");
    REQUIRE(create_anchor);
    REQUIRE(uuid);
    REQUIRE(components);
    REQUIRE(set);
    REQUIRE(get);
    REQUIRE(save);
    REQUIRE(erase);
    REQUIRE(query);
    REQUIRE(retrieve);
    REQUIRE(discover);
    REQUIRE(discovery);

    XrAsyncRequestIdFB id{};
    const auto next = [&]<typename T>(T event) {
      XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
      do {
        buffer = {XR_TYPE_EVENT_DATA_BUFFER};
        REQUIRE(xrPollEvent(instance, &buffer) == XR_SUCCESS);
      } while (buffer.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED);
      REQUIRE(buffer.type == event.type);
      std::memcpy(&event, &buffer, sizeof(event));
      CHECK(event.requestId == id);
      return event;
    };
    XrReferenceSpaceCreateInfo origin{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_LOCAL,
                                      {{0, 0, 0, 1}, {0.5f, 0, 1}}};
    XrSpace base{};
    REQUIRE(xrCreateReferenceSpace(session, &origin, &base) == XR_SUCCESS);
    XrSpatialAnchorCreateInfoFB offset{XR_TYPE_SPATIAL_ANCHOR_CREATE_INFO_FB, nullptr, base,
                                       {{0, 0, 0, 1}, {1, 2, 3}}, frame.predictedDisplayTime};
    REQUIRE(create_anchor(session, &offset, &id) == XR_SUCCESS);
    auto created = next(XrEventDataSpatialAnchorCreateCompleteFB{XR_TYPE_EVENT_DATA_SPATIAL_ANCHOR_CREATE_COMPLETE_FB});
    REQUIRE(created.result == XR_SUCCESS);
    XrUuidEXT original{};
    REQUIRE(uuid(created.space, &original) == XR_SUCCESS);
    CHECK(std::memcmp(&original, &created.uuid, sizeof(original)) == 0);
    std::uint32_t count{};
    REQUIRE(components(created.space, 0, &count, nullptr) == XR_SUCCESS);
    CHECK(count == 2);
    XrSpaceComponentStatusSetInfoFB change{XR_TYPE_SPACE_COMPONENT_STATUS_SET_INFO_FB, nullptr,
                                           XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, XR_FALSE};
    for (XrBool32 enabled : {XR_FALSE, XR_TRUE}) {
      change.enabled = enabled;
      REQUIRE(set(created.space, &change, &id) == XR_SUCCESS);
      CHECK(next(XrEventDataSpaceSetStatusCompleteFB{XR_TYPE_EVENT_DATA_SPACE_SET_STATUS_COMPLETE_FB}).enabled == enabled);
      XrSpaceComponentStatusFB status{XR_TYPE_SPACE_COMPONENT_STATUS_FB};
      REQUIRE(get(created.space, change.componentType, &status) == XR_SUCCESS);
      CHECK(status.enabled == enabled);
      XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
      REQUIRE(xrLocateSpace(created.space, base, offset.time, &location) == XR_SUCCESS);
      CHECK(bool(location.locationFlags) == bool(enabled));
      // Hosts with 1.1 core batching and those lowered to single-space
      // locates must agree about a disabled anchor in the same batch.
      for (const auto* name : {"xrLocateSpaces", "xrLocateSpacesKHR"}) {
        const auto locate = function<PFN_xrLocateSpaces>(instance, name);
        REQUIRE(locate);
        const XrSpace spaces[]{created.space, base};
        XrSpacesLocateInfo batch{XR_TYPE_SPACES_LOCATE_INFO, nullptr, base, offset.time, 2, spaces};
        XrSpaceLocationData data[2]{};
        XrSpaceVelocityData velocity[2]{};
        XrSpaceVelocities velocities{XR_TYPE_SPACE_VELOCITIES, nullptr, 2, velocity};
        XrSpaceLocations locations{XR_TYPE_SPACE_LOCATIONS, &velocities, 2, data};
        REQUIRE(locate(session, &batch, &locations) == XR_SUCCESS);
        CHECK(data[0].locationFlags == location.locationFlags);
        CHECK(data[1].locationFlags != 0);
        if (!enabled) CHECK(velocity[0].velocityFlags == 0);
      }
      if (enabled) CHECK(same_pose(location.pose, offset.poseInSpace));
      else {
        auto relative = offset;
        relative.space = created.space;
        CHECK(create_anchor(session, &relative, &id) == XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB);
      }
    }
    XrSpaceSaveInfoFB storage{XR_TYPE_SPACE_SAVE_INFO_FB, nullptr, created.space, XR_SPACE_STORAGE_LOCATION_CLOUD_FB,
                              XR_SPACE_PERSISTENCE_MODE_INDEFINITE_FB};
    REQUIRE(save(session, &storage, &id) == XR_SUCCESS);
    CHECK(next(XrEventDataSpaceSaveCompleteFB{XR_TYPE_EVENT_DATA_SPACE_SAVE_COMPLETE_FB}).result ==
          XR_ERROR_SPACE_CLOUD_STORAGE_DISABLED_FB);
    storage.location = XR_SPACE_STORAGE_LOCATION_LOCAL_FB;
    REQUIRE(save(session, &storage, &id) == XR_SUCCESS);
    REQUIRE(next(XrEventDataSpaceSaveCompleteFB{XR_TYPE_EVENT_DATA_SPACE_SAVE_COMPLETE_FB}).result == XR_SUCCESS);
    REQUIRE(xrDestroySpace(created.space) == XR_SUCCESS);
    XrSpaceUuidFilterInfoFB ids{XR_TYPE_SPACE_UUID_FILTER_INFO_FB, nullptr, 1, &original};
    XrSpaceQueryInfoFB find{XR_TYPE_SPACE_QUERY_INFO_FB, nullptr, XR_SPACE_QUERY_ACTION_LOAD_FB, 1, 0,
                            reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB*>(&ids)};
    REQUIRE(query(session, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB*>(&find), &id) == XR_SUCCESS);
    next(XrEventDataSpaceQueryResultsAvailableFB{XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB});
    XrSpaceQueryResultsFB results{XR_TYPE_SPACE_QUERY_RESULTS_FB};
    REQUIRE(retrieve(session, id, &results) == XR_SUCCESS);
    REQUIRE(results.resultCountOutput == 1);
    XrSpaceQueryResultFB hit{};
    results.resultCapacityInput = 1;
    results.results = &hit;
    REQUIRE(retrieve(session, id, &results) == XR_SUCCESS);
    CHECK(std::memcmp(&original, &hit.uuid, sizeof(original)) == 0);
    REQUIRE(next(XrEventDataSpaceQueryCompleteFB{XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB}).result == XR_SUCCESS);
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
    REQUIRE(xrLocateSpace(hit.space, base, offset.time, &location) == XR_SUCCESS);
    CHECK(same_pose(location.pose, offset.poseInSpace));

    for (unsigned expected : {1u, 0u}) {
      if (!expected) {
        XrSpaceEraseInfoFB remove{XR_TYPE_SPACE_ERASE_INFO_FB, nullptr, hit.space, XR_SPACE_STORAGE_LOCATION_LOCAL_FB};
        REQUIRE(erase(session, &remove, &id) == XR_SUCCESS);
        REQUIRE(next(XrEventDataSpaceEraseCompleteFB{XR_TYPE_EVENT_DATA_SPACE_ERASE_COMPLETE_FB}).result == XR_SUCCESS);
      }
      XrSpaceDiscoveryInfoMETA search{XR_TYPE_SPACE_DISCOVERY_INFO_META};
      REQUIRE(discover(session, &search, &id) == XR_SUCCESS);
      next(XrEventDataSpaceDiscoveryResultsAvailableMETA{XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_RESULTS_AVAILABLE_META});
      XrSpaceDiscoveryResultsMETA found{XR_TYPE_SPACE_DISCOVERY_RESULTS_META};
      REQUIRE(discovery(session, id, &found) == XR_SUCCESS);
      CHECK(found.resultCountOutput == expected);
      CHECK(next(XrEventDataSpaceDiscoveryCompleteMETA{XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_COMPLETE_META}).result ==
            XR_SUCCESS);
    }
    CHECK(xrDestroySpace(hit.space) == XR_SUCCESS);
    CHECK(xrDestroySpace(base) == XR_SUCCESS);
  }
  SUBCASE("layer resolution follows the host stereo size and frame time") {
    if (expected_emulated.contains("XR_META_recommended_layer_resolution")) {
      const auto recommend = function<PFN_xrGetRecommendedLayerResolutionMETA>(
          instance, "xrGetRecommendedLayerResolutionMETA");
      XrReferenceSpaceCreateInfo origin{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
      origin.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
      origin.poseInReferenceSpace.orientation.w = 1;
      XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
      REQUIRE(xrCreateReferenceSpace(session, &origin, &projection.space) == XR_SUCCESS);
      XrRecommendedLayerResolutionGetInfoMETA query{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_GET_INFO_META};
      XrRecommendedLayerResolutionMETA output{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META};
      query.predictedDisplayTime = frame.predictedDisplayTime;
      CHECK(recommend(session, &query, &output) == XR_ERROR_VALIDATION_FAILURE);
      query.layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
      CHECK(recommend(session, &query, &output) == XR_ERROR_VALIDATION_FAILURE);
      XrCompositionLayerProjectionView eyes[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                                {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
      projection.viewCount = 2;
      projection.views = eyes;
      --query.predictedDisplayTime;
      CHECK(recommend(session, &query, &output) == XR_ERROR_TIME_INVALID);
      ++query.predictedDisplayTime;
      REQUIRE(recommend(session, &query, &output) == XR_SUCCESS);
      REQUIRE(output.isValid == XR_TRUE);
      XrViewConfigurationView views[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
      std::uint32_t count = 0;
      REQUIRE(xrEnumerateViewConfigurationViews(instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                 2, &count, views) == XR_SUCCESS);
      REQUIRE(count == 2);
      CHECK(output.recommendedImageDimensions.width == int(views[0].recommendedImageRectWidth));
      CHECK(output.recommendedImageDimensions.height == int(views[0].recommendedImageRectHeight));
      eyes[0].subImage.swapchain = reinterpret_cast<XrSwapchain>(std::uintptr_t{17});
      CHECK(recommend(session, &query, &output) == XR_ERROR_HANDLE_INVALID);
      REQUIRE(xrDestroySpace(projection.space) == XR_SUCCESS);
    }
  }
  // A recenter can retire a space while Unity's render thread is finishing
  // its frame. This fixture has no actual GPU: omit the quad's swapchain
  // so the mock's layer validation distinguishes a live space (bad image)
  // from a stale handle, then submit the usual empty frame.
  XrCompositionLayerQuad pending{XR_TYPE_COMPOSITION_LAYER_QUAD};
  const auto* header = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&pending);
  SUBCASE("a retired origin survives the pending layer and is collected on an empty frame") {
    XrReferenceSpaceCreateInfo origin{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    origin.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    origin.poseInReferenceSpace.orientation.w = 1;
    REQUIRE(xrCreateReferenceSpace(session, &origin, &pending.space) == XR_SUCCESS);
  }
  // More frames for the session's frame timing.
  for (int i = 0; i < 20; ++i) {
    XrFrameState state{XR_TYPE_FRAME_STATE};
    REQUIRE(xrWaitFrame(session, nullptr, &state) == XR_SUCCESS);
    REQUIRE(xrBeginFrame(session, nullptr) == XR_SUCCESS);
    XrFrameEndInfo info{XR_TYPE_FRAME_END_INFO, nullptr, state.predictedDisplayTime, XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
    if (pending.space && i < 2) {
      if (i == 0) {
        REQUIRE(xrDestroySpace(pending.space) == XR_SUCCESS);
        CHECK(xrDestroySpace(pending.space) == XR_ERROR_HANDLE_INVALID);
      }
      auto with_layer = info;
      with_layer.layerCount = 1;
      with_layer.layers = &header;
      const XrResult expected = i == 0 ? XR_ERROR_LAYER_INVALID : XR_ERROR_HANDLE_INVALID;
      CHECK(xrEndFrame(session, &with_layer) == expected);
    }
    REQUIRE(xrEndFrame(session, &info) == XR_SUCCESS);
  }

  SUBCASE("refresh rates") {
    const auto list = function<PFN_xrEnumerateDisplayRefreshRatesFB>(instance, "xrEnumerateDisplayRefreshRatesFB");
    const auto get = function<PFN_xrGetDisplayRefreshRateFB>(instance, "xrGetDisplayRefreshRateFB");
    const auto request = function<PFN_xrRequestDisplayRefreshRateFB>(instance, "xrRequestDisplayRefreshRateFB");
    REQUIRE(list);
    REQUIRE(get);
    REQUIRE(request);
    std::uint32_t count = 0;
    REQUIRE(list(session, 0, &count, nullptr) == XR_SUCCESS);
    std::vector<float> rates(count);
    REQUIRE(list(session, count, &count, rates.data()) == XR_SUCCESS);
    REQUIRE(!rates.empty());
    if (expected_emulated.contains("XR_FB_display_refresh_rate")) {
      // The display rate the runtime reports through xrWaitFrame.
      const float hz = std::round(1e11f / static_cast<float>(frame.predictedDisplayPeriod)) / 100.0f;
      CHECK(rates == std::vector<float>{hz});
    } else {
      CHECK(std::ranges::equal(rates, headset.refresh_rates));
    }
    // Every listed rate is granted, as on Quest.
    for (const float rate : rates) CHECK(request(session, rate) == XR_SUCCESS);
    CHECK(request(session, 0.0f) == XR_SUCCESS);
    CHECK(request(session, 61.0f) == XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB);
    // An error a game gets is recorded with the function's name.
    CHECK(recorded("xrRequestDisplayRefreshRateFB returned XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB"));
    if (headset.refuses_refresh_requests)
      CHECK(recorded("the runtime lists the rate but returned XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB"));
    float current = 0;
    CHECK(get(session, &current) == XR_SUCCESS);
    CHECK(std::ranges::find(rates, current) != rates.end());
    const auto fallbacks = headset.refuses_refresh_requests ? rates.size() : 0;
    CHECK(layer_report().ends_with(";refresh_fallbacks=" + std::to_string(fallbacks)));
  }

  SUBCASE("spaces") {
    XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    space_info.poseInReferenceSpace.orientation.w = 1;
    for (int legacy : {1000043000, 1000043001}) {
      XrSpace space = XR_NULL_HANDLE;
      space_info.referenceSpaceType = static_cast<XrReferenceSpaceType>(legacy);
      REQUIRE(xrCreateReferenceSpace(session, &space_info, &space) == XR_SUCCESS);
      CHECK(xrDestroySpace(space) == XR_SUCCESS);
    }
    XrSpace floor = XR_NULL_HANDLE, stage = XR_NULL_HANDLE, view = XR_NULL_HANDLE, local = XR_NULL_HANDLE;
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR;
    REQUIRE(xrCreateReferenceSpace(session, &space_info, &floor) == XR_SUCCESS);
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    REQUIRE(xrCreateReferenceSpace(session, &space_info, &stage) == XR_SUCCESS);
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    REQUIRE(xrCreateReferenceSpace(session, &space_info, &view) == XR_SUCCESS);
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    REQUIRE(xrCreateReferenceSpace(session, &space_info, &local) == XR_SUCCESS);

    std::uint32_t count = 0;
    REQUIRE(xrEnumerateReferenceSpaces(session, 0, &count, nullptr) == XR_SUCCESS);
    std::vector<XrReferenceSpaceType> types(count);
    REQUIRE(xrEnumerateReferenceSpaces(session, count, &count, types.data()) == XR_SUCCESS);
    CHECK(std::ranges::find(types, XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR) != types.end());

    const auto time = frame.predictedDisplayTime;
    const XrSpace spaces[] = {view, floor, stage};
    std::vector<XrSpaceLocation> single;
    for (const auto space : spaces) {
      XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
      REQUIRE(xrLocateSpace(space, local, time, &location) == XR_SUCCESS);
      single.push_back(location);
    }
    if (lowered && runtime_lacks_local_floor()) {
      CHECK(same_pose(single[1].pose, single[2].pose));
      CHECK(recorded("shim: the LOCAL_FLOOR space is the runtime's STAGE space"));
    }

    // xrLocateSpaces (1.1 core) where the layer lowered the instance, and
    // xrLocateSpacesKHR where it answers XR_KHR_locate_spaces.
    std::vector<const char*> names;
    if (lowered) names.push_back("xrLocateSpaces");
    if (expected_emulated.contains("XR_KHR_locate_spaces")) names.push_back("xrLocateSpacesKHR");
    for (const auto* name : names) {
      CAPTURE(name);
      const auto locate = function<PFN_xrLocateSpaces>(instance, name);
      REQUIRE(locate);
      XrSpaceLocationData data[3]{};
      XrSpaceVelocityData velocity[3]{};
      XrSpaceVelocities velocities{XR_TYPE_SPACE_VELOCITIES, nullptr, 3, velocity};
      XrSpaceLocations locations{XR_TYPE_SPACE_LOCATIONS, &velocities, 3, data};
      XrSpacesLocateInfo info{XR_TYPE_SPACES_LOCATE_INFO, nullptr, local, time, 3, spaces};
      REQUIRE(locate(session, &info, &locations) == XR_SUCCESS);
      for (int i = 0; i < 3; ++i) {
        CHECK(data[i].locationFlags == single[i].locationFlags);
        CHECK(same_pose(data[i].pose, single[i].pose));
      }
      locations.locationCount = 2;
      CHECK(locate(session, &info, &locations) == XR_ERROR_VALIDATION_FAILURE);
    }
    for (const auto space : {floor, stage, view, local}) CHECK(xrDestroySpace(space) == XR_SUCCESS);
  }

  SUBCASE("foveation profiles can be created and retired without native foveation") {
    if (expected_emulated.contains("XR_FB_foveation")) {
      const auto make = function<PFN_xrCreateFoveationProfileFB>(instance, "xrCreateFoveationProfileFB");
      const auto drop = function<PFN_xrDestroyFoveationProfileFB>(instance, "xrDestroyFoveationProfileFB");
      REQUIRE(make);
      REQUIRE(drop);
      REQUIRE(function<PFN_xrUpdateSwapchainFB>(instance, "xrUpdateSwapchainFB"));
      REQUIRE(function<PFN_xrGetSwapchainStateFB>(instance, "xrGetSwapchainStateFB"));
      XrFoveationLevelProfileCreateInfoFB level{XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB};
      level.level = XR_FOVEATION_LEVEL_HIGH_FB;
      level.dynamic = XR_FOVEATION_DYNAMIC_LEVEL_ENABLED_FB;
      XrFoveationProfileCreateInfoFB create_profile{XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB, &level};
      XrFoveationProfileFB profile = XR_NULL_HANDLE;
      level.verticalOffset = NAN;
      CHECK(make(session, &create_profile, &profile) == XR_ERROR_VALIDATION_FAILURE);
      CHECK(profile == XR_NULL_HANDLE);
      level.verticalOffset = 0;
      REQUIRE(make(session, &create_profile, &profile) == XR_SUCCESS);
      CHECK(profile != XR_NULL_HANDLE);
      REQUIRE(drop(profile) == XR_SUCCESS);
      CHECK(drop(profile) == XR_ERROR_HANDLE_INVALID);
    }
  }

  SUBCASE("the fallback leaves the host boundary visible") {
    if (expected_emulated.contains("XR_META_boundary_visibility")) {
      XrSystemBoundaryVisibilityPropertiesMETA caps{XR_TYPE_SYSTEM_BOUNDARY_VISIBILITY_PROPERTIES_META};
      XrSystemProperties props{XR_TYPE_SYSTEM_PROPERTIES, &caps};
      REQUIRE(xrGetSystemProperties(instance, system, &props) == XR_SUCCESS);
      CHECK(caps.supportsBoundaryVisibility == XR_TRUE);
      const auto request = function<PFN_xrRequestBoundaryVisibilityMETA>(instance, "xrRequestBoundaryVisibilityMETA");
      REQUIRE(request);
      CHECK(request(session, XR_BOUNDARY_VISIBILITY_NOT_SUPPRESSED_META) == XR_SUCCESS);
      CHECK(request(session, XR_BOUNDARY_VISIBILITY_SUPPRESSED_META) == XR_BOUNDARY_VISIBILITY_SUPPRESSION_NOT_ALLOWED_META);
    }
  }

  SUBCASE("performance hints on a host without power controls") {
    if (expected_emulated.contains("XR_EXT_performance_settings")) {
      const auto set = function<PFN_xrPerfSettingsSetPerformanceLevelEXT>(instance, "xrPerfSettingsSetPerformanceLevelEXT");
      REQUIRE(set);
      for (auto domain : {XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_DOMAIN_GPU_EXT}) {
        for (auto level : {XR_PERF_SETTINGS_LEVEL_POWER_SAVINGS_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT,
                           XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT, XR_PERF_SETTINGS_LEVEL_BOOST_EXT})
          CHECK(set(session, domain, level) == XR_SUCCESS);
        CHECK(set(session, domain, XR_PERF_SETTINGS_LEVEL_MAX_ENUM_EXT) == XR_ERROR_VALIDATION_FAILURE);
      }
      CHECK(set(session, XR_PERF_SETTINGS_DOMAIN_MAX_ENUM_EXT, XR_PERF_SETTINGS_LEVEL_BOOST_EXT) ==
            XR_ERROR_VALIDATION_FAILURE);
    }
  }

  SUBCASE("metric paths and session state without invented samples") {
    if (expected_emulated.contains("XR_META_performance_metrics")) {
      const auto list = function<PFN_xrEnumeratePerformanceMetricsCounterPathsMETA>(
          instance, "xrEnumeratePerformanceMetricsCounterPathsMETA");
      const auto set = function<PFN_xrSetPerformanceMetricsStateMETA>(instance, "xrSetPerformanceMetricsStateMETA");
      const auto get = function<PFN_xrGetPerformanceMetricsStateMETA>(instance, "xrGetPerformanceMetricsStateMETA");
      const auto query = function<PFN_xrQueryPerformanceMetricsCounterMETA>(instance, "xrQueryPerformanceMetricsCounterMETA");
      REQUIRE(list);
      REQUIRE(set);
      REQUIRE(get);
      REQUIRE(query);
      std::uint32_t count{};
      REQUIRE(list(instance, 0, &count, nullptr) == XR_SUCCESS);
      REQUIRE(count >= 2);
      std::vector<XrPath> paths(count);
      CHECK(list(instance, count - 1, &count, paths.data()) == XR_ERROR_SIZE_INSUFFICIENT);
      REQUIRE(list(instance, count, &count, paths.data()) == XR_SUCCESS);
      CHECK(std::set<XrPath>(paths.begin(), paths.end()).size() == count);
      XrPath cpu{}, unknown{};
      REQUIRE(xrStringToPath(instance, "/perfmetrics_meta/app/cpu_frametime", &cpu) == XR_SUCCESS);
      REQUIRE(xrStringToPath(instance, "/user/head", &unknown) == XR_SUCCESS);
      CHECK(std::ranges::find(paths, cpu) != paths.end());
      XrPerformanceMetricsStateMETA state{XR_TYPE_PERFORMANCE_METRICS_STATE_META};
      XrPerformanceMetricsCounterMETA counter{XR_TYPE_PERFORMANCE_METRICS_COUNTER_META};
      REQUIRE(get(session, &state) == XR_SUCCESS);
      CHECK(state.enabled == XR_FALSE);
      CHECK(query(session, cpu, &counter) == XR_ERROR_VALIDATION_FAILURE);
      state.enabled = XR_TRUE;
      REQUIRE(set(session, &state) == XR_SUCCESS);
      state.enabled = XR_FALSE;
      REQUIRE(get(session, &state) == XR_SUCCESS);
      CHECK(state.enabled == XR_TRUE);
      CHECK(query(session, unknown, &counter) == XR_ERROR_PATH_UNSUPPORTED);
      for (auto path : paths) {
        counter.counterFlags = ~XrFlags64{0};
        REQUIRE(query(session, path, &counter) == XR_SUCCESS);
        CHECK(counter.counterFlags == 0);
      }
      state.enabled = XR_FALSE;
      REQUIRE(set(session, &state) == XR_SUCCESS);
      CHECK(query(session, cpu, &counter) == XR_ERROR_VALIDATION_FAILURE);
    }
  }

  SUBCASE("color space and thread hints") {
    if (expected_emulated.contains("XR_FB_color_space")) {
      const auto list = function<PFN_xrEnumerateColorSpacesFB>(instance, "xrEnumerateColorSpacesFB");
      const auto set = function<PFN_xrSetColorSpaceFB>(instance, "xrSetColorSpaceFB");
      REQUIRE(list);
      REQUIRE(set);
      std::uint32_t count = 0;
      REQUIRE(list(session, 0, &count, nullptr) == XR_SUCCESS);
      std::vector<XrColorSpaceFB> spaces(count);
      REQUIRE(list(session, count, &count, spaces.data()) == XR_SUCCESS);
      CHECK(spaces == std::vector<XrColorSpaceFB>{XR_COLOR_SPACE_UNMANAGED_FB});
      XrSystemColorSpacePropertiesFB color{XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB, nullptr, XR_COLOR_SPACE_REC2020_FB};
      XrSystemProperties props{XR_TYPE_SYSTEM_PROPERTIES, &color};
      REQUIRE(xrGetSystemProperties(instance, system, &props) == XR_SUCCESS);
      CHECK(color.colorSpace == XR_COLOR_SPACE_UNMANAGED_FB);
      CHECK(set(session, XR_COLOR_SPACE_REC2020_FB) == XR_SUCCESS);
    }
    if (expected_emulated.contains("XR_KHR_android_thread_settings")) {
      using SetThread = XrResult(XRAPI_PTR*)(XrSession, std::int32_t, std::uint32_t);
      const auto set_thread = function<SetThread>(instance, "xrSetAndroidApplicationThreadKHR");
      REQUIRE(set_thread);
      CHECK(set_thread(session, 1, 1234) == XR_SUCCESS);
    }
  }

  CHECK(xrEndSession(session) != XR_ERROR_HANDLE_INVALID);
  CHECK(xrDestroySession(session) == XR_SUCCESS);
  // Check this session's summary even if an earlier test created a session.
  const auto log = layer_records();
  const auto summary = log.rfind("frame timing, session ");
  REQUIRE(summary != std::string::npos);
  CHECK(log.find(" ended: 21 frames in ", summary) != std::string::npos);
  CHECK(log.find(" fps average; frame time p95 ", summary) != std::string::npos);
  CHECK(xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("unused stereo motion and depth attachments need storage only without space warp") {
  for (auto attachment : {XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT, XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT}) {
    XrSwapchainCreateInfo image{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    image.usageFlags = attachment | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    image.faceCount = image.sampleCount = image.mipCount = 1;
    image.arraySize = 2;
    CHECK_FALSE(quest_layer::supply_auxiliary_extent(image, false, false));
    CHECK_FALSE(quest_layer::supply_auxiliary_extent(image, true, true));
    CHECK(image.width == 0);
    CHECK(image.height == 0);
    auto reject = [](XrSwapchainCreateInfo other) {
      CHECK_FALSE(quest_layer::supply_auxiliary_extent(other, false, true));
    };
    auto plain = image;
    plain.width = 800;
    reject(plain);
    plain.height = 600;
    reject(plain);
    plain = image;
    plain.arraySize = 1;
    reject(plain);
    plain = image;
    plain.createFlags = XR_SWAPCHAIN_CREATE_PROTECTED_CONTENT_BIT;
    reject(plain);
    plain = image;
    plain.next = &image;
    reject(plain);
    CHECK(quest_layer::supply_auxiliary_extent(image, false, true));
    CHECK(image.width == 1);
    CHECK(image.height == 1);
  }
}

TEST_CASE("a resolution recommendation fits both images and keeps a panel's aspect ratio") {
  xr::LayerResolution query;
  XrCompositionLayerQuad panel{XR_TYPE_COMPOSITION_LAYER_QUAD};
  auto* header = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&panel);
  CHECK(query.inspect(header) == XR_ERROR_VALIDATION_FAILURE);
  panel.size = {2.f, 1.f};
  REQUIRE(query.inspect(header) == XR_SUCCESS);
  query.constrain(800, 1024);
  query.constrain(960, 350);
  XrRecommendedLayerResolutionMETA output{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META};
  query.recommend({1024, 1024, 4096, 4096}, &output);
  CHECK(output.isValid == XR_TRUE);
  CHECK(output.recommendedImageDimensions.width == 700);
  CHECK(output.recommendedImageDimensions.height == 350);
  query.unbounded = true;
  query.recommend({1024, 1024, 1200, 1200}, &output);
  CHECK(output.recommendedImageDimensions.width == 1200);
  CHECK(output.recommendedImageDimensions.height == 600);
  query.recommend({}, &output);
  CHECK(output.isValid == XR_FALSE);
}

TEST_CASE("a game that asks for OpenXR 1.0 gets a 1.0 instance, not a lowered one") {
  if (loader_ignores_test_environment()) return;
  const char* layers[] = {VENTURE_QUEST_LAYER_NAME};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  std::strcpy(create.applicationInfo.applicationName, "Quest layer test");
  create.applicationInfo.apiVersion = XR_API_VERSION_1_0;
  create.enabledApiLayerCount = 1;
  create.enabledApiLayerNames = layers;
  XrInstance instance = XR_NULL_HANDLE;
  REQUIRE(xrCreateInstance(&create, &instance) == XR_SUCCESS);
  CHECK(layer_report() == "lowered=0;emulated=;refresh_fallbacks=0");
  CHECK(xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("without the layer, the profile's runtime accepts only its own OpenXR version") {
  if (loader_ignores_test_environment()) return;
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  std::strcpy(create.applicationInfo.applicationName, "Quest layer test");
  create.applicationInfo.apiVersion = XR_API_VERSION_1_1;
  XrInstance instance = XR_NULL_HANDLE;
  const auto result = xrCreateInstance(&create, &instance);
  if (profile().api_minor == 0) {
    CHECK(result == XR_ERROR_API_VERSION_UNSUPPORTED);
  } else {
    REQUIRE(result == XR_SUCCESS);
    CHECK(xrDestroyInstance(instance) == XR_SUCCESS);
  }
}
