#define XR_USE_GRAPHICS_API_OPENGL_ES
#include "../async_wait.h"

using EGLenum = unsigned int;
#include "common/environment.h"
#include "common/log.h"
#include <deque>
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include "xr/menu_chord.h"
#include "xr_menu_binding_fixture.h"
#include "../mock_openxr_runtime/control.h"
#include "core/thread_runtime.h"
#include "core/wait.h"
#include "core/process.h"
#include "gfx/gpu_device.h"
#include "gfx/queue_priority.h"
#include "gfx/robust_access.h"
#include "gfx/gpu_device_internal.h"
#include "hle/libc/vfs.h"
#include "hle/openxr/openxr.h"
#include "hle/openxr/state.h"
#include "hle/openxr/layer_layout.h"
#include "xr/bindings.h"
#include "xr/clock.h"
#include "xr/frame_hitches.h"
#include "xr/session.h"
#include "xr/display_override.h"
#include "xr/eye_scale.h"
#include "xr/desktop_mirror.h"
#include "common/library/display.h"
#include "common/paths.h"
#include "xr/hands.h"
#include "xr/host_xr.h"
#include "xr/host_teardown.h"
#include "xr/math.h"
#include "xr/haptic_output.h"
#include "xr/haptic_sequence.h"
#include "platform/thread_priority.h"
#include "xr_images_fixture.h"
#include "xr_refresh_host.h"
#include "vulkan_test_support.h"
#include "hle/vulkan/internal.h"
#include "hle/vulkan/chain.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <span>
#include <thread>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <future>
#include <limits>
#include <numbers>
#include <cstdio>
#include <doctest/doctest.h>
#include "xr_zero_copy_setting.h"

static_assert(sizeof(venture::xr::SamplerOpenGLES) == sizeof(XrSwapchainStateSamplerOpenGLESFB));
static_assert(offsetof(venture::xr::SamplerOpenGLES, borderColor) == offsetof(XrSwapchainStateSamplerOpenGLESFB, borderColor));

namespace {
struct XrForwardingFixture {
  venture::xr::HostXr& host = venture::xr::host_xr();
  void* original = host.get_instance_proc_addr;
  inline static XrForwardingFixture* active = nullptr;
  std::atomic<unsigned> bounds_resolves{0}, sync_resolves{0}, missing_resolves{0};
  bool second = false, missing = false, transient = false;
  int bounds_type = -1;
  XrInstance instance{};
  XrSession session = reinterpret_cast<XrSession>(0x3330);
  XrForwardingFixture() {
    active = this;
    host.get_instance_proc_addr = reinterpret_cast<void*>(resolve);
    venture::xr::invalidate_host_procedures();
  }
  ~XrForwardingFixture() {
    if (instance) venture::hle::openxr::guest::xrDestroyInstance(instance);
    host.get_instance_proc_addr = original;
    venture::xr::invalidate_host_procedures();
    active = nullptr;
  }
  XrResult create() {
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    auto result = venture::hle::openxr::guest::xrCreateInstance(&info, &instance);
    if (XR_SUCCEEDED(result)) venture::hle::openxr::track_handle(session, "XrSession", instance);
    return result;
  }
  static XrResult XRAPI_CALL first(XrSession, XrReferenceSpaceType type, XrExtent2Df* out) {
    active->bounds_type = int(type);
    *out = {1234, 1}; return XR_SUCCESS;
  }
  static XrResult XRAPI_CALL next(XrSession, XrReferenceSpaceType, XrExtent2Df* out) {
    *out = {4321, 0}; return XR_SUCCESS;
  }
  static XrResult XRAPI_CALL sync(XrSession, const XrActionsSyncInfo*) { return XR_SUCCESS; }
  static XrResult XRAPI_CALL lost_joints(XrHandTrackerEXT, const XrHandJointsLocateInfoEXT*,
                                         XrHandJointLocationsEXT* out) {
    auto* source = static_cast<XrHandTrackingDataSourceStateEXT*>(out->next);
    if (!source || source->type != XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT)
      return XR_ERROR_VALIDATION_FAILURE;
    source->isActive = XR_TRUE;
    source->dataSource = XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT;
    out->isActive = XR_FALSE;
    return XR_SUCCESS;
  }
  static XrResult XRAPI_CALL resolve(XrInstance, const char* name, PFN_xrVoidFunction* out) {
    *out = nullptr;
    if (std::strcmp(name, "xrGetReferenceSpaceBoundsRect") == 0) {
      ++active->bounds_resolves;
      if (active->transient) { active->transient = false; return XR_ERROR_OUT_OF_MEMORY; }
      if (active->missing) return XR_ERROR_FUNCTION_UNSUPPORTED;
      *out = reinterpret_cast<PFN_xrVoidFunction>(active->second ? next : first);
    } else if (std::strcmp(name, "xrSyncActions") == 0) {
      ++active->sync_resolves;
      *out = reinterpret_cast<PFN_xrVoidFunction>(sync);
    } else if (std::strcmp(name, "xrLocateHandJointsEXT") == 0) {
      *out = reinterpret_cast<PFN_xrVoidFunction>(lost_joints);
    } else { ++active->missing_resolves; return XR_ERROR_FUNCTION_UNSUPPORTED; }
    return XR_SUCCESS;
  }
};
struct HapticRootFallbackFixture {
  venture::xr::HostXr& host = venture::xr::host_xr();
  void* original = host.get_instance_proc_addr;
  PFN_xrCreateAction native_create{};
  inline static HapticRootFallbackFixture* active = nullptr;
  XrActionSet set{};
  std::vector<std::uint32_t> counts;
  HapticRootFallbackFixture() {
    PFN_xrVoidFunction function{};
    const auto resolve = reinterpret_cast<PFN_xrGetInstanceProcAddr>(original);
    if (XR_FAILED(resolve(host.instance, "xrCreateAction", &function)))
      throw std::runtime_error("Native action creation unavailable");
    native_create = reinterpret_cast<PFN_xrCreateAction>(function);
    active = this;
    host.get_instance_proc_addr = reinterpret_cast<void*>(lookup);
    venture::xr::invalidate_host_procedures();
  }
  ~HapticRootFallbackFixture() {
    host.get_instance_proc_addr = original;
    venture::xr::invalidate_host_procedures();
    if (set) ::xrDestroyActionSet(set);
    active = nullptr;
  }
  static XrResult XRAPI_CALL create(XrActionSet set, const XrActionCreateInfo* info, XrAction* out) {
    active->counts.push_back(info->countSubactionPaths);
    if (info->countSubactionPaths) { *out = XR_NULL_HANDLE; return XR_ERROR_PATH_UNSUPPORTED; }
    return active->native_create(set, info, out);
  }
  static XrResult XRAPI_CALL lookup(XrInstance instance, const char* name, PFN_xrVoidFunction* out) {
    if (std::strcmp(name, "xrCreateAction") == 0) {
      *out = reinterpret_cast<PFN_xrVoidFunction>(create);return XR_SUCCESS;
    }
    return reinterpret_cast<PFN_xrGetInstanceProcAddr>(active->original)(instance, name, out);
  }
};
}
TEST_CASE("XR queue priority is high only on a local Steam Frame") {
  using namespace venture::gfx;
  CHECK(steam_frame_model("SM8650 MP rev1 4slam 2et"));
  CHECK(steam_frame_model("Valve Deckard"));
  CHECK_FALSE(steam_frame_model("SM8650"));
  CHECK_FALSE(steam_frame_model("SteamVR/OpenXR : cv"));
  CHECK_FALSE(steam_frame_model(""));

  VkExtensionProperties ext{VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME, 1};
  VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  info.queueCreateInfoCount = 1;
  info.pQueueCreateInfos = &queue;
  QueuePriority priority;
  CHECK_FALSE(apply_queue_priority(info, {&ext, 1}, priority, false));
  CHECK(info.pQueueCreateInfos == &queue);
  REQUIRE(apply_queue_priority(info, {&ext, 1}, priority, true));
  CHECK(priority.priorities.front().globalPriority == VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR);
  CHECK(info.pQueueCreateInfos->pNext == priority.priorities.data());
}

TEST_CASE("Bounds-checked buffer access is set in copies, never in the caller's device features") {
  using namespace venture::gfx;
  // What ANGLE hands over is const: every write here would be a write to its storage.
  const auto core = [] {
    VkPhysicalDeviceFeatures f{};
    f.samplerAnisotropy = VK_TRUE;
    return f;
  }();
  const VkPhysicalDeviceVulkan12Features behind{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  const auto untouched = [&] { return !core.robustBufferAccess && core.samplerAnisotropy && !behind.pNext; };
  SUBCASE("pEnabledFeatures, as ANGLE lists them") {
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &behind};
    info.pEnabledFeatures = &core;
    RobustAccess robust;
    apply_robust_access(info, true, robust);
    CHECK(robust.on);
    CHECK_FALSE(robust.asked);
    CHECK(info.pEnabledFeatures == &robust.features);
    CHECK(robust.features.robustBufferAccess == VK_TRUE);
    CHECK(robust.features.samplerAnisotropy == VK_TRUE);
    CHECK(info.pNext == &behind);
    CHECK(untouched());
    // A retry starts from a copy of the create info and creates the same device.
    const VkDeviceCreateInfo retry = info;
    CHECK(retry.pEnabledFeatures->robustBufferAccess == VK_TRUE);
  }
  SUBCASE("VkPhysicalDeviceFeatures2 at the head of the chain") {
    const VkPhysicalDeviceFeatures2 head{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                         const_cast<VkPhysicalDeviceVulkan12Features*>(&behind), core};
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &head};
    RobustAccess robust;
    apply_robust_access(info, true, robust);
    CHECK(robust.on);
    CHECK(info.pEnabledFeatures == nullptr);
    CHECK(info.pNext == &robust.features2);
    CHECK(robust.features2.features.robustBufferAccess == VK_TRUE);
    CHECK(robust.features2.features.samplerAnisotropy == VK_TRUE);
    // The rest of the chain follows the copy.
    CHECK(robust.features2.pNext == &behind);
    CHECK_FALSE(head.features.robustBufferAccess);
    CHECK(head.pNext == &behind);
    CHECK(untouched());
  }
  SUBCASE("VkPhysicalDeviceFeatures2 behind another structure is left alone") {
    const VkPhysicalDeviceFeatures2 deep{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, nullptr, core};
    const VkPhysicalDeviceVulkan12Features first{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                                 const_cast<VkPhysicalDeviceFeatures2*>(&deep)};
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &first};
    RobustAccess robust;
    apply_robust_access(info, true, robust);
    CHECK_FALSE(robust.on);
    CHECK_FALSE(robust.replaceable);
    CHECK(info.pNext == &first);
    CHECK(first.pNext == &deep);
    CHECK_FALSE(deep.features.robustBufferAccess);
  }
  SUBCASE("No core features listed") {
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &behind};
    RobustAccess robust;
    apply_robust_access(info, true, robust);
    CHECK(robust.on);
    CHECK(info.pEnabledFeatures == &robust.features);
    CHECK(robust.features.robustBufferAccess == VK_TRUE);
    CHECK_FALSE(robust.features.samplerAnisotropy);
    CHECK(info.pNext == &behind);
  }
  SUBCASE("Off (VENTURE_ANGLE_ROBUST_ACCESS=0, or a GPU without it) changes nothing") {
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &behind};
    info.pEnabledFeatures = &core;
    RobustAccess robust;
    apply_robust_access(info, false, robust);
    CHECK_FALSE(robust.on);
    CHECK(info.pEnabledFeatures == &core);
    CHECK(info.pNext == &behind);
    CHECK(untouched());
  }
  SUBCASE("A caller that asked for it itself") {
    auto with = core;
    with.robustBufferAccess = VK_TRUE;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pEnabledFeatures = &with;
    RobustAccess robust;
    apply_robust_access(info, false, robust);
    CHECK(robust.asked);
    CHECK(robust.on);
    CHECK(info.pEnabledFeatures == &with);
  }
  // Buffers updated after bind need the GPU's robustBufferAccessUpdateAfterBind as well.
  VkPhysicalDeviceVulkan12Features indexing{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &indexing};
  CHECK_FALSE(buffer_update_after_bind(info));
  indexing.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
  CHECK(buffer_update_after_bind(info));
}

TEST_CASE("GLES sessions list Quest's 8-bit GL color formats for any host RGBA8 order") {
  using venture::hle::openxr::gles_swapchain_formats;
  const auto listed = [](const std::vector<std::int64_t>& formats, std::int64_t f) {
    return std::ranges::count(formats, f) == 1;
  };
  constexpr std::int64_t gl_rgba8 = 0x8058, gl_srgb8_alpha8 = 0x8c43, gl_rgba16f = 0x881a;
  // SteamVR on NVIDIA lists no R8G8B8A8_UNORM; Unity's OpenXR plugin wants GL_RGBA8 and
  // ended Sea Monkeys VR ("No runtime swapchain format supported for color swapchain").
  const std::vector<std::int64_t> steamvr{VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB,
      VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT,
      VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_D32_SFLOAT, VK_FORMAT_D16_UNORM,
      VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT};
  auto gl = gles_swapchain_formats(steamvr);
  CHECK(listed(gl, gl_rgba8));
  CHECK(listed(gl, gl_srgb8_alpha8));
  CHECK(listed(gl, gl_rgba16f));
  CHECK(listed(gl, 0x8059));
  for (std::int64_t depth : {0x8cac, 0x81a5, 0x88f0}) CHECK(listed(gl, depth));
  // The host's own preference stays first; only GL enums are listed.
  CHECK(gl.front() == gl_srgb8_alpha8);
  CHECK(std::ranges::none_of(gl, [](std::int64_t f) { return venture::hle::openxr::gl_to_vk(f) == VK_FORMAT_UNDEFINED; }));
  // A host with only BGRA orders still gets both.
  gl = gles_swapchain_formats({VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R16G16B16A16_SFLOAT});
  CHECK(gl == std::vector<std::int64_t>{gl_rgba16f, gl_srgb8_alpha8, gl_rgba8});
  // Without any 8-bit RGBA host chain there is nothing to convert into.
  CHECK(gles_swapchain_formats({VK_FORMAT_R16G16B16A16_SFLOAT}) == std::vector<std::int64_t>{gl_rgba16f});
  // A host listing both keeps its order, without duplicates.
  CHECK(gles_swapchain_formats({VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB}) ==
        std::vector<std::int64_t>{gl_rgba8, gl_srgb8_alpha8});
}
TEST_CASE("Aggregate vibration falls back when native subaction roots are unsupported") {
  HapticRootFallbackFixture fixture;
  XrActionSetCreateInfo set{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strcpy(set.actionSetName, "root_fallback");std::strcpy(set.localizedActionSetName, "Root fallback");
  REQUIRE(::xrCreateActionSet(fixture.host.instance, &set, &fixture.set) == XR_SUCCESS);
  XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
  std::strcpy(info.actionName, "vibration");std::strcpy(info.localizedActionName, "Vibration");
  info.actionType = XR_ACTION_TYPE_VIBRATION_OUTPUT;
  XrAction action{};
  REQUIRE(venture::hle::openxr::guest::create_action_for_host(fixture.set, &info, &action) == XR_SUCCESS);
  REQUIRE(action != XR_NULL_HANDLE);
  CHECK(fixture.counts == std::vector<std::uint32_t>{4, 0});
  CHECK(info.countSubactionPaths == 0);CHECK(info.subactionPaths == nullptr);
  CHECK_FALSE(venture::hle::openxr::state().actions.contains(action));
  REQUIRE(::xrDestroyAction(action) == XR_SUCCESS);
  fixture.counts.clear();
  XrPath hand{};
  REQUIRE(::xrStringToPath(fixture.host.instance, "/user/hand/left", &hand) == XR_SUCCESS);
  info.countSubactionPaths = 1;info.subactionPaths = &hand;
  CHECK(venture::hle::openxr::guest::create_action_for_host(fixture.set, &info, &action) == XR_ERROR_PATH_UNSUPPORTED);
  CHECK(action == XR_NULL_HANDLE);
  CHECK(fixture.counts == std::vector<std::uint32_t>{1});
  fixture.counts.clear();info.countSubactionPaths = 0;info.subactionPaths = nullptr;
  info.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
  REQUIRE(venture::hle::openxr::guest::create_action_for_host(fixture.set, &info, &action) == XR_SUCCESS);
  CHECK(fixture.counts == std::vector<std::uint32_t>{0});
  REQUIRE(::xrDestroyAction(action) == XR_SUCCESS);
}
TEST_CASE("XR forwarding slots retain results and refresh after instance recreation") {
  namespace xg = venture::hle::openxr::guest;
  XrForwardingFixture fixture;
  REQUIRE(fixture.create() == XR_SUCCESS);
  constexpr auto stage = XR_REFERENCE_SPACE_TYPE_STAGE;
  XrExtent2Df bounds{};
  for (unsigned i = 0; i < 100; ++i) {
    bounds = {};
    REQUIRE(xg::xrGetReferenceSpaceBoundsRect(fixture.session, stage, &bounds) == XR_SUCCESS);
    CHECK(bounds.width == 1234); CHECK(bounds.height == 1);
  }
  CHECK(fixture.bounds_resolves == 1);
  CHECK(xg::xrGetReferenceSpaceBoundsRect(fixture.session, stage, nullptr) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(fixture.bounds_resolves == 1);
  REQUIRE(xg::xrDestroyInstance(fixture.instance) == XR_SUCCESS);
  fixture.instance = {};
  CHECK(xg::xrGetReferenceSpaceBoundsRect(fixture.session, stage, &bounds) == XR_ERROR_HANDLE_INVALID);
  CHECK(fixture.bounds_resolves == 1);
  fixture.second = true;
  fixture.session = reinterpret_cast<XrSession>(0x4440);
  REQUIRE(fixture.create() == XR_SUCCESS);
  REQUIRE(xg::xrGetReferenceSpaceBoundsRect(fixture.session, stage, &bounds) == XR_SUCCESS);
  CHECK(bounds.width == 4321); CHECK(bounds.height == 0);
  CHECK(fixture.bounds_resolves == 2);
}
TEST_CASE("XR play area bounds of the floor spaces built from STAGE are STAGE's") {
  namespace xg = venture::hle::openxr::guest;
  XrForwardingFixture fixture;
  REQUIRE(fixture.create() == XR_SUCCESS);
  // The legacy raw and floor types of XR_OCULUS_common_reference_spaces and
  // LOCAL_FLOOR share the STAGE play area; a game that asks with them must not
  // read a host refusal as no play area (issue 175: room scale greyed out).
  for (int type : {1000043000, 1000043001, int(XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR), int(XR_REFERENCE_SPACE_TYPE_STAGE)}) {
    XrExtent2Df bounds{};
    fixture.bounds_type = -1;
    REQUIRE(xg::xrGetReferenceSpaceBoundsRect(fixture.session, XrReferenceSpaceType(type), &bounds) == XR_SUCCESS);
    CHECK(fixture.bounds_type == int(XR_REFERENCE_SPACE_TYPE_STAGE));
    CHECK(bounds.width == 1234);
  }
  XrExtent2Df bounds{};
  REQUIRE(xg::xrGetReferenceSpaceBoundsRect(fixture.session, XR_REFERENCE_SPACE_TYPE_LOCAL, &bounds) == XR_SUCCESS);
  CHECK(fixture.bounds_type == int(XR_REFERENCE_SPACE_TYPE_LOCAL));
}
TEST_CASE("XR forwarding caches missing procedures but retries transient lookup errors") {
  namespace xg = venture::hle::openxr::guest;
  XrForwardingFixture fixture;
  fixture.missing = true;
  REQUIRE(fixture.create() == XR_SUCCESS);
  constexpr auto stage = XR_REFERENCE_SPACE_TYPE_STAGE;
  XrExtent2Df bounds{99, 99};
  for (unsigned i = 0; i < 100; ++i)
    CHECK(xg::xrGetReferenceSpaceBoundsRect(fixture.session, stage, &bounds) == XR_ERROR_FUNCTION_UNSUPPORTED);
  CHECK(bounds.width == 99); CHECK(fixture.bounds_resolves == 1);
  REQUIRE(xg::xrDestroyInstance(fixture.instance) == XR_SUCCESS);
  fixture.instance = {};
  fixture.missing = false; fixture.transient = true;
  REQUIRE(fixture.create() == XR_SUCCESS);
  CHECK(xg::xrGetReferenceSpaceBoundsRect(fixture.session, stage, &bounds) == XR_ERROR_FUNCTION_UNSUPPORTED);
  REQUIRE(xg::xrGetReferenceSpaceBoundsRect(fixture.session, stage, &bounds) == XR_SUCCESS);
  CHECK(bounds.width == 1234); CHECK(fixture.bounds_resolves == 3);
}
TEST_CASE("XR forwarding resolves one shared procedure across threads and distinguishes names") {
  XrForwardingFixture fixture;
  REQUIRE(fixture.create() == XR_SUCCESS);
  XrActionsSyncInfo info{XR_TYPE_ACTIONS_SYNC_INFO};
  std::vector<std::future<XrResult>> results;
  for (unsigned i = 0; i < 16; ++i)
    results.push_back(std::async(std::launch::async, [&] {
      return venture::xr::host_call<PFN_xrSyncActions, "xrSyncActions">(fixture.session, &info);
    }));
  for (auto& result : results) CHECK(result.get() == XR_SUCCESS);
  CHECK(fixture.sync_resolves == 1);
  for (unsigned i = 0; i < 100; ++i)
    CHECK(venture::xr::host_call<PFN_xrSyncActions, "xrMissing">(fixture.session, &info) == XR_ERROR_FUNCTION_UNSUPPORTED);
  CHECK(fixture.missing_resolves == 1); CHECK(fixture.sync_resolves == 1);
}
TEST_CASE("XR forwarding slots follow host instance and loader replacement") {
  XrForwardingFixture fixture;
  const auto original_instance = fixture.host.instance;
  struct RestoreInstance {
    venture::xr::HostXr& host;
    XrInstance instance;
    ~RestoreInstance() { host.instance = instance; }
  } restore{fixture.host, original_instance};
  constexpr auto stage = XR_REFERENCE_SPACE_TYPE_STAGE;
  XrExtent2Df bounds{};
  using Bounds = PFN_xrGetReferenceSpaceBoundsRect;
  REQUIRE((venture::xr::host_call<Bounds, "xrGetReferenceSpaceBoundsRect">(fixture.session, stage, &bounds)) == XR_SUCCESS);
  CHECK(bounds.width == 1234);
  fixture.second = true;
  fixture.host.instance = reinterpret_cast<XrInstance>(0x7770);
  REQUIRE((venture::xr::host_call<Bounds, "xrGetReferenceSpaceBoundsRect">(fixture.session, stage, &bounds)) == XR_SUCCESS);
  CHECK(bounds.width == 4321);
  CHECK(fixture.bounds_resolves == 2);
  fixture.host.get_instance_proc_addr = nullptr;
  CHECK((venture::xr::host_call<Bounds, "xrGetReferenceSpaceBoundsRect">(fixture.session, stage, &bounds)) ==
        XR_ERROR_FUNCTION_UNSUPPORTED);
  fixture.host.get_instance_proc_addr = reinterpret_cast<void*>(XrForwardingFixture::resolve);
  REQUIRE((venture::xr::host_call<Bounds, "xrGetReferenceSpaceBoundsRect">(fixture.session, stage, &bounds)) == XR_SUCCESS);
  CHECK(fixture.bounds_resolves == 3);
}

TEST_CASE("Display timing distinguishes startup, measured modes and prediction jitter") {
  venture::xr::DisplayTiming timing;
  CHECK(timing.source == venture::xr::DisplayTiming::Source::unknown);
  CHECK(timing.rate() == doctest::Approx(90));
  CHECK_FALSE(timing.observe(6'944'444, venture::xr::DisplayTiming::Source::predicted));
  CHECK(timing.rate() == doctest::Approx(144));
  for (int i = 0; i < 100; ++i) {
    CHECK_FALSE(timing.observe(i % 2 ? 8'333'333 : 6'944'444,
                              venture::xr::DisplayTiming::Source::predicted));
  }
  CHECK_FALSE(timing.observe(6'944'444, venture::xr::DisplayTiming::Source::predicted));
  for (int i = 0; i < 29; ++i)
    CHECK_FALSE(timing.observe(8'333'333, venture::xr::DisplayTiming::Source::predicted));
  CHECK(timing.observe(8'333'333, venture::xr::DisplayTiming::Source::predicted));
  CHECK(timing.rate() == doctest::Approx(120));
  CHECK(timing.observe(6'944'444, venture::xr::DisplayTiming::Source::host));
  for (int i = 0; i < 40; ++i)
    CHECK_FALSE(timing.observe(11'111'111, venture::xr::DisplayTiming::Source::predicted));
  CHECK(timing.rate() == doctest::Approx(144));
  timing.restart();
  CHECK(timing.source == venture::xr::DisplayTiming::Source::unknown);
  CHECK(timing.rate() == doctest::Approx(144));
  CHECK_FALSE(timing.observe(8'333'333, venture::xr::DisplayTiming::Source::predicted));
  CHECK(timing.rate() == doctest::Approx(120));
}

TEST_CASE("The first XR period supersedes a fallback reported to a player during session startup") {
  venture::xr::DisplayTiming timing;
  CHECK(timing.rate_before_wait() == 0);
  CHECK(timing.reported_rate() == doctest::Approx(90));
  CHECK(timing.rate_before_wait() == doctest::Approx(90));
  timing.observe(13'888'889, venture::xr::DisplayTiming::Source::predicted);
  CHECK(timing.rate_before_wait() == doctest::Approx(72));
  timing.restart();
  CHECK(timing.rate_before_wait() == 0);
  CHECK(timing.reported_rate() == doctest::Approx(72));
  timing.reset();
  CHECK(timing.rate_before_wait() == 0);
}

TEST_CASE("A remembered host period stands in until the host reports one") {
  using Source = venture::xr::DisplayTiming::Source;
  venture::xr::DisplayTiming timing;
  CHECK(timing.remember(6'944'444));
  CHECK(timing.source == Source::remembered);
  CHECK(timing.rate() == doctest::Approx(144));
  CHECK_FALSE(timing.remember(8'333'333));  // only ever the first knowledge
  timing.restart();  // a session created before the first frame keeps it
  CHECK(timing.source == Source::remembered);
  // The host's first predicted period replaces it at once, without the 30-frame mode filter.
  CHECK_FALSE(timing.observe(8'333'333, Source::predicted));
  CHECK(timing.source == Source::predicted);
  CHECK(timing.rate() == doctest::Approx(120));
  CHECK_FALSE(timing.remember(6'944'444));
}

TEST_CASE("XR invalid predicted periods leave the host rate and cap unchanged") {
  venture::xr::Session session;
  session.cap.period_ns = 22'222'222;
  for (XrDuration period : {XrDuration(-1), XrDuration(0), XrDuration(1), XrDuration(999'999),
                            XrDuration(1'000'000'001), std::numeric_limits<XrDuration>::max()}) {
    XrFrameState frame{XR_TYPE_FRAME_STATE, nullptr, 1, period, XR_TRUE};
    session.observe_capped_frame(frame);
    CHECK_FALSE(session.host_rate_recorded);
    CHECK(session.cap.host_period_ns == 0);
    CHECK(session.cap.target_ns == 0);
    CHECK(frame.predictedDisplayPeriod == period);
  }
  CHECK(venture::xr::DisplayTiming::valid_period(1'000'000));
  CHECK(venture::xr::DisplayTiming::valid_period(1'000'000'000));
}

TEST_CASE("Host mode events update shared Android timing before guest filtering") {
  venture::xr::Session session;
  session.display_timing.reset();
  XrEventDataDisplayRefreshRateChangedFB event{
      XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB, nullptr, 90, 144};
  XrEventDataBuffer buffer{};
  std::memcpy(&buffer, &event, sizeof(event));
  session.observe_host_event(buffer);
  CHECK(session.display_timing.source == venture::xr::DisplayTiming::Source::host);
  CHECK(session.display_timing.rate() == doctest::Approx(144));
  // Prediction cadence cannot override the user's actual host mode.
  session.observe_display_period(11'111'111, venture::xr::DisplayTiming::Source::predicted);
  CHECK(session.display_timing.rate() == doctest::Approx(144));
  session.display_timing.reset();
}

namespace ox = venture::hle::openxr;
namespace xg = ox::guest;

TEST_CASE("A Khronos loader built into the game finds and negotiates with Venture's runtime") {
  bool exists = false;
  const auto manifest = venture::hle::libc::proc_file(venture::hle::libc::openxr_runtime_manifest, &exists);
  CHECK(exists);
  CHECK(manifest.find("\"library_path\":\"libopenxr_forwardloader.so\"") != std::string::npos);
  xg::NegotiateLoaderInfo info{1, 1, sizeof(xg::NegotiateLoaderInfo), 1, 1, XR_MAKE_VERSION(1, 0, 0),
                               XR_MAKE_VERSION(1, 0x3ff, 0xfff)};
  xg::NegotiateRuntimeRequest request{3, 1, sizeof(xg::NegotiateRuntimeRequest)};
  REQUIRE(xg::xrNegotiateLoaderRuntimeInterface(&info, &request) == XR_SUCCESS);
  CHECK(request.runtime_interface_version == 1);
  CHECK(request.runtime_api_version == XR_CURRENT_API_VERSION);
  CHECK(request.get_instance_proc_addr == venture::hle::openxr::command_thunk("xrGetInstanceProcAddr"));
  info.max_api_version = XR_MAKE_VERSION(1, 0, 34);
  REQUIRE(xg::xrNegotiateLoaderRuntimeInterface(&info, &request) == XR_SUCCESS);
  CHECK(request.runtime_api_version == XR_MAKE_VERSION(1, 0, 34));
  info.min_interface_version = 2;
  info.max_interface_version = 2;
  CHECK(xg::xrNegotiateLoaderRuntimeInterface(&info, &request) == XR_ERROR_INITIALIZATION_FAILED);
}
TEST_CASE("PCM haptics retain signed carrier energy and report consumed input samples") {
  std::array<float, 8> carrier{1, -1, 1, -1, 0, 0, 0, 0};
  uint32_t consumed = 99;
  auto pulses = venture::xr::pcm_envelope(carrier, 1000, 1, consumed);
  REQUIRE(pulses.size() == 1);
  CHECK(consumed == 4);
  CHECK(pulses[0].amplitude == doctest::Approx(1));
  CHECK(pulses[0].duration == 4'000'000);
  pulses = venture::xr::pcm_envelope(carrier, 1000, 4000, consumed);
  REQUIRE(pulses.size() == 2);
  CHECK(consumed == 8);
  CHECK(pulses[1].amplitude == 0);
  pulses = venture::xr::pcm_envelope(carrier, 1000, 0, consumed);
  CHECK(pulses.empty());
  CHECK(consumed == 0);
  std::array<float, 4> overshoot{1.031019f, -2.f, 2.f, -1.5f};
  pulses = venture::xr::pcm_envelope(overshoot, 2000, 4000, consumed);
  REQUIRE(pulses.size() == 1);
  CHECK(consumed == 4);
  CHECK(pulses[0].amplitude == 1);
}

TEST_CASE("PCM haptics preserve clipping, fractional boundaries and short final windows") {
  std::array<float, 7> input{-1.5f, 0, -0.25f, 0.5f, -0.5f, 0, -1};
  std::uint32_t consumed = 99;
  // A rate at or below the envelope rate gives one pulse per accepted sample.
  auto pulses = venture::xr::pcm_envelope(input, 125, 3, consumed);
  REQUIRE(pulses.size() == 3);
  CHECK(consumed == 3);
  CHECK(pulses[0].amplitude == 1);
  CHECK(pulses[1].amplitude == 0);
  CHECK(pulses[2].amplitude == 0.25f);
  for (const auto &pulse : pulses) CHECK(pulse.duration == 8'000'000);

  // 1.5 samples per window: the ends round up to 2, 3, 5, 6 and finally 7.
  pulses = venture::xr::pcm_envelope(input, 375, 5, consumed);
  REQUIRE(pulses.size() == 5);
  CHECK(consumed == input.size());
  CHECK(pulses[0].amplitude == doctest::Approx(std::sqrt(0.5)));
  CHECK(pulses[1].amplitude == 0.25f);
  CHECK(pulses[2].amplitude == 0.5f);
  CHECK(pulses[3].amplitude == 0);
  CHECK(pulses[4].amplitude == 1);
  CHECK(pulses[0].duration == 5'333'333);
  CHECK(pulses[1].duration == 2'666'667);
  CHECK(pulses[4].duration == 2'666'667);

  // A pair, then two singles. Stop at the queue limit before the next pair.
  pulses = venture::xr::pcm_envelope(input, 320, 3, consumed);
  REQUIRE(pulses.size() == 3);
  CHECK(consumed == 4);
  CHECK(pulses[0].amplitude == doctest::Approx(std::sqrt(0.5)));
  CHECK(pulses[0].duration == 6'250'000);
  CHECK(pulses[1].amplitude == 0.25f);
  CHECK(pulses[2].amplitude == 0.5f);
  CHECK(pulses[2].duration == 3'125'000);

  pulses = venture::xr::pcm_envelope(input, 500, 4, consumed);
  REQUIRE(pulses.size() == 4);
  CHECK(consumed == input.size());
  CHECK(pulses[0].amplitude == doctest::Approx(std::sqrt(0.5)));
  CHECK(pulses[0].duration == 4'000'000);
  CHECK(pulses[3].amplitude == 1);
  CHECK(pulses[3].duration == 2'000'000);

  pulses = venture::xr::pcm_envelope(input, 750, 1, consumed);
  REQUIRE(pulses.size() == 1);
  CHECK(consumed == 3);
  CHECK(pulses[0].amplitude == doctest::Approx(std::sqrt(1.0625 / 3)));
  CHECK(pulses[0].duration == 4'000'000);

  pulses = venture::xr::pcm_envelope(input, 1000, 2, consumed);
  REQUIRE(pulses.size() == 2);
  CHECK(consumed == input.size());
  CHECK(pulses[0].duration == 4'000'000);
  CHECK(pulses[1].duration == 3'000'000);
  CHECK(pulses[1].amplitude == doctest::Approx(std::sqrt(1.25 / 3)));

  pulses = venture::xr::pcm_envelope(input, 1500, 2, consumed);
  REQUIRE(pulses.size() == 2);
  CHECK(consumed == input.size());
  CHECK(pulses[0].amplitude == doctest::Approx(std::sqrt(1.5625 / 6)));
  CHECK(pulses[0].duration == 4'000'000);
  CHECK(pulses[1].amplitude == 1);
  CHECK(pulses[1].duration == 666'667);

  std::array<float, 9> fast{-2, 1, 0, 0, 0, 0, 0, 0, -0.25f};
  pulses = venture::xr::pcm_envelope(fast, 2000, 2, consumed);
  REQUIRE(pulses.size() == 2);
  CHECK(consumed == fast.size());
  CHECK(pulses[0].amplitude == 0.5f);
  CHECK(pulses[0].duration == 4'000'000);
  CHECK(pulses[1].amplitude == 0.25f);
  CHECK(pulses[1].duration == 500'000);
}

TEST_CASE("PCM haptics keep each four-millisecond window independent") {
  // Start one float into the buffer and end with an incomplete window.
  alignas(16) std::array<float, 74> samples{};
  for (std::size_t i = 0; i < samples.size(); ++i)
    samples[i] = float(int(i * 17 % 43) - 21) / 13;
  const auto input = std::span(samples).subspan(1);
  for (std::size_t width : {2u, 4u, 8u}) {
    for (std::size_t limit : {3u, 4u, 5u, 40u}) {
      std::uint32_t consumed = 0;
      auto pulses = venture::xr::pcm_envelope(input, float(width) * 250, limit, consumed);
      const auto accepted = std::min(input.size(), limit * width);
      CHECK(consumed == accepted);
      REQUIRE(pulses.size() == (accepted + width - 1) / width);
      for (std::size_t i = 0; i < pulses.size(); ++i) {
        auto window = input.subspan(i * width, std::min(width, accepted - i * width));
        double energy = 0;
        for (double sample : window) energy += std::min(1.0, sample * sample);
        CHECK(pulses[i].amplitude == float(std::sqrt(energy / window.size())));
        CHECK(pulses[i].duration == XrDuration(window.size()) * 4'000'000 / XrDuration(width));
      }
    }
  }
}

TEST_CASE("Registry controller mappings preserve haptic outputs on either hand") {
  for (auto profile : {"/interaction_profiles/oculus/touch_controller",
                       "/interaction_profiles/valve/index_controller",
                       "/interaction_profiles/htc/vive_controller",
                       "/interaction_profiles/khr/simple_controller"})
    for (auto source : {"/user/hand/left/output/haptic", "/user/hand/right/output/haptic"})
      CHECK(venture::xr::touch_bindings(source, profile) == std::vector<std::string>{source});
  CHECK(venture::xr::touch_bindings("/user/hand/left/input/thumbstick/x",
      "/interaction_profiles/htc/vive_controller") == std::vector<std::string>{"/user/hand/left/input/trackpad/x"});
  // The Vive wand's face buttons are its trackpad halves.
  CHECK(venture::xr::touch_bindings("/user/hand/left/input/x/click",
      "/interaction_profiles/htc/vive_controller") == std::vector<std::string>{"/user/hand/left/input/trackpad/dpad_down"});
}

TEST_CASE("XR PCM and envelope haptics bind both hands, append, replace and stop") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char *extensions[]{"XR_KHR_opengl_es_enable", "XR_FB_haptic_pcm",
                           "XR_FB_haptic_amplitude_envelope"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionCount = 3;
  create.enabledExtensionNames = extensions;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding graphics{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo ci{XR_TYPE_SESSION_CREATE_INFO, &graphics, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &ci, &session) == XR_SUCCESS);
  XrActionSetCreateInfo set_info{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strcpy(set_info.actionSetName, "haptic_test");
  std::strcpy(set_info.localizedActionSetName, "Haptic test");
  XrActionSet set{};
  REQUIRE(xg::xrCreateActionSet(instance, &set_info, &set) == XR_SUCCESS);
  XrPath hands[2]{}, outputs[2]{}, profile{};
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/left", &hands[0]) == XR_SUCCESS);
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/right", &hands[1]) == XR_SUCCESS);
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/left/output/haptic", &outputs[0]) == XR_SUCCESS);
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/right/output/haptic", &outputs[1]) == XR_SUCCESS);
  REQUIRE(xg::xrStringToPath(instance, "/interaction_profiles/oculus/touch_controller", &profile) == XR_SUCCESS);
  XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
  ai.actionType = XR_ACTION_TYPE_VIBRATION_OUTPUT;
  ai.countSubactionPaths = 2;
  ai.subactionPaths = hands;
  std::strcpy(ai.actionName, "vibration");
  std::strcpy(ai.localizedActionName, "Vibration");
  SUBCASE("Explicit vibration subactions retain their contract") {}
  SUBCASE("Aggregate mobile vibration supports later per-hand targeting") {
    ai.countSubactionPaths = 0;
    ai.subactionPaths = nullptr;
  }
  XrAction action{}, unbound{};
  REQUIRE(xg::xrCreateAction(set, &ai, &action) == XR_SUCCESS);
  const auto& declaration = venture::hle::openxr::state().actions.at(action);
  CHECK(declaration.subactions.size() == ai.countSubactionPaths);
  CHECK(declaration.haptic_subactions().size() == (ai.countSubactionPaths ? 2 : 4));
  if (!ai.countSubactionPaths) {
    CHECK(ai.subactionPaths == nullptr);
    for (const char* name : {"/user/head", "/user/gamepad"}) {
      XrPath root{};
      REQUIRE(xg::xrStringToPath(instance, name, &root) == XR_SUCCESS);
      const auto paths = declaration.haptic_subactions();
      CHECK(std::find(paths.begin(), paths.end(), root) != paths.end());
    }
  }
  std::strcpy(ai.actionName, "unbound");
  REQUIRE(xg::xrCreateAction(set, &ai, &unbound) == XR_SUCCESS);
  XrActionSuggestedBinding bindings[]{{action, outputs[0]}, {action, outputs[1]}};
  XrInteractionProfileSuggestedBinding suggestion{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING,
      nullptr, profile, 2, bindings};
  REQUIRE(xg::xrSuggestInteractionProfileBindings(instance, &suggestion) == XR_SUCCESS);
  XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1, &set};
  REQUIRE(xg::xrAttachSessionActionSets(session, &attach) == XR_SUCCESS);
  auto poll = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  poll();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll();
  MockXrScript script{};
  ventureMockXrSetScript(&script);
  XrHapticActionInfo request{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, action, hands[0]};
  XrDevicePcmSampleRateGetInfoFB rate{XR_TYPE_DEVICE_PCM_SAMPLE_RATE_STATE_FB};
  CHECK(xg::xrGetDeviceSampleRateFB(session, &request, &rate) == XR_SUCCESS);
  CHECK(rate.sampleRate == 250);
  auto before = ventureMockXrStats().haptic_pulses;
  XrHapticVibration zero{XR_TYPE_HAPTIC_VIBRATION, nullptr, 10'000'000, 0, 0};
  CHECK(xg::xrApplyHapticFeedback(session, nullptr, reinterpret_cast<XrHapticBaseHeader *>(&zero)) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(xg::xrApplyHapticFeedback(session, &request, nullptr) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(xg::xrStopHapticFeedback(session, nullptr) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(xg::xrGetDeviceSampleRateFB(session, &request, nullptr) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(xg::xrGetDeviceSampleRateFB(session, nullptr, &rate) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(::xrApplyHapticFeedback(session, nullptr, reinterpret_cast<XrHapticBaseHeader *>(&zero)) == XR_ERROR_VALIDATION_FAILURE);
  auto unsupported = request;
  unsupported.subactionPath = outputs[0]; // A valid path not declared as a subaction.
  CHECK(xg::xrApplyHapticFeedback(session, &unsupported, reinterpret_cast<XrHapticBaseHeader *>(&zero)) == XR_ERROR_PATH_UNSUPPORTED);
  CHECK(xg::xrStopHapticFeedback(session, &unsupported) == XR_ERROR_PATH_UNSUPPORTED);
  zero.amplitude = std::numeric_limits<float>::quiet_NaN();
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&zero)) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(ventureMockXrStats().haptic_pulses == before);
  zero.amplitude = 0;
  // Amplitude 0 is a stop at the host (SteamVR ignores a silent vibration and kept the last one).
  const auto silent_stops = ventureMockXrStats().haptic_stops;
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&zero)) == XR_SUCCESS);
  REQUIRE(venture::xr::haptics_settled(std::chrono::seconds(2)));
  CHECK(ventureMockXrStats().haptic_pulses == before);
  CHECK(ventureMockXrStats().haptic_stops == silent_stops + 1);
  XrBaseInStructure unknown{static_cast<XrStructureType>(0x7ffffffe), nullptr};
  request.next = &unknown;
  zero.next = &unknown;
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&zero)) == XR_SUCCESS);
  CHECK(xg::xrStopHapticFeedback(session, &request) == XR_SUCCESS);
  rate.next = &unknown;
  CHECK(xg::xrGetDeviceSampleRateFB(session, &request, &rate) == XR_SUCCESS);
  CHECK(rate.sampleRate == 250);
  CHECK(request.next == &unknown);
  CHECK(zero.next == &unknown);
  unknown.next = &unknown;
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&zero)) == XR_ERROR_VALIDATION_FAILURE);
  unknown.next = nullptr;
  request.next = zero.next = rate.next = nullptr;
  zero.amplitude = 1;
  zero.duration = 0; // A valid no-op must not count as controller output.
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&zero)) == XR_SUCCESS);
  REQUIRE(venture::xr::haptics_settled(std::chrono::seconds(2)));
  CHECK(ventureMockXrStats().haptic_pulses == before);
  zero.duration = 10'000'000;
  zero.amplitude = 2.5f; // Captured finite overdrive from a grip interaction.
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&zero)) == XR_SUCCESS);
  REQUIRE(venture::xr::haptics_settled(std::chrono::seconds(2)));
  CHECK(ventureMockXrStats().haptic_pulses == before + 1);
  CHECK(zero.amplitude == 2.5f);
  ++before;
  auto wildcard = request;
  wildcard.subactionPath = XR_NULL_PATH;
  const auto stops = ventureMockXrStats().haptic_stops;
  REQUIRE(xg::xrApplyHapticFeedback(session, &wildcard, reinterpret_cast<XrHapticBaseHeader *>(&zero)) == XR_SUCCESS);
  REQUIRE(venture::xr::haptics_settled(std::chrono::seconds(2)));
  CHECK(ventureMockXrStats().haptic_pulses == before + 2);
  REQUIRE(xg::xrStopHapticFeedback(session, &wildcard) == XR_SUCCESS);
  REQUIRE(venture::xr::haptics_settled(std::chrono::seconds(2)));
  CHECK(ventureMockXrStats().haptic_stops == stops + 1);
  before += 2;
  request.action = unbound;
  CHECK(xg::xrGetDeviceSampleRateFB(session, &request, &rate) == XR_SUCCESS);
  CHECK(rate.sampleRate == 0);
  zero.amplitude = 1;
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&zero)) == XR_SUCCESS);
  REQUIRE(venture::xr::haptics_settled(std::chrono::seconds(2)));
  CHECK(ventureMockXrStats().haptic_pulses == before);
  request.action = action;
  float first[]{-0.5f};
  uint32_t consumed = 99;
  XrHapticPcmVibrationFB pcm{XR_TYPE_HAPTIC_PCM_VIBRATION_FB, nullptr, 1, first, 2, XR_FALSE, &consumed};
  pcm.next = &unknown;
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&pcm)) == XR_SUCCESS);
  CHECK(pcm.next == &unknown);
  pcm.next = nullptr;
  CHECK(consumed == 1);
  REQUIRE(ventureMockXrAwaitHaptics(before + 1, 1000));
  pcm.append = XR_TRUE;
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&pcm)) == XR_SUCCESS);
  // The first sample plays for 500 ms, past the backlog a host keeps: the append waits.
  CHECK(consumed == 0);
  CHECK_FALSE(ventureMockXrAwaitHaptics(before + 2, 30));
  pcm.append = XR_FALSE;
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&pcm)) == XR_SUCCESS);
  REQUIRE(ventureMockXrAwaitHaptics(before + 2, 1000));
  REQUIRE(xg::xrStopHapticFeedback(session, &request) == XR_SUCCESS);
  CHECK_FALSE(ventureMockXrAwaitHaptics(before + 3, 550));
  request.subactionPath = hands[1];
  float amplitudes[]{0.2f, 0.8f};
  XrHapticAmplitudeEnvelopeVibrationFB env{XR_TYPE_HAPTIC_AMPLITUDE_ENVELOPE_VIBRATION_FB,
      nullptr, 16'000'000, 2, amplitudes};
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&env)) == XR_SUCCESS);
  // Two 8 ms steps reach the host as one 16 ms pulse: host pulses are at least 20 ms apart.
  REQUIRE(ventureMockXrAwaitHaptics(before + 3, 1000));
  REQUIRE(xg::xrStopHapticFeedback(session, &request) == XR_SUCCESS);
  // Appending PCM must replace an overlapping non-PCM all-hands effect.
  auto overlap = ventureMockXrStats().haptic_pulses;
  request.subactionPath = XR_NULL_PATH;
  env.duration = 1'000'000'000;
  REQUIRE(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&env)) == XR_SUCCESS);
  REQUIRE(ventureMockXrAwaitHaptics(overlap + 2, 1000));
  request.subactionPath = hands[1];
  pcm.append = XR_TRUE;
  REQUIRE(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&pcm)) == XR_SUCCESS);
  CHECK(consumed == 1);
  REQUIRE(ventureMockXrAwaitHaptics(overlap + 3, 1000));
  REQUIRE(xg::xrStopHapticFeedback(session, &request) == XR_SUCCESS);
  CHECK_FALSE(ventureMockXrAwaitHaptics(overlap + 4, 550));
  auto dense = ventureMockXrStats().haptic_pulses;
  env.duration = 1; // Dense envelopes are resampled, not rejected for rounding.
  REQUIRE(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&env)) == XR_SUCCESS);
  REQUIRE(ventureMockXrAwaitHaptics(dense + 1, 1000));
  std::array<float, 180> mixed_clip;
  mixed_clip.fill(1.031019f);
  pcm.buffer = mixed_clip.data(); pcm.bufferSize = mixed_clip.size();
  pcm.sampleRate = 2000; pcm.append = XR_FALSE;
  REQUIRE(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&pcm)) == XR_SUCCESS);
  CHECK(consumed == 180);
  REQUIRE(ventureMockXrAwaitHaptics(dense + 2, 1000));
  // Emulated PCM is paced as a host paces it: a whole clip when nothing waits, and an
  // appended one only while less than native_pcm_backlog waits (not a second of buzz).
  std::array<float, 2000> long_clip;
  long_clip.fill(0.5f);
  pcm.buffer = long_clip.data(); pcm.bufferSize = long_clip.size();
  REQUIRE(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&pcm)) == XR_SUCCESS);
  CHECK(consumed == 2000);
  pcm.append = XR_TRUE;
  REQUIRE(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&pcm)) == XR_SUCCESS);
  CHECK(consumed == 0);
  pcm.append = XR_FALSE;
  CHECK(xg::xrStopHapticFeedback(session, &request) == XR_SUCCESS);
  // Nonfinite PCM must be rejected in complete batches and in the final partial batch.
  for (auto i : {0, 31, 32, 1983, 1984, 1999}) {
    CAPTURE(i);
    long_clip[i] = i % 2 ? std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN();
    consumed = 99;
    CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&pcm)) ==
          XR_ERROR_VALIDATION_FAILURE);
    CHECK(consumed == 0);
    long_clip[i] = 0.5f;
  }
  pcm.sampleRate = 0;
  consumed = 99;
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&pcm)) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(consumed == 0);
  SUBCASE("Guest request retains STOPPING, IDLE, EXITING") {
    REQUIRE(xg::xrRequestExitSession(session) == XR_SUCCESS);
    poll();
    CHECK(venture::xr::session().state == XR_SESSION_STATE_STOPPING);
    CHECK(xg::xrEndSession(session) == XR_SUCCESS);
    poll();
    CHECK(venture::xr::session().state == XR_SESSION_STATE_EXITING);
  }
  SUBCASE("Host Activity quit stops at IDLE without guest EXITING") {
    REQUIRE(venture::xr::session().request_host_stop() == XR_SUCCESS);
    REQUIRE(venture::xr::session().request_host_stop() == XR_SUCCESS);
    poll();
    CHECK(venture::xr::session().state == XR_SESSION_STATE_STOPPING);
    CHECK(xg::xrEndSession(session) == XR_SUCCESS);
    poll();
    CHECK(venture::xr::session().state == XR_SESSION_STATE_IDLE);
  }
  SUBCASE("Guest exit after host STOPPING still delivers EXITING") {
    REQUIRE(venture::xr::session().request_host_stop() == XR_SUCCESS);
    poll();
    REQUIRE(xg::xrRequestExitSession(session) == XR_SUCCESS);
    CHECK(xg::xrEndSession(session) == XR_SUCCESS);
    poll();
    CHECK(venture::xr::session().state == XR_SESSION_STATE_EXITING);
    CHECK_FALSE(venture::xr::session().host_ended.load());
  }
  SUBCASE("A quit from the host runtime's menu stops at IDLE without guest EXITING and starts the host quit") {
    CHECK_FALSE(venture::xr::session().host_ended.load());
    ventureMockXrEndSession();
    poll();
    CHECK(venture::xr::session().state == XR_SESSION_STATE_STOPPING);
    CHECK(xg::xrEndSession(session) == XR_SUCCESS);
    poll();
    CHECK(venture::xr::session().state == XR_SESSION_STATE_IDLE);
    CHECK(venture::xr::session().host_ended.load());
  }
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

// Host audio plays and records on the endpoints the runtime names for the headset
// (Meta PC runtime: XR_OCULUS_audio_device_guid), following its current answer.
TEST_CASE("XR host names the headset audio endpoints the runtime reports") {
  const auto set = [](const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1); else unsetenv(name);
#endif
    venture::environment::refresh();
    ventureMockXrRefreshEnvironment();
  };
  struct Clear {
    decltype(set)& clear;
    ~Clear() { clear("VENTURE_MOCK_AUDIO_OUTPUT_DEVICE", ""); clear("VENTURE_MOCK_AUDIO_INPUT_DEVICE", ""); }
  } restore{set};
  auto& host = venture::xr::host_xr();
#ifdef _WIN32
  REQUIRE(host.enabled_extensions.contains("XR_OCULUS_audio_device_guid"));
  CHECK(venture::xr::headset_audio_endpoint(false).empty());
  set("VENTURE_MOCK_AUDIO_OUTPUT_DEVICE", "{0.0.0.00000000}.{8d2c4c1e-6b1f-4f39-9c1a-2e4a6d7b9f01}");
  set("VENTURE_MOCK_AUDIO_INPUT_DEVICE", "{0.0.1.00000000}.{5a7e0f9b-2c3d-4e5f-8a9b-0c1d2e3f4a5b}");
  CHECK(venture::xr::headset_audio_endpoint(false) == "{0.0.0.00000000}.{8d2c4c1e-6b1f-4f39-9c1a-2e4a6d7b9f01}");
  CHECK(venture::xr::headset_audio_endpoint(true) == "{0.0.1.00000000}.{5a7e0f9b-2c3d-4e5f-8a9b-0c1d2e3f4a5b}");
  // A changed answer is reported on the next query.
  set("VENTURE_MOCK_AUDIO_OUTPUT_DEVICE", "{0.0.0.00000000}.{11111111-2222-3333-4444-555555555555}");
  CHECK(venture::xr::headset_audio_endpoint(false) == "{0.0.0.00000000}.{11111111-2222-3333-4444-555555555555}");
  // A runtime without the extension names nothing.
  auto offered = host.enabled_extensions.extract("XR_OCULUS_audio_device_guid");
  CHECK(venture::xr::headset_audio_endpoint(false).empty());
  host.enabled_extensions.insert(std::move(offered));
#else
  // Linux runtimes expose no standard headset endpoint; the default is used.
  CHECK_FALSE(host.enabled_extensions.contains("XR_OCULUS_audio_device_guid"));
  set("VENTURE_MOCK_AUDIO_OUTPUT_DEVICE", "headset");
  CHECK(venture::xr::headset_audio_endpoint(false).empty());
#endif
}

// A host offering XR_FB_haptic_pcm that answers a device sample rate of 0 (Monado, for
// controllers whose driver reports no output limits) cannot play PCM, but core vibration
// still reaches the controller: the title sees the emulation rate and its PCM is played as
// core vibration instead of being forwarded to a device that drops it.
TEST_CASE("XR PCM haptics use core vibration when the host's PCM sample rate is 0") {
  struct PcmHost {
    bool enabled = venture::xr::host_xr().enabled_extensions.contains("XR_FB_haptic_pcm");
    PcmHost() { set("0"); venture::xr::host_xr().enabled_extensions.insert("XR_FB_haptic_pcm"); }
    ~PcmHost() { set(""); if (!enabled) venture::xr::host_xr().enabled_extensions.erase("XR_FB_haptic_pcm"); }
    static void set(const char* value) {
#ifdef _WIN32
      _putenv_s("VENTURE_MOCK_PCM_RATE", value);
#else
      if (*value) setenv("VENTURE_MOCK_PCM_RATE", value, 1); else unsetenv("VENTURE_MOCK_PCM_RATE");
#endif
      venture::environment::refresh();
      ventureMockXrRefreshEnvironment();
    }
  } host;
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char *extensions[]{"XR_KHR_opengl_es_enable", "XR_FB_haptic_pcm"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionCount = 2;
  create.enabledExtensionNames = extensions;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding graphics{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo ci{XR_TYPE_SESSION_CREATE_INFO, &graphics, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &ci, &session) == XR_SUCCESS);
  XrActionSetCreateInfo set_info{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strcpy(set_info.actionSetName, "pcm_host_test");
  std::strcpy(set_info.localizedActionSetName, "PCM host test");
  XrActionSet set{};
  REQUIRE(xg::xrCreateActionSet(instance, &set_info, &set) == XR_SUCCESS);
  XrPath hands[2]{}, outputs[2]{}, profile{};
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/left", &hands[0]) == XR_SUCCESS);
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/right", &hands[1]) == XR_SUCCESS);
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/left/output/haptic", &outputs[0]) == XR_SUCCESS);
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/right/output/haptic", &outputs[1]) == XR_SUCCESS);
  REQUIRE(xg::xrStringToPath(instance, "/interaction_profiles/oculus/touch_controller", &profile) == XR_SUCCESS);
  XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
  ai.actionType = XR_ACTION_TYPE_VIBRATION_OUTPUT;
  ai.countSubactionPaths = 2;
  ai.subactionPaths = hands;
  std::strcpy(ai.actionName, "vibration");
  std::strcpy(ai.localizedActionName, "Vibration");
  XrAction action{}, unbound{};
  REQUIRE(xg::xrCreateAction(set, &ai, &action) == XR_SUCCESS);
  std::strcpy(ai.actionName, "unbound");
  REQUIRE(xg::xrCreateAction(set, &ai, &unbound) == XR_SUCCESS);
  XrActionSuggestedBinding bindings[]{{action, outputs[0]}, {action, outputs[1]}};
  XrInteractionProfileSuggestedBinding suggestion{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING,
      nullptr, profile, 2, bindings};
  REQUIRE(xg::xrSuggestInteractionProfileBindings(instance, &suggestion) == XR_SUCCESS);
  XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1, &set};
  REQUIRE(xg::xrAttachSessionActionSets(session, &attach) == XR_SUCCESS);
  auto poll = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  poll();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll();
  MockXrScript script{};
  ventureMockXrSetScript(&script);
  XrHapticActionInfo request{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, action, hands[1]};
  XrDevicePcmSampleRateGetInfoFB rate{XR_TYPE_DEVICE_PCM_SAMPLE_RATE_STATE_FB};
  REQUIRE(xg::xrGetDeviceSampleRateFB(session, &request, &rate) == XR_SUCCESS);
  CHECK(rate.sampleRate == venture::xr::haptic_emulation_rate);
  auto before = ventureMockXrStats().haptic_pulses;
  float samples[]{0.8f, -0.8f, 0.8f, -0.8f};
  uint32_t consumed = 99;
  XrHapticPcmVibrationFB pcm{XR_TYPE_HAPTIC_PCM_VIBRATION_FB, nullptr, 4, samples, rate.sampleRate, XR_FALSE, &consumed};
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&pcm)) == XR_SUCCESS);
  CHECK(consumed == 4);
  REQUIRE(ventureMockXrAwaitHaptics(before + 1, 1000));
  CHECK(xg::xrStopHapticFeedback(session, &request) == XR_SUCCESS);
  // A title that sends PCM without asking first is routed the same way.
  request.subactionPath = hands[0];
  before = ventureMockXrStats().haptic_pulses;
  CHECK(xg::xrApplyHapticFeedback(session, &request, reinterpret_cast<XrHapticBaseHeader *>(&pcm)) == XR_SUCCESS);
  REQUIRE(ventureMockXrAwaitHaptics(before + 1, 1000));
  CHECK(xg::xrStopHapticFeedback(session, &request) == XR_SUCCESS);
  // An action bound to nothing still reports no rate.
  request.action = unbound;
  REQUIRE(xg::xrGetDeviceSampleRateFB(session, &request, &rate) == XR_SUCCESS);
  CHECK(rate.sampleRate == 0);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

// A session with one vibration action bound to both Touch controllers' outputs. A
// positive pcm_rate makes the mock a host that plays XR_FB_haptic_pcm itself.
struct HapticSession {
  struct Env {
    explicit Env(const char* rate) { set(rate); }
    ~Env() { set(""); }
    static void set(const char* value) {
#ifdef _WIN32
      _putenv_s("VENTURE_MOCK_PCM_RATE", value);
#else
      if (*value) setenv("VENTURE_MOCK_PCM_RATE", value, 1); else unsetenv("VENTURE_MOCK_PCM_RATE");
#endif
      venture::environment::refresh();
      ventureMockXrRefreshEnvironment();
    }
  } env;
  bool had_pcm = venture::xr::host_xr().enabled_extensions.contains("XR_FB_haptic_pcm");
  venture::test::XrImageFixture interop;
  XrInstance instance{};
  XrSession session{};
  XrAction action{};
  XrPath hands[2]{};
  MockXrScript script{};
  explicit HapticSession(const char* pcm_rate = "") : env(pcm_rate) {
    if (*pcm_rate) venture::xr::host_xr().enabled_extensions.insert("XR_FB_haptic_pcm");
    venture::xr::install_xr_images(&interop);
    const char *extensions[]{"XR_KHR_opengl_es_enable", "XR_FB_haptic_pcm", "XR_FB_haptic_amplitude_envelope"};
    XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
    create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    create.enabledExtensionCount = 3;
    create.enabledExtensionNames = extensions;
    REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
    xg::GlesBinding graphics{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
    XrSessionCreateInfo ci{XR_TYPE_SESSION_CREATE_INFO, &graphics, 0, 1};
    REQUIRE(xg::xrCreateSession(instance, &ci, &session) == XR_SUCCESS);
    XrActionSetCreateInfo set_info{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(set_info.actionSetName, "haptic_timing");
    std::strcpy(set_info.localizedActionSetName, "Haptic timing");
    XrActionSet set{};
    REQUIRE(xg::xrCreateActionSet(instance, &set_info, &set) == XR_SUCCESS);
    XrPath outputs[2]{}, profile{};
    REQUIRE(xg::xrStringToPath(instance, "/user/hand/left", &hands[0]) == XR_SUCCESS);
    REQUIRE(xg::xrStringToPath(instance, "/user/hand/right", &hands[1]) == XR_SUCCESS);
    REQUIRE(xg::xrStringToPath(instance, "/user/hand/left/output/haptic", &outputs[0]) == XR_SUCCESS);
    REQUIRE(xg::xrStringToPath(instance, "/user/hand/right/output/haptic", &outputs[1]) == XR_SUCCESS);
    REQUIRE(xg::xrStringToPath(instance, "/interaction_profiles/oculus/touch_controller", &profile) == XR_SUCCESS);
    XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
    ai.actionType = XR_ACTION_TYPE_VIBRATION_OUTPUT;
    ai.countSubactionPaths = 2;
    ai.subactionPaths = hands;
    std::strcpy(ai.actionName, "vibration");
    std::strcpy(ai.localizedActionName, "Vibration");
    REQUIRE(xg::xrCreateAction(set, &ai, &action) == XR_SUCCESS);
    XrActionSuggestedBinding bindings[]{{action, outputs[0]}, {action, outputs[1]}};
    XrInteractionProfileSuggestedBinding suggestion{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING,
        nullptr, profile, 2, bindings};
    REQUIRE(xg::xrSuggestInteractionProfileBindings(instance, &suggestion) == XR_SUCCESS);
    XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1, &set};
    REQUIRE(xg::xrAttachSessionActionSets(session, &attach) == XR_SUCCESS);
    poll();
    XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
    REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
    poll();
    ventureMockXrSetScript(&script);
    ventureMockXrClearHapticLog();
  }
  ~HapticSession() {
    ventureMockXrGateHaptics(false);
    ventureMockXrSetHapticDelay(-1);
    CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
    CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
    venture::xr::install_xr_images(nullptr);
    if (!had_pcm) venture::xr::host_xr().enabled_extensions.erase("XR_FB_haptic_pcm");
  }
  void poll() {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  }
  XrHapticActionInfo hand(int index) const { return {XR_TYPE_HAPTIC_ACTION_INFO, nullptr, action, hands[index]}; }
  XrResult pcm(int index, std::span<const float> samples, float rate, bool append, std::uint32_t& consumed) {
    const auto info = hand(index);
    XrHapticPcmVibrationFB p{XR_TYPE_HAPTIC_PCM_VIBRATION_FB, nullptr, std::uint32_t(samples.size()), samples.data(),
                             rate, XrBool32(append ? XR_TRUE : XR_FALSE), &consumed};
    return xg::xrApplyHapticFeedback(session, &info, reinterpret_cast<const XrHapticBaseHeader*>(&p));
  }
  static std::vector<MockXrHapticRecord> log() {
    std::vector<MockXrHapticRecord> out(ventureMockXrHapticLog(nullptr, 0));
    out.resize(ventureMockXrHapticLog(out.data(), std::uint32_t(out.size())));
    return out;
  }
};

// A host whose haptic calls are slow (a runtime's IPC to its compositor, a wireless
// controller link) must never hold up the guest's OpenXR calls: the game's frame calls
// (xrEndFrame and the rest) take the same lock its haptic calls do.
TEST_CASE("XR haptics on a slow host never block the guest's OpenXR calls") {
  HapticSession s;
  using clock = std::chrono::steady_clock;
  auto ms = [](clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
  SUBCASE("Streamed PCM on both hands, 50 ms per host call") {
    // Meta's Haptics SDK: 72-sample batches at 2000 Hz per controller, appended, as long
    // as the runtime consumes them, on its own thread.
    ventureMockXrSetHapticDelay(50'000);
    std::atomic<bool> done{false};
    double worst_call = 0, worst_lock = 0;
    std::uint64_t calls = 0;
    std::thread game([&] {
      std::array<float, 72> batch;
      for (std::size_t i = 0; i < batch.size(); ++i) batch[i] = (i % 2 ? -0.6f : 0.6f);
      const auto end = clock::now() + std::chrono::milliseconds(1500);
      bool append = false;
      while (clock::now() < end) {
        for (int h = 0; h < 2; ++h) {
          std::uint32_t consumed = 0;
          const auto start = clock::now();
          CHECK(s.pcm(h, batch, 2000, append, consumed) == XR_SUCCESS);
          worst_call = std::max(worst_call, ms(clock::now() - start));
          ++calls;
        }
        append = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(36));
      }
      done = true;
    });
    // The render thread: each frame takes the guest API lock as xrEndFrame does.
    while (!done) {
      const auto start = clock::now();
      { std::lock_guard lock(ox::state().mutex); }
      worst_lock = std::max(worst_lock, ms(clock::now() - start));
      std::this_thread::sleep_for(std::chrono::milliseconds(11));
    }
    game.join();
    MESSAGE("slow host PCM: worst guest call " << worst_call << " ms, worst frame lock wait " << worst_lock
            << " ms over " << calls << " calls");
    // Waiting on the host would cost its whole 50 ms; a busy runner preempts a thread for tens of ms.
    CHECK(worst_call < 40);
    CHECK(worst_lock < 40);
    CHECK(ventureMockXrStats().haptic_pulses > 0);
  }
  SUBCASE("Core vibration and stops, 300 ms per host call") {
    ventureMockXrSetHapticDelay(300'000);
    XrHapticVibration pulse{XR_TYPE_HAPTIC_VIBRATION, nullptr, 50'000'000, XR_FREQUENCY_UNSPECIFIED, 0.7f};
    const auto before = ventureMockXrStats();
    // The worker is held inside the host call for the first pulse (left) until every later
    // request is queued, so what it finds waiting is fixed.
    ventureMockXrGateHaptics(true);
    double worst = 0;
    for (int i = 0; i < 6; ++i) {
      const auto info = s.hand(i % 2);
      const auto start = clock::now();
      CHECK(xg::xrApplyHapticFeedback(s.session, &info, reinterpret_cast<const XrHapticBaseHeader*>(&pulse)) == XR_SUCCESS);
      if (i == 5) CHECK(xg::xrStopHapticFeedback(s.session, &info) == XR_SUCCESS);
      worst = std::max(worst, ms(clock::now() - start));
      if (i == 0) REQUIRE(ventureMockXrAwaitGatedHaptic(5000));
    }
    MESSAGE("slow host core: worst guest call " << worst << " ms");
    CHECK(worst < 20);
    ventureMockXrGateHaptics(false);
    // Waiting requests are replaced by newer ones for their hand (the third pulse by the
    // fifth, the second and fourth by the sixth) and the stop withdraws the right hand's:
    // the host gets the first and fifth pulses, both left, and the stop.
    CHECK(ventureMockXrAwaitHapticStops(before.haptic_stops + 1, 5000));
    REQUIRE(venture::xr::haptics_settled(std::chrono::seconds(5)));
    CHECK(ventureMockXrStats().haptic_stops == before.haptic_stops + 1);
    const auto log = HapticSession::log();
    REQUIRE(log.size() == 2);
    for (const auto &record : log) {
      CHECK(record.hand == 0);
      CHECK(record.amplitude == doctest::Approx(0.7f));
      CHECK(record.duration_ns == 50'000'000);
      CHECK(record.pcm_samples == 0);
    }
  }
}

// XR_MIN_HAPTIC_DURATION is a tap (Unity's haptic impulse of duration 0; H3VR2's hover and slot taps).
// SteamVR plays it as 250 ms at 200 Hz, so the host gets an explicit short pulse; explicit durations
// pass unchanged.
TEST_CASE("XR minimum-duration haptics reach the host as a short explicit pulse") {
  HapticSession s;
  auto apply = [&](int hand, XrDuration duration) {
    XrHapticVibration pulse{XR_TYPE_HAPTIC_VIBRATION, nullptr, duration, XR_FREQUENCY_UNSPECIFIED, 0.5f};
    const auto info = s.hand(hand);
    REQUIRE(xg::xrApplyHapticFeedback(s.session, &info, reinterpret_cast<const XrHapticBaseHeader*>(&pulse)) == XR_SUCCESS);
    REQUIRE(venture::xr::haptics_settled(std::chrono::seconds(2)));
  };
  apply(0, XR_MIN_HAPTIC_DURATION);
  apply(1, 50'000'000);
  const auto log = HapticSession::log();
  REQUIRE(log.size() == 2);
  CHECK(log[0].hand == 0);
  CHECK(log[0].duration_ns == venture::xr::min_haptic_pulse);
  CHECK(log[0].duration_ns == 20'000'000);
  CHECK(log[0].amplitude == doctest::Approx(0.5f));
  CHECK(log[1].hand == 1);
  CHECK(log[1].duration_ns == 50'000'000);
}

// The emulated PCM path (hosts without XR_FB_haptic_pcm, such as SteamVR) plays a clip as
// core pulses at the emulation rate: one per 4 ms of samples, equal neighbours merged,
// each starting where the previous one ends.
TEST_CASE("XR emulated PCM haptics keep their pulse amplitudes and timing") {
  HapticSession s;
  std::vector<float> clip;
  const float levels[]{0.9f, 0.9f, 0.3f, 0.6f, 0.6f, 0.6f, 0.1f, 1.0f};
  for (auto level : levels)
    for (int i = 0; i < 8; ++i) clip.push_back(i % 2 ? -level : level);  // 8 samples = 4 ms at 2000 Hz
  std::uint32_t consumed = 0;
  REQUIRE(s.pcm(1, clip, 2000, false, consumed) == XR_SUCCESS);
  CHECK(consumed == clip.size());
  // Appended while the first part plays: continues it without a gap.
  REQUIRE(s.pcm(1, clip, 2000, true, consumed) == XR_SUCCESS);
  // The host gets the stream as next_host_pulse shapes it (its own test case below).
  std::deque<venture::xr::HapticSample> stream;
  for (int pass = 0; pass < 2; ++pass)
    for (auto level : levels) stream.push_back({level, 4'000'000});
  std::vector<std::pair<float, std::int64_t>> expected;  // amplitude, duration
  std::vector<std::int64_t> spans;
  while (!stream.empty()) {
    const auto pulse = venture::xr::next_host_pulse(stream);
    if (pulse.amplitude > 0) expected.push_back({pulse.amplitude, pulse.duration});
    spans.push_back(pulse.span);
  }
  REQUIRE(ventureMockXrAwaitHaptics(std::uint32_t(expected.size()), 2000));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const auto log = HapticSession::log();
  REQUIRE(log.size() == expected.size());
  std::int64_t offset = 0;
  for (std::size_t i = 0; i < log.size(); ++i) {
    CAPTURE(i);
    CHECK(log[i].hand == 1);
    CHECK(log[i].amplitude == doctest::Approx(expected[i].first).epsilon(0.001));
    CHECK(log[i].duration_ns == expected[i].second);
    // Each pulse starts when the previous one ends (scheduling jitter allowed).
    const auto at = std::int64_t(log[i].time_ns - log[0].time_ns);
    CHECK(std::abs(at - offset) < 20'000'000);
    offset += spans[i];
  }
}

TEST_CASE("XR emulated haptics follow the stream's shape at most 50 host pulses a second") {
  using venture::xr::HapticSample;
  using venture::xr::next_host_pulse;
  const auto stream = [](std::initializer_list<float> levels) {
    std::deque<HapticSample> out;
    for (auto level : levels) out.push_back({level, 4'000'000});
    return out;
  };
  // A steady buzz is one pulse however long it lasts.
  auto steady = stream({0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f});
  auto pulse = next_host_pulse(steady);
  CHECK(pulse.amplitude == doctest::Approx(0.5f));
  CHECK(pulse.duration == 40'000'000);
  CHECK(steady.empty());
  // A 4 ms hit followed by silence: a short full-strength pulse, then nothing for the gap.
  auto hit = stream({1.0f, 0, 0, 0, 0, 0, 0, 0, 0, 0});
  pulse = next_host_pulse(hit);
  CHECK(pulse.amplitude == doctest::Approx(1.0f));
  CHECK(pulse.duration == 4'000'000);
  CHECK(pulse.span == 20'000'000);
  pulse = next_host_pulse(hit);
  CHECK(pulse.amplitude == 0);
  CHECK(pulse.span == 20'000'000);
  // A hit with a weak tail keeps most of its peak, and the tail is a pulse of its own.
  auto tail = stream({1.0f, 0.2f, 0.2f, 0.2f, 0.2f, 0.2f, 0.2f, 0.2f, 0.2f, 0.2f});
  pulse = next_host_pulse(tail);
  CHECK(pulse.amplitude == doctest::Approx(0.7f));
  CHECK(pulse.duration == 20'000'000);
  pulse = next_host_pulse(tail);
  CHECK(pulse.amplitude == doctest::Approx(0.2f));
  CHECK(pulse.duration == 20'000'000);
  // A ramp arrives as rising steps.
  auto ramp = stream({0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f, 0.9f, 1.0f});
  const auto low = next_host_pulse(ramp), high = next_host_pulse(ramp);
  CHECK(low.amplitude < high.amplitude);
  CHECK(low.duration == 20'000'000);
  CHECK(high.duration == 20'000'000);
  CHECK(ramp.empty());
  // A stream that changes every sample still makes host calls at least 20 ms apart.
  std::deque<HapticSample> rough;
  for (int i = 0; i < 250; ++i) rough.push_back({i % 2 ? 0.1f : 0.9f, 4'000'000});
  std::int64_t at = 0, last_call = -20'000'000;
  while (!rough.empty()) {
    pulse = next_host_pulse(rough);
    if (pulse.amplitude > 0) {
      CHECK(at - last_call >= 20'000'000);
      last_call = at;
    }
    at += pulse.span;
  }
}

TEST_CASE("VrApi haptic buffers advance past every sample covered by a host pulse") {
  using venture::xr::HapticSample;
  using venture::xr::next_host_pulse;
  // A hit, a rest and a changing tail. Time spent silent still advances the
  // stream even when the motor stops before the end of the pulse window.
  std::vector<HapticSample> clip;
  for (float amplitude : {1.f, 0.f, 0.f, 0.f, 0.f, 0.f, .2f, .3f, .6f, .8f, 1.f, 0.f})
    clip.push_back({amplitude, 4'000'000});
  for (std::size_t skipped = 0; skipped <= clip.size(); ++skipped) {
    auto remaining = std::span<const HapticSample>(clip).subspan(skipped);
    std::deque<HapticSample> reference(remaining.begin(), remaining.end());
    while (!reference.empty()) {
      const auto expected = next_host_pulse(reference);
      const auto actual = next_host_pulse(remaining);
      CHECK(actual.amplitude == expected.amplitude);
      CHECK(actual.duration == expected.duration);
      CHECK(actual.span == expected.span);
      REQUIRE(remaining.size() == reference.size());
    }
    CHECK(next_host_pulse(remaining).span == 0);
  }
}

TEST_CASE("XR PCM follows controller changes without a new guest sample rate query") {
  HapticSession s("0");
  const std::array<float, 4> samples{0.5f, -0.5f, 0.5f, -0.5f};
  const auto play = [&](bool native) {
    ventureMockXrClearHapticLog();
    const auto before = ventureMockXrStats().haptic_pulses;
    std::uint32_t consumed = 0;
    REQUIRE(s.pcm(0, samples, 2000, false, consumed) == XR_SUCCESS);
    CHECK(consumed == samples.size());
    REQUIRE(ventureMockXrAwaitHaptics(before + 1, 2000));
    REQUIRE(venture::xr::haptics_settled(std::chrono::seconds(2)));
    const auto log = HapticSession::log();
    REQUIRE(log.size() == 1);
    CHECK(log.front().pcm_samples == (native ? samples.size() : 0));
  };
  play(false);
  // A replacement controller can use the same binding and profile name.
  HapticSession::Env::set("2000");
  ventureMockXrSetProfile(nullptr);
  s.poll();
  play(true);
  HapticSession::Env::set("0");
  ventureMockXrSetProfile(nullptr);
  s.poll();
  play(false);
}

// On a host with XR_FB_haptic_pcm the samples go to the host as the game sent them, in order,
// scaled only by the player's vibration strength, and a new clip replaces the old one.
TEST_CASE("XR native PCM haptics reach the host in order and keep their samples") {
  HapticSession s("2000");
  std::array<float, 72> batch;
  for (std::size_t i = 0; i < batch.size(); ++i) batch[i] = (i % 2 ? -0.5f : 0.5f) * float(i + 1) / batch.size();
  std::uint32_t total = 0;
  for (int i = 0; i < 10; ++i) {
    std::uint32_t consumed = 0;
    REQUIRE(s.pcm(0, batch, 2000, i > 0, consumed) == XR_SUCCESS);
    CHECK(consumed == batch.size());
    total += consumed;
    std::this_thread::sleep_for(std::chrono::milliseconds(36));
  }
  REQUIRE(ventureMockXrAwaitHaptics(1, 2000));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  auto log = HapticSession::log();
  REQUIRE_FALSE(log.empty());
  std::uint32_t played = 0;
  for (std::size_t i = 0; i < log.size(); ++i) {
    CAPTURE(i);
    CHECK(log[i].hand == 0);
    CHECK(log[i].pcm_samples > 0);
    CHECK(log[i].pcm_rate == 2000);
    CHECK(log[i].append == (i > 0 ? 1u : 0u));
    CHECK(log[i].amplitude == doctest::Approx(0.5f));
    played += log[i].pcm_samples;
  }
  CHECK(played == total);
  // A new clip (append false) is sent as one, replacing what plays.
  ventureMockXrClearHapticLog();
  std::uint32_t consumed = 0;
  REQUIRE(s.pcm(0, batch, 2000, false, consumed) == XR_SUCCESS);
  CHECK(consumed == batch.size());
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  log = HapticSession::log();
  REQUIRE(log.size() == 1);
  CHECK(log[0].append == 0);
  CHECK(log[0].pcm_samples == batch.size());
}

TEST_CASE("XR boundary visibility is negotiable and stays visible without passthrough") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  // Part of Civilization VII's fixed instance list, with GLES standing in for Vulkan.
  const char* extensions[]{"XR_KHR_opengl_es_enable", "XR_EXT_performance_settings", "XR_KHR_android_thread_settings",
                           "XR_FB_display_refresh_rate", "XR_META_recommended_layer_resolution",
                           "XR_META_boundary_visibility", "XR_FB_composition_layer_settings"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 7;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  XrSystemBoundaryVisibilityPropertiesMETA boundary{XR_TYPE_SYSTEM_BOUNDARY_VISIBILITY_PROPERTIES_META};
  XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES, &boundary};
  REQUIRE(xg::xrGetSystemProperties(instance, venture::xr::host_xr().system, &properties) == XR_SUCCESS);
  CHECK(boundary.supportsBoundaryVisibility == XR_TRUE);
  PFN_xrVoidFunction proc{};
  REQUIRE(xg::xrGetInstanceProcAddr(instance, "xrRequestBoundaryVisibilityMETA", &proc) == XR_SUCCESS);
  CHECK(proc != nullptr);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  CHECK(xg::xrRequestBoundaryVisibilityMETA(session, XR_BOUNDARY_VISIBILITY_NOT_SUPPRESSED_META) == XR_SUCCESS);
  CHECK(xg::xrRequestBoundaryVisibilityMETA(session, XR_BOUNDARY_VISIBILITY_SUPPRESSED_META) ==
        XR_BOUNDARY_VISIBILITY_SUPPRESSION_NOT_ALLOWED_META);
  CHECK(xg::xrRequestBoundaryVisibilityMETA(session, XrBoundaryVisibilityMETA(7)) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(xg::xrRequestBoundaryVisibilityMETA(XrSession{}, XR_BOUNDARY_VISIBILITY_NOT_SUPPRESSED_META) == XR_ERROR_HANDLE_INVALID);
  ox::state().enabled.erase("XR_META_boundary_visibility");
  CHECK(xg::xrGetInstanceProcAddr(instance, "xrRequestBoundaryVisibilityMETA", &proc) == XR_ERROR_FUNCTION_UNSUPPORTED);
  CHECK(xg::xrRequestBoundaryVisibilityMETA(session, XR_BOUNDARY_VISIBILITY_NOT_SUPPRESSED_META) == XR_ERROR_FUNCTION_UNSUPPORTED);
  ox::state().enabled.insert("XR_META_boundary_visibility");
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

namespace {
// Civilization VII's instance list, with GLES standing in for Vulkan.
const char* const kCivExtensions[]{"XR_KHR_opengl_es_enable", "XR_EXT_performance_settings",
    "XR_KHR_android_thread_settings", "XR_FB_display_refresh_rate", "XR_META_recommended_layer_resolution",
    "XR_META_boundary_visibility", "XR_EXT_hand_tracking", "XR_EXT_hand_joints_motion_range",
    "XR_EXT_hand_tracking_data_source", "XR_EXT_debug_utils", "XR_FB_passthrough", "XR_FB_spatial_entity",
    "XR_FB_spatial_entity_query", "XR_FB_spatial_entity_storage", "XR_FB_scene", "XR_FB_scene_capture"};
XrEventDataBuffer next_event(XrInstance instance) {
  XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
  REQUIRE(xg::xrPollEvent(instance, &event) == XR_SUCCESS);
  return event;
}
template <class E> E as_event(const XrEventDataBuffer& buffer) {
  E event;
  std::memcpy(&event, &buffer, sizeof(event));
  return event;
}
}  // namespace

TEST_CASE("XR spatial entities work in process as a Quest without a room setup") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = kCivExtensions;
  create.enabledExtensionCount = std::uint32_t(std::size(kCivExtensions));
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  XrSystemSpatialEntityPropertiesFB entity{XR_TYPE_SYSTEM_SPATIAL_ENTITY_PROPERTIES_FB};
  XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES, &entity};
  REQUIRE(xg::xrGetSystemProperties(instance, venture::xr::host_xr().system, &properties) == XR_SUCCESS);
  CHECK(entity.supportsSpatialEntity == XR_TRUE);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo ri{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_LOCAL,
                                {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace local{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &ri, &local) == XR_SUCCESS);
  ri.poseInReferenceSpace.position = {0, 0, -1};
  XrSpace shifted{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &ri, &shifted) == XR_SUCCESS);
  const XrTime time = 1'000'000;

  // An anchor is placed relative to its space and stays where it was placed.
  XrSpatialAnchorCreateInfoFB anchor_info{XR_TYPE_SPATIAL_ANCHOR_CREATE_INFO_FB, nullptr, shifted,
                                          {{0, 0, 0, 1}, {1, 0, 0}}, time};
  XrAsyncRequestIdFB request{};
  anchor_info.poseInSpace.orientation.w = 2;
  CHECK(xg::xrCreateSpatialAnchorFB(session, &anchor_info, &request) == XR_ERROR_POSE_INVALID);
  anchor_info.poseInSpace.orientation.w = 1;
  anchor_info.time = 0;
  CHECK(xg::xrCreateSpatialAnchorFB(session, &anchor_info, &request) == XR_ERROR_TIME_INVALID);
  anchor_info.time = time;
  REQUIRE(xg::xrCreateSpatialAnchorFB(session, &anchor_info, &request) == XR_SUCCESS);
  auto created = as_event<XrEventDataSpatialAnchorCreateCompleteFB>(next_event(instance));
  REQUIRE(created.type == XR_TYPE_EVENT_DATA_SPATIAL_ANCHOR_CREATE_COMPLETE_FB);
  CHECK(created.requestId == request);
  REQUIRE(created.result == XR_SUCCESS);
  REQUIRE(created.space != XR_NULL_HANDLE);
  const XrSpace anchor = created.space;
  XrSpaceLocation where{XR_TYPE_SPACE_LOCATION};
  REQUIRE(xg::xrLocateSpace(anchor, local, time, &where) == XR_SUCCESS);
  CHECK(where.locationFlags == 15);
  CHECK(where.pose.position.x == doctest::Approx(1));
  CHECK(where.pose.position.z == doctest::Approx(-1));
  XrUuidEXT uuid{};
  REQUIRE(xg::xrGetSpaceUuidFB(anchor, &uuid) == XR_SUCCESS);
  CHECK(std::memcmp(uuid.data, created.uuid.data, XR_UUID_SIZE_EXT) == 0);
  CHECK((uuid.data[6] >> 4) == 4);
  CHECK(xg::xrGetSpaceUuidFB(local, &uuid) == XR_ERROR_VALIDATION_FAILURE);

  // Components: an anchor is locatable and storable, both enabled; other spaces have none.
  std::uint32_t count = 0;
  XrSpaceComponentTypeFB types[4]{};
  REQUIRE(xg::xrEnumerateSpaceSupportedComponentsFB(anchor, 0, &count, nullptr) == XR_SUCCESS);
  CHECK(count == 2);
  CHECK(xg::xrEnumerateSpaceSupportedComponentsFB(anchor, 1, &count, types) == XR_ERROR_SIZE_INSUFFICIENT);
  REQUIRE(xg::xrEnumerateSpaceSupportedComponentsFB(anchor, 4, &count, types) == XR_SUCCESS);
  CHECK(types[0] == XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB);
  CHECK(types[1] == XR_SPACE_COMPONENT_TYPE_STORABLE_FB);
  REQUIRE(xg::xrEnumerateSpaceSupportedComponentsFB(local, 0, &count, nullptr) == XR_SUCCESS);
  CHECK(count == 0);
  XrSpaceComponentStatusFB status{XR_TYPE_SPACE_COMPONENT_STATUS_FB};
  REQUIRE(xg::xrGetSpaceComponentStatusFB(anchor, XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, &status) == XR_SUCCESS);
  CHECK(status.enabled == XR_TRUE);
  CHECK(status.changePending == XR_FALSE);
  CHECK(xg::xrGetSpaceComponentStatusFB(anchor, XR_SPACE_COMPONENT_TYPE_SHARABLE_FB, &status) ==
        XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB);
  CHECK(xg::xrGetSpaceComponentStatusFB(local, XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, &status) ==
        XR_ERROR_SPACE_COMPONENT_NOT_SUPPORTED_FB);
  XrSpaceComponentStatusSetInfoFB set{XR_TYPE_SPACE_COMPONENT_STATUS_SET_INFO_FB, nullptr,
                                      XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, XR_TRUE, 0};
  CHECK(xg::xrSetSpaceComponentStatusFB(anchor, &set, &request) == XR_ERROR_SPACE_COMPONENT_STATUS_ALREADY_SET_FB);
  set.enabled = XR_FALSE;
  REQUIRE(xg::xrSetSpaceComponentStatusFB(anchor, &set, &request) == XR_SUCCESS);
  auto changed = as_event<XrEventDataSpaceSetStatusCompleteFB>(next_event(instance));
  CHECK(changed.type == XR_TYPE_EVENT_DATA_SPACE_SET_STATUS_COMPLETE_FB);
  CHECK(changed.requestId == request);
  CHECK(changed.result == XR_SUCCESS);
  CHECK(changed.space == anchor);
  CHECK(changed.enabled == XR_FALSE);
  REQUIRE(xg::xrLocateSpace(anchor, local, time, &where) == XR_SUCCESS);
  CHECK(where.locationFlags == 0);
  set.enabled = XR_TRUE;
  REQUIRE(xg::xrSetSpaceComponentStatusFB(anchor, &set, &request) == XR_SUCCESS);
  CHECK(next_event(instance).type == XR_TYPE_EVENT_DATA_SPACE_SET_STATUS_COMPLETE_FB);

  // Storage: a LOCAL save lasts for the process and a query by UUID finds the same space.
  XrSpaceSaveInfoFB save{XR_TYPE_SPACE_SAVE_INFO_FB, nullptr, anchor, XR_SPACE_STORAGE_LOCATION_LOCAL_FB,
                         XR_SPACE_PERSISTENCE_MODE_INDEFINITE_FB};
  REQUIRE(xg::xrSaveSpaceFB(session, &save, &request) == XR_SUCCESS);
  auto saved = as_event<XrEventDataSpaceSaveCompleteFB>(next_event(instance));
  CHECK(saved.type == XR_TYPE_EVENT_DATA_SPACE_SAVE_COMPLETE_FB);
  CHECK(saved.requestId == request);
  CHECK(saved.result == XR_SUCCESS);
  CHECK(saved.space == anchor);
  save.location = XR_SPACE_STORAGE_LOCATION_CLOUD_FB;
  REQUIRE(xg::xrSaveSpaceFB(session, &save, &request) == XR_SUCCESS);
  CHECK(as_event<XrEventDataSpaceSaveCompleteFB>(next_event(instance)).result == XR_ERROR_SPACE_CLOUD_STORAGE_DISABLED_FB);
  CHECK(xg::xrSaveSpaceFB(session, &save, nullptr) == XR_ERROR_VALIDATION_FAILURE);
  XrSpaceUuidFilterInfoFB by_uuid{XR_TYPE_SPACE_UUID_FILTER_INFO_FB, nullptr, 1, &uuid};
  XrSpaceQueryInfoFB query{XR_TYPE_SPACE_QUERY_INFO_FB, nullptr, XR_SPACE_QUERY_ACTION_LOAD_FB, 8, 0,
                           reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB*>(&by_uuid), nullptr};
  const auto run_query = [&] {
    XrAsyncRequestIdFB id{};
    std::vector<XrSpaceQueryResultFB> list;
    REQUIRE(xg::xrQuerySpacesFB(session, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB*>(&query), &id) == XR_SUCCESS);
    auto available = as_event<XrEventDataSpaceQueryResultsAvailableFB>(next_event(instance));
    CHECK(available.type == XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB);
    CHECK(available.requestId == id);
    auto complete = as_event<XrEventDataSpaceQueryCompleteFB>(next_event(instance));
    CHECK(complete.type == XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB);
    CHECK(complete.requestId == id);
    CHECK(complete.result == XR_SUCCESS);
    XrSpaceQueryResultFB found[4]{};
    XrSpaceQueryResultsFB results{XR_TYPE_SPACE_QUERY_RESULTS_FB, nullptr, 0, 0, nullptr};
    REQUIRE(xg::xrRetrieveSpaceQueryResultsFB(session, id, &results) == XR_SUCCESS);
    if (results.resultCountOutput) {
      results.resultCapacityInput = 4;
      results.results = found;
      REQUIRE(xg::xrRetrieveSpaceQueryResultsFB(session, id, &results) == XR_SUCCESS);
      list.assign(found, found + results.resultCountOutput);
      CHECK(xg::xrRetrieveSpaceQueryResultsFB(session, id, &results) == XR_ERROR_VALIDATION_FAILURE);
    }
    return list;
  };
  auto results = run_query();
  REQUIRE(results.size() == 1);
  CHECK(results[0].space == anchor);
  CHECK(std::memcmp(results[0].uuid.data, uuid.data, XR_UUID_SIZE_EXT) == 0);
  // No scene: a room-layout query finds nothing, and the getters report no scene component.
  XrSpaceComponentFilterInfoFB by_room{XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB, nullptr,
                                       XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB};
  query.filter = reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB*>(&by_room);
  CHECK(run_query().empty());
  XrRoomLayoutFB room{XR_TYPE_ROOM_LAYOUT_FB};
  CHECK(xg::xrGetSpaceRoomLayoutFB(session, anchor, &room) == XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB);
  XrRect3DfFB box{};
  CHECK(xg::xrGetSpaceBoundingBox3DFB(session, anchor, &box) == XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB);
  XrSemanticLabelsFB labels{XR_TYPE_SEMANTIC_LABELS_FB};
  CHECK(xg::xrGetSpaceSemanticLabelsFB(session, local, &labels) == XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB);
  // Erasing removes the save; a later query by UUID finds nothing.
  XrSpaceEraseInfoFB erase{XR_TYPE_SPACE_ERASE_INFO_FB, nullptr, anchor, XR_SPACE_STORAGE_LOCATION_LOCAL_FB};
  REQUIRE(xg::xrEraseSpaceFB(session, &erase, &request) == XR_SUCCESS);
  auto erased = as_event<XrEventDataSpaceEraseCompleteFB>(next_event(instance));
  CHECK(erased.type == XR_TYPE_EVENT_DATA_SPACE_ERASE_COMPLETE_FB);
  CHECK(erased.result == XR_SUCCESS);
  query.filter = reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB*>(&by_uuid);
  CHECK(run_query().empty());


  // Destroying the anchor space ends it as an anchor; the extension gates its functions.
  REQUIRE(xg::xrDestroySpace(anchor) == XR_SUCCESS);
  CHECK(ox::state().anchors.empty());
  CHECK(xg::xrGetSpaceUuidFB(anchor, &uuid) == XR_ERROR_HANDLE_INVALID);
  ox::state().enabled.erase("XR_FB_spatial_entity");
  PFN_xrVoidFunction proc{};
  CHECK(xg::xrGetInstanceProcAddr(instance, "xrCreateSpatialAnchorFB", &proc) == XR_ERROR_FUNCTION_UNSUPPORTED);
  CHECK(xg::xrCreateSpatialAnchorFB(session, &anchor_info, &request) == XR_ERROR_FUNCTION_UNSUPPORTED);
  ox::state().enabled.insert("XR_FB_spatial_entity");
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  ox::state().saved_anchors.clear();
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR scene capture sets up a room around the play area that queries and discovery find") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* const extensions[]{"XR_KHR_opengl_es_enable", "XR_FB_spatial_entity", "XR_FB_spatial_entity_query",
                                 "XR_FB_spatial_entity_container", "XR_FB_scene", "XR_FB_scene_capture",
                                 "XR_META_spatial_entity_discovery"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = std::uint32_t(std::size(extensions));
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  XrSystemSpaceDiscoveryPropertiesMETA discovery{XR_TYPE_SYSTEM_SPACE_DISCOVERY_PROPERTIES_META};
  XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES, &discovery};
  REQUIRE(xg::xrGetSystemProperties(instance, venture::xr::host_xr().system, &properties) == XR_SUCCESS);
  CHECK(discovery.supportsSpaceDiscovery == XR_TRUE);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo ri{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_STAGE,
                                {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace stage{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &ri, &stage) == XR_SUCCESS);
  const XrTime time = 1'000'000;
  XrSpaceFilterComponentMETA by_room{XR_TYPE_SPACE_FILTER_COMPONENT_META, nullptr,
                                     XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB};
  const XrSpaceFilterBaseHeaderMETA* room_filter[]{reinterpret_cast<const XrSpaceFilterBaseHeaderMETA*>(&by_room)};
  const auto discover = [&](std::uint32_t count, const XrSpaceFilterBaseHeaderMETA* const* filters) {
    XrSpaceDiscoveryInfoMETA info{XR_TYPE_SPACE_DISCOVERY_INFO_META, nullptr, count, filters};
    XrAsyncRequestIdFB id{};
    REQUIRE(xg::xrDiscoverSpacesMETA(session, &info, &id) == XR_SUCCESS);
    auto available = as_event<XrEventDataSpaceDiscoveryResultsAvailableMETA>(next_event(instance));
    CHECK(available.type == XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_RESULTS_AVAILABLE_META);
    CHECK(available.requestId == id);
    auto complete = as_event<XrEventDataSpaceDiscoveryCompleteMETA>(next_event(instance));
    CHECK(complete.type == XR_TYPE_EVENT_DATA_SPACE_DISCOVERY_COMPLETE_META);
    CHECK(complete.result == XR_SUCCESS);
    XrSpaceDiscoveryResultsMETA results{XR_TYPE_SPACE_DISCOVERY_RESULTS_META};
    REQUIRE(xg::xrRetrieveSpaceDiscoveryResultsMETA(session, id, &results) == XR_SUCCESS);
    std::vector<XrSpaceDiscoveryResultMETA> list(results.resultCountOutput);
    results.resultCapacityInput = std::uint32_t(list.size());
    results.results = list.data();
    if (!list.empty()) REQUIRE(xg::xrRetrieveSpaceDiscoveryResultsMETA(session, id, &results) == XR_SUCCESS);
    return list;
  };

  // No room before a capture.
  CHECK(discover(1, room_filter).empty());
  XrSceneCaptureRequestInfoFB capture{XR_TYPE_SCENE_CAPTURE_REQUEST_INFO_FB, nullptr, 0, nullptr};
  XrAsyncRequestIdFB request{};
  REQUIRE(xg::xrRequestSceneCaptureFB(session, &capture, &request) == XR_SUCCESS);
  auto captured = as_event<XrEventDataSceneCaptureCompleteFB>(next_event(instance));
  CHECK(captured.type == XR_TYPE_EVENT_DATA_SCENE_CAPTURE_COMPLETE_FB);
  CHECK(captured.requestId == request);
  CHECK(captured.result == XR_SUCCESS);

  // The room: a layout naming a floor, a ceiling and four walls, and a container holding all six.
  const auto rooms = discover(1, room_filter);
  REQUIRE(rooms.size() == 1);
  const XrSpace room = rooms[0].space;
  CHECK(discover(1, room_filter)[0].space == room);  // the same space each time
  XrUuidEXT walls[4]{};
  XrRoomLayoutFB layout{XR_TYPE_ROOM_LAYOUT_FB};
  REQUIRE(xg::xrGetSpaceRoomLayoutFB(session, room, &layout) == XR_SUCCESS);
  CHECK(layout.wallUuidCountOutput == 4);
  layout.wallUuidCapacityInput = 4;
  layout.wallUuids = walls;
  REQUIRE(xg::xrGetSpaceRoomLayoutFB(session, room, &layout) == XR_SUCCESS);
  XrUuidEXT children[6]{};
  XrSpaceContainerFB container{XR_TYPE_SPACE_CONTAINER_FB, nullptr, 0, 0, nullptr};
  REQUIRE(xg::xrGetSpaceContainerFB(session, room, &container) == XR_SUCCESS);
  CHECK(container.uuidCountOutput == 6);
  container.uuidCapacityInput = 6;
  container.uuids = children;
  REQUIRE(xg::xrGetSpaceContainerFB(session, room, &container) == XR_SUCCESS);
  XrRect2Df rect{};
  CHECK(xg::xrGetSpaceBoundingBox2DFB(session, room, &rect) == XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB);

  // The planes come back by UUID, through a query or discovery.
  XrSpaceFilterUuidMETA by_uuid{XR_TYPE_SPACE_FILTER_UUID_META, nullptr, 6, children};
  const XrSpaceFilterBaseHeaderMETA* uuid_filter[]{reinterpret_cast<const XrSpaceFilterBaseHeaderMETA*>(&by_uuid)};
  CHECK(discover(1, uuid_filter).size() == 6);
  CHECK(discover(0, nullptr).size() == 7);
  XrSpaceUuidFilterInfoFB floor_filter{XR_TYPE_SPACE_UUID_FILTER_INFO_FB, nullptr, 1, &layout.floorUuid};
  XrSpaceQueryInfoFB query{XR_TYPE_SPACE_QUERY_INFO_FB, nullptr, XR_SPACE_QUERY_ACTION_LOAD_FB, 8, 0,
                           reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB*>(&floor_filter), nullptr};
  REQUIRE(xg::xrQuerySpacesFB(session, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB*>(&query), &request) ==
          XR_SUCCESS);
  CHECK(next_event(instance).type == XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB);
  CHECK(next_event(instance).type == XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB);
  XrSpaceQueryResultFB found[2]{};
  XrSpaceQueryResultsFB results{XR_TYPE_SPACE_QUERY_RESULTS_FB, nullptr, 2, 0, found};
  REQUIRE(xg::xrRetrieveSpaceQueryResultsFB(session, request, &results) == XR_SUCCESS);
  REQUIRE(results.resultCountOutput == 1);
  const XrSpace floor = found[0].space;

  // The floor: on the stage floor, its +Z out of the room (down) as on a Quest, labeled, bounded by its outline.
  XrSpaceLocation where{XR_TYPE_SPACE_LOCATION};
  REQUIRE(xg::xrLocateSpace(floor, stage, time, &where) == XR_SUCCESS);
  CHECK(where.pose.position.y == doctest::Approx(0));
  const auto out = venture::xr::rotate(where.pose.orientation, {0, 0, 1});
  CHECK(out.y == doctest::Approx(-1));
  char label[16]{};
  XrSemanticLabelsFB labels{XR_TYPE_SEMANTIC_LABELS_FB, nullptr, 0, 0, nullptr};
  REQUIRE(xg::xrGetSpaceSemanticLabelsFB(session, floor, &labels) == XR_SUCCESS);
  // No counted null: OVRPlugin makes the string from the count (MRUK knows no "FLOOR ").
  CHECK(labels.bufferCountOutput == 5);
  labels.bufferCapacityInput = sizeof(label);
  labels.buffer = label;
  REQUIRE(xg::xrGetSpaceSemanticLabelsFB(session, floor, &labels) == XR_SUCCESS);
  CHECK(std::string(label, labels.bufferCountOutput) == "FLOOR");
  CHECK(std::string(label) == "FLOOR");
  char exact[5]{};
  labels.bufferCapacityInput = sizeof(exact);
  labels.buffer = exact;
  REQUIRE(xg::xrGetSpaceSemanticLabelsFB(session, floor, &labels) == XR_SUCCESS);
  CHECK(std::string(exact, sizeof(exact)) == "FLOOR");
  labels.buffer = label;
  REQUIRE(xg::xrGetSpaceBoundingBox2DFB(session, floor, &rect) == XR_SUCCESS);
  CHECK(rect.extent.width >= 1);
  CHECK(rect.offset.x == doctest::Approx(-rect.extent.width / 2));
  XrVector2f outline[4]{};
  XrBoundary2DFB boundary{XR_TYPE_BOUNDARY_2D_FB, nullptr, 0, 0, nullptr};
  REQUIRE(xg::xrGetSpaceBoundary2DFB(session, floor, &boundary) == XR_SUCCESS);
  CHECK(boundary.vertexCountOutput == 4);
  boundary.vertexCapacityInput = 4;
  boundary.vertices = outline;
  REQUIRE(xg::xrGetSpaceBoundary2DFB(session, floor, &boundary) == XR_SUCCESS);
  CHECK(outline[2].x == doctest::Approx(rect.extent.width / 2));
  std::uint32_t count = 0;
  REQUIRE(xg::xrEnumerateSpaceSupportedComponentsFB(floor, 0, &count, nullptr) == XR_SUCCESS);
  CHECK(count == 3);  // locatable, bounded 2D (with its outline), semantic labels
  XrSpaceComponentStatusFB status{XR_TYPE_SPACE_COMPONENT_STATUS_FB};
  REQUIRE(xg::xrGetSpaceComponentStatusFB(floor, XR_SPACE_COMPONENT_TYPE_BOUNDED_2D_FB, &status) == XR_SUCCESS);
  CHECK(status.enabled == XR_TRUE);

  // A wall stands on the floor at the room's edge, its +Z out of the room, labeled WALL_FACE.
  XrSpaceFilterUuidMETA by_wall{XR_TYPE_SPACE_FILTER_UUID_META, nullptr, 1, &walls[0]};
  const XrSpaceFilterBaseHeaderMETA* wall_filter[]{reinterpret_cast<const XrSpaceFilterBaseHeaderMETA*>(&by_wall)};
  const auto wall_found = discover(1, wall_filter);
  REQUIRE(wall_found.size() == 1);
  const XrSpace wall = wall_found[0].space;
  REQUIRE(xg::xrLocateSpace(wall, stage, time, &where) == XR_SUCCESS);
  XrRect2Df wall_rect{};
  REQUIRE(xg::xrGetSpaceBoundingBox2DFB(session, wall, &wall_rect) == XR_SUCCESS);
  CHECK(wall_rect.extent.height == doctest::Approx(2.5f));
  CHECK(where.pose.position.y == doctest::Approx(1.25f));
  const auto outward = venture::xr::rotate(where.pose.orientation, {0, 0, 1});
  CHECK(outward.x * where.pose.position.x + outward.z * where.pose.position.z > 0);
  labels.bufferCapacityInput = sizeof(label);
  REQUIRE(xg::xrGetSpaceSemanticLabelsFB(session, wall, &labels) == XR_SUCCESS);
  CHECK(std::string(label) == "WALL_FACE");
  REQUIRE(xg::xrGetSpaceBoundary2DFB(session, wall, &boundary) == XR_SUCCESS);
  CHECK(outline[2].y == doctest::Approx(1.25f));

  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(ox::state().anchors.empty());
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  ox::state().room.clear();
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR scene capture gives the room a global mesh: its box, facing in") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* const extensions[]{"XR_KHR_opengl_es_enable", "XR_FB_spatial_entity", "XR_FB_spatial_entity_container",
                                 "XR_FB_scene", "XR_FB_scene_capture", "XR_META_spatial_entity_discovery",
                                 "XR_META_spatial_entity_mesh"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = std::uint32_t(std::size(extensions));
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrSceneCaptureRequestInfoFB capture{XR_TYPE_SCENE_CAPTURE_REQUEST_INFO_FB, nullptr, 0, nullptr};
  XrAsyncRequestIdFB request{};
  REQUIRE(xg::xrRequestSceneCaptureFB(session, &capture, &request) == XR_SUCCESS);
  CHECK(as_event<XrEventDataSceneCaptureCompleteFB>(next_event(instance)).result == XR_SUCCESS);
  // Discovery by the mesh component finds the one global mesh.
  XrSpaceFilterComponentMETA by_mesh{XR_TYPE_SPACE_FILTER_COMPONENT_META, nullptr,
                                     XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META};
  const XrSpaceFilterBaseHeaderMETA* filters[]{reinterpret_cast<const XrSpaceFilterBaseHeaderMETA*>(&by_mesh)};
  XrSpaceDiscoveryInfoMETA info{XR_TYPE_SPACE_DISCOVERY_INFO_META, nullptr, 1, filters};
  REQUIRE(xg::xrDiscoverSpacesMETA(session, &info, &request) == XR_SUCCESS);
  next_event(instance);
  next_event(instance);
  XrSpaceDiscoveryResultMETA found[2]{};
  XrSpaceDiscoveryResultsMETA results{XR_TYPE_SPACE_DISCOVERY_RESULTS_META, nullptr, 2, 0, found};
  REQUIRE(xg::xrRetrieveSpaceDiscoveryResultsMETA(session, request, &results) == XR_SUCCESS);
  REQUIRE(results.resultCountOutput == 1);
  const XrSpace mesh = found[0].space;
  char label[16]{};
  XrSemanticLabelsFB labels{XR_TYPE_SEMANTIC_LABELS_FB, nullptr, sizeof(label), 0, label};
  REQUIRE(xg::xrGetSpaceSemanticLabelsFB(session, mesh, &labels) == XR_SUCCESS);
  CHECK(std::string(label, labels.bufferCountOutput) == "GLOBAL_MESH");
  XrSpaceTriangleMeshGetInfoMETA get{XR_TYPE_SPACE_TRIANGLE_MESH_GET_INFO_META};
  XrSpaceTriangleMeshMETA out{XR_TYPE_SPACE_TRIANGLE_MESH_META};
  REQUIRE(xg::xrGetSpaceTriangleMeshMETA(mesh, &get, &out) == XR_SUCCESS);
  REQUIRE(out.vertexCountOutput == 8);
  REQUIRE(out.indexCountOutput == 36);
  std::vector<XrVector3f> vertices(8);
  std::vector<std::uint32_t> indices(36);
  out.vertexCapacityInput = 8;
  out.vertices = vertices.data();
  out.indexCapacityInput = 35;
  out.indices = indices.data();
  CHECK(xg::xrGetSpaceTriangleMeshMETA(mesh, &get, &out) == XR_ERROR_SIZE_INSUFFICIENT);
  out.indexCapacityInput = 36;
  REQUIRE(xg::xrGetSpaceTriangleMeshMETA(mesh, &get, &out) == XR_SUCCESS);
  // The mock's 2 x 2 m play area, 2.5 m high, from the floor up.
  float top = 0;
  for (const auto& v : vertices) {
    CHECK(std::abs(v.x) == doctest::Approx(1));
    CHECK(std::abs(v.z) == doctest::Approx(1));
    top = std::max(top, v.y);
  }
  CHECK(top == doctest::Approx(2.5f));
  // Every triangle counterclockwise seen from the room's centre.
  for (std::size_t i = 0; i < indices.size(); i += 3) {
    const auto &a = vertices[indices[i]], &b = vertices[indices[i + 1]], &c = vertices[indices[i + 2]];
    const XrVector3f u{b.x - a.x, b.y - a.y, b.z - a.z}, v{c.x - a.x, c.y - a.y, c.z - a.z};
    const XrVector3f n{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
    CHECK(n.x * -a.x + n.y * (1.25f - a.y) + n.z * -a.z > 0);
  }
  // The room's container holds the mesh beside the six planes; a plane has no mesh.
  XrSpaceContainerFB container{XR_TYPE_SPACE_CONTAINER_FB, nullptr, 0, 0, nullptr};
  XrSpaceFilterComponentMETA by_room{XR_TYPE_SPACE_FILTER_COMPONENT_META, nullptr,
                                     XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB};
  filters[0] = reinterpret_cast<const XrSpaceFilterBaseHeaderMETA*>(&by_room);
  REQUIRE(xg::xrDiscoverSpacesMETA(session, &info, &request) == XR_SUCCESS);
  next_event(instance);
  next_event(instance);
  results.resultCapacityInput = 2;
  REQUIRE(xg::xrRetrieveSpaceDiscoveryResultsMETA(session, request, &results) == XR_SUCCESS);
  REQUIRE(results.resultCountOutput == 1);
  REQUIRE(xg::xrGetSpaceContainerFB(session, found[0].space, &container) == XR_SUCCESS);
  CHECK(container.uuidCountOutput == 7);
  CHECK(xg::xrGetSpaceTriangleMeshMETA(found[0].space, &get, &out) == XR_ERROR_SPACE_COMPONENT_NOT_ENABLED_FB);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  ox::state().room.clear();
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR debug utils accept messengers and labels and log submitted messages") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  struct Callback {
    static XrBool32 XRAPI_CALL call(XrDebugUtilsMessageSeverityFlagsEXT, XrDebugUtilsMessageTypeFlagsEXT,
                                    const XrDebugUtilsMessengerCallbackDataEXT*, void*) { return XR_FALSE; }
  };
  XrDebugUtilsMessengerCreateInfoEXT messenger_info{XR_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, nullptr,
      XR_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | XR_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
      XR_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &Callback::call, nullptr};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO, &messenger_info};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = kCivExtensions;
  create.enabledExtensionCount = 9;  // without XR_EXT_debug_utils its structure is invalid here
  XrInstance instance{};
  CHECK(xg::xrCreateInstance(&create, &instance) == XR_ERROR_VALIDATION_FAILURE);
  create.enabledExtensionCount = 10;
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  XrDebugUtilsMessengerEXT messenger{};
  REQUIRE(xg::xrCreateDebugUtilsMessengerEXT(instance, &messenger_info, &messenger) == XR_SUCCESS);
  CHECK(messenger != XR_NULL_HANDLE);
  messenger_info.userCallback = nullptr;
  XrDebugUtilsMessengerEXT invalid{};
  CHECK(xg::xrCreateDebugUtilsMessengerEXT(instance, &messenger_info, &invalid) == XR_ERROR_VALIDATION_FAILURE);
  XrDebugUtilsMessengerCallbackDataEXT data{XR_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT, nullptr, "id", "fn", "hello"};
  CHECK(xg::xrSubmitDebugUtilsMessageEXT(instance, XR_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
                                         XR_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &data) == XR_SUCCESS);
  CHECK(xg::xrSubmitDebugUtilsMessageEXT(instance, 0, XR_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &data) ==
        XR_ERROR_VALIDATION_FAILURE);
  XrDebugUtilsObjectNameInfoEXT name{XR_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, nullptr, XR_OBJECT_TYPE_INSTANCE,
                                     reinterpret_cast<std::uint64_t>(instance), "instance"};
  CHECK(xg::xrSetDebugUtilsObjectNameEXT(instance, &name) == XR_SUCCESS);
  name.objectType = XR_OBJECT_TYPE_UNKNOWN;
  CHECK(xg::xrSetDebugUtilsObjectNameEXT(instance, &name) == XR_ERROR_VALIDATION_FAILURE);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrDebugUtilsLabelEXT label{XR_TYPE_DEBUG_UTILS_LABEL_EXT, nullptr, "frame"};
  CHECK(xg::xrSessionBeginDebugUtilsLabelRegionEXT(session, &label) == XR_SUCCESS);
  CHECK(xg::xrSessionInsertDebugUtilsLabelEXT(session, &label) == XR_SUCCESS);
  CHECK(xg::xrSessionEndDebugUtilsLabelRegionEXT(session) == XR_SUCCESS);
  CHECK(xg::xrSessionInsertDebugUtilsLabelEXT(session, nullptr) == XR_ERROR_VALIDATION_FAILURE);
  REQUIRE(xg::xrDestroyDebugUtilsMessengerEXT(messenger) == XR_SUCCESS);
  CHECK(xg::xrDestroyDebugUtilsMessengerEXT(messenger) == XR_ERROR_HANDLE_INVALID);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR hand tracking data source is reported as a Quest reports it on a host without it") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  REQUIRE(!venture::xr::host_xr().enabled_extensions.contains("XR_EXT_hand_tracking_data_source"));
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = kCivExtensions;
  create.enabledExtensionCount = 9;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo ri{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_LOCAL,
                                {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace local{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &ri, &local) == XR_SUCCESS);
  const auto source_of = [&](std::vector<XrHandTrackingDataSourceEXT> sources, XrResult expected) {
    XrHandTrackingDataSourceInfoEXT request{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT, nullptr,
                                            std::uint32_t(sources.size()), sources.data()};
    XrHandTrackerCreateInfoEXT hi{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT, &request, XR_HAND_RIGHT_EXT,
                                  XR_HAND_JOINT_SET_DEFAULT_EXT};
    XrHandTrackerEXT tracker{};
    XrHandTrackingDataSourceStateEXT state{XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT};
    REQUIRE(xg::xrCreateHandTrackerEXT(session, &hi, &tracker) == expected);
    if (XR_FAILED(expected)) return state;
    XrHandJointLocationEXT joints[26]{};
    XrHandJointLocationsEXT locations{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, &state, XR_FALSE, 26, joints};
    XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, nullptr, local, 1'000'000};
    REQUIRE(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
    CHECK(state.isActive == locations.isActive);
    CHECK(xg::xrDestroyHandTrackerEXT(tracker) == XR_SUCCESS);
    return state;
  };
  CHECK(source_of({XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT, XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT},
                  XR_SUCCESS).dataSource == XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT);
  CHECK(source_of({XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT}, XR_SUCCESS).dataSource ==
        XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT);
  source_of({}, XR_ERROR_VALIDATION_FAILURE);
  source_of({XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT, XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT},
            XR_ERROR_VALIDATION_FAILURE);
  source_of({XrHandTrackingDataSourceEXT(7)}, XR_ERROR_VALIDATION_FAILURE);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR hand trackers requesting controller data stay active while holding controllers on hosts with the extension") {
  struct DataSourceHost {
    bool enabled = venture::xr::host_xr().enabled_extensions.contains("XR_EXT_hand_tracking_data_source");
    DataSourceHost() { venture::xr::host_xr().enabled_extensions.insert("XR_EXT_hand_tracking_data_source"); }
    ~DataSourceHost() {
      if (!enabled) venture::xr::host_xr().enabled_extensions.erase("XR_EXT_hand_tracking_data_source");
    }
  } host;
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  std::vector<const char*> extensions(kCivExtensions, kCivExtensions + 9);
  extensions.push_back("XR_FB_hand_tracking_aim");
  extensions.push_back("XR_FB_hand_tracking_capsules");
  create.enabledExtensionNames = extensions.data();
  create.enabledExtensionCount = std::uint32_t(extensions.size());
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrActionSetCreateInfo set_info{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strcpy(set_info.actionSetName, "hand_source_test");
  std::strcpy(set_info.localizedActionSetName, "Hand source test");
  XrActionSet set{};
  REQUIRE(xg::xrCreateActionSet(instance, &set_info, &set) == XR_SUCCESS);
  XrPath right_hand{}, trigger_path{}, touch_profile{};
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/right", &right_hand) == XR_SUCCESS);
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/right/input/trigger/value", &trigger_path) == XR_SUCCESS);
  REQUIRE(xg::xrStringToPath(instance, "/interaction_profiles/oculus/touch_controller", &touch_profile) == XR_SUCCESS);
  XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
  ai.actionType = XR_ACTION_TYPE_FLOAT_INPUT;
  ai.countSubactionPaths = 1;
  ai.subactionPaths = &right_hand;
  std::strcpy(ai.actionName, "trigger");
  std::strcpy(ai.localizedActionName, "Trigger");
  XrAction trigger{};
  REQUIRE(xg::xrCreateAction(set, &ai, &trigger) == XR_SUCCESS);
  XrActionSuggestedBinding suggested{trigger, trigger_path};
  XrInteractionProfileSuggestedBinding suggestion{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr,
                                                  touch_profile, 1, &suggested};
  REQUIRE(xg::xrSuggestInteractionProfileBindings(instance, &suggestion) == XR_SUCCESS);
  XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1, &set};
  REQUIRE(xg::xrAttachSessionActionSets(session, &attach) == XR_SUCCESS);
  auto poll = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  poll();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll();
  MockXrScript script{};
  ventureMockXrSetScript(&script);
  XrActiveActionSet active_set{set, XR_NULL_PATH};
  XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO, nullptr, 1, &active_set};
  REQUIRE(xg::xrSyncActions(session, &sync) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo ri{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_LOCAL,
                                {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace local{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &ri, &local) == XR_SUCCESS);
  const auto active_for = [&](std::vector<XrHandTrackingDataSourceEXT> sources) {
    XrHandTrackingDataSourceInfoEXT request{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT, nullptr,
                                            std::uint32_t(sources.size()), sources.data()};
    XrHandTrackerCreateInfoEXT hi{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT,
                                  sources.empty() ? nullptr : &request,
                                  XR_HAND_RIGHT_EXT, XR_HAND_JOINT_SET_DEFAULT_EXT};
    XrHandTrackerEXT tracker{};
    REQUIRE(xg::xrCreateHandTrackerEXT(session, &hi, &tracker) == XR_SUCCESS);
    XrHandJointLocationEXT joints[26]{};
    XrHandTrackingCapsulesStateFB capsules{XR_TYPE_HAND_TRACKING_CAPSULES_STATE_FB};
    XrHandTrackingAimStateFB aim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB, &capsules};
    // Reuse buffers with a pinch and collision geometry left over from a tracked frame.
    joints[0] = {XR_SPACE_LOCATION_POSITION_VALID_BIT, {{0, 0, 0, 1}, {1, 2, 3}}, 0.01f};
    capsules.capsules[0].radius = 0.1f;
    aim.pinchStrengthIndex = 1;
    aim.status = XR_HAND_TRACKING_AIM_VALID_BIT_FB | XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB;
    XrHandJointLocationsEXT locations{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, &aim, XR_FALSE, 26, joints};
    XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, nullptr, local, 1'000'000};
    REQUIRE(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
    if (!locations.isActive) {
      CHECK(joints[0].locationFlags == 0);
      CHECK(joints[0].pose.position.z == 0);
      CHECK(joints[0].pose.orientation.w == 1);
      CHECK(aim.status == 0);
      CHECK(aim.pinchStrengthIndex == 0);
      CHECK(aim.next == &capsules);
      CHECK(capsules.capsules[0].radius == 0);
    }
    const bool tracked = locations.isActive == XR_TRUE;
    if (sources.size() == 2) {
      // The device can remain active while tracking temporarily loses the hand.
      XrForwardingFixture forwarding;
      XrHandTrackingDataSourceStateEXT device{XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT, &aim};
      locations.next = &device;
      REQUIRE(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
      CHECK_FALSE(locations.isActive);
      CHECK(joints[0].locationFlags == 0);
      CHECK(device.isActive);
      CHECK(device.dataSource == XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT);
      CHECK(device.next == &aim);
    }
    CHECK(xg::xrDestroyHandTrackerEXT(tracker) == XR_SUCCESS);
    return tracked;
  };
  // While a Touch controller is active, only trackers that opted into controller-held
  // hand data may query host joints; default/unobstructed trackers stay inactive.
  CHECK(active_for({XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT}));
  CHECK(active_for({XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT, XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT}));
  CHECK_FALSE(active_for({XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT}));
  CHECK_FALSE(active_for({}));
  CHECK(xg::xrDestroySpace(local) == XR_SUCCESS);
  CHECK(xg::xrDestroyActionSet(set) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR layer sizing uses runtime pixels, honors allocation limits and rejects stale time") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_KHR_opengl_es_enable", "XR_META_recommended_layer_resolution",
                           "XR_KHR_composition_layer_color_scale_bias"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 3;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  PFN_xrVoidFunction proc{};
  REQUIRE(xg::xrGetInstanceProcAddr(instance, "xrGetRecommendedLayerResolutionMETA", &proc) == XR_SUCCESS);
  REQUIRE(proc != nullptr);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace space{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &space_info, &space) == XR_SUCCESS);
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
  quad.space = space;
  quad.pose.orientation.w = 1;
  quad.pose.position.z = -2;
  quad.size = {2, 1};
  XrRecommendedLayerResolutionGetInfoMETA info{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_GET_INFO_META,
      nullptr, reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad), 1};
  XrRecommendedLayerResolutionMETA out{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META};
  // OVRPlugin chains XrCompositionLayerImageLayoutFB without enabling its
  // extension; runtimes ignore unenabled next nodes (OpenXR 2.9.7).
  XrCompositionLayerImageLayoutFB layout{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB};
  quad.next = &layout;
  REQUIRE(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_SUCCESS);
  quad.next = nullptr;
  CHECK(out.isValid == XR_TRUE);
  CHECK(out.recommendedImageDimensions.width > 32);
  CHECK(out.recommendedImageDimensions.height > 16);
  CHECK(std::abs(out.recommendedImageDimensions.width - 2 * out.recommendedImageDimensions.height) <= 1);
  const auto allocation = out.recommendedImageDimensions;
  ox::state().enabled.erase("XR_META_recommended_layer_resolution");
  CHECK(xg::xrGetInstanceProcAddr(instance, "xrGetRecommendedLayerResolutionMETA", &proc) == XR_ERROR_FUNCTION_UNSUPPORTED);
  CHECK(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_ERROR_FUNCTION_UNSUPPORTED);
  ox::state().enabled.insert("XR_META_recommended_layer_resolution");
  XrSwapchainCreateInfo image_info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  image_info.format = 0x8058;
  image_info.width = 32; image_info.height = 16;
  image_info.arraySize = image_info.sampleCount = image_info.mipCount = image_info.faceCount = 1;
  image_info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
  XrSwapchain chain{};
  REQUIRE(xg::xrCreateSwapchain(session, &image_info, &chain) == XR_SUCCESS);
  quad.subImage = {chain, {{0, 0}, {32, 16}}, 0};
  REQUIRE(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_SUCCESS);
  CHECK(out.recommendedImageDimensions.width <= 32);
  CHECK(out.recommendedImageDimensions.height <= 16);
  XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                           {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  views[0].subImage.swapchain = chain;
  XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 0, space, 2, views};
  info.layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
  // Any null required swapchain removes all allocation limits, even if another
  // eye already has a smaller allocation (extension's explicit exception).
  // OVRPlugin's projection carries color scale/bias, whose registry
  // structextends is XrCompositionLayerBaseHeader, then the unenabled layout.
  XrCompositionLayerColorScaleBiasKHR color{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR, &layout};
  projection.next = &color;
  REQUIRE(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_SUCCESS);
  projection.next = nullptr;
  CHECK(out.recommendedImageDimensions.width > 32);
  views[1].subImage.swapchain = chain;
  REQUIRE(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_SUCCESS);
  CHECK(out.recommendedImageDimensions.width <= 32);
  CHECK(out.recommendedImageDimensions.height <= 16);
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
  while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  XrFrameState frame{XR_TYPE_FRAME_STATE};
  REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
  CHECK(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_ERROR_TIME_INVALID);
  info.predictedDisplayTime = frame.predictedDisplayTime;
  info.layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
  quad.subImage.swapchain = XR_NULL_HANDLE;
  REQUIRE(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_SUCCESS);
  CHECK(out.recommendedImageDimensions.width == allocation.width);
  // The allocation-sizing exception permits null swapchains, not null spaces.
  // Reject bad handles without overwriting the caller's existing recommendation.
  quad.space = XR_NULL_HANDLE;
  CHECK(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_ERROR_HANDLE_INVALID);
  CHECK(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_ERROR_HANDLE_INVALID);
  CHECK(xg::xrGetRecommendedLayerResolutionMETA(XR_NULL_HANDLE, &info, &out) == XR_ERROR_HANDLE_INVALID);
  CHECK(out.recommendedImageDimensions.width == allocation.width);
  quad.space = space;
  REQUIRE(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  quad.subImage.swapchain = chain;
  CHECK(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_ERROR_HANDLE_INVALID);
  CHECK(out.recommendedImageDimensions.width == allocation.width);
  quad.subImage.swapchain = XR_NULL_HANDLE;
  quad.size.height = 0;
  CHECK(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_ERROR_VALIDATION_FAILURE);

  // GOLF+ sizes a projection on the render thread while the main thread
  // waits ahead and replaces the app space.
  views[0].subImage.swapchain = views[1].subImage.swapchain = XR_NULL_HANDLE;
  info.layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
  REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
  XrFrameState next{XR_TYPE_FRAME_STATE};
  REQUIRE(xg::xrWaitFrame(session, nullptr, &next) == XR_SUCCESS);
  REQUIRE(next.predictedDisplayTime > frame.predictedDisplayTime);
  CHECK(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_SUCCESS);
  REQUIRE(xg::xrDestroySpace(space) == XR_SUCCESS);
  CHECK(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_SUCCESS);
  // An empty submission releases the retired space and advances the frame.
  XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, frame.predictedDisplayTime, XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
  REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  CHECK(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_ERROR_TIME_INVALID);
  info.predictedDisplayTime = next.predictedDisplayTime;
  CHECK(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_ERROR_HANDLE_INVALID);
  REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
  end.displayTime = next.predictedDisplayTime;
  REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  REQUIRE(xg::xrDestroySession(session) == XR_SUCCESS);
  REQUIRE(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

// A mock runtime setting (VENTURE_MOCK_*) that is on for a scope.
struct MockSetting {
  explicit MockSetting(const char* name) : name(name) { set("1"); }
  ~MockSetting() { set(""); }
  void set(const char* value) const {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1); else unsetenv(name);
#endif
    venture::environment::refresh();
    ventureMockXrRefreshEnvironment();
  }
  const char* name;
};

TEST_CASE("XR legacy OVRPlugin reference spaces preserve floor tracking") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extension = "XR_KHR_opengl_es_enable";
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 27);
  create.enabledExtensionNames = &extension;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  CHECK_FALSE(ox::enabled("XR_EXT_local_floor"));
  CHECK_FALSE(ox::enabled("XR_OCULUS_common_reference_spaces"));
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &sessionInfo, &session) == XR_SUCCESS);
  MockXrScript input;
  ventureMockXrSetScript(&input);
  XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_VIEW, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace view{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &info, &view) == XR_SUCCESS);
  const XrTime time = 1;
  // Job Simulator's OVRPlugin 1.88 creates these with next=null even when
  // XR_OCULUS_common_reference_spaces was not advertised/enabled.
  for (const auto [legacy, native] : {
           std::pair{1000043000, XR_REFERENCE_SPACE_TYPE_STAGE},
           std::pair{1000043001, XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR}}) {
    info.referenceSpaceType = static_cast<XrReferenceSpaceType>(legacy);
    XrSpace space{};
    const auto result = xg::xrCreateReferenceSpace(session, &info, &space);
    CHECK(result == XR_SUCCESS);
    if (XR_FAILED(result)) continue;
    CHECK(ox::valid_handle(space, "XrSpace"));
    CHECK(int(info.referenceSpaceType) == legacy);
    CHECK(info.next == nullptr);
    XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
    REQUIRE(xg::xrLocateSpace(view, space, time, &head) == XR_SUCCESS);
    CHECK(head.locationFlags == 15);
    CHECK(head.pose.position.y == doctest::Approx(1.6f));
    REQUIRE(xg::xrDestroySpace(space) == XR_SUCCESS);

    // A translated space must retain the caller's position and orientation.
    info.poseInReferenceSpace = {{0, .38268343f, 0, .92387953f}, {.3f, .4f, -.5f}};
    REQUIRE(xg::xrCreateReferenceSpace(session, &info, &space) == XR_SUCCESS);
    auto nativeInfo = info;
    nativeInfo.referenceSpaceType = native;
    XrSpace reference{};
    // The host enables local-floor independently of the guest's 1.0 instance.
    REQUIRE(::xrCreateReferenceSpace(session, &nativeInfo, &reference) == XR_SUCCESS);
    XrSpaceLocation relative{XR_TYPE_SPACE_LOCATION};
    REQUIRE(::xrLocateSpace(space, reference, time, &relative) == XR_SUCCESS);
    CHECK(relative.locationFlags == 15);
    CHECK(relative.pose.position.x == doctest::Approx(0).epsilon(.00001));
    CHECK(relative.pose.position.y == doctest::Approx(0).epsilon(.00001));
    CHECK(relative.pose.position.z == doctest::Approx(0).epsilon(.00001));
    CHECK(relative.pose.orientation.w == doctest::Approx(1));
    CHECK(info.poseInReferenceSpace.position.y == .4f);
    CHECK(info.poseInReferenceSpace.orientation.y == .38268343f);
    REQUIRE(::xrDestroySpace(reference) == XR_SUCCESS);
    REQUIRE(xg::xrDestroySpace(space) == XR_SUCCESS);
    info.poseInReferenceSpace = {{0, 0, 0, 1}, {0, 0, 0}};
  }
  info.referenceSpaceType = static_cast<XrReferenceSpaceType>(1000043002);
  XrSpace unsupported{};
  CHECK(xg::xrCreateReferenceSpace(session, &info, &unsupported) == XR_ERROR_REFERENCE_SPACE_UNSUPPORTED);
  CHECK(unsupported == XR_NULL_HANDLE);
  // A host without XR_EXT_local_floor (Virtual Desktop) gets that extension's
  // floor: LOCAL lowered to the STAGE floor, where the host's own would be.
  info.referenceSpaceType = static_cast<XrReferenceSpaceType>(1000043001);
  auto floor_extension = venture::xr::host_xr().enabled_extensions.extract("XR_EXT_local_floor");
  XrSpace emulated{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &info, &emulated) == XR_SUCCESS);
  venture::xr::host_xr().enabled_extensions.insert(std::move(floor_extension));
  XrReferenceSpaceCreateInfo floor_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
                                        XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace floor{};
  REQUIRE(::xrCreateReferenceSpace(session, &floor_info, &floor) == XR_SUCCESS);
  XrSpaceLocation offset{XR_TYPE_SPACE_LOCATION};
  REQUIRE(::xrLocateSpace(emulated, floor, time, &offset) == XR_SUCCESS);
  CHECK(offset.pose.position.x == doctest::Approx(0).epsilon(.00001));
  CHECK(offset.pose.position.y == doctest::Approx(0).epsilon(.00001));
  CHECK(offset.pose.position.z == doctest::Approx(0).epsilon(.00001));
  CHECK(offset.pose.orientation.w == doctest::Approx(1));
  {
    // The extension was negotiated, but this session refuses the floor.
    MockSetting refused("VENTURE_MOCK_REFUSE_LOCAL_FLOOR");
    for (auto type : {XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR, static_cast<XrReferenceSpaceType>(1000043001)}) {
      info.referenceSpaceType = type;
      info.poseInReferenceSpace = {{0, .38268343f, 0, .92387953f}, {.3f, .4f, -.5f}};
      XrSpace adjusted{};
      REQUIRE(xg::xrCreateReferenceSpace(session, &info, &adjusted) == XR_SUCCESS);
      CHECK(info.referenceSpaceType == type);
      REQUIRE(::xrLocateSpace(adjusted, floor, time, &offset) == XR_SUCCESS);
      CHECK(offset.pose.position.x == doctest::Approx(.3f));
      CHECK(offset.pose.position.y == doctest::Approx(.4f));
      CHECK(offset.pose.position.z == doctest::Approx(-.5f));
      CHECK(offset.pose.orientation.y == doctest::Approx(.38268343f));
      REQUIRE(xg::xrDestroySpace(adjusted) == XR_SUCCESS);
    }
    refused.set("runtime");
    info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR;
    CHECK(xg::xrCreateReferenceSpace(session, &info, &unsupported) == XR_ERROR_RUNTIME_FAILURE);
  }
  REQUIRE(::xrDestroySpace(floor) == XR_SUCCESS);
  REQUIRE(xg::xrDestroySpace(emulated) == XR_SUCCESS);
  REQUIRE(xg::xrDestroySpace(view) == XR_SUCCESS);
  REQUIRE(xg::xrDestroySession(session) == XR_SUCCESS);
  REQUIRE(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR guest capabilities advertise implemented sampler states") {
  auto& host = venture::xr::host_xr();
  struct Restore {
    venture::xr::HostXr& host;
    decltype(host.available_extensions) available = host.available_extensions;
    decltype(host.enabled_extensions) enabled = host.enabled_extensions;
    ~Restore() {
      host.available_extensions = std::move(available);
      host.enabled_extensions = std::move(enabled);
    }
  } restore{host};
  for (const char* name : {"XR_FB_swapchain_update_state_vulkan", "XR_FB_swapchain_update_state_opengl_es"}) {
    host.available_extensions[name] = 1;
    host.enabled_extensions.insert(name);
  }
  const auto capabilities = venture::hle::openxr::capabilities();
  CHECK(capabilities.contains("XR_FB_swapchain_update_state_vulkan"));
  CHECK(capabilities.contains("XR_FB_swapchain_update_state_opengl_es"));
  CHECK(capabilities.contains("XR_FB_swapchain_update_state"));
}

TEST_CASE("XR_FB_passthrough is offered with passthrough reported unsupported") {
  // Prey VR requires both extensions at instance creation; performance levels
  // are hints, accepted whether or not the host has the extension.
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_KHR_opengl_es_enable", "XR_FB_passthrough", "XR_EXT_performance_settings"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 3;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
  XrSystemId system{};
  REQUIRE(xg::xrGetSystem(instance, &systemInfo, &system) == XR_SUCCESS);
  XrSystemPassthroughProperties2FB properties2{XR_TYPE_SYSTEM_PASSTHROUGH_PROPERTIES2_FB};
  properties2.capabilities = XR_PASSTHROUGH_CAPABILITY_BIT_FB;
  XrSystemPassthroughPropertiesFB passthrough{XR_TYPE_SYSTEM_PASSTHROUGH_PROPERTIES_FB, &properties2, XR_TRUE};
  XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES, &passthrough};
  REQUIRE(xg::xrGetSystemProperties(instance, system, &properties) == XR_SUCCESS);
  CHECK(passthrough.supportsPassthrough == XR_FALSE);
  CHECK(properties2.capabilities == 0);
  CHECK(passthrough.next == &properties2);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, system};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &sessionInfo, &session) == XR_SUCCESS);
  PFN_xrVoidFunction proc{};
  REQUIRE(xg::xrGetInstanceProcAddr(instance, "xrCreatePassthroughFB", &proc) == XR_SUCCESS);
  CHECK(proc != nullptr);
  XrPassthroughCreateInfoFB passthroughInfo{XR_TYPE_PASSTHROUGH_CREATE_INFO_FB};
  XrPassthroughFB handle{reinterpret_cast<XrPassthroughFB>(1)};
  CHECK(xg::xrCreatePassthroughFB(session, &passthroughInfo, &handle) == XR_ERROR_FEATURE_UNSUPPORTED);
  CHECK(handle == XR_NULL_HANDLE);
  CHECK(xg::xrPassthroughStartFB(handle) == XR_ERROR_HANDLE_INVALID);
  CHECK(xg::xrPerfSettingsSetPerformanceLevelEXT(session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT,
                                                 XR_PERF_SETTINGS_LEVEL_BOOST_EXT) == XR_SUCCESS);
  CHECK(xg::xrPerfSettingsSetPerformanceLevelEXT(session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT,
                                                 XrPerfSettingsLevelEXT(7)) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR foveation hints preserve full-rate GLES stereo submission") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_FB_swapchain_update_state", "XR_FB_foveation",
                           "XR_KHR_opengl_es_enable", "XR_FB_foveation_configuration"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 4;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  PFN_xrVoidFunction proc{};
  REQUIRE(xg::xrGetInstanceProcAddr(instance, "xrCreateFoveationProfileFB", &proc) == XR_SUCCESS);
  CHECK(proc != nullptr);
  REQUIRE(xg::xrGetInstanceProcAddr(instance, "xrUpdateSwapchainFB", &proc) == XR_SUCCESS);
  CHECK(proc != nullptr);
  std::uint32_t count{};
  REQUIRE(xg::xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr) == XR_SUCCESS);
  std::vector<XrExtensionProperties> advertised(count, {XR_TYPE_EXTENSION_PROPERTIES});
  REQUIRE(xg::xrEnumerateInstanceExtensionProperties(nullptr, count, &count, advertised.data()) == XR_SUCCESS);
  std::set<std::string> names;
  for (const auto& extension : advertised) names.insert(extension.extensionName);
  CHECK(names.contains("XR_FB_foveation"));
  CHECK(names.contains("XR_FB_foveation_configuration"));
  CHECK(names.contains("XR_FB_swapchain_update_state"));
  CHECK(names.contains("XR_FB_foveation_vulkan") == ox::full_rate_composition());
  CHECK(names.contains("XR_FB_space_warp") == ox::full_rate_composition());
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &sessionInfo, &session) == XR_SUCCESS);

  XrFoveationLevelProfileCreateInfoFB level{XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB};
  level.level = XR_FOVEATION_LEVEL_HIGH_FB;
  level.dynamic = XR_FOVEATION_DYNAMIC_LEVEL_ENABLED_FB;
  level.verticalOffset = 12;
  XrFoveationProfileCreateInfoFB profileInfo{XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB, &level};
  XrFoveationProfileFB profile{};
  level.next = &level;
  CHECK(xg::xrCreateFoveationProfileFB(session, &profileInfo, &profile) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(profile == XR_NULL_HANDLE);
  level.next = nullptr;
  level.verticalOffset = std::numeric_limits<float>::quiet_NaN();
  CHECK(xg::xrCreateFoveationProfileFB(session, &profileInfo, &profile) == XR_ERROR_VALIDATION_FAILURE);
  level.verticalOffset = 12;
  for (int value = XR_FOVEATION_LEVEL_NONE_FB; value <= XR_FOVEATION_LEVEL_HIGH_FB; ++value) {
    level.level = static_cast<XrFoveationLevelFB>(value);
    REQUIRE(xg::xrCreateFoveationProfileFB(session, &profileInfo, &profile) == XR_SUCCESS);
    CHECK(ox::state().foveation.at(profile)->level == level.level);
    CHECK(ox::state().foveation.at(profile)->dynamic == level.dynamic);
    CHECK(ox::state().foveation.at(profile)->vertical == level.verticalOffset);
    if (level.level != XR_FOVEATION_LEVEL_HIGH_FB)
      REQUIRE(xg::xrDestroyFoveationProfileFB(profile) == XR_SUCCESS);
  }
  CHECK(level.level == XR_FOVEATION_LEVEL_HIGH_FB);
  CHECK(level.dynamic == XR_FOVEATION_DYNAMIC_LEVEL_ENABLED_FB);
  CHECK(level.verticalOffset == 12);
  CHECK(level.next == nullptr);

  XrSwapchainCreateInfoFoveationFB foveation{XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB};
  XrSwapchainCreateInfo imageInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO, &foveation};
  imageInfo.format = 0x8058;
  imageInfo.width = imageInfo.height = 32;
  imageInfo.arraySize = 2;
  imageInfo.sampleCount = imageInfo.mipCount = imageInfo.faceCount = 1;
  imageInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
  XrSwapchain chain{};
  foveation.flags = XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB;
  // Negotiating the Vulkan resource contract does not make it usable with
  // a GLES graphics binding. Cover the defensive guard independently here.
  ox::state().enabled.insert("XR_FB_foveation_vulkan");
  CHECK(xg::xrCreateSwapchain(session, &imageInfo, &chain) == XR_ERROR_FEATURE_UNSUPPORTED);
  ox::state().enabled.erase("XR_FB_foveation_vulkan");
  CHECK(chain == XR_NULL_HANDLE);
  foveation.flags = 4;
  CHECK(xg::xrCreateSwapchain(session, &imageInfo, &chain) == XR_ERROR_VALIDATION_FAILURE);
  foveation.flags = XR_SWAPCHAIN_CREATE_FOVEATION_SCALED_BIN_BIT_FB;
  REQUIRE(xg::xrCreateSwapchain(session, &imageInfo, &chain) == XR_SUCCESS);
  REQUIRE(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  // OVRPlugin also sets the density-map bit without negotiating Vulkan
  // foveation. Preserve full-rate color images and successful stereo frames.
  foveation.flags = XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB;
  REQUIRE(xg::xrCreateSwapchain(session, &imageInfo, &chain) == XR_SUCCESS);
  CHECK(foveation.next == nullptr);
  CHECK(foveation.flags == XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB);
  XrSwapchainStateFoveationFB selected{XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB, nullptr, 0, profile};
  REQUIRE(xg::xrUpdateSwapchainFB(chain, reinterpret_cast<XrSwapchainStateBaseHeaderFB*>(&selected)) == XR_SUCCESS);
  selected.profile = XR_NULL_HANDLE;
  REQUIRE(xg::xrGetSwapchainStateFB(chain, reinterpret_cast<XrSwapchainStateBaseHeaderFB*>(&selected)) == XR_SUCCESS);
  CHECK(selected.profile == profile);
  REQUIRE(xg::xrDestroyFoveationProfileFB(profile) == XR_SUCCESS);

  XrReferenceSpaceCreateInfo spaceInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace local{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &spaceInfo, &local) == XR_SUCCESS);
  auto poll = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  poll();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll();
  XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                           {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  for (std::uint32_t eye = 0; eye < 2; ++eye) {
    views[eye].pose.orientation.w = 1;
    views[eye].fov = {-0.5f, 0.5f, 0.5f, -0.5f};
    views[eye].subImage = {chain, {{0, 0}, {32, 32}}, eye};
  }
  XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 0, local, 2, views};
  const auto* layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
  const auto previous = ventureMockXrStats().ends;
  for (int frame = 0; frame < 2; ++frame) {
    XrFrameState timing{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    std::uint32_t index{};
    REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    REQUIRE(xg::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
    REQUIRE(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 1, &layer};
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    const auto pixel = interop.read_pixel();
    CHECK(pixel[0] == 64);
    CHECK((pixel[1] == 127 || pixel[1] == 128));
    CHECK(pixel[2] == 191);
    CHECK(pixel[3] == 255);
  }
  CHECK(ventureMockXrStats().ends == previous + 2);
  REQUIRE(xg::xrRequestExitSession(session) == XR_SUCCESS);
  poll();
  CHECK(xg::xrEndSession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(local) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR GLES subimage rects reach the host in the bridged image's row order") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_KHR_opengl_es_enable", "XR_KHR_composition_layer_cylinder",
                           "XR_FB_composition_layer_image_layout", "XR_FB_composition_layer_settings"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 4;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace space{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &space_info, &space) == XR_SUCCESS);
  auto make_chain = [&](std::uint32_t width, std::uint32_t height, std::uint32_t layers) {
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.format = 0x8058;  // GL_RGBA8
    info.width = width;
    info.height = height;
    info.arraySize = layers;
    info.sampleCount = info.mipCount = info.faceCount = 1;
    info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    XrSwapchain chain{};
    REQUIRE(xg::xrCreateSwapchain(session, &info, &chain) == XR_SUCCESS);
    return chain;
  };
  const auto eyes = make_chain(32, 24, 2);
  const auto overlay = make_chain(16, 8, 1);
  auto poll = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  poll();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll();
  // OVRPlugin dynamic resolution renders part of a GLES image. Its rects are
  // in XR_KHR_opengl_es_enable coordinates, with the origin at the lower left.
  XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                           {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  for (auto& view : views) {
    view.pose.orientation.w = 1;
    view.fov = {-0.5f, 0.5f, 0.5f, -0.5f};
  }
  views[0].subImage = {eyes, {{0, 0}, {32, 16}}, 0};
  views[1].subImage = {eyes, {{4, 1}, {24, 20}}, 1};
  XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 0, space, 2, views};
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD, nullptr, 0, space, XR_EYE_VISIBILITY_BOTH,
      {overlay, {{0, 0}, {16, 8}}, 0}, {{0, 0, 0, 1}, {0, 0, -2}}, {2, 1}};
  XrCompositionLayerCylinderKHR cylinder{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR, nullptr, 0, space,
      XR_EYE_VISIBILITY_BOTH, {overlay, {{2, 1}, {12, 3}}, 0}, {{0, 0, 0, 1}, {0, 0, 0}}, 2, 1, 4};
  const XrCompositionLayerBaseHeader* layers[]{
      reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection),
      reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad),
      reinterpret_cast<const XrCompositionLayerBaseHeader*>(&cylinder)};
  for (int frame = 0; frame < 2; ++frame) {
    XrFrameState timing{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    for (auto chain : {eyes, overlay}) {
      std::uint32_t index{};
      REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
      XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
      REQUIRE(xg::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
      REQUIRE(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
    }
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 3, layers};
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    // The bridge copies GLES rows bottom-up into the host image, so the host
    // samples y' = height - y - h; x, extent and the array index are unchanged.
    XrSwapchainSubImage host[5]{};
    REQUIRE(ventureMockXrLastSubImages(host, 5) == 4);
    CHECK(host[0].swapchain == venture::hle::openxr::state().swapchains.at(eyes).host_handle);
    CHECK(host[0].imageArrayIndex == 0);
    CHECK(host[0].imageRect.offset.x == 0);
    CHECK(host[0].imageRect.offset.y == 8);
    CHECK(host[0].imageRect.extent.width == 32);
    CHECK(host[0].imageRect.extent.height == 16);
    CHECK(host[1].imageArrayIndex == 1);
    CHECK(host[1].imageRect.offset.x == 4);
    CHECK(host[1].imageRect.offset.y == 3);
    CHECK(host[1].imageRect.extent.height == 20);
    CHECK(host[2].swapchain == venture::hle::openxr::state().swapchains.at(overlay).host_handle);
    CHECK(host[2].imageRect.offset.y == 0);
    CHECK(host[2].imageRect.extent.height == 8);
    CHECK(host[3].imageRect.offset.x == 2);
    CHECK(host[3].imageRect.offset.y == 4);
    CHECK(host[3].imageRect.extent.height == 3);
    // Only host copies change; the application's layers keep GLES coordinates.
    CHECK(projection.views == views);
    CHECK(views[0].subImage.imageRect.offset.y == 0);
    CHECK(views[1].subImage.imageRect.offset.y == 1);
    CHECK(cylinder.subImage.imageRect.offset.y == 1);
  }
  // XR_FB_composition_layer_image_layout: Venture reverses the flipped layer's
  // rows once more in the host copy, so its rect keeps the application's y.
  XrCompositionLayerImageLayoutFB flip{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB, nullptr,
                                       XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB};
  // XR_FB_composition_layer_settings filter requests are accepted and left out of host copies.
  XrCompositionLayerSettingsFB settings{XR_TYPE_COMPOSITION_LAYER_SETTINGS_FB, nullptr,
                                        XR_COMPOSITION_LAYER_SETTINGS_QUALITY_SUPER_SAMPLING_BIT_FB};
  flip.next = &settings;
  cylinder.next = &flip;
  for (int frame = 0; frame < 2; ++frame) {
    XrFrameState timing{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    for (auto chain : {eyes, overlay}) {
      std::uint32_t index{};
      REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
      XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
      REQUIRE(xg::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
      REQUIRE(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
    }
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 3, layers};
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    XrSwapchainSubImage host[5]{};
    REQUIRE(ventureMockXrLastSubImages(host, 5) == 4);
    CHECK(host[0].imageRect.offset.y == 8);
    CHECK(host[3].imageRect.offset.y == 1);
    CHECK(venture::hle::openxr::state().swapchains.at(overlay).host_flip);
    CHECK_FALSE(venture::hle::openxr::state().swapchains.at(eyes).host_flip);
  }
  // Unreal can round a crop a pixel or two past the right and bottom edges;
  // the host copy is clipped instead of the host rejecting the frame.
  views[1].subImage.imageRect = {{4, 1}, {30, 25}};
  {
    XrFrameState timing{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    for (auto chain : {eyes, overlay}) {
      std::uint32_t index{};
      REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
      XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
      REQUIRE(xg::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
      REQUIRE(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
    }
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 3, layers};
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    XrSwapchainSubImage host[5]{};
    REQUIRE(ventureMockXrLastSubImages(host, 5) == 4);
    CHECK(host[1].imageRect.offset.x == 4);
    CHECK(host[1].imageRect.offset.y == 0);
    CHECK(host[1].imageRect.extent.width == 28);
    CHECK(host[1].imageRect.extent.height == 23);
    CHECK(views[1].subImage.imageRect.extent.width == 30);
  }
  // Unity's OVRPlugin with a swapchain narrower than its eye starts the right
  // eye's rect left of the image (Hell Horde: x=-32): clipped on that side too.
  views[1].subImage.imageRect = {{-3, 0}, {20, 24}};
  {
    XrFrameState timing{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    for (auto chain : {eyes, overlay}) {
      std::uint32_t index{};
      REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
      XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
      REQUIRE(xg::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
      REQUIRE(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
    }
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 3, layers};
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    XrSwapchainSubImage host[5]{};
    REQUIRE(ventureMockXrLastSubImages(host, 5) == 4);
    CHECK(host[1].imageRect.offset.x == 0);
    CHECK(host[1].imageRect.offset.y == 0);
    CHECK(host[1].imageRect.extent.width == 17);
    CHECK(host[1].imageRect.extent.height == 24);
  }
  REQUIRE(xg::xrRequestExitSession(session) == XR_SUCCESS);
  poll();
  CHECK(xg::xrEndSession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(space) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(overlay) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(eyes) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR GLES swapchains upload staged layers and fail creation, not release, out of memory") {
  // A Beat Saber report (Linux NVIDIA, PSVR2) resized its eye chain to
  // 4998x5094x2; the bridge's per-release allocation failed with
  // GL_OUT_OF_MEMORY, xrReleaseSwapchainImage returned RUNTIME_FAILURE and
  // Unity crashed. A GLES chain now allocates everything at creation, and its
  // provider staging is the slot storage (no private image per slot).
  venture::test::XrImageFixture interop;
  interop.staging = true;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace space{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &space_info, &space) == XR_SUCCESS);
  XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  info.format = 0x8058;  // GL_RGBA8
  info.width = 8;
  info.height = 4;
  info.arraySize = 2;
  info.sampleCount = info.mipCount = info.faceCount = 1;
  info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
  auto& chains = venture::hle::openxr::state().swapchains;
  const auto existing = chains.size();
  // Out of memory while staging: creation fails, and nothing stays behind.
  interop.staging_result = XR_ERROR_OUT_OF_MEMORY;
  XrSwapchain failed{};
  CHECK(xg::xrCreateSwapchain(session, &info, &failed) == XR_ERROR_OUT_OF_MEMORY);
  CHECK(failed == XR_NULL_HANDLE);
  CHECK(chains.size() == existing);
  CHECK(interop.ring_textures() == 0);
  CHECK(interop.staged_images.empty());
  interop.staging_result = XR_SUCCESS;
  XrSwapchain eyes{};
  REQUIRE(xg::xrCreateSwapchain(session, &info, &eyes) == XR_SUCCESS);
  {
    auto& record = chains.at(eyes);
    CHECK(record.backing->private_bytes() == 0);
    CHECK(record.backing->staged().size() == record.textures.size());
    CHECK(interop.staged_images.size() == record.textures.size());
  }
  auto poll = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  poll();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll();
  XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                           {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  for (std::uint32_t eye = 0; eye < 2; ++eye) {
    views[eye].pose.orientation.w = 1;
    views[eye].fov = {-0.5f, 0.5f, 0.5f, -0.5f};
    views[eye].subImage = {eyes, {{0, 0}, {8, 4}}, eye};
  }
  XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 0, space, 2, views};
  const auto* layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
  for (std::uint32_t frame = 0; frame < 4; ++frame) {
    CAPTURE(frame);
    XrFrameState timing{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    std::uint32_t index{};
    REQUIRE(xg::xrAcquireSwapchainImage(eyes, nullptr, &index) == XR_SUCCESS);
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    REQUIRE(xg::xrWaitSwapchainImage(eyes, &wait) == XR_SUCCESS);
    // GLES rows: row 0 is the bottom. Each eye and frame is distinct.
    const std::uint8_t shade = frame % 2 ? 255 : 0;
    interop.paint(chains.at(eyes).textures[index], [&](std::uint32_t eye, std::uint32_t, std::uint32_t y) {
      return std::array<std::uint8_t, 4>{std::uint8_t(eye == 0 ? 255 : 0), std::uint8_t(y == 0 ? 255 : 0),
                                         std::uint8_t(eye == 1 ? 255 : shade), 255};
    });
    REQUIRE(xg::xrReleaseSwapchainImage(eyes, nullptr) == XR_SUCCESS);
    CHECK(interop.stages == frame + 1);
    CHECK(interop.copies == 0);
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 1, &layer};
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    // The host image is top-down: the GLES bottom row is its last row.
    const auto& record = chains.at(eyes);
    const auto host = record.host_images.at(record.host_index).image;
    for (std::uint32_t eye = 0; eye < 2; ++eye)
      for (std::int32_t y = 0; y < 4; ++y) {
        CAPTURE(eye);
        CAPTURE(y);
        const auto pixel = interop.read_pixel(5, y, eye, host);
        CHECK(pixel[0] == (eye == 0 ? 255 : 0));
        CHECK(pixel[1] == (y == 3 ? 255 : 0));
        CHECK(pixel[2] == (eye == 1 ? 255 : shade));
        CHECK(pixel[3] == 255);
      }
    XrSwapchainSubImage sub[2]{};
    REQUIRE(ventureMockXrLastSubImages(sub, 2) == 2);
    CHECK(sub[1].imageArrayIndex == 1);
    CHECK(sub[1].imageRect.offset.y == 0);
    CHECK(sub[1].imageRect.extent.height == 4);
  }
  // A provider without staging keeps private slot images and the bridge copy.
  interop.staging = false;
  XrSwapchain plain{};
  REQUIRE(xg::xrCreateSwapchain(session, &info, &plain) == XR_SUCCESS);
  CHECK(chains.at(plain).backing->private_bytes() > 0);
  CHECK(interop.staged_images.size() == chains.at(eyes).textures.size());
  {
    std::uint32_t index{};
    REQUIRE(xg::xrAcquireSwapchainImage(plain, nullptr, &index) == XR_SUCCESS);
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    REQUIRE(xg::xrWaitSwapchainImage(plain, &wait) == XR_SUCCESS);
    REQUIRE(xg::xrReleaseSwapchainImage(plain, nullptr) == XR_SUCCESS);
    CHECK(interop.copies == 1);
  }
  REQUIRE(xg::xrRequestExitSession(session) == XR_SUCCESS);
  poll();
  CHECK(xg::xrEndSession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(space) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(plain) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(eyes) == XR_SUCCESS);
  CHECK(interop.staged_images.empty());
  CHECK(interop.ring_textures() == 0);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR layer arrangements are described once, when they change, with chained structures the guest did not enable") {
  // A black menu in a report shows what the game submitted at that menu.
  const auto eyes = reinterpret_cast<XrSwapchain>(std::uintptr_t(0x10));
  const auto panel = reinterpret_cast<XrSwapchain>(std::uintptr_t(0x20));
  const auto space = reinterpret_cast<XrSpace>(std::uintptr_t(77));
  const venture::hle::openxr::LayerLayoutQueries queries{
      [&](XrSwapchain chain) -> std::optional<XrExtent2Di> {
        if (chain == eyes) return XrExtent2Di{100, 90};
        if (chain == panel) return XrExtent2Di{64, 32};
        return std::nullopt;
      },
      [](const char*) { return false; }};
  std::array<XrCompositionLayerProjectionView, 2> views{};
  for (std::uint32_t i = 0; i < 2; ++i)
    views[i] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW, nullptr, {}, {-0.9075712f, 0.7853982f, 0.8377580f, -0.8726646f},
                {eyes, {{0, 0}, {100, 90}}, i}};
  XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 0, space, 2, views.data()};
  XrCompositionLayerColorScaleBiasKHR fade{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR};
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD, &fade, XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT,
                              space, XR_EYE_VISIBILITY_BOTH, {panel, {{0, 0}, {64, 32}}, 0},
                              {{0, 0.7071068f, 0, 0.7071068f}, {0, 1, -2}}, {2, 1}};
  std::array<const XrCompositionLayerBaseHeader*, 2> both{
      reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection),
      reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad)};
  XrFrameEndInfo menu{XR_TYPE_FRAME_END_INFO, nullptr, 1, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 2, both.data()};
  XrFrameEndInfo game = menu;
  game.layerCount = 1;
  venture::hle::openxr::LayerLayouts layouts;
  const auto first = layouts.change(game, queries);
  REQUIRE(first);
  CHECK(*first == "layers arrangement #1: 1 layer, blend mode 1; [0] projection flags=0x0 space=77 "
                  "view 0 chain 100x90 slice 0 rect 100x90 fov -52.0/45.0/48.0/-50.0 "
                  "view 1 chain 100x90 slice 1 rect 100x90 fov -52.0/45.0/48.0/-50.0");
  CHECK_FALSE(layouts.change(game, queries));
  // Dynamic resolution is not a change.
  views[0].subImage.imageRect.extent.width = views[1].subImage.imageRect.extent.width = 80;
  CHECK_FALSE(layouts.change(game, queries));
  const auto opened = layouts.change(menu, queries);
  REQUIRE(opened);
  CHECK(opened->starts_with("layers arrangement #2: 2 layers, blend mode 1; [0] projection flags=0x0 space=77 view 0 chain 100x90 slice 0 rect 80x90"));
  CHECK(opened->ends_with("; [1] quad flags=0x2 space=77 eye both chain 64x32 slice 0 rect 64x32 2.00x1.00 m at (0.00,1.00,-2.00)"
                          " rot (0.00,0.71,0.00,0.71)"
                          " +XrCompositionLayerColorScaleBiasKHR (not enabled)"));
  // A moving or turning panel is not a change either (the orientation is named
  // because a panel turned edge-on shows as a thin strip); a return to the game
  // is named by number.
  quad.pose.position.z = -3;
  quad.pose.orientation = {0, 0, 0, 1};
  CHECK_FALSE(layouts.change(menu, queries));
  CHECK(layouts.change(game, queries) == "layers back to arrangement #1");
  CHECK(layouts.change(menu, queries) == "layers back to arrangement #2");
  CHECK(venture::hle::openxr::layer_type_list(both) == "projection, quad");
  CHECK(venture::hle::openxr::layer_type_list({}) == "none");
  // Chains are read before validation rejects a cycle: the walk stops.
  XrCompositionLayerImageLayoutFB loop{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB};
  loop.next = &loop;
  quad.next = &loop;
  venture::hle::openxr::LayerLayouts cyclic;
  const auto described = cyclic.change(menu, queries);
  REQUIRE(described);
  CHECK(described->ends_with("+XrCompositionLayerImageLayoutFB (not enabled) +..."));
  CHECK_FALSE(cyclic.change(menu, queries));
  quad.next = &fade;
  // Reports stop at the limit.
  for (unsigned i = 0; i < venture::hle::openxr::LayerLayouts::kMaxReports; ++i)
    (void)layouts.change(i % 2 ? menu : game, queries);
  CHECK_FALSE(layouts.change(game, queries));
  CHECK_FALSE(layouts.change(menu, queries));
}

TEST_CASE("XR draws guest cylinders a host cannot compose at their true arc, honoring the FB vertical flip") {
  // SteamVR has no XR_KHR_composition_layer_cylinder. A guest cylinder is
  // drawn into a projection layer: read its pixels back in both eyes. With
  // provider staging, Venture's own copy turns the GLES rows top-down (the
  // fixture's copy_to_image does not reverse rows as the ANGLE bridge does).
  venture::test::XrImageFixture interop;
  interop.staging = true;
  venture::xr::install_xr_images(&interop);
  struct Restore {
    std::set<std::string>& extensions = venture::xr::host_xr().enabled_extensions;
    std::set<std::string>::node_type node = extensions.extract("XR_KHR_composition_layer_cylinder");
    ~Restore() {
      if (node) extensions.insert(std::move(node));
      MockXrScript defaults{};
      ventureMockXrSetScript(&defaults);
      venture::xr::install_xr_images(nullptr);
    }
  } restore;
  MockXrScript script{};
  const float quarter = std::numbers::pi_v<float> / 4;
  script.view_fov = std::array{-quarter, quarter, quarter, -quarter};
  ventureMockXrSetScript(&script);
  const char* extensions[]{"XR_KHR_opengl_es_enable", "XR_KHR_composition_layer_cylinder",
                           "XR_FB_composition_layer_image_layout"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 3;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_VIEW, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace space{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &space_info, &space) == XR_SUCCESS);
  XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  info.format = 0x8058;  // GL_RGBA8
  info.width = info.height = 16;
  info.arraySize = info.sampleCount = info.mipCount = info.faceCount = 1;
  info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
  XrSwapchain panel{};
  REQUIRE(xg::xrCreateSwapchain(session, &info, &panel) == XR_SUCCESS);
  auto& chains = venture::hle::openxr::state().swapchains;
  auto poll = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  poll();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll();
  // A quarter turn of a radius 2 cylinder around the eyes, pi high: as seen,
  // red top left, green top right, blue bottom left, white bottom right.
  XrCompositionLayerCylinderKHR cylinder{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
  cylinder.space = space;
  cylinder.pose.orientation.w = 1;
  cylinder.subImage = {panel, {{0, 0}, {16, 16}}, 0};
  cylinder.radius = 2;
  cylinder.centralAngle = std::numbers::pi_v<float> / 2;
  cylinder.aspectRatio = 1;
  const auto* layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&cylinder);
  using Pixel = std::array<std::uint8_t, 4>;
  const Pixel red{255, 0, 0, 255}, green{0, 255, 0, 255}, blue{0, 0, 255, 255}, white{255, 255, 255, 255},
      clear{0, 0, 0, 0};
  auto submit = [&] {
    XrFrameState timing{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    std::uint32_t index{};
    REQUIRE(xg::xrAcquireSwapchainImage(panel, nullptr, &index) == XR_SUCCESS);
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    REQUIRE(xg::xrWaitSwapchainImage(panel, &wait) == XR_SUCCESS);
    // GLES rows: row 0 is the bottom.
    interop.paint(chains.at(panel).textures[index], [&](std::uint32_t, std::uint32_t x, std::uint32_t y) {
      return y >= 8 ? (x < 8 ? red : green) : (x < 8 ? blue : white);
    });
    REQUIRE(xg::xrReleaseSwapchainImage(panel, nullptr) == XR_SUCCESS);
    const auto cylinders = ventureMockXrStats().cylinder;
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 1, &layer};
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    CHECK(ventureMockXrStats().cylinder == cylinders);
  };
  // The drawn projection layer's texel for an eye at view tangents (x, y).
  auto pixel = [&](std::uint32_t eye, float x, float y) {
    std::array<XrSwapchainSubImage, 2> drawn{};
    REQUIRE(ventureMockXrLastSubImages(drawn.data(), 2) == 2);
    CHECK(drawn[0].swapchain != panel);
    const auto image = reinterpret_cast<VkImage>(ventureMockXrReleasedImage(drawn[eye].swapchain));
    REQUIRE(image);
    const auto size = drawn[eye].imageRect.extent;
    const auto px = std::int32_t((x + 1) / 2 * float(size.width)), py = std::int32_t((1 - y) / 2 * float(size.height));
    return interop.read_pixel(px, py, std::uint32_t(drawn[eye].imageArrayIndex), image);
  };
  submit();
  for (std::uint32_t eye = 0; eye < 2; ++eye) {
    CAPTURE(eye);
    CHECK(pixel(eye, -0.3f, 0.2f) == red);
    CHECK(pixel(eye, 0.3f, 0.2f) == green);
    CHECK(pixel(eye, -0.3f, -0.2f) == blue);
    CHECK(pixel(eye, 0.3f, -0.2f) == white);
    // 1.57 high above the eyes ends at a tangent of 0.78; flat strips would
    // end at the chord, not at the arc.
    CHECK(pixel(eye, 0, 0.9f) == clear);
    CHECK(pixel(eye, 0, 0.7f) != clear);
    CHECK(pixel(eye, 0.9f, 0.7f) != clear);  // near the arc's edge, still on it
  }
  // XR_FB_composition_layer_image_layout: the image is upside down.
  XrCompositionLayerImageLayoutFB flip{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB};
  flip.flags = XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB;
  cylinder.next = &flip;
  submit();
  CHECK(pixel(0, -0.3f, 0.2f) == blue);
  CHECK(pixel(0, 0.3f, -0.2f) == green);
  cylinder.next = nullptr;
  REQUIRE(xg::xrRequestExitSession(session) == XR_SUCCESS);
  poll();
  CHECK(xg::xrEndSession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(space) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(panel) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("XR draws quads under a source-alpha projection with it, so they show through its alpha holes") {
  // Behemoth's menu (#120): two quads under a projection layer whose alpha is
  // 0 where they show (flags 0x7). SteamVR's OpenVR compositor has no layer
  // under its scene, and the menu was black. The host gets one drawn
  // projection layer: the quad where the eye image is transparent, the eye
  // image where it is opaque.
  venture::test::XrImageFixture interop;
  interop.staging = true;
  venture::xr::install_xr_images(&interop);
  struct Restore {
    ~Restore() {
      MockXrScript defaults{};
      ventureMockXrSetScript(&defaults);
      venture::xr::install_xr_images(nullptr);
    }
  } restore;
  MockXrScript script{};
  const float quarter = std::numbers::pi_v<float> / 4;
  script.view_fov = std::array{-quarter, quarter, quarter, -quarter};
  ventureMockXrSetScript(&script);
  const char* extensions[]{"XR_KHR_opengl_es_enable", "XR_KHR_composition_layer_color_scale_bias"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 2;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_VIEW, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace space{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &space_info, &space) == XR_SUCCESS);
  XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  info.format = 0x8058;  // GL_RGBA8
  info.width = info.height = 16;
  info.arraySize = info.sampleCount = info.mipCount = info.faceCount = 1;
  info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
  XrSwapchain panel{};
  REQUIRE(xg::xrCreateSwapchain(session, &info, &panel) == XR_SUCCESS);
  info.arraySize = 2;
  XrSwapchain eyes{};
  REQUIRE(xg::xrCreateSwapchain(session, &info, &eyes) == XR_SUCCESS);
  auto& chains = venture::hle::openxr::state().swapchains;
  auto poll = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  poll();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll();
  using Pixel = std::array<std::uint8_t, 4>;
  const Pixel red{255, 0, 0, 255}, green{0, 255, 0, 255}, clear{0, 0, 0, 0};
  // A 1 m red quad 1 m ahead: view tangents -0.5 to 0.5.
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
  quad.layerFlags = 7;
  quad.space = space;
  quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
  quad.subImage = {panel, {{0, 0}, {16, 16}}, 0};
  quad.pose = {{0, 0, 0, 1}, {0, 0, -1}};
  quad.size = {1, 1};
  // Each eye's image: transparent on the left half, opaque green on the right.
  std::array<XrCompositionLayerProjectionView, 2> views{};
  for (std::uint32_t eye = 0; eye < 2; ++eye)
    views[eye] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW, nullptr, {{0, 0, 0, 1}, {0, 0, 0}},
                  {-quarter, quarter, quarter, -quarter}, {eyes, {{0, 0}, {16, 16}}, eye}};
  XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 7, space, 2, views.data()};
  const auto* quad_layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
  const auto* projection_layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
  auto submit = [&](std::array<const XrCompositionLayerBaseHeader*, 2> layers) {
    XrFrameState timing{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    for (auto chain : {panel, eyes}) {
      std::uint32_t index{};
      REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
      XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
      REQUIRE(xg::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
      interop.paint(chains.at(chain).textures[index], [&](std::uint32_t, std::uint32_t x, std::uint32_t) {
        return chain == panel ? red : x < 8 ? clear : green;
      });
      REQUIRE(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
    }
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 2, layers.data()};
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  };
  auto pixel = [&](std::uint32_t eye, float x, float y) {
    std::array<XrSwapchainSubImage, 2> drawn{};
    REQUIRE(ventureMockXrLastSubImages(drawn.data(), 2) == 2);
    CHECK(drawn[eye].swapchain != chains.at(eyes).host_handle);
    const auto image = reinterpret_cast<VkImage>(ventureMockXrReleasedImage(drawn[eye].swapchain));
    REQUIRE(image);
    const auto size = drawn[eye].imageRect.extent;
    const auto px = std::int32_t((x + 1) / 2 * float(size.width)), py = std::int32_t((1 - y) / 2 * float(size.height));
    return interop.read_pixel(px, py, std::uint32_t(drawn[eye].imageArrayIndex), image);
  };
  submit({quad_layer, projection_layer});
  CHECK(ventureMockXrLastQuads(nullptr, 0) == 0);
  for (std::uint32_t eye = 0; eye < 2; ++eye) {
    CAPTURE(eye);
    CHECK(pixel(eye, -0.25f, 0.2f) == red);    // the quad through the hole
    CHECK(pixel(eye, -0.75f, 0.2f) == clear);  // the hole, past the quad
    CHECK(pixel(eye, 0.25f, 0.2f) == green);   // the eye image over the quad
    CHECK(pixel(eye, 0.75f, -0.2f) == green);
    CHECK(pixel(eye, -0.25f, 0.75f) == clear);  // above the quad
  }
  // The same images again (a paused game): nothing is drawn, and the host
  // shows the image it has.
  std::array<XrSwapchainSubImage, 2> before{};
  REQUIRE(ventureMockXrLastSubImages(before.data(), 2) == 2);
  const auto acquired = ventureMockXrStats().acquired;
  {
    XrFrameState timing{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    std::array layers{quad_layer, projection_layer};
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 2, layers.data()};
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  }
  CHECK(ventureMockXrStats().acquired == acquired);
  std::array<XrSwapchainSubImage, 2> after{};
  REQUIRE(ventureMockXrLastSubImages(after.data(), 2) == 2);
  CHECK(after[0].swapchain == before[0].swapchain);
  CHECK(pixel(0, -0.25f, 0.2f) == red);
  // A moved quad is drawn again.
  quad.pose.position.x = 0.5f;
  submit({quad_layer, projection_layer});
  CHECK(ventureMockXrStats().acquired > acquired);
  CHECK(pixel(0, -0.25f, 0.2f) == clear);  // left of the moved quad, in the hole
  CHECK(pixel(0, 0.25f, 0.2f) == green);
  quad.pose.position.x = 0;
  // The projection's fade applies to the eye image before blending.
  // The panel seen through the transparent half stays red.
  XrCompositionLayerColorScaleBiasKHR fade{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR};
  fade.colorScale = {0, 0, 0, 1};
  projection.next = &fade;
  submit({quad_layer, projection_layer});
  const Pixel black{0, 0, 0, 255};
  CHECK(pixel(0, -0.25f, 0.2f) == red);
  CHECK(pixel(1, 0.25f, 0.2f) == black);
  projection.next = nullptr;
  // A quad over the projection, or under an opaque one, reaches the host as submitted.
  submit({projection_layer, quad_layer});
  CHECK(ventureMockXrLastQuads(nullptr, 0) == 1);
  projection.layerFlags = 0;
  submit({quad_layer, projection_layer});
  CHECK(ventureMockXrLastQuads(nullptr, 0) == 1);
  std::array<XrSwapchainSubImage, 3> forwarded{};
  CHECK(ventureMockXrLastSubImages(forwarded.data(), 3) == 3);
  REQUIRE(xg::xrRequestExitSession(session) == XR_SUCCESS);
  poll();
  CHECK(xg::xrEndSession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(space) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(eyes) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(panel) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("XR gives games upright LOCAL and LOCAL_FLOOR spaces when the host's are upside down") {
  // SteamVR without a room setup returned both turned upside down against
  // STAGE; Batman: Arkham Shadow's camera became NaN and the view stayed black.
  struct UpsideDown {
    UpsideDown() { set("1"); }
    ~UpsideDown() { set(""); }
    static void set(const char* value) {
#ifdef _WIN32
      _putenv_s("VENTURE_MOCK_UPSIDE_DOWN_LOCAL", value);
#else
      if (*value) setenv("VENTURE_MOCK_UPSIDE_DOWN_LOCAL", value, 1); else unsetenv("VENTURE_MOCK_UPSIDE_DOWN_LOCAL");
#endif
      venture::environment::refresh();
      ventureMockXrRefreshEnvironment();
    }
  } upside_down;
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  auto space = [&](XrReferenceSpaceType type, XrPosef pose = {{0, 0, 0, 1}, {0, 0, 0}}) {
    XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, type, pose};
    XrSpace out{};
    REQUIRE(xg::xrCreateReferenceSpace(session, &info, &out) == XR_SUCCESS);
    return out;
  };
  const auto view = space(XR_REFERENCE_SPACE_TYPE_VIEW), local = space(XR_REFERENCE_SPACE_TYPE_LOCAL),
             floor = space(XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR),
             // OVRPlugin's legacy floor-level space maps to LOCAL_FLOOR too.
             legacy_floor = space(XrReferenceSpaceType(1000043001)),
             raised = space(XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0.5f, 0}});
  XrTime now{};
  std::int64_t monotonic{};
  REQUIRE(venture::xr::clock_sample(&now, &monotonic) == XR_SUCCESS);
  auto head_in = [&](XrSpace base) {
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
    REQUIRE(xg::xrLocateSpace(view, base, now, &location) == XR_SUCCESS);
    return location.pose;
  };
  for (const auto base : {local, floor, legacy_floor, raised})
    CHECK(venture::xr::rotate(head_in(base).orientation, {0, 1, 0}).y > 0.99f);
  // LOCAL starts at the head, LOCAL_FLOOR on the floor below it.
  CHECK(std::abs(head_in(local).position.y) < 1e-3f);
  CHECK(std::abs(head_in(floor).position.y - 1.6f) < 1e-3f);
  CHECK(std::abs(head_in(legacy_floor).position.y - 1.6f) < 1e-3f);
  CHECK(std::abs(head_in(raised).position.y + 0.5f) < 1e-3f);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR keeps LOCAL and LOCAL_FLOOR upright when a host with LOCAL on the floor turns them over later") {
  // SteamVR started by the game itself: LOCAL and LOCAL_FLOOR were upright at the
  // STAGE origin when the game made its spaces, and upside down seconds later.
  // BodyCombat's floor-level head then read 1.5 m below the floor, the view turned over.
  MockSetting on_floor("VENTURE_MOCK_LOCAL_ON_FLOOR");
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  auto space = [&](XrReferenceSpaceType type) {
    XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, type, {{0, 0, 0, 1}, {0, 0, 0}}};
    XrSpace out{};
    REQUIRE(xg::xrCreateReferenceSpace(session, &info, &out) == XR_SUCCESS);
    return out;
  };
  // OVRPlugin's order: its legacy floor-level space first, LOCAL after it.
  const auto view = space(XR_REFERENCE_SPACE_TYPE_VIEW), legacy_floor = space(XrReferenceSpaceType(1000043001)),
             local = space(XR_REFERENCE_SPACE_TYPE_LOCAL), floor = space(XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR);
  XrTime now{};
  std::int64_t monotonic{};
  REQUIRE(venture::xr::clock_sample(&now, &monotonic) == XR_SUCCESS);
  auto head_in = [&](XrSpace base) {
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
    REQUIRE(xg::xrLocateSpace(view, base, now, &location) == XR_SUCCESS);
    return location.pose;
  };
  auto check_spaces = [&] {
    for (const auto base : {local, floor, legacy_floor})
      CHECK(venture::xr::rotate(head_in(base).orientation, {0, 1, 0}).y > 0.99f);
    // LOCAL starts at the head, LOCAL_FLOOR on the floor below it.
    CHECK(std::abs(head_in(local).position.y) < 1e-3f);
    CHECK(std::abs(head_in(floor).position.y - 1.6f) < 1e-3f);
    CHECK(std::abs(head_in(legacy_floor).position.y - 1.6f) < 1e-3f);
  };
  check_spaces();
  {
    MockSetting turned_over("VENTURE_MOCK_UPSIDE_DOWN_LOCAL");
    check_spaces();
    // A space made after the host's turned over shares the first ones' origin.
    const auto later = space(XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR);
    CHECK(venture::xr::rotate(head_in(later).orientation, {0, 1, 0}).y > 0.99f);
    CHECK(std::abs(head_in(later).position.y - 1.6f) < 1e-3f);
  }
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR corrects LOCAL on a host with LOCAL on the floor when LOCAL_FLOOR was asked for before the head was tracked") {
  // A sample taken while the head is not tracked cannot tell how far LOCAL is below
  // it. It must not settle the session: the LOCAL made once tracking is back still
  // starts at the head.
  MockSetting on_floor("VENTURE_MOCK_LOCAL_ON_FLOOR");
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  auto space = [&](XrReferenceSpaceType type) {
    XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, type, {{0, 0, 0, 1}, {0, 0, 0}}};
    XrSpace out{};
    REQUIRE(xg::xrCreateReferenceSpace(session, &info, &out) == XR_SUCCESS);
    return out;
  };
  const auto view = space(XR_REFERENCE_SPACE_TYPE_VIEW);
  XrTime now{};
  std::int64_t monotonic{};
  REQUIRE(venture::xr::clock_sample(&now, &monotonic) == XR_SUCCESS);
  auto head_in = [&](XrSpace base) {
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
    REQUIRE(xg::xrLocateSpace(view, base, now, &location) == XR_SUCCESS);
    return location;
  };
  XrSpace early_floor{};
  {
    MockSetting untracked("VENTURE_MOCK_HEAD_UNTRACKED");
    early_floor = space(XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR);
    CHECK(head_in(early_floor).locationFlags == 0);
  }
  // Tracking is back. The early space is the host's, upright on the floor.
  CHECK(std::abs(head_in(early_floor).pose.position.y - 1.6f) < 1e-3f);
  {
    // Exhausting the host's space limit once cannot permanently disable
    // measurement for the whole session.
    MockSetting busy("VENTURE_MOCK_STAGE_BUSY");
    const auto provisional = space(XR_REFERENCE_SPACE_TYPE_LOCAL);
    CHECK(std::abs(head_in(provisional).pose.position.y - 1.6f) < 1e-3f);
  }
  const auto local = space(XR_REFERENCE_SPACE_TYPE_LOCAL), floor = space(XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR);
  // LOCAL starts at the head, not 1.6 m below it on the host's floor-level origin.
  CHECK(std::abs(head_in(local).pose.position.y) < 1e-3f);
  CHECK(std::abs(head_in(floor).pose.position.y - 1.6f) < 1e-3f);
  for (const auto base : {local, floor}) CHECK(venture::xr::rotate(head_in(base).pose.orientation, {0, 1, 0}).y > 0.99f);
  {
    // That measurement settled the session: the host turning its spaces over
    // afterwards moves neither space, nor one made from then on.
    MockSetting turned_over("VENTURE_MOCK_UPSIDE_DOWN_LOCAL");
    CHECK(std::abs(head_in(local).pose.position.y) < 1e-3f);
    CHECK(std::abs(head_in(floor).pose.position.y - 1.6f) < 1e-3f);
    const auto later = space(XR_REFERENCE_SPACE_TYPE_LOCAL);
    CHECK(venture::xr::rotate(head_in(later).pose.orientation, {0, 1, 0}).y > 0.99f);
    CHECK(std::abs(head_in(later).pose.position.y) < 1e-3f);
  }
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR leaves out the smallest layers when the host takes fewer than the game submits") {
  // SteamVR on Linux refused every frame (XR_ERROR_LAYER_LIMIT_EXCEEDED) once
  // AC Nexus showed more panels than it takes; the game froze.
  struct LayerLimit {
    LayerLimit() { set("2"); }
    ~LayerLimit() { set(""); }
    static void set(const char* value) {
#ifdef _WIN32
      _putenv_s("VENTURE_MOCK_MAX_LAYERS", value);
#else
      if (*value) setenv("VENTURE_MOCK_MAX_LAYERS", value, 1); else unsetenv("VENTURE_MOCK_MAX_LAYERS");
#endif
      venture::environment::refresh();
      ventureMockXrRefreshEnvironment();
    }
  } limit;
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_KHR_opengl_es_enable", "XR_KHR_composition_layer_cylinder",
                           "XR_FB_composition_layer_image_layout"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 3;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace space{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &space_info, &space) == XR_SUCCESS);
  auto make_chain = [&](std::uint32_t width, std::uint32_t height, std::uint32_t layers) {
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.format = 0x8058;  // GL_RGBA8
    info.width = width;
    info.height = height;
    info.arraySize = layers;
    info.sampleCount = info.mipCount = info.faceCount = 1;
    info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    XrSwapchain chain{};
    REQUIRE(xg::xrCreateSwapchain(session, &info, &chain) == XR_SUCCESS);
    return chain;
  };
  const auto eyes = make_chain(32, 24, 2);
  const auto overlay = make_chain(16, 8, 1);
  auto poll = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  poll();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll();
  // OVRPlugin dynamic resolution renders part of a GLES image. Its rects are
  // in XR_KHR_opengl_es_enable coordinates, with the origin at the lower left.
  XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                           {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  for (auto& view : views) {
    view.pose.orientation.w = 1;
    view.fov = {-0.5f, 0.5f, 0.5f, -0.5f};
  }
  views[0].subImage = {eyes, {{0, 0}, {32, 16}}, 0};
  views[1].subImage = {eyes, {{4, 1}, {24, 20}}, 1};
  XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 0, space, 2, views};
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD, nullptr, 0, space, XR_EYE_VISIBILITY_BOTH,
      {overlay, {{0, 0}, {16, 8}}, 0}, {{0, 0, 0, 1}, {0, 0, -2}}, {2, 1}};
  XrCompositionLayerCylinderKHR cylinder{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR, nullptr, 0, space,
      XR_EYE_VISIBILITY_BOTH, {overlay, {{2, 1}, {12, 3}}, 0}, {{0, 0, 0, 1}, {0, 0, 0}}, 2, 1, 4};
  const XrCompositionLayerBaseHeader* layers[]{
      reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection),
      reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad),
      reinterpret_cast<const XrCompositionLayerBaseHeader*>(&cylinder)};
  for (int frame = 0; frame < 2; ++frame) {
    XrFrameState timing{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    for (auto chain : {eyes, overlay}) {
      std::uint32_t index{};
      REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
      XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
      REQUIRE(xg::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
      REQUIRE(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
    }
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 3, layers};
    CHECK(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    // Both eye views and the quad; the cylinder, the smallest, is left out.
    XrSwapchainSubImage host[5]{};
    CHECK(ventureMockXrLastSubImages(host, 5) == 3);
    CHECK(host[2].imageRect.extent.width == 16);
  }
  REQUIRE(xg::xrRequestExitSession(session) == XR_SUCCESS);
  poll();
  CHECK(xg::xrEndSession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(space) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(overlay) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(eyes) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR moves a later quad on an earlier quad's plane toward the viewer") {
  // CitraVR puts its bottom screen on its panel's plane; SteamVR's overlays dithered them together.
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace space{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &space_info, &space) == XR_SUCCESS);
  XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  info.format = 0x8058;  // GL_RGBA8
  info.width = 16;
  info.height = 8;
  info.arraySize = info.sampleCount = info.mipCount = info.faceCount = 1;
  info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
  XrSwapchain chain{};
  REQUIRE(xg::xrCreateSwapchain(session, &info, &chain) == XR_SUCCESS);
  auto poll = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  poll();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll();
  // Tilted back like CitraVR's panel; the screen on the same plane, the third quad elsewhere.
  const XrPosef tilted{{-0.38268343f, 0, 0, 0.92387953f}, {0, -0.75f, -1.5f}};
  XrCompositionLayerQuad panel{XR_TYPE_COMPOSITION_LAYER_QUAD, nullptr, 0, space, XR_EYE_VISIBILITY_BOTH,
      {chain, {{0, 0}, {16, 8}}, 0}, tilted, {1.09f, 0.67f}};
  XrCompositionLayerQuad screen = panel;
  screen.size = {0.75f, 0.56f};
  XrCompositionLayerQuad apart = panel;
  apart.pose.position = {0, 0, -2};
  const XrCompositionLayerBaseHeader* layers[]{reinterpret_cast<const XrCompositionLayerBaseHeader*>(&panel),
                                               reinterpret_cast<const XrCompositionLayerBaseHeader*>(&screen),
                                               reinterpret_cast<const XrCompositionLayerBaseHeader*>(&apart)};
  XrFrameState timing{XR_TYPE_FRAME_STATE};
  REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
  REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
  std::uint32_t index{};
  REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
  XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
  REQUIRE(xg::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
  REQUIRE(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
  XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                     XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 3, layers};
  CHECK(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  XrCompositionLayerQuad host[3]{};
  REQUIRE(ventureMockXrLastQuads(host, 3) == 3);
  // The panel stays; the screen is 1 mm in front of it, along the panel's normal (0, 0.71, 0.71).
  CHECK(host[0].pose.position.y == doctest::Approx(-0.75f));
  CHECK(host[0].pose.position.z == doctest::Approx(-1.5f));
  CHECK(host[1].pose.position.y == doctest::Approx(-0.75f + 0.000707f).epsilon(1e-5));
  CHECK(host[1].pose.position.z == doctest::Approx(-1.5f + 0.000707f).epsilon(1e-5));
  CHECK(host[1].size.width == doctest::Approx(0.75f));
  CHECK(host[2].pose.position.z == doctest::Approx(-2.f));
  // The game's own layer is left as it was.
  CHECK(screen.pose.position.z == -1.5f);
  REQUIRE(xg::xrRequestExitSession(session) == XR_SUCCESS);
  poll();
  CHECK(xg::xrEndSession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(space) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR keeps a destroyed space for the frame in flight, as a Quest does") {
  // H3VR2 recenters by replacing its app space on the main thread while the render
  // thread still submits the frame begun on the old one. Rejecting that frame made
  // Unity tear the session down (Quest Link then crashed in xrDestroySwapchain).
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace old_space{}, new_space{}, view{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &space_info, &old_space) == XR_SUCCESS);
  REQUIRE(xg::xrCreateReferenceSpace(session, &space_info, &new_space) == XR_SUCCESS);
  space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
  REQUIRE(xg::xrCreateReferenceSpace(session, &space_info, &view) == XR_SUCCESS);
  XrSwapchainCreateInfo chain_info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  chain_info.format = 0x8058;  // GL_RGBA8
  chain_info.width = 32;
  chain_info.height = 24;
  chain_info.arraySize = 2;
  chain_info.sampleCount = chain_info.mipCount = chain_info.faceCount = 1;
  chain_info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
  XrSwapchain eyes{};
  REQUIRE(xg::xrCreateSwapchain(session, &chain_info, &eyes) == XR_SUCCESS);
  auto poll = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  poll();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll();
  XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                           {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  for (std::uint32_t eye = 0; eye < 2; ++eye) {
    views[eye].pose.orientation.w = 1;
    views[eye].fov = {-0.5f, 0.5f, 0.5f, -0.5f};
    views[eye].subImage = {eyes, {{0, 0}, {32, 24}}, eye};
  }
  auto frame = [&](XrSpace space) {
    XrFrameState timing{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
    // The frame after a rejected one discards it.
    const auto began = xg::xrBeginFrame(session, nullptr);
    REQUIRE((began == XR_SUCCESS || began == XR_FRAME_DISCARDED));
    std::uint32_t index{};
    REQUIRE(xg::xrAcquireSwapchainImage(eyes, nullptr, &index) == XR_SUCCESS);
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    REQUIRE(xg::xrWaitSwapchainImage(eyes, &wait) == XR_SUCCESS);
    REQUIRE(xg::xrReleaseSwapchainImage(eyes, nullptr) == XR_SUCCESS);
    XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 0, space, 2, views};
    const XrCompositionLayerBaseHeader* layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 1, &layer};
    return xg::xrEndFrame(session, &end);
  };
  CHECK(frame(old_space) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(old_space) == XR_SUCCESS);
  // Gone for the guest at once...
  CHECK(xg::xrDestroySpace(old_space) == XR_ERROR_HANDLE_INVALID);
  XrSpaceLocation where{XR_TYPE_SPACE_LOCATION};
  CHECK(xg::xrLocateSpace(old_space, view, 1, &where) == XR_ERROR_HANDLE_INVALID);
  // ...but the frame begun on it still composes, and so does the next on the new space.
  CHECK(frame(old_space) == XR_SUCCESS);
  CHECK(frame(new_space) == XR_SUCCESS);
  // Once a frame went without it, it is gone for frames too.
  CHECK(frame(old_space) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(frame(new_space) == XR_SUCCESS);
  REQUIRE(xg::xrRequestExitSession(session) == XR_SUCCESS);
  poll();
  CHECK(xg::xrEndSession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(new_space) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(view) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(eyes) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR paced waits survive session restart, guest interruption and session loss") {
  using namespace std::chrono_literals;
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char *extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &sessionInfo, &session) == XR_SUCCESS);
  // Drains events and reports whether `wanted` was among them.
  auto poll = [&](XrSessionState wanted) {
    bool seen = false;
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) {
      if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED &&
          reinterpret_cast<XrEventDataSessionStateChanged &>(event).state == wanted)
        seen = true;
      event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    return seen;
  };
  REQUIRE(poll(XR_SESSION_STATE_READY));
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  REQUIRE(poll(XR_SESSION_STATE_FOCUSED));
  XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, 0, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 0, nullptr};
  // Release a broken implementation's blocked waiter before an assertion
  // unwinds its future; the session cannot be reused afterwards.
  auto settle = [&](auto &future) {
    const bool ready = future.wait_for(30s) == std::future_status::ready;
    if (!ready) FAIL_CHECK("frame wait did not complete after the session transition; destroying session to release it");
    if (!ready) xg::xrDestroySession(session);
    return ready;
  };

  // A frame waited before a runtime-initiated stop (STOPPING, then READY)
  // must not gate the first wait after xrBeginSession: the host's frame state
  // starts reset. A pipelined render thread never began it.
  XrFrameState stale{XR_TYPE_FRAME_STATE}, fresh{XR_TYPE_FRAME_STATE};
  REQUIRE(xg::xrWaitFrame(session, nullptr, &stale) == XR_SUCCESS);
  ventureMockXrRestartSession();
  REQUIRE(poll(XR_SESSION_STATE_STOPPING));
  REQUIRE(xg::xrEndSession(session) == XR_SUCCESS);
  CHECK(xg::xrBeginFrame(session, nullptr) == XR_ERROR_SESSION_NOT_RUNNING);
  CHECK(xg::xrWaitFrame(session, nullptr, &fresh) == XR_ERROR_SESSION_NOT_RUNNING);
  REQUIRE(poll(XR_SESSION_STATE_READY));
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  auto restarted = std::async(std::launch::async, [&] {
    return xg::xrWaitFrame(session, nullptr, &fresh);
  });
  REQUIRE(settle(restarted));
  REQUIRE(restarted.get() == XR_SUCCESS);
  CHECK(fresh.predictedDisplayTime > stale.predictedDisplayTime);
  REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
  end.displayTime = fresh.predictedDisplayTime;
  REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  poll(XR_SESSION_STATE_FOCUSED);

  // A guest thread parked in the paced wait blocks through futex_wait
  // (core/wait.h): a signal interrupt re-blocks it, process or thread exit
  // unwinds it, and the frame it was waiting behind is unaffected.
  XrFrameState first{XR_TYPE_FRAME_STATE}, following{XR_TYPE_FRAME_STATE};
  REQUIRE(xg::xrWaitFrame(session, nullptr, &first) == XR_SUCCESS);
  std::promise<venture::GuestThread *> adopted;
  auto parked = std::async(std::launch::async, [&] {
    adopted.set_value(&venture::GuestThread::adopt_current());
    return xg::xrWaitFrame(session, nullptr, &following);
  });
  auto *thread = adopted.get_future().get();
  CHECK(parked.wait_for(50ms) == std::future_status::timeout);
  thread->interrupt();
  CHECK(parked.wait_for(50ms) == std::future_status::timeout);
  thread->exit_requested = true;
  thread->interrupt();
  REQUIRE(settle(parked));
  CHECK_THROWS_AS(static_cast<void>(parked.get()), venture::ThreadExit);
  REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
  end.displayTime = first.predictedDisplayTime;
  REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);

  // A host session loss reported by the render thread's xrBeginFrame
  // releases the pipelined waiter with the host's error, and later waits on
  // the lost handle return it immediately instead of blocking.
  XrFrameState waited{XR_TYPE_FRAME_STATE}, next{XR_TYPE_FRAME_STATE};
  REQUIRE(xg::xrWaitFrame(session, nullptr, &waited) == XR_SUCCESS);
  auto pipelined = std::async(std::launch::async, [&] {
    venture::GuestThread::adopt_current();
    return xg::xrWaitFrame(session, nullptr, &next);
  });
  CHECK(pipelined.wait_for(50ms) == std::future_status::timeout);
  ventureMockXrLoseSession();
  CHECK(xg::xrBeginFrame(session, nullptr) == XR_ERROR_SESSION_LOST);
  REQUIRE(settle(pipelined));
  CHECK(pipelined.get() == XR_ERROR_SESSION_LOST);
  CHECK(xg::xrWaitFrame(session, nullptr, &next) == XR_ERROR_SESSION_LOST);
  CHECK(poll(XR_SESSION_STATE_LOSS_PENDING));
  REQUIRE(xg::xrDestroySession(session) == XR_SUCCESS);
  REQUIRE(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

static void frame_lead_case(bool async) {
  using namespace std::chrono_literals;
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char *extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &sessionInfo, &session) == XR_SUCCESS);
  auto poll = [&](XrSessionState wanted) {
    bool seen = false;
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) {
      if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED &&
          reinterpret_cast<XrEventDataSessionStateChanged &>(event).state == wanted)
        seen = true;
      event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    return seen;
  };
  REQUIRE(poll(XR_SESSION_STATE_READY));
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  REQUIRE(poll(XR_SESSION_STATE_FOCUSED));
  auto &s = venture::xr::session();
  {
    std::lock_guard lock(s.mutex);
    s.lead.enabled = true;
    s.lead.lead_ns = 1'000'000;
    s.lead.async = async;
  }
  // Frames run on an adopted guest thread, as led waits require.
  auto frames = [&](int count, bool finish_last) {
    return std::async(std::launch::async, [&, count, finish_last] {
      venture::GuestThread::adopt_current();
      for (int i = 0; i < count; ++i) {
        XrFrameState state{XR_TYPE_FRAME_STATE};
        if (auto r = xg::xrWaitFrame(session, nullptr, &state); r != XR_SUCCESS) return r;
        if (auto r = xg::xrBeginFrame(session, nullptr); r != XR_SUCCESS) return r;
        if (i + 1 == count && !finish_last) return XR_SUCCESS;
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, state.predictedDisplayTime,
                           XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 0, nullptr};
        if (auto r = xg::xrEndFrame(session, &end); r != XR_SUCCESS) return r;
      }
      return XR_SUCCESS;
    });
  };
  auto settle = [&](auto &future) {
    const bool ready = future.wait_for(30s) == std::future_status::ready;
    if (!ready) FAIL_CHECK("led frame loop did not complete; destroying session to release it");
    if (!ready) xg::xrDestroySession(session);
    return ready;
  };
  // After one host-waited frame, waits are led and End consumes the host wait
  // the waiter issued right after the previous host end.
  auto led = frames(6, true);
  REQUIRE(settle(led));
  CHECK(led.get() == XR_SUCCESS);
  CHECK(s.lead.led_frames >= 4);
  // Asynchronous submission: the host waiter made those frames' host ends.
  CHECK((s.lead.async_ends >= 4) == async);

  // A runtime stop with a host wait in flight: xrEndSession drains it first.
  ventureMockXrRestartSession();
  REQUIRE(poll(XR_SESSION_STATE_STOPPING));
  auto ended = std::async(std::launch::async, [&] { return xg::xrEndSession(session); });
  REQUIRE(settle(ended));
  CHECK(ended.get() == XR_SUCCESS);
  REQUIRE(poll(XR_SESSION_STATE_READY));
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll(XR_SESSION_STATE_FOCUSED);
  auto resumed = frames(4, true);
  REQUIRE(settle(resumed));
  CHECK(resumed.get() == XR_SUCCESS);

  // Loss while a led frame is begun: its End returns the loss, never hangs. An asynchronous End that was handed
  // to the host before the loss was seen succeeds, and the next Wait returns the loss instead.
  auto begun = frames(2, false);
  REQUIRE(settle(begun));
  REQUIRE(begun.get() == XR_SUCCESS);
  ventureMockXrLoseSession();
  auto lost = std::async(std::launch::async, [&] {
    venture::GuestThread::adopt_current();
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, 0, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 0, nullptr};
    const auto ended = xg::xrEndFrame(session, &end);
    if (ended != XR_SUCCESS || !async) return ended;
    XrFrameState state{XR_TYPE_FRAME_STATE};
    return xg::xrWaitFrame(session, nullptr, &state);
  });
  REQUIRE(settle(lost));
  CHECK(lost.get() == XR_ERROR_SESSION_LOST);
  REQUIRE(xg::xrDestroySession(session) == XR_SUCCESS);
  REQUIRE(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR frame lead keeps the host wait on schedule through restart and loss") {
  frame_lead_case(false);
}

TEST_CASE("XR asynchronous submission keeps the frame lead's order through restart and loss") {
  frame_lead_case(true);
}

TEST_CASE("XR asynchronous submission finishes its host End before host objects are destroyed") {
  using namespace std::chrono_literals;
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char *extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &sessionInfo, &session) == XR_SUCCESS);
  XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
  auto drain_events = [&] { while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER}; };
  drain_events();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  drain_events();
  XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace space{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &space_info, &space) == XR_SUCCESS);
  auto &s = venture::xr::session();
  {
    std::lock_guard lock(s.mutex);
    s.lead.enabled = s.lead.async = true;
    s.lead.lead_ns = 1'000'000;
  }
  struct ReleaseEnd { ~ReleaseEnd() { ventureMockXrGateEnd(false); } } release;
  // A failed wait releases the gate first: the futures' destructors wait for their calls.
  auto settled = [](auto &future, auto timeout) {
    if (future.wait_for(timeout) == std::future_status::ready) return true;
    ventureMockXrGateEnd(false);
    future.wait_for(30s);
    return false;
  };
  // Arm the gate only once the previous asynchronous End has returned, so it
  // holds the next frame's End and not an earlier one.
  auto gate = [&] {
    s.finish_host_end();
    ventureMockXrGateEnd(true);
  };
  auto frames = [&](int count) {
    return std::async(std::launch::async, [&, count] {
      venture::GuestThread::adopt_current();
      for (int i = 0; i < count; ++i) {
        XrFrameState state{XR_TYPE_FRAME_STATE};
        if (auto r = xg::xrWaitFrame(session, nullptr, &state); r != XR_SUCCESS) return r;
        if (auto r = xg::xrBeginFrame(session, nullptr); r != XR_SUCCESS) return r;
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, state.predictedDisplayTime,
                           XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 0, nullptr};
        if (auto r = xg::xrEndFrame(session, &end); r != XR_SUCCESS) return r;
      }
      return XR_SUCCESS;
    });
  };
  auto warm = frames(4);
  REQUIRE(settled(warm, 30s));
  REQUIRE(warm.get() == XR_SUCCESS);
  REQUIRE(s.lead.async_ends >= 2);
  // The guest's End returns while the host End is still held.
  gate();
  auto held = frames(1);
  CHECK(ventureMockXrAwaitGatedEnd(5000));
  REQUIRE(settled(held, 5s));
  CHECK(held.get() == XR_SUCCESS);
  // Destroying a space or the session waits for that End, and the session's
  // drain runs before its queue lock, which the held End owns.
  // The guest's space goes at once; its host copy waits for the next End, which
  // first finishes the held one.
  CHECK(xg::xrDestroySpace(space) == XR_SUCCESS);
  ventureMockXrGateEnd(false);
  gate();
  auto last = frames(1);
  CHECK(ventureMockXrAwaitGatedEnd(5000));
  REQUIRE(settled(last, 5s));
  CHECK(last.get() == XR_SUCCESS);
  auto gone = std::async(std::launch::async, [&] { return xg::xrDestroySession(session); });
  CHECK(gone.wait_for(100ms) == std::future_status::timeout);
  ventureMockXrGateEnd(false);
  REQUIRE(settled(gone, 30s));
  CHECK(gone.get() == XR_SUCCESS);
  CHECK(ventureMockXrDestroysDuringEnd() == 0);
  REQUIRE(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("OpenXR reports the launch-selected Horizon compatibility identity") {
  auto& config = venture::process_config();
  struct Restore {
    const venture::DeviceIdentity* saved;
    ~Restore() { venture::process_config().device_identity = saved; }
  } restore{config.device_identity};
  config.device_identity = &venture::select_device_identity("quest2|cambria");
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
  CHECK(xg::xrGetSystemProperties(instance, venture::xr::host_xr().system, &properties) == XR_SUCCESS);
  CHECK(std::string(properties.systemName) == "Meta Quest Pro");
  CHECK(properties.vendorId == 0x2833);
  // Not enabled: the headset id node is left untouched.
  XrSystemHeadsetIdPropertiesMETA headset{XR_TYPE_SYSTEM_HEADSET_ID_PROPERTIES_META};
  properties.next = &headset;
  CHECK(xg::xrGetSystemProperties(instance, venture::xr::host_xr().system, &properties) == XR_SUCCESS);
  CHECK(std::all_of(std::begin(headset.id.data), std::end(headset.id.data), [](auto b) { return b == 0; }));
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);

  // Enabled: the selected identity's id, which OVRPlugin maps to that headset.
  const char *extension = "XR_META_headset_id";
  create.enabledExtensionCount = 1;
  create.enabledExtensionNames = &extension;
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  CHECK(xg::xrGetSystemProperties(instance, venture::xr::host_xr().system, &properties) == XR_SUCCESS);
  CHECK(headset.type == XR_TYPE_SYSTEM_HEADSET_ID_PROPERTIES_META);
  CHECK(headset.next == nullptr);
  const std::uint8_t pro[16]{0xb5, 0x84, 0x43, 0xc9, 0xdf, 0x86, 0x40, 0xcd,
                             0x89, 0x18, 0x2a, 0x27, 0x8e, 0x18, 0xab, 0x71};
  CHECK(std::equal(std::begin(pro), std::end(pro), std::begin(headset.id.data)));
  CHECK(std::string(properties.systemName) == "Meta Quest Pro");
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("XR hand aim drops stale pinches when the pointer origin becomes invalid") {
  XrHandJointLocationEXT data[XR_HAND_JOINT_COUNT_EXT]{};
  for (auto &joint : data) {
    joint.locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    joint.pose = {{0, 0, 0, 1}, {1, 2, 3}};
    joint.radius = 0.01f;
  }
  XrHandJointLocationsEXT hand{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, nullptr, XR_TRUE, XR_HAND_JOINT_COUNT_EXT, data};
  XrHandTrackingAimStateFB aim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
  std::array<bool, 4> pinching{};
  venture::xr::hand_aim(hand, pinching, aim);
  REQUIRE((aim.status & XR_HAND_TRACKING_AIM_VALID_BIT_FB) != 0);
  REQUIRE(pinching[0]);
  data[XR_HAND_JOINT_INDEX_PROXIMAL_EXT].locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  venture::xr::hand_aim(hand, pinching, aim);
  CHECK((aim.status & XR_HAND_TRACKING_AIM_VALID_BIT_FB) == 0);
  CHECK(aim.aimPose.position.x == 0);
  CHECK(aim.aimPose.orientation.w == 1);
  CHECK(aim.pinchStrengthIndex == 0);
  CHECK_FALSE(pinching[0]);
  data[XR_HAND_JOINT_INDEX_PROXIMAL_EXT].locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT;
  venture::xr::hand_aim(hand, pinching, aim);
  CHECK((aim.status & XR_HAND_TRACKING_AIM_VALID_BIT_FB) != 0);
  CHECK(aim.aimPose.position.x == 1);
}

TEST_CASE("XR fallback hand model points every joint's -Z along its bone") {
  // XR_EXT_hand_tracking: a joint's -Z runs along its bone toward the tip. Runtimes follow it, so
  // a model joint off its bone turns that bone when their rotations drive the bind skeleton.
  for (bool left : {true, false}) {
    const auto &model = venture::xr::hand_model(left);
    for (int joint = 2; joint < 26; ++joint) {
      if (joint == XR_HAND_JOINT_THUMB_TIP_EXT || joint == XR_HAND_JOINT_INDEX_TIP_EXT ||
          joint == XR_HAND_JOINT_MIDDLE_TIP_EXT || joint == XR_HAND_JOINT_RING_TIP_EXT ||
          joint == XR_HAND_JOINT_LITTLE_TIP_EXT)
        continue;
      CAPTURE(left);
      CAPTURE(joint);
      const auto a = model.joints[joint].position, b = model.joints[joint + 1].position;
      const XrVector3f bone{b.x - a.x, b.y - a.y, b.z - a.z};
      const float length = venture::xr::length(bone);
      const auto axis = venture::xr::rotate(model.joints[joint].orientation, {0, 0, -1});
      CHECK(axis.x == doctest::Approx(bone.x / length).epsilon(0.00001));
      CHECK(axis.y == doctest::Approx(bone.y / length).epsilon(0.00001));
      CHECK(axis.z == doctest::Approx(bone.z / length).epsilon(0.00001));
    }
  }
}

TEST_CASE("XR fallback hand scale retains wrist and matches bind size") {
  const auto &model = venture::xr::hand_model(true);
  XrHandJointLocationEXT values[26]{};
  XrHandJointVelocityEXT speeds[26]{};
  for (int i = 0; i < 26; ++i) {
    values[i].pose = model.joints[i];
    auto &p = values[i].pose.position;
    p = {3 + 2 * p.x, 4 + 2 * p.y, 5 + 2 * p.z};
    values[i].radius = 2 * model.radii[i];
    values[i].locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    speeds[i].velocityFlags = XR_SPACE_VELOCITY_LINEAR_VALID_BIT;
    speeds[i].linearVelocity = {2, 4, 6};
  }
  speeds[1].linearVelocity = {1, 2, 3};
  XrHandJointLocationsEXT joints{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, nullptr, XR_TRUE, 26, values};
  XrHandJointVelocitiesEXT velocities{XR_TYPE_HAND_JOINT_VELOCITIES_EXT, nullptr, 26, speeds};
  XrHandTrackingScaleFB scale{XR_TYPE_HAND_TRACKING_SCALE_FB};
  CHECK(venture::xr::hand_scale(true, joints, &velocities, scale) == XR_SUCCESS);
  CHECK(scale.sensorOutput == doctest::Approx(2));
  CHECK(scale.currentOutput == doctest::Approx(2));
  scale.overrideHandScale = XR_TRUE;
  scale.overrideValueInput = 1;
  REQUIRE(venture::xr::hand_scale(true, joints, &velocities, scale) == XR_SUCCESS);
  CHECK(scale.sensorOutput == doctest::Approx(2));
  CHECK(scale.currentOutput == doctest::Approx(1));
  for (int i = 0; i < 26; ++i) {
    CHECK(values[i].pose.position.x == doctest::Approx(3 + model.joints[i].position.x));
    CHECK(values[i].pose.position.y == doctest::Approx(4 + model.joints[i].position.y));
    CHECK(values[i].pose.position.z == doctest::Approx(5 + model.joints[i].position.z));
    CHECK(values[i].radius == doctest::Approx(model.radii[i]));
  }
  CHECK(speeds[0].linearVelocity.x == doctest::Approx(1.5f));
  CHECK(speeds[1].linearVelocity.x == doctest::Approx(1));
  scale.overrideValueInput = -1;
  CHECK(venture::xr::hand_scale(true, joints, nullptr, scale) == XR_ERROR_VALIDATION_FAILURE);
}

TEST_CASE("XR generated metadata retains A64 member layouts") {
  CHECK(ox::command_metadata().size() >= 80);
  bool found = false;
  for (auto &m : ox::member_metadata())
    if (std::strcmp(m.structure, "XrInstanceCreateInfo") == 0 &&
        std::strcmp(m.name, "enabledExtensionNames") == 0) {
      found = true;
      CHECK(m.pointer);
      CHECK(m.offset == offsetof(XrInstanceCreateInfo, enabledExtensionNames));
    }
  CHECK(found);
  CHECK(venture::xr::touch_bindings("/user/hand/left/input/x/click",
                               "/interaction_profiles/valve/index_controller") ==
        std::vector<std::string>{"/user/hand/left/input/a/click"});
  CHECK(venture::xr::touch_bindings("/user/hand/right/input/system/click",
                                    "/interaction_profiles/valve/index_controller").empty());
}
TEST_CASE("XR chain limits count ignored nodes and reject repeated addresses and types") {
  std::array<XrBaseInStructure, 65> ignored{};
  for (std::size_t i = 0; i < ignored.size(); ++i)
    ignored[i] = {static_cast<XrStructureType>(0x7ffffff0),
                  i + 1 < ignored.size() ? &ignored[i + 1] : nullptr};
  XrFrameWaitInfo root{XR_TYPE_FRAME_WAIT_INFO, ignored.data()};
  ox::InputChain copy;
  // Validation starts at next, whereas copying includes the root.
  ignored[62].next = nullptr;
  REQUIRE(copy.copy(&root) == XR_SUCCESS);
  REQUIRE(copy.head() != nullptr);
  CHECK(static_cast<const XrFrameWaitInfo*>(copy.head())->next == nullptr);
  ignored[62].next = &ignored[63];
  ignored[63].next = nullptr;
  CHECK(ox::validate_struct(&root, root.type) == XR_SUCCESS);
  CHECK(copy.copy(&root) == XR_ERROR_VALIDATION_FAILURE);
  ignored[63].next = &ignored[64];
  CHECK(ox::validate_struct(&root, root.type) == XR_ERROR_VALIDATION_FAILURE);
  ignored[4].next = &ignored[1];
  CHECK(ox::validate_struct(&root, root.type) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(copy.copy(&root) == XR_ERROR_VALIDATION_FAILURE);

  XrFrameWaitInfo duplicate{XR_TYPE_FRAME_WAIT_INFO};
  root.next = &duplicate;
  CHECK(ox::validate_chain(&root) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(copy.copy(&root, false) == XR_ERROR_VALIDATION_FAILURE);
}

TEST_CASE("XR composition headers recognize passthrough flags and exclude projection views") {
  const auto registry = ox::structure_metadata();
  const auto color = std::find_if(registry.begin(), registry.end(), [](const auto& item) {
    return item.type == XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR;
  });
  REQUIRE(color != registry.end());
  CHECK(ox::extends_structure(*color, XR_TYPE_COMPOSITION_LAYER_PROJECTION));
  CHECK(ox::extends_structure(*color, XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB));
  CHECK_FALSE(ox::extends_structure(*color, XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW));
  CHECK_FALSE(ox::extends_structure(*color, XR_TYPE_FRAME_WAIT_INFO));
}

TEST_CASE("XR input-chain filtering preserves an enabled tail and guest memory") {
  const char* extension = "XR_KHR_composition_layer_color_scale_bias";
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionCount = 1;
  create.enabledExtensionNames = &extension;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  XrCompositionLayerColorScaleBiasKHR color{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR};
  color.colorScale = {0.25f, 0.5f, 1, 1};
  XrBaseInStructure ignored{static_cast<XrStructureType>(1000294000),
      reinterpret_cast<const XrBaseInStructure*>(&color)};
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
  quad.next = &ignored;
  ox::InputChain copy;
  REQUIRE(copy.copy(&quad, false) == XR_SUCCESS);
  const auto* copied_quad = static_cast<const XrCompositionLayerQuad*>(copy.head());
  REQUIRE(copied_quad != &quad);
  const auto* copied_color = static_cast<const XrCompositionLayerColorScaleBiasKHR*>(copied_quad->next);
  REQUIRE(copied_color != nullptr);
  CHECK(copied_color->type == color.type);
  CHECK(copied_color->colorScale.r == color.colorScale.r);
  CHECK(copied_color->next == nullptr);
  CHECK(quad.next == &ignored);
  CHECK(ignored.next == reinterpret_cast<const XrBaseInStructure*>(&color));
  {
    auto& host = venture::xr::host_xr().enabled_extensions;
    auto node = host.extract(extension);
    REQUIRE_FALSE(node.empty());
    CHECK(ox::capabilities().contains(extension));
    REQUIRE(copy.copy(&quad, false) == XR_SUCCESS);
    const auto* local = static_cast<const XrCompositionLayerQuad*>(copy.head());
    REQUIRE(local->next != nullptr);
    CHECK(static_cast<const XrCompositionLayerColorScaleBiasKHR*>(local->next)->colorScale.r == 0.25f);
    host.insert(std::move(node));
  }
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("XR input-chain filtering preserves Equirect2 subimages") {
  // Filtering unknown/unenabled next nodes must preserve the complete base
  // layer, including the opaque handle used by OVRPlugin's loading panorama.
  XrBaseInStructure unknown{static_cast<XrStructureType>(0x7ffffff0), nullptr};
  XrCompositionLayerEquirect2KHR sphere{XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR};
  sphere.next = &unknown;
  sphere.eyeVisibility = XR_EYE_VISIBILITY_LEFT;
  sphere.subImage = {reinterpret_cast<XrSwapchain>(std::uintptr_t(0x5678)), {{0, 0}, {256, 512}}, 0};
  sphere.centralHorizontalAngle = std::numbers::pi_v<float>;
  ox::InputChain copy;
  REQUIRE(copy.copy(&sphere, false) == XR_SUCCESS);
  const auto* copied = static_cast<const XrCompositionLayerEquirect2KHR*>(copy.head());
  REQUIRE(copied != &sphere);
  CHECK(copied->next == nullptr);
  CHECK(copied->subImage.swapchain == sphere.subImage.swapchain);
  CHECK(copied->subImage.imageRect.extent.width == 256);
  CHECK(copied->subImage.imageRect.extent.height == 512);
  CHECK(copied->subImage.imageArrayIndex == 0);
  CHECK(copied->eyeVisibility == XR_EYE_VISIBILITY_LEFT);
  CHECK(copied->centralHorizontalAngle == sphere.centralHorizontalAngle);
  CHECK(sphere.next == &unknown);
}

TEST_CASE("XR legacy Vulkan games get the shared GPU from their own instance") {
  // XR_KHR_vulkan_enable games create their VkInstance themselves. The mock,
  // like the Oculus runtime, rejects instances it did not create.
  const char *extension = "XR_KHR_vulkan_enable";
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionCount = 1;
  create.enabledExtensionNames = &extension;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo vci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  vci.pApplicationInfo = &app;
  VkInstance vkInstance{};
  REQUIRE(venture::test::vk_call("vkCreateInstance", &vci, nullptr, &vkInstance) == VK_SUCCESS);
  VkPhysicalDevice physical{};
  REQUIRE(xg::xrGetVulkanGraphicsDeviceKHR(instance, venture::xr::host_xr().system, vkInstance, &physical) == XR_SUCCESS);
  std::uint32_t count = 0;
  REQUIRE(venture::test::vk_call("vkEnumeratePhysicalDevices", vkInstance, &count, nullptr) == VK_SUCCESS);
  std::vector<VkPhysicalDevice> devices(count);
  REQUIRE(venture::test::vk_call("vkEnumeratePhysicalDevices", vkInstance, &count, devices.data()) == VK_SUCCESS);
  CHECK(std::find(devices.begin(), devices.end(), physical) != devices.end());
  // A host that refuses the query for game-made instances altogether gets the
  // shared device's GPU in the game's instance (Epic Roller Coasters on Oculus).
  MockXrScript refusing{}; refusing.refuse_app_vulkan_instances = true;
  ventureMockXrSetScript(&refusing);
  VkPhysicalDevice fallback{};
  CHECK(xg::xrGetVulkanGraphicsDeviceKHR(instance, venture::xr::host_xr().system, vkInstance, &fallback) == XR_SUCCESS);
  CHECK(fallback == physical);
  // Its session on a device of that GPU is accepted too (Batman: Arkham Shadow
  // aborted when xrCreateSession failed on Oculus with an AMD GPU).
  {
    venture::test::VulkanDevice gpu;
    XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr,
        gpu.instance, gpu.physical, gpu.device, gpu.family, 0};
    XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, venture::xr::host_xr().system};
    XrSession session{};
    CHECK(xg::xrCreateSession(instance, &si, &session) == XR_SUCCESS);
    if (session) CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
    // A device on another GPU is refused, and the log names why for the
    // launcher, which reports it instead of the game's later crash.
    const auto previous = venture::log::file();
    const auto log_path = std::filesystem::temp_directory_path() /
        std::format("venture-xr-session-failed-{}", std::chrono::steady_clock::now().time_since_epoch().count());
    venture::log::set_file(log_path.string());
    binding.physicalDevice = physical;  // a handle of the game's other instance
    CHECK(xg::xrCreateSession(instance, &si, &session) == XR_ERROR_GRAPHICS_DEVICE_INVALID);
    venture::log::set_file(previous);
    std::ifstream input(log_path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(input), {}};
    input.close();
    std::error_code ignored;
    std::filesystem::remove(log_path, ignored);
    CHECK(text.find(" E [xr] The VR session could not be created: the game's Vulkan device is not on the GPU ") !=
          std::string::npos);
  }
  MockXrScript restored{};
  ventureMockXrSetScript(&restored);
  venture::test::vk_call("vkDestroyInstance", vkInstance, nullptr);
  REQUIRE(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("XR enable2 creates tracked guest Vulkan objects with feature chains") {
  const char *extension = "XR_KHR_vulkan_enable2";
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionCount = 1;
  create.enabledExtensionNames = &extension;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_2;
  VkInstanceCreateInfo vci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  vci.pApplicationInfo = &app;
  XrVulkanInstanceCreateInfoKHR ici{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
  ici.systemId = venture::xr::host_xr().system;
  // The resolver is guest ARM64 code, entered through its CPU trampoline.
  ici.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
      venture::vulkan::instance_proc(nullptr, "vkGetInstanceProcAddr"));
  ici.vulkanCreateInfo = &vci;
  VkInstance vkInstance{};
  VkResult result = VK_ERROR_UNKNOWN;
  REQUIRE(xg::xrCreateVulkanInstanceKHR(instance, &ici, &vkInstance, &result) == XR_SUCCESS);
  REQUIRE(result == VK_SUCCESS);
  XrVulkanGraphicsDeviceGetInfoKHR get{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
  get.systemId = ici.systemId; get.vulkanInstance = vkInstance;
  // An instance the runtime made is asked through enable2 first, so a runtime
  // whose enable1 query spoils it still names its GPU and creates its device.
  MockXrScript spoiling{}; spoiling.enable1_spoils_runtime_instances = true;
  ventureMockXrSetScript(&spoiling);
  VkPhysicalDevice physical{};
  {
    const auto previous = venture::log::file();
    const auto log_path = std::filesystem::temp_directory_path() /
        std::format("venture-xr-enable2-query-{}", std::chrono::steady_clock::now().time_since_epoch().count());
    venture::log::set_file(log_path.string());
    REQUIRE(xg::xrGetVulkanGraphicsDevice2KHR(instance, &get, &physical) == XR_SUCCESS);
    venture::log::set_file(previous);
    std::ifstream input(log_path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(input), {}};
    input.close();
    std::error_code ignored;
    std::filesystem::remove(log_path, ignored);
    CHECK(text.find("Host Vulkan graphics device query failed") == std::string::npos);
  }
  std::uint32_t count = 0;
  venture::test::vk_call("vkGetPhysicalDeviceQueueFamilyProperties", physical, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  venture::test::vk_call("vkGetPhysicalDeviceQueueFamilyProperties", physical, &count, families.data());
  std::uint32_t family = 0;
  while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
  REQUIRE(family < count);
  float priority = 1;
  VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  queue.queueFamilyIndex = family; queue.queueCount = 1; queue.pQueuePriorities = &priority;
  // ASTC HDR is requested as on Quest; hosts without it decode to FP16.
  VkPhysicalDeviceTextureCompressionASTCHDRFeatures hdr{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXTURE_COMPRESSION_ASTC_HDR_FEATURES};
  hdr.textureCompressionASTC_HDR = VK_TRUE;
  VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &hdr};
  features.features.textureCompressionASTC_LDR = VK_TRUE;
  features.features.textureCompressionETC2 = VK_TRUE;
  const char* hdr_extension = VK_EXT_TEXTURE_COMPRESSION_ASTC_HDR_EXTENSION_NAME;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features};
  dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &queue;
  dci.enabledExtensionCount = 1; dci.ppEnabledExtensionNames = &hdr_extension;
  XrVulkanDeviceCreateInfoKHR deviceInfo{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
  deviceInfo.systemId = ici.systemId; deviceInfo.pfnGetInstanceProcAddr = ici.pfnGetInstanceProcAddr;
  deviceInfo.vulkanPhysicalDevice = physical; deviceInfo.vulkanCreateInfo = &dci;
  VkDevice device{};
  REQUIRE(xg::xrCreateVulkanDeviceKHR(instance, &deviceInfo, &device, &result) == XR_SUCCESS);
  REQUIRE(result == VK_SUCCESS);
  CHECK(device != venture::gfx::gpu_device().device);
  CHECK(venture::vulkan::device_instance(device) == vkInstance);
  CHECK(venture::vulkan::device_physical(device) == physical);
  CHECK(dci.pNext == &features);
  CHECK(features.features.textureCompressionASTC_LDR == VK_TRUE);
  CHECK(features.features.textureCompressionETC2 == VK_TRUE);
  struct DeviceHook { VkDevice device; venture::GuestAddr thunk{}, allocator{}; unsigned resolves{}, creates{}; } hook{device};
  hook.thunk = venture::hle::make_thunk("xr-test", "existing device", [](venture::hle::CallContext& ctx) {
    auto& hook = *static_cast<DeviceHook*>(ctx.user());
    // The game's own vkCreateDevice gets back the allocator it passed.
    CHECK(ctx.x(2) == hook.allocator);
    *venture::g2h<VkDevice>(ctx.x(3)) = hook.device;
    ++hook.creates;
    ctx.return_x(VK_SUCCESS);
  }, &hook);
  auto resolve = venture::hle::make_thunk("xr-test", "Vulkan resolver", [](venture::hle::CallContext& ctx) {
    auto& hook = *static_cast<DeviceHook*>(ctx.user());
    CHECK(std::strcmp(venture::g2h<const char>(ctx.x(1)), "vkCreateDevice") == 0);
    ++hook.resolves;
    ctx.return_x(hook.thunk);
  }, &hook);
  deviceInfo.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(resolve);
  // A game allocator is guest code. A runtime may keep it for objects it makes
  // on the device later (Virtual Desktop in xrCreateSession, Lumenoir), so it
  // must receive host callbacks, never the guest functions.
  const auto guest_fn = hook.thunk;
  VkAllocationCallbacks game_allocator{reinterpret_cast<void*>(0x5150),
      reinterpret_cast<PFN_vkAllocationFunction>(guest_fn), reinterpret_cast<PFN_vkReallocationFunction>(guest_fn),
      reinterpret_cast<PFN_vkFreeFunction>(guest_fn), nullptr, nullptr};
  deviceInfo.vulkanAllocator = &game_allocator;
  hook.allocator = venture::h2g(&game_allocator);
  VkDevice reused{};
  REQUIRE(xg::xrCreateVulkanDeviceKHR(instance, &deviceInfo, &reused, &result) == XR_SUCCESS);
  REQUIRE(result == VK_SUCCESS);
  const auto* runtime_allocator = static_cast<const VkAllocationCallbacks*>(ventureMockXrLastVulkanAllocator());
  REQUIRE(runtime_allocator);
  CHECK(runtime_allocator != &game_allocator);
  CHECK(reinterpret_cast<venture::GuestAddr>(runtime_allocator->pfnAllocation) != guest_fn);
  CHECK(reinterpret_cast<venture::GuestAddr>(runtime_allocator->pfnFree) != guest_fn);
  deviceInfo.vulkanAllocator = nullptr;
  CHECK(reused == device);
  CHECK(hook.resolves == 1);
  CHECK(hook.creates == 1);
  CHECK(venture::vulkan::device_proc(device, "vkQueueSubmit") != 0);
  VkQueue actualQueue{};
  venture::test::vk_call("vkGetDeviceQueue", device, family, 0u, &actualQueue);
  CHECK(actualQueue != VK_NULL_HANDLE);
  venture::test::vk_call("vkDestroyDevice", device, nullptr);
  MockXrScript restored{};
  ventureMockXrSetScript(&restored);
  venture::test::vk_call("vkDestroyInstance", vkInstance, nullptr);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}
TEST_CASE("XR enable2 creates the device itself when the host refuses the GPU it was not asked about") {
  const char *extension = "XR_KHR_vulkan_enable2";
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionCount = 1;
  create.enabledExtensionNames = &extension;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_2;
  VkInstanceCreateInfo vci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  vci.pApplicationInfo = &app;
  XrVulkanInstanceCreateInfoKHR ici{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
  ici.systemId = venture::xr::host_xr().system;
  ici.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
      venture::vulkan::instance_proc(nullptr, "vkGetInstanceProcAddr"));
  ici.vulkanCreateInfo = &vci;
  VkInstance vkInstance{};
  VkResult result = VK_ERROR_UNKNOWN;
  REQUIRE(xg::xrCreateVulkanInstanceKHR(instance, &ici, &vkInstance, &result) == XR_SUCCESS);
  REQUIRE(result == VK_SUCCESS);
  // Oculus on an AMD + NVIDIA laptop refuses the GPU query for the game's
  // instance, then refuses device creation without calling vkCreateDevice
  // (Kaiju Battle Simulator, issue 92).
  MockXrScript refusing{};
  refusing.refused_vulkan_instance = vkInstance;
  refusing.refuse_vulkan_devices = true;
  ventureMockXrSetScript(&refusing);
  XrVulkanGraphicsDeviceGetInfoKHR get{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
  get.systemId = ici.systemId; get.vulkanInstance = vkInstance;
  VkPhysicalDevice physical{};
  REQUIRE(xg::xrGetVulkanGraphicsDevice2KHR(instance, &get, &physical) == XR_SUCCESS);
  CHECK(physical == venture::vulkan::shared_physical_device_in(vkInstance));
  std::uint32_t count = 0;
  venture::test::vk_call("vkGetPhysicalDeviceQueueFamilyProperties", physical, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  venture::test::vk_call("vkGetPhysicalDeviceQueueFamilyProperties", physical, &count, families.data());
  std::uint32_t family = 0;
  while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
  REQUIRE(family < count);
  float priority = 1;
  VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  queue.queueFamilyIndex = family; queue.queueCount = 1; queue.pQueuePriorities = &priority;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &queue;
  // The game's resolver may be hooked (a plugin wrapping vkCreateDevice); the
  // device is still created through it.
  struct Hook { venture::GuestAddr real{}, wrapper{}; unsigned resolves{}, creates{}; } hook;
  hook.real = venture::vulkan::instance_proc(vkInstance, "vkCreateDevice");
  hook.wrapper = venture::hle::make_thunk("xr-test", "hooked vkCreateDevice", [](venture::hle::CallContext& ctx) {
    auto& hook = *static_cast<Hook*>(ctx.user());
    ++hook.creates;
    ctx.return_x(venture::GuestThread::adopt_current().call(hook.real, {ctx.x(0), ctx.x(1), ctx.x(2), ctx.x(3)}));
  }, &hook);
  auto resolve = venture::hle::make_thunk("xr-test", "hooked resolver", [](venture::hle::CallContext& ctx) {
    auto& hook = *static_cast<Hook*>(ctx.user());
    CHECK(std::strcmp(venture::g2h<const char>(ctx.x(1)), "vkCreateDevice") == 0);
    ++hook.resolves;
    ctx.return_x(hook.wrapper);
  }, &hook);
  XrVulkanDeviceCreateInfoKHR deviceInfo{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
  deviceInfo.systemId = ici.systemId;
  deviceInfo.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(resolve);
  deviceInfo.vulkanPhysicalDevice = physical; deviceInfo.vulkanCreateInfo = &dci;
  VkDevice device{};
  result = VK_ERROR_UNKNOWN;
  CHECK(xg::xrCreateVulkanDeviceKHR(instance, &deviceInfo, &device, &result) == XR_SUCCESS);
  CHECK(result == VK_SUCCESS);
  CHECK(hook.resolves == 1);
  CHECK(hook.creates == 1);
  REQUIRE(device != VK_NULL_HANDLE);
  CHECK(venture::vulkan::device_instance(device) == vkInstance);
  CHECK(venture::vulkan::device_physical(device) == physical);
  venture::test::vk_call("vkDestroyDevice", device, nullptr);
  // A GPU the host named itself keeps the host's answer: its refusal stands.
  MockXrScript answering{};
  answering.refuse_vulkan_devices = true;
  ventureMockXrSetScript(&answering);
  REQUIRE(xg::xrGetVulkanGraphicsDevice2KHR(instance, &get, &physical) == XR_SUCCESS);
  VkDevice refused{};
  CHECK(xg::xrCreateVulkanDeviceKHR(instance, &deviceInfo, &refused, &result) == XR_ERROR_HANDLE_INVALID);
  CHECK(refused == VK_NULL_HANDLE);
  CHECK(hook.creates == 1);
  MockXrScript restored{};
  ventureMockXrSetScript(&restored);
  venture::test::vk_call("vkDestroyInstance", vkInstance, nullptr);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}
TEST_CASE("XR negotiates Vulkan foveation only with implemented full-rate resources") {
  std::uint32_t count{};
  REQUIRE(xg::xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr) == XR_SUCCESS);
  std::vector<XrExtensionProperties> properties(count, {XR_TYPE_EXTENSION_PROPERTIES});
  REQUIRE(xg::xrEnumerateInstanceExtensionProperties(nullptr, count, &count, properties.data()) ==
          XR_SUCCESS);
  bool offered = false;
  for (const auto& property : properties)
    offered |= std::strcmp(property.extensionName, "XR_FB_foveation_vulkan") == 0;
  CHECK(offered == ox::full_rate_composition());
  const char* extensions[]{"XR_KHR_vulkan_enable2", "XR_FB_swapchain_update_state",
                           "XR_FB_foveation", "XR_FB_foveation_vulkan"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionCount = std::size(extensions);
  create.enabledExtensionNames = extensions;
  XrInstance instance{};
  CHECK(xg::xrCreateInstance(&create, &instance) ==
        (offered ? XR_SUCCESS : XR_ERROR_EXTENSION_NOT_PRESENT));
  if (offered) REQUIRE(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  else CHECK(instance == XR_NULL_HANDLE);
}

TEST_CASE("XR full-resolution startup resources enumerate real Vulkan images") {
  if (!venture::hle::openxr::full_rate_composition()) {
    CHECK_FALSE(venture::hle::openxr::capabilities().contains("XR_FB_foveation_vulkan"));
    return;
  }
  const char* extensions[]{"XR_KHR_vulkan_enable2", "XR_FB_swapchain_update_state",
                           "XR_FB_foveation", "XR_FB_foveation_vulkan"};
  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  ci.enabledExtensionCount = std::size(extensions);
  ci.enabledExtensionNames = extensions;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&ci, &instance) == XR_SUCCESS);
  venture::test::VulkanDevice gpu;
  XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr,
      gpu.instance, gpu.physical, gpu.device, gpu.family, 0};
  XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, venture::xr::host_xr().system};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &si, &session) == XR_SUCCESS);
  XrSwapchainCreateInfoFoveationFB hint{XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB};
  hint.flags = XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB;
  XrSwapchainCreateInfo create{XR_TYPE_SWAPCHAIN_CREATE_INFO, &hint};
  create.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
  create.format = VK_FORMAT_R8G8B8A8_UNORM;
  create.width = create.height = 64;
  create.sampleCount = create.faceCount = create.mipCount = 1;
  create.arraySize = 2;
  XrSwapchain chain{};
  REQUIRE(xg::xrCreateSwapchain(session, &create, &chain) == XR_SUCCESS);
  std::uint32_t count{};
  REQUIRE(xg::xrEnumerateSwapchainImages(chain, 0, &count, nullptr) == XR_SUCCESS);
  REQUIRE(count > 0);
  std::vector<XrSwapchainImageVulkanKHR> images(count, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
  std::vector<XrSwapchainImageFoveationVulkanFB> resources(count,
      {XR_TYPE_SWAPCHAIN_IMAGE_FOVEATION_VULKAN_FB});
  for (std::uint32_t i = 0; i < count; ++i) images[i].next = &resources[i];
  REQUIRE(xg::xrEnumerateSwapchainImages(chain, count, &count,
      reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())) == XR_SUCCESS);
  for (const auto& resource : resources) {
    REQUIRE(resource.image != VK_NULL_HANDLE);
    // One texel per density texel of the 64x64 eye: 1x1 without density maps,
    // 2x2 at the 32x32 texel size offered as on Quest (or a native host's).
    CHECK((resource.width == 1 || resource.width == 2));
    CHECK(resource.height == resource.width);
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = resource.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    view.format = VK_FORMAT_R8G8_UNORM;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2};
    VkImageView handle{};
    REQUIRE(venture::test::vk_call("vkCreateImageView", gpu.device, &view, nullptr, &handle) == VK_SUCCESS);
    venture::test::vk_call("vkDestroyImageView", gpu.device, handle, nullptr);
  }
  REQUIRE(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  // Clients can reuse the output chain even when this particular swapchain
  // did not request density-map resources. Preserve the inapplicable payload
  // and return every color image, without allocating or fabricating a map.
  for (bool with_hint : {false, true}) {
    hint.flags = 0;
    create.next = with_hint ? &hint : nullptr;
    REQUIRE(xg::xrCreateSwapchain(session, &create, &chain) == XR_SUCCESS);
    for (std::uint32_t i = 0; i < count; ++i) {
      images[i].image = VK_NULL_HANDLE;
      resources[i].image = VK_NULL_HANDLE;
      resources[i].width = 17;
      resources[i].height = 19;
    }
    REQUIRE(xg::xrEnumerateSwapchainImages(chain, count, &count,
        reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())) == XR_SUCCESS);
    for (std::uint32_t i = 0; i < count; ++i) {
      CHECK(images[i].image != VK_NULL_HANDLE);
      CHECK(images[i].next == &resources[i]);
      CHECK(resources[i].image == VK_NULL_HANDLE);
      CHECK(resources[i].width == 17);
      CHECK(resources[i].height == 19);
    }
    REQUIRE(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  }
  REQUIRE(xg::xrDestroySession(session) == XR_SUCCESS);
  REQUIRE(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("XR guest lifecycle and real Vulkan swapchain through mock loader") {
  venture::test::ZeroCopySetting copies("0");  // the copy path (lazy host chains)
  REQUIRE(venture::xr::host_xr().available);
  CHECK(venture::xr::host_xr().runtime_name == "Venture Mock OpenXR");
  const char *extensions[]{
      "XR_KHR_vulkan_enable2",     "XR_FB_display_refresh_rate",    "XR_FB_color_space",
      "XR_FB_foveation",           "XR_FB_foveation_configuration", "XR_FB_swapchain_update_state",
      "XR_EXT_hand_tracking", "XR_FB_touch_controller_pro", "XR_KHR_composition_layer_equirect2", "XR_KHR_composition_layer_cylinder"};
  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 2, 0);
  ci.enabledExtensionCount = std::size(extensions);
  ci.enabledExtensionNames = extensions;
  XrInstance instance{};
  CHECK(xg::xrCreateInstance(&ci, &instance) == XR_ERROR_API_VERSION_UNSUPPORTED);
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 1, 0);
  REQUIRE(xg::xrCreateInstance(&ci, &instance) == XR_SUCCESS);
  PFN_xrVoidFunction thunk{}, again{};
  CHECK(xg::xrGetInstanceProcAddr(instance, "xrLocateSpaces", &again) == XR_SUCCESS);
  CHECK(again != nullptr);
  CHECK(xg::xrGetInstanceProcAddr(instance, "xrWaitFrame", &thunk) == XR_SUCCESS);
  CHECK(xg::xrGetInstanceProcAddr(instance, "xrWaitFrame", &again) == XR_SUCCESS);
  CHECK(thunk == again);
  REQUIRE(thunk);
  // Guest action dispatch below exercises thunk execution and return; the
  // internal instruction count can change to support native instrumentation.
  CHECK(xg::xrGetInstanceProcAddr(instance, "xrCreatePassthroughFB", &again) ==
        XR_ERROR_FUNCTION_UNSUPPORTED);
  CHECK(again == nullptr);
  CHECK(xg::xrGetInstanceProcAddr(instance, "xrCreateFoveationProfileFB", &again) ==
        XR_SUCCESS);
  CHECK(again != nullptr);
  XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
  CHECK(xg::xrGetInstanceProperties(instance, &ip) == XR_SUCCESS);
  CHECK(std::string(ip.runtimeName) == "Oculus");
  XrSystemHandTrackingPropertiesEXT duplicate{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
  duplicate.supportsHandTracking = 0x12345678;
  XrSystemHandTrackingPropertiesEXT handProperties{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT, &duplicate};
  struct UnknownProperty {
    XrStructureType type;
    void* next;
    std::uint64_t sentinel;
  } unknown{static_cast<XrStructureType>(0x6fff1234), &handProperties, 0xabcdef1234567890ULL};
  XrSystemProperties systemProperties{XR_TYPE_SYSTEM_PROPERTIES, &unknown};
  REQUIRE(xg::xrGetSystemProperties(instance, venture::xr::host_xr().system, &systemProperties) == XR_SUCCESS);
  CHECK(handProperties.supportsHandTracking == XR_TRUE);
  CHECK(duplicate.supportsHandTracking == 0x12345678);
  CHECK(unknown.sentinel == 0xabcdef1234567890ULL);
  CHECK(unknown.next == &handProperties);
  CHECK(handProperties.next == &duplicate);
  auto &gpu = venture::gfx::gpu_device();
  XrGraphicsBindingVulkanKHR b{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR,
                               nullptr,
                               gpu.instance,
                               gpu.physical_device,
                               gpu.device,
                               gpu.queue_family,
                               gpu.queue_index};
  XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, &b, 0, venture::xr::host_xr().system};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &si, &session) == XR_SUCCESS);
  XrActionSetCreateInfo asi{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strcpy(asi.actionSetName, "test");
  std::strcpy(asi.localizedActionSetName, "Test");
  XrActionSet action_set{};
  REQUIRE(xg::xrCreateActionSet(instance, &asi, &action_set) == XR_SUCCESS);
  XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
  ai.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
  std::strcpy(ai.actionName, "left_x");
  std::strcpy(ai.localizedActionName, "Left X");
  XrAction action{};
  REQUIRE(xg::xrCreateAction(action_set, &ai, &action) == XR_SUCCESS);
  XrPath touch_profile{}, source{}, hand{};
  REQUIRE(xg::xrStringToPath(instance, "/interaction_profiles/facebook/touch_controller_pro",
                             &touch_profile) == XR_SUCCESS);
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/left/input/x/click", &source) == XR_SUCCESS);
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/left", &hand) == XR_SUCCESS);
  XrActionSuggestedBinding binding{action, source};
  XrPath right{};
  REQUIRE(xg::xrStringToPath(instance, "/user/hand/right", &right) == XR_SUCCESS);
  XrPath hands[]{hand, right};
  auto create_action = [&](const char* name, XrActionType type) {
    XrActionCreateInfo create{XR_TYPE_ACTION_CREATE_INFO};
    std::strcpy(create.actionName, name);
    std::strcpy(create.localizedActionName, name);
    create.actionType = type;
    create.countSubactionPaths = 2;
    create.subactionPaths = hands;
    XrAction result{};
    REQUIRE(xg::xrCreateAction(action_set, &create, &result) == XR_SUCCESS);
    return result;
  };
  auto trigger = create_action("trigger", XR_ACTION_TYPE_FLOAT_INPUT);
  auto stick = create_action("stick", XR_ACTION_TYPE_VECTOR2F_INPUT);
  auto aim = create_action("aim", XR_ACTION_TYPE_POSE_INPUT);
  std::vector<XrActionSuggestedBinding> input_bindings{binding};
  for (const auto* side : {"left", "right"})
    for (const auto& [action, suffix] : std::initializer_list<std::pair<XrAction, const char*>>{
             {trigger, "trigger/value"}, {stick, "thumbstick"}, {aim, "aim/pose"}}) {
      XrPath path{};
      REQUIRE(xg::xrStringToPath(instance, (std::string("/user/hand/") + side + "/input/" + suffix).c_str(), &path) == XR_SUCCESS);
      input_bindings.push_back({action, path});
    }
  XrInteractionProfileSuggestedBinding suggestion{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING,
                                                  nullptr, touch_profile, std::uint32_t(input_bindings.size()), input_bindings.data()};
  REQUIRE(xg::xrSuggestInteractionProfileBindings(instance, &suggestion) == XR_SUCCESS);
  XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1,
                                       &action_set};
  REQUIRE(xg::xrAttachSessionActionSets(session, &attach) == XR_SUCCESS);
  XrInteractionProfileState current{XR_TYPE_INTERACTION_PROFILE_STATE};
  REQUIRE(xg::xrGetCurrentInteractionProfile(session, hand, &current) == XR_SUCCESS);
  CHECK(current.interactionProfile == touch_profile);
  XrBoundSourcesForActionEnumerateInfo bound{XR_TYPE_BOUND_SOURCES_FOR_ACTION_ENUMERATE_INFO,
                                             nullptr, action};
  XrPath actual{};
  std::uint32_t source_count = 0;
  REQUIRE(xg::xrEnumerateBoundSourcesForAction(session, &bound, 1, &source_count, &actual) ==
          XR_SUCCESS);
  CHECK(actual == source);
  XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
  while (xg::xrPollEvent(instance, &event) == XR_SUCCESS)
    event = {XR_TYPE_EVENT_DATA_BUFFER};
  XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO, nullptr,
                        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &bi) == XR_SUCCESS);
  event = {XR_TYPE_EVENT_DATA_BUFFER};
  while (xg::xrPollEvent(instance, &event) == XR_SUCCESS)
    event = {XR_TYPE_EVENT_DATA_BUFFER};
  XrActiveActionSet active_set{action_set, XR_NULL_PATH};
  XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO, nullptr, 1, &active_set};
  REQUIRE(xg::xrSyncActions(session, &sync) == XR_SUCCESS);
  XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, trigger, right};
  XrActionStateFloat trigger_state{XR_TYPE_ACTION_STATE_FLOAT};
  REQUIRE(xg::xrGetActionStateFloat(session, &get, &trigger_state) == XR_SUCCESS);
  CHECK(trigger_state.isActive);
  CHECK(trigger_state.currentState == doctest::Approx(0.25));
  MockXrScript input;
  input.left.trigger = 0.1f;
  input.left.primary = true;
  input.right.trigger = 0.9f;
  input.right.thumbstick = {-0.4f, 0.8f};
  input.right.aim = {{0, 0, 0, 1}, {0.4f, 1.2f, -0.6f}};
  ventureMockXrSetScript(&input);
  REQUIRE(xg::xrGetActionStateFloat(session, &get, &trigger_state) == XR_SUCCESS);
  CHECK(trigger_state.currentState == doctest::Approx(0.25)); // Frozen until sync.
  REQUIRE(xg::xrSyncActions(session, &sync) == XR_SUCCESS);
  REQUIRE(xg::xrGetActionStateFloat(session, &get, &trigger_state) == XR_SUCCESS);
  CHECK(trigger_state.currentState == doctest::Approx(0.9));
  CHECK(trigger_state.changedSinceLastSync);
  CHECK(trigger_state.lastChangeTime > 0);
  const auto changed_at = trigger_state.lastChangeTime;
  get.subactionPath = hand;
  REQUIRE(xg::xrGetActionStateFloat(session, &get, &trigger_state) == XR_SUCCESS);
  CHECK(trigger_state.currentState == doctest::Approx(0.1));
  get = {XR_TYPE_ACTION_STATE_GET_INFO, nullptr, stick, right};
  XrActionStateVector2f vector{XR_TYPE_ACTION_STATE_VECTOR2F};
  REQUIRE(xg::xrGetActionStateVector2f(session, &get, &vector) == XR_SUCCESS);
  CHECK(vector.currentState.x == doctest::Approx(-0.4));
  CHECK(vector.currentState.y == doctest::Approx(0.8));
  XrActionStateBoolean button{XR_TYPE_ACTION_STATE_BOOLEAN};
  get = {XR_TYPE_ACTION_STATE_GET_INFO, nullptr, action, XR_NULL_PATH};
  REQUIRE(xg::xrGetActionStateBoolean(session, &get, &button) == XR_SUCCESS);
  CHECK(button.currentState);
  CHECK(button.changedSinceLastSync);
  auto& guest_thread = venture::GuestThread::adopt_current();
  auto& cpu = guest_thread.cpu();
  auto fast_action = [&](const char* name, void* out) {
    auto thunk = ox::command_thunk(name);
    REQUIRE(thunk != 0);
    cpu.set_x(0, venture::h2g(session));
    cpu.set_x(1, venture::h2g(&get));
    cpu.set_x(2, venture::h2g(out));
    cpu.set_lr(venture::hle::return_to_host_trampoline());
    cpu.set_pc(thunk);
    CHECK(cpu.run() == venture::CpuExit::Svc);
    CHECK(cpu.svc_immediate() == venture::kSvcReturnToHost);
    return static_cast<XrResult>(std::int32_t(cpu.x(0)));
  };
  button.currentState = XR_FALSE;
  REQUIRE(fast_action("xrGetActionStateBoolean", &button) == XR_SUCCESS);
  CHECK(button.currentState);
  CHECK(button.changedSinceLastSync);
  get = {XR_TYPE_ACTION_STATE_GET_INFO, nullptr, trigger, right};
  CHECK(fast_action("xrGetActionStateBoolean", &button) == XR_ERROR_ACTION_TYPE_MISMATCH);
  trigger_state.currentState = 0;
  REQUIRE(fast_action("xrGetActionStateFloat", &trigger_state) == XR_SUCCESS);
  CHECK(trigger_state.currentState == doctest::Approx(0.9));
  CHECK(trigger_state.changedSinceLastSync);
  CHECK(trigger_state.lastChangeTime == changed_at);
  CHECK(fast_action("xrGetActionStateFloat", nullptr) == XR_ERROR_VALIDATION_FAILURE);
  // A lifecycle owner must never be waited on inside the callback/gate.
  std::atomic<bool> locked = false, released = false;
  std::thread owner([&] {
    std::lock_guard lock(ox::state().mutex);
    locked.store(true, std::memory_order_release);
    while (!released.load(std::memory_order_acquire)) std::this_thread::yield();
  });
  while (!locked.load(std::memory_order_acquire)) std::this_thread::yield();
  for (const auto* name : {"xrGetActionStateBoolean", "xrGetActionStateFloat"}) {
    cpu.set_x(0, venture::h2g(session));
    cpu.set_x(1, venture::h2g(&get));
    cpu.set_x(2, 0);
    cpu.set_pc(ox::command_thunk(name));
    CHECK(cpu.run() == venture::CpuExit::Svc);
    CHECK(cpu.svc_immediate() == venture::kSvcHleCallFastFp);
    CHECK(cpu.x(0) == venture::h2g(session));
    CHECK(cpu.x(1) == venture::h2g(&get));
    CHECK(cpu.x(2) == 0);
  }
  released.store(true, std::memory_order_release);
  owner.join();
  REQUIRE(xg::xrSyncActions(session, &sync) == XR_SUCCESS);
  REQUIRE(xg::xrGetActionStateFloat(session, &get, &trigger_state) == XR_SUCCESS);
  CHECK_FALSE(trigger_state.changedSinceLastSync);
  CHECK(trigger_state.lastChangeTime == changed_at);
  XrActionSpaceCreateInfo pose_info{XR_TYPE_ACTION_SPACE_CREATE_INFO, nullptr, aim, right,
                                   {{0, 0, 0, 1}, {0, 0, -0.1f}}};
  XrSpace aim_space{}, local_space{};
  REQUIRE(xg::xrCreateActionSpace(session, &pose_info, &aim_space) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo local_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
                                      XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
  REQUIRE(xg::xrCreateReferenceSpace(session, &local_info, &local_space) == XR_SUCCESS);
  XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
  REQUIRE(xg::xrLocateSpace(aim_space, local_space, venture::monotonic_ns(), &location) == XR_SUCCESS);
  CHECK(location.locationFlags == 15);
  CHECK(location.pose.position.x == doctest::Approx(0.4));
  CHECK(location.pose.position.y == doctest::Approx(-0.4));
  CHECK(location.pose.position.z == doctest::Approx(-0.7));
  XrSpace stage_space{}, view_space{}, floor_space{};
  local_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR;
  REQUIRE(xg::xrCreateReferenceSpace(session, &local_info, &floor_space) == XR_SUCCESS);
  REQUIRE(xg::xrLocateSpace(floor_space, local_space, venture::monotonic_ns(), &location) == XR_SUCCESS);
  CHECK(location.pose.position.y == doctest::Approx(-1.6));
  local_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
  REQUIRE(xg::xrCreateReferenceSpace(session, &local_info, &stage_space) == XR_SUCCESS);
  local_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
  REQUIRE(xg::xrCreateReferenceSpace(session, &local_info, &view_space) == XR_SUCCESS);
  REQUIRE(xg::xrLocateSpace(view_space, local_space, venture::monotonic_ns(), &location) == XR_SUCCESS);
  CHECK(location.pose.position.y == doctest::Approx(0));
  REQUIRE(xg::xrLocateSpace(view_space, stage_space, venture::monotonic_ns(), &location) == XR_SUCCESS);
  CHECK(location.pose.position.y == doctest::Approx(1.6));
  REQUIRE(xg::xrLocateSpace(aim_space, stage_space, venture::monotonic_ns(), &location) == XR_SUCCESS);
  CHECK(location.pose.position.y == doctest::Approx(1.2));
  input.head.position.y += 0.1f;
  ventureMockXrSetScript(&input);
  REQUIRE(xg::xrLocateSpace(view_space, local_space, venture::monotonic_ns(), &location) == XR_SUCCESS);
  CHECK(location.pose.position.y == doctest::Approx(0.1)); // LOCAL stays world-locked.
  // Velocities the runtime does not report reach the guest as zero, never NaN (xr_no_velocity).
  XrSpaceVelocity velocity{XR_TYPE_SPACE_VELOCITY};
  location.next = &velocity;
  REQUIRE(xg::xrLocateSpace(view_space, local_space, venture::monotonic_ns(), &location) == XR_SUCCESS);
  location.next = nullptr;
  for (auto v : {velocity.linearVelocity, velocity.angularVelocity})
    CHECK((std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z)));
  if (std::getenv("VENTURE_MOCK_NO_VELOCITY")) {
    CHECK(velocity.velocityFlags == 0);
    CHECK(velocity.linearVelocity.x == 0);
    CHECK(velocity.angularVelocity.y == 0);
  }
  REQUIRE(xg::xrLocateSpace(view_space, floor_space, venture::monotonic_ns(), &location) == XR_SUCCESS);
  CHECK(location.pose.position.y == doctest::Approx(1.7));

  // App recentering creates an offset LOCAL space; it must neither move the
  // floor nor fold a STAGE offset into the calibrated eye-level origin.
  const auto before_recenter = input;
  input.head.position.x += 0.35f;
  input.head.position.z -= 0.25f;
  input.head.orientation = {0, std::sin(0.35f), 0, std::cos(0.35f)};
  ventureMockXrSetScript(&input);
  REQUIRE(xg::xrLocateSpace(view_space, local_space, venture::monotonic_ns(), &location) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo recenter_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
                                         XR_REFERENCE_SPACE_TYPE_LOCAL, location.pose};
  XrSpace recentered{}, offset_stage{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &recenter_info, &recentered) == XR_SUCCESS);
  REQUIRE(xg::xrLocateSpace(view_space, recentered, venture::monotonic_ns(), &location) == XR_SUCCESS);
  CHECK(location.pose.position.x == doctest::Approx(0));
  CHECK(location.pose.position.y == doctest::Approx(0));
  CHECK(location.pose.position.z == doctest::Approx(0));
  CHECK(location.pose.orientation.y == doctest::Approx(0));
  CHECK(location.pose.orientation.w == doctest::Approx(1));
  REQUIRE(xg::xrLocateSpace(view_space, stage_space, venture::monotonic_ns(), &location) == XR_SUCCESS);
  CHECK(location.pose.position.y == doctest::Approx(1.7));
  recenter_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
  recenter_info.poseInReferenceSpace = {{0, 0, 0, 1}, {0, 0.25f, 0}};
  REQUIRE(xg::xrCreateReferenceSpace(session, &recenter_info, &offset_stage) == XR_SUCCESS);
  REQUIRE(xg::xrLocateSpace(view_space, offset_stage, venture::monotonic_ns(), &location) == XR_SUCCESS);
  CHECK(location.pose.position.y == doctest::Approx(1.45));
  REQUIRE(xg::xrLocateSpace(stage_space, local_space, venture::monotonic_ns(), &location) == XR_SUCCESS);
  CHECK(location.pose.position.y == doctest::Approx(-1.6));
  CHECK(xg::xrDestroySpace(recentered) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(offset_stage) == XR_SUCCESS);
  ventureMockXrSetScript(&before_recenter);
  CHECK(xg::xrDestroySpace(floor_space) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(stage_space) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(view_space) == XR_SUCCESS);
  sync.countActiveActionSets = 0;
  REQUIRE(xg::xrSyncActions(session, &sync) == XR_SUCCESS);
  REQUIRE(xg::xrGetActionStateFloat(session, &get, &trigger_state) == XR_SUCCESS);
  CHECK_FALSE(trigger_state.isActive);
  CHECK(trigger_state.currentState == 0);
  REQUIRE(xg::xrLocateSpace(aim_space, local_space, venture::monotonic_ns(), &location) == XR_SUCCESS);
  CHECK(location.locationFlags == 0);
  CHECK(xg::xrDestroySpace(aim_space) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(local_space) == XR_SUCCESS);
  {
    RefreshHost host;
    float current = 0, listed = 0;
    std::uint32_t count = 0;
    CHECK(xg::xrGetDisplayRefreshRateFB(session, &current) == XR_SUCCESS);
    CHECK(current == doctest::Approx(144));
    RefreshHost::query_result = XR_ERROR_SESSION_NOT_RUNNING;
    current = 0;
    CHECK(xg::xrGetDisplayRefreshRateFB(session, &current) == XR_SUCCESS);
    CHECK(current == doctest::Approx(144));
    RefreshHost::query_result = XR_ERROR_SESSION_LOST;
    CHECK(xg::xrGetDisplayRefreshRateFB(session, &current) == XR_ERROR_SESSION_LOST);
    RefreshHost::query_result = XR_SUCCESS;
    CHECK(xg::xrEnumerateDisplayRefreshRatesFB(session, 1, &count, &listed) == XR_SUCCESS);
    CHECK(count == 1);
    CHECK(listed == current);
    CHECK(xg::xrRequestDisplayRefreshRateFB(session, 0) == XR_SUCCESS);
    CHECK(xg::xrRequestDisplayRefreshRateFB(session, 144) == XR_SUCCESS);
    CHECK(xg::xrRequestDisplayRefreshRateFB(session, 72) == XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB);
    CHECK(RefreshHost::requests == 0);
    CHECK(RefreshHost::enumerations == 0);
  }
  venture::xr::session().display_timing.reset();
  MockXrScript original;
  ventureMockXrSetScript(&original);
  XrFrameState frame{XR_TYPE_FRAME_STATE};
  REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
  float rate = 0;
  CHECK(xg::xrGetDisplayRefreshRateFB(session, &rate) == XR_SUCCESS);
  CHECK(rate == doctest::Approx(90));
  CHECK(xg::xrRequestDisplayRefreshRateFB(session, 72) ==
        XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB);
  std::uint32_t color_count = 0;
  REQUIRE(xg::xrEnumerateColorSpacesFB(session, 0, &color_count, nullptr) == XR_SUCCESS);
  REQUIRE(color_count == venture::xr::color_spaces.size());
  std::array<XrColorSpaceFB, 8> colors{};
  colors.fill(XR_COLOR_SPACE_MAX_ENUM_FB);
  CHECK(xg::xrEnumerateColorSpacesFB(session, 1, &color_count, colors.data()) == XR_ERROR_SIZE_INSUFFICIENT);
  CHECK(colors[0] == XR_COLOR_SPACE_MAX_ENUM_FB);
  REQUIRE(xg::xrEnumerateColorSpacesFB(session, colors.size(), &color_count, colors.data()) == XR_SUCCESS);
  CHECK(colors == venture::xr::color_spaces);
  for (auto color : colors) CHECK(xg::xrSetColorSpaceFB(session, color) == XR_SUCCESS);
  CHECK(xg::xrSetColorSpaceFB(session, XR_COLOR_SPACE_MAX_ENUM_FB) == XR_ERROR_COLOR_SPACE_UNSUPPORTED_FB);
  CHECK(xg::xrSetColorSpaceFB(session, XR_COLOR_SPACE_REC2020_FB) == XR_SUCCESS);
  XrSystemColorSpacePropertiesFB display_color{XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB};
  XrSystemProperties display_properties{XR_TYPE_SYSTEM_PROPERTIES, &display_color};
  REQUIRE(xg::xrGetSystemProperties(instance, venture::xr::host_xr().system, &display_properties) == XR_SUCCESS);
  CHECK(display_color.colorSpace == XR_COLOR_SPACE_REC709_FB);

  CHECK(xg::xrSetColorSpaceFB(session, XR_COLOR_SPACE_REC709_FB) == XR_SUCCESS);
  REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
  XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
  sci.format = VK_FORMAT_R8G8B8A8_UNORM;
  sci.width = 64;
  sci.height = 64;
  sci.sampleCount = sci.faceCount = sci.arraySize = sci.mipCount = 1;
  XrSwapchain chain{};
  XrBaseInStructure unknownImageChain{XR_STRUCTURE_TYPE_MAX_ENUM};
  unknownImageChain.next = &unknownImageChain;
  sci.next = &unknownImageChain;
  CHECK(xg::xrCreateSwapchain(session, &sci, &chain) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(chain == XR_NULL_HANDLE);
  unknownImageChain.next = nullptr;
  {
    // The host lists no BGRA order (SteamVR on AMD lists no RGBA UNORM); a
    // Quest takes it, and the host chain converts.
    auto bgra = sci;
    bgra.next = nullptr;
    bgra.format = VK_FORMAT_B8G8R8A8_UNORM;
    XrSwapchain other{};
    REQUIRE(xg::xrCreateSwapchain(session, &bgra, &other) == XR_SUCCESS);
    CHECK(xg::xrDestroySwapchain(other) == XR_SUCCESS);
    bgra.format = VK_FORMAT_R16G16_UNORM;
    CHECK(xg::xrCreateSwapchain(session, &bgra, &other) == XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED);
  }
  XrSwapchainCreateInfoFoveationFB hint{XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB};
  hint.flags = XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB;
  hint.next = &unknownImageChain;
  sci.next = &hint;
  REQUIRE(xg::xrCreateSwapchain(session, &sci, &chain) == XR_SUCCESS);
  CHECK(sci.next == &hint);
  CHECK(hint.next == &unknownImageChain);
  CHECK(hint.flags == XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB);
  CHECK(ventureMockXrStats().live_images == 0); // guest-only backing has no host XR images
  XrSwapchainImageVulkanKHR images[3]{{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR},
                                      {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR},
                                      {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR}};
  std::uint32_t count{};
  // OVRPlugin appends these even without negotiating XR_FB_foveation_vulkan.
  // Return the real color images and leave unnegotiated output fields alone.
  XrSwapchainImageFoveationVulkanFB density[3]{};
  for (auto& image : density) {
    image.type = XR_TYPE_SWAPCHAIN_IMAGE_FOVEATION_VULKAN_FB;
    image.width = 17;
    image.height = 19;
  }
  for (std::size_t i = 0; i < 3; ++i) images[i].next = &density[i];
  density[0].next = &density[0];
  CHECK(xg::xrEnumerateSwapchainImages(chain, 3, &count,
          reinterpret_cast<XrSwapchainImageBaseHeader*>(images)) == XR_ERROR_VALIDATION_FAILURE);
  density[0].next = &unknownImageChain;
  CHECK(xg::xrEnumerateSwapchainImages(chain, 3, &count,
                                       reinterpret_cast<XrSwapchainImageBaseHeader *>(images)) ==
        XR_SUCCESS);
  CHECK(images[0].image != VK_NULL_HANDLE);
  // The guest resolves into the runtime's eye images without creating them;
  // the Vulkan layer's attachment clamp needs their extents.
  for (const auto& image : images) {
    CHECK(venture::vulkan::attachment_extent(image.image).width == 64);
    CHECK(venture::vulkan::attachment_extent(image.image).height == 64);
  }
  for (std::size_t i = 0; i < 3; ++i) {
    CHECK(images[i].next == &density[i]);
    CHECK(density[i].type == XR_TYPE_SWAPCHAIN_IMAGE_FOVEATION_VULKAN_FB);
    CHECK(density[i].width == 17);
    CHECK(density[i].height == 19);
    CHECK(density[i].image == VK_NULL_HANDLE);
  }
  CHECK(density[0].next == &unknownImageChain);
  std::uint32_t index{};
  REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
  CHECK(index < count);
  CHECK(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_ERROR_CALL_ORDER_INVALID);
  XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
  REQUIRE(xg::xrWaitSwapchainImage(chain, &wi) == XR_SUCCESS);
  REQUIRE(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
  XrFoveationProfileCreateInfoFB fi{XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB};
  XrFoveationProfileFB profile{};
  CHECK(xg::xrCreateFoveationProfileFB(session, &fi, &profile) == XR_SUCCESS);
  XrSwapchainStateFoveationFB f{XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB};
  f.profile = profile;
  CHECK(xg::xrUpdateSwapchainFB(chain, reinterpret_cast<XrSwapchainStateBaseHeaderFB *>(&f)) ==
        XR_SUCCESS);
  f.profile = {};
  CHECK(xg::xrGetSwapchainStateFB(chain, reinterpret_cast<XrSwapchainStateBaseHeaderFB *>(&f)) ==
        XR_SUCCESS);
  CHECK(f.profile == profile);
  CHECK(xg::xrDestroyFoveationProfileFB(profile) == XR_SUCCESS);
  XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
  end.displayTime = frame.predictedDisplayTime;
  end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
  XrReferenceSpaceCreateInfo spaceInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
  spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR;
  spaceInfo.poseInReferenceSpace.orientation.w = 1;
  XrSpace space{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &spaceInfo, &space) == XR_SUCCESS);
  XrSpaceLocationData located{};
  XrSpaceLocations locations{XR_TYPE_SPACE_LOCATIONS, nullptr, 1, &located};
  XrSpacesLocateInfo locate{XR_TYPE_SPACES_LOCATE_INFO, nullptr, space,
                           frame.predictedDisplayTime, 1, &space};
  REQUIRE(xg::xrLocateSpaces(session, &locate, &locations) == XR_SUCCESS);
  CHECK(located.pose.position.y == 0);
  XrCompositionLayerEquirect2KHR sphere{XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR};
  sphere.space = space; sphere.pose.orientation.w = 1;
  sphere.subImage = {chain, {{0, 0}, {64, 64}}, 0};
  sphere.centralHorizontalAngle = 6.28f;
  sphere.lowerVerticalAngle = -1.57f; sphere.upperVerticalAngle = 1.57f;
  const auto* layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&sphere);
  end.layerCount = 1; end.layers = &layer;
  sphere.radius = -1;
  CHECK(xg::xrEndFrame(session, &end) == XR_ERROR_LAYER_INVALID);
  sphere.radius = 0; // Infinite-distance panorama, as submitted by OVRPlugin.
  // Native errors retire the frame. Do not retry EndFrame with edited layers:
  // begin a fresh frame, allowing runtimes that discard the rejected one here.
  CHECK(xg::xrEndFrame(session, &end) == XR_ERROR_CALL_ORDER_INVALID);
  {
    // Photon: Immersive Media submits its video sphere with NaN angles and pose and a 0x0
    // rect while the video's size is not known yet, beside its other layers. Only that
    // layer is left out: the frame is accepted and the valid layer reaches the host.
    constexpr float nan = std::numeric_limits<float>::quiet_NaN();
    auto empty = sphere;
    empty.centralHorizontalAngle = empty.upperVerticalAngle = empty.lowerVerticalAngle = nan;
    empty.pose = {{nan, nan, nan, nan}, {nan, nan, nan}};
    empty.subImage.imageRect.extent = {0, 0};
    const auto* empty_layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&empty);
    for (const bool empty_first : {true, false}) {
      const XrCompositionLayerBaseHeader* both[]{empty_first ? empty_layer : layer, empty_first ? layer : empty_layer};
      REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
      REQUIRE(XR_SUCCEEDED(xg::xrBeginFrame(session, nullptr)));
      auto mixed = end;
      mixed.displayTime = frame.predictedDisplayTime;
      mixed.layerCount = 2;
      mixed.layers = both;
      const auto before = ventureMockXrStats();
      CHECK(xg::xrEndFrame(session, &mixed) == XR_SUCCESS);
      CHECK(ventureMockXrStats().ends == before.ends + 1);
      CHECK(ventureMockXrStats().equirect == before.equirect + 1);
    }
    // Alone, it leaves a frame without layers rather than a refused one.
    REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
    REQUIRE(XR_SUCCEEDED(xg::xrBeginFrame(session, nullptr)));
    auto alone = end;
    alone.displayTime = frame.predictedDisplayTime;
    alone.layers = &empty_layer;
    const auto before = ventureMockXrStats();
    CHECK(xg::xrEndFrame(session, &alone) == XR_SUCCESS);
    CHECK(ventureMockXrStats().ends == before.ends + 1);
    CHECK(ventureMockXrStats().equirect == before.equirect);
  }
  REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
  REQUIRE(XR_SUCCEEDED(xg::xrBeginFrame(session, nullptr)));
  end.displayTime = frame.predictedDisplayTime;
  const auto previousSpheres = ventureMockXrStats().equirect;
  CHECK(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  CHECK(ventureMockXrStats().equirect == previousSpheres + 1);
  CHECK(xg::xrEndFrame(session, &end) == XR_ERROR_CALL_ORDER_INVALID);
  // OpenXR Frame Submission allows synchronized Begin/End on separate threads.
  REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
  REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
  auto threaded_empty = end;
  threaded_empty.displayTime = frame.predictedDisplayTime;
  threaded_empty.layerCount = 0;
  threaded_empty.layers = nullptr;
  XrResult threaded_end = XR_ERROR_RUNTIME_FAILURE;
  std::thread renderer([&] { threaded_end = xg::xrEndFrame(session, &threaded_empty); });
  renderer.join();
  REQUIRE(threaded_end == XR_SUCCESS);
  XrCompositionLayerCylinderKHR cylinder{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
  cylinder.space = space; cylinder.pose.orientation.w = 1;
  cylinder.subImage = sphere.subImage; cylinder.aspectRatio = 2; cylinder.centralAngle = 1;
  const auto* cylinder_layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&cylinder);
  end.layers = &cylinder_layer;
  for (auto radius : {0.f, std::numeric_limits<float>::infinity()}) {
    REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    end.displayTime = frame.predictedDisplayTime;
    cylinder.radius = -1;
    CHECK(xg::xrEndFrame(session, &end) == XR_ERROR_LAYER_INVALID);
    REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
    REQUIRE(XR_SUCCEEDED(xg::xrBeginFrame(session, nullptr)));
    end.displayTime = frame.predictedDisplayTime;
    cylinder.radius = radius;
    cylinder.centralAngle = 2*std::numbers::pi_v<float>;
    CHECK(xg::xrEndFrame(session, &end) == XR_ERROR_LAYER_INVALID);
    REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
    REQUIRE(XR_SUCCEEDED(xg::xrBeginFrame(session, nullptr)));
    end.displayTime = frame.predictedDisplayTime;
    cylinder.centralAngle = 0;
    CHECK(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  }
  end.layers = &layer;

  // A host without Equirect2 can display a full panorama through Equirect1.
  // Unsupported cropped layers must not discard the valid projection eyes.
  {
    auto& extensions = venture::xr::host_xr().enabled_extensions;
    struct Restore {
      std::set<std::string>& extensions;
      std::set<std::string>::node_type node;
      ~Restore() { extensions.insert(std::move(node)); }
    } restore{extensions, extensions.extract("XR_KHR_composition_layer_equirect2")};
    sphere.centralHorizontalAngle = 2*std::numbers::pi_v<float>;
    sphere.upperVerticalAngle = std::numbers::pi_v<float>/2;
    sphere.lowerVerticalAngle = -sphere.upperVerticalAngle;
    REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    end.displayTime = frame.predictedDisplayTime;
    CHECK(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    CHECK(ventureMockXrStats().equirect == previousSpheres + 2);
    XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                             {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    for (auto& view : views) { view.subImage = sphere.subImage; view.pose.orientation.w = 1; }
    XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    projection.space = space; projection.viewCount = 2; projection.views = views;
    const XrCompositionLayerBaseHeader* both[]{
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection), layer};
    sphere.centralHorizontalAngle = 1; // Needs clipping: drawn into a projection layer of its own.
    end.layerCount = 2; end.layers = both;
    const auto beforeProjection = ventureMockXrStats().projection;
    REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    end.displayTime = frame.predictedDisplayTime;
    CHECK(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    CHECK(ventureMockXrStats().projection == beforeProjection + 2);
    CHECK(ventureMockXrStats().equirect == previousSpheres + 2);
    {
      // The drawn layer is one array chain of the host's, an eye per layer.
      std::array<XrSwapchainSubImage, 8> drawn{};
      REQUIRE(ventureMockXrLastSubImages(drawn.data(), 8) == 4);
      CHECK(drawn[2].swapchain != chain);
      CHECK(drawn[2].swapchain == drawn[3].swapchain);
      CHECK(drawn[2].imageArrayIndex == 0);
      CHECK(drawn[3].imageArrayIndex == 1);
    }
    {
      // A host without cylinders (SteamVR) gets one drawn into a projection
      // layer at its true arc (xr/sphere_images.h), not as flat strips.
      Restore cylinderRestore{extensions, extensions.extract("XR_KHR_composition_layer_cylinder")};
      CHECK(venture::hle::openxr::capabilities().contains("XR_KHR_composition_layer_cylinder"));
      cylinder.radius = 2; cylinder.centralAngle = 1;
      end.layerCount = 1; end.layers = &cylinder_layer;
      const auto quads = ventureMockXrStats().quad, cylinders = ventureMockXrStats().cylinder;
      const auto projections = ventureMockXrStats().projection;
      REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
      REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
      end.displayTime = frame.predictedDisplayTime;
      CHECK(xg::xrEndFrame(session, &end) == XR_SUCCESS);
      CHECK(ventureMockXrStats().quad == quads);
      CHECK(ventureMockXrStats().cylinder == cylinders);
      CHECK(ventureMockXrStats().projection == projections + 1);
      std::array<XrSwapchainSubImage, 4> drawn{};
      REQUIRE(ventureMockXrLastSubImages(drawn.data(), 4) == 2);
      CHECK(drawn[0].swapchain != chain);
      CHECK(drawn[0].swapchain == drawn[1].swapchain);
      CHECK(drawn[1].imageArrayIndex == 1);
      end.layerCount = 2; end.layers = both;
    }
    Restore colorRestore{extensions, extensions.extract("XR_KHR_composition_layer_color_scale_bias")};
    Restore layoutRestore{extensions, extensions.extract("XR_FB_composition_layer_image_layout")};
    auto submit = [&] {
      REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
      REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
      end.displayTime = frame.predictedDisplayTime;
      return xg::xrEndFrame(session, &end);
    };
    // Unenabled extension nodes are ignored regardless of their payload.
    XrCompositionLayerColorScaleBiasKHR color{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR};
    color.colorScale = {0.5f, 1, 1, 1};
    projection.next = &color;
    CHECK(submit() == XR_SUCCESS);
    CHECK(projection.next == &color);
    CHECK(color.colorScale.r == 0.5f);
    CHECK(ventureMockXrStats().projection == beforeProjection + 5);
    XrCompositionLayerImageLayoutFB layout{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB};
    layout.flags = XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB;
    projection.next = &layout;
    CHECK(submit() == XR_SUCCESS);
    CHECK(projection.next == &layout);
    CHECK(ventureMockXrStats().projection == beforeProjection + 7);
    color.next = &layout;
    projection.next = &color;
    CHECK(submit() == XR_SUCCESS);
    CHECK(projection.next == &color);
    CHECK(color.next == &layout);
    CHECK(ventureMockXrStats().projection == beforeProjection + 9);
    const XrCompositionLayerBaseHeader* twinProjections[]{
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection),
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection)};
    end.layers = twinProjections;
    CHECK(submit() == XR_SUCCESS);
    CHECK(ventureMockXrStats().projection == beforeProjection + 11);
    // Job Simulator's OVRPlugin 1.88 also attaches this to its loading quads.
    // Multiple copied layers must remain valid and preserve the guest chain.
    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    quad.next = &layout;
    quad.space = space;
    quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    quad.subImage = sphere.subImage;
    quad.pose.orientation.w = 1;
    quad.size = {1, 1};
    const XrCompositionLayerBaseHeader* mixed[]{
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad),
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection),
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad)};
    end.layerCount = 3; end.layers = mixed;
    const auto beforeQuads = ventureMockXrStats().quad;
    CHECK(submit() == XR_SUCCESS);
    CHECK(quad.next == &layout);
    CHECK(layout.next == nullptr);
    CHECK(layout.flags == XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB);
    CHECK(ventureMockXrStats().quad == beforeQuads + 2);
    CHECK(ventureMockXrStats().projection == beforeProjection + 12);
    // Even ignored nodes must form a finite, acyclic chain.
    layout.next = &layout;
    CHECK(submit() == XR_ERROR_VALIDATION_FAILURE);
    layout.next = nullptr;
    CHECK(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    {
      // Without either equirect extension (VDXR), a run of equirect layers is
      // drawn into one projection layer at its place (AC Nexus's menu backdrop).
      Restore v1Restore{extensions, extensions.extract("XR_KHR_composition_layer_equirect")};
      CHECK(venture::hle::openxr::capabilities().contains("XR_KHR_composition_layer_equirect"));
      CHECK(venture::hle::openxr::capabilities().contains("XR_KHR_composition_layer_equirect2"));
      sphere.centralHorizontalAngle = 2*std::numbers::pi_v<float>;
      sphere.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
      const XrCompositionLayerBaseHeader* stack[]{
          reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection), layer, layer};
      end.layerCount = 3; end.layers = stack;
      const auto projections = ventureMockXrStats().projection, spheres = ventureMockXrStats().equirect;
      CHECK(submit() == XR_SUCCESS);
      CHECK(ventureMockXrStats().projection == projections + 2);
      CHECK(ventureMockXrStats().equirect == spheres);
      std::array<XrSwapchainSubImage, 8> drawn{};
      REQUIRE(ventureMockXrLastSubImages(drawn.data(), 8) == 4);
      CHECK(drawn[2].swapchain != chain);
      CHECK(drawn[3].imageArrayIndex == 1);
      // The next frame reuses the host chain.
      CHECK(submit() == XR_SUCCESS);
      std::array<XrSwapchainSubImage, 8> again{};
      REQUIRE(ventureMockXrLastSubImages(again.data(), 8) == 4);
      CHECK(again[2].swapchain == drawn[2].swapchain);
      sphere.layerFlags = 0;
    }
    end.layerCount = 2;
    end.layers = both;
  }
  end.layerCount = 0; end.layers = nullptr;
  CHECK(xg::xrDestroySpace(space) == XR_SUCCESS);
  // Wait N+1 before ending N. The state retains N's display time and allows
  // the render thread to finish while the simulation thread is pacing ahead.
  REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
  REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
  MockXrScript changed{};
  changed.display_period = 10'000'000;
  ventureMockXrSetScript(&changed);
  XrFrameState next{XR_TYPE_FRAME_STATE};
  REQUIRE(xg::xrWaitFrame(session, nullptr, &next) == XR_SUCCESS);
  CHECK(next.predictedDisplayTime > frame.predictedDisplayTime);
  end.displayTime = frame.predictedDisplayTime;
  REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
  end.displayTime = next.predictedDisplayTime;
  REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  event = {XR_TYPE_EVENT_DATA_BUFFER};
  CHECK(xg::xrPollEvent(instance, &event) == XR_EVENT_UNAVAILABLE);
  for (int i = 0; i < 29; ++i) {
    REQUIRE(xg::xrWaitFrame(session, nullptr, &next) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    end.displayTime = next.predictedDisplayTime;
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  }
  event = {XR_TYPE_EVENT_DATA_BUFFER};
  REQUIRE(xg::xrPollEvent(instance, &event) == XR_SUCCESS);
  CHECK(event.type == XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB);
  auto &change = reinterpret_cast<XrEventDataDisplayRefreshRateChangedFB &>(event);
  CHECK(change.fromDisplayRefreshRate == doctest::Approx(90));
  CHECK(change.toDisplayRefreshRate == doctest::Approx(100));
  // Both the guest bridge and the standalone mock must pace the next wait at
  // BeginFrame. Waiting for EndFrame would deadlock a pipelined engine.
  struct FrameApi {
    PFN_xrWaitFrame wait;
    PFN_xrBeginFrame begin;
    PFN_xrEndFrame end;
  };
  for (auto api : {FrameApi{xg::xrWaitFrame, xg::xrBeginFrame, xg::xrEndFrame},
                   FrameApi{::xrWaitFrame, ::xrBeginFrame, ::xrEndFrame}}) {
    XrFrameState first{XR_TYPE_FRAME_STATE}, following{XR_TYPE_FRAME_STATE};
    REQUIRE(api.wait(session, nullptr, &first) == XR_SUCCESS);
    std::promise<void> entered;
    auto started = entered.get_future();
    auto waiting = std::async(std::launch::async, [&] {
      entered.set_value();
      return api.wait(session, nullptr, &following);
    });
    started.wait();
    CHECK(waiting.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout);
    const auto begun = api.begin(session, nullptr);
    const auto ready = waiting.wait_for(venture::test::hang_timeout);
    // Release a broken implementation before an assertion unwinds the future.
    if (XR_FAILED(begun) || ready != std::future_status::ready)
      xg::xrDestroySession(session);
    INFO("begin result=", begun, " pipelined waiter ready=", ready == std::future_status::ready);
    REQUIRE(begun == XR_SUCCESS);
    REQUIRE(ready == std::future_status::ready);
    REQUIRE(waiting.get() == XR_SUCCESS);
    CHECK(following.predictedDisplayTime > first.predictedDisplayTime);
    end.displayTime = first.predictedDisplayTime;
    REQUIRE(api.end(session, &end) == XR_SUCCESS);
    REQUIRE(api.begin(session, nullptr) == XR_SUCCESS);
    end.displayTime = following.predictedDisplayTime;
    REQUIRE(api.end(session, &end) == XR_SUCCESS);
  }
  MockXrScript restored{};
  ventureMockXrSetScript(&restored);
  auto static_info = sci;
  static_info.next = nullptr;
  static_info.createFlags = XR_SWAPCHAIN_CREATE_PROTECTED_CONTENT_BIT;
  XrSwapchain static_chain{};
  CHECK(xg::xrCreateSwapchain(session, &static_info, &static_chain) == XR_ERROR_FEATURE_UNSUPPORTED);
  static_info.createFlags = XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT;
  REQUIRE(xg::xrCreateSwapchain(session, &static_info, &static_chain) == XR_SUCCESS);
  std::uint32_t static_count{};
  REQUIRE(xg::xrEnumerateSwapchainImages(static_chain, 0, &static_count, nullptr) == XR_SUCCESS);
  CHECK(static_count == 1);
  XrSwapchainImageVulkanKHR static_image{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR};
  REQUIRE(xg::xrEnumerateSwapchainImages(static_chain, 1, &static_count,
      reinterpret_cast<XrSwapchainImageBaseHeader*>(&static_image)) == XR_SUCCESS);
  CHECK(static_image.image != VK_NULL_HANDLE);
  std::uint32_t static_index{};
  REQUIRE(xg::xrAcquireSwapchainImage(static_chain, nullptr, &static_index) == XR_SUCCESS);
  CHECK(static_index == 0);
  XrSwapchainImageWaitInfo static_wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
  REQUIRE(xg::xrWaitSwapchainImage(static_chain, &static_wait) == XR_SUCCESS);
  REQUIRE(xg::xrReleaseSwapchainImage(static_chain, nullptr) == XR_SUCCESS);
  CHECK(xg::xrAcquireSwapchainImage(static_chain, nullptr, &static_index) == XR_ERROR_CALL_ORDER_INVALID);
  XrReferenceSpaceCreateInfo static_space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
  static_space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
  static_space_info.poseInReferenceSpace.orientation.w = 1;
  XrSpace static_space{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &static_space_info, &static_space) == XR_SUCCESS);
  XrCompositionLayerQuad static_quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
  static_quad.space = static_space;
  static_quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
  static_quad.subImage.swapchain = static_chain;
  static_quad.subImage.imageRect.extent = {std::int32_t(static_info.width), std::int32_t(static_info.height)};
  static_quad.pose.orientation.w = 1;
  static_quad.size = {1, 1};
  const XrCompositionLayerBaseHeader* static_layers[]{reinterpret_cast<const XrCompositionLayerBaseHeader*>(&static_quad)};
  const auto static_quads_before = ventureMockXrStats().quad;
  for (int repeat = 0; repeat < 3; ++repeat) {
    REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    end.displayTime = frame.predictedDisplayTime;
    end.layerCount = 1; end.layers = static_layers;
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  }
  CHECK(ventureMockXrStats().quad == static_quads_before + 3);
  CHECK(xg::xrDestroySpace(static_space) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(static_chain) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  // Host chains stay parked for reuse until the session ends (dev_dump.cpp).
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(ventureMockXrStats().live_images == 0);
  for (const auto& image : images) CHECK(venture::vulkan::attachment_extent(image.image).width == 0);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("XR system-property output chains ignore unenabled nodes and retain bytes") {
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  struct Unknown {
    XrStructureType type;
    void* next;
    std::uint64_t payload;
  } unknown{static_cast<XrStructureType>(123456), nullptr, 0xabcdef};
  XrSystemColorSpacePropertiesFB color{XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB,
                                      &unknown, XR_COLOR_SPACE_REC2020_FB};
  XrSystemHandTrackingPropertiesEXT hands{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT,
                                        &color, 1234};
  XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES, &hands};
  REQUIRE(xg::xrGetSystemProperties(instance, venture::xr::host_xr().system,
                                    &properties) == XR_SUCCESS);
  CHECK(properties.systemId == venture::xr::host_xr().system);
  CHECK(properties.next == &hands);
  CHECK(hands.next == &color);
  CHECK(hands.supportsHandTracking == 1234);
  CHECK(color.next == &unknown);
  CHECK(color.colorSpace == XR_COLOR_SPACE_REC2020_FB);
  CHECK(unknown.type == static_cast<XrStructureType>(123456));
  CHECK(unknown.next == nullptr);
  CHECK(unknown.payload == 0xabcdef);
  unknown.next = &hands;
  CHECK(xg::xrGetSystemProperties(instance, venture::xr::host_xr().system,
                                  &properties) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("XR Android chains, GLES image copies, host-clock conversion and hands") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  xg::AndroidInit init{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR, nullptr, 0x1234, 0x5678};
  CHECK(xg::xrInitializeLoaderKHR(reinterpret_cast<XrLoaderInitInfoBaseHeaderKHR *>(&init)) ==
        XR_SUCCESS);
  const char *extensions[]{
      "XR_KHR_android_create_instance", "XR_KHR_opengl_es_enable", "XR_KHR_convert_timespec_time",
      "XR_EXT_hand_tracking",           "XR_FB_hand_tracking_aim", "XR_FB_hand_tracking_capsules",
      "XR_FB_hand_tracking_mesh",       "XR_FB_color_space",       "XR_KHR_locate_spaces",
      "XR_EXT_hand_joints_motion_range"};
  xg::AndroidInstance android{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR, nullptr, 0x1234, 0x5678};
  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO, &android};
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  ci.enabledExtensionCount = std::size(extensions);
  ci.enabledExtensionNames = extensions;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&ci, &instance) == XR_SUCCESS);
  XrSystemColorSpacePropertiesFB color{XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB};
  XrSystemHandTrackingPropertiesEXT hands{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT, &color};
  XrSystemProperties props{XR_TYPE_SYSTEM_PROPERTIES, &hands};
  REQUIRE(xg::xrGetSystemProperties(instance, venture::xr::host_xr().system, &props) == XR_SUCCESS);
  CHECK(hands.supportsHandTracking);
  CHECK(hands.next == &color);
  CHECK(color.colorSpace == XR_COLOR_SPACE_REC709_FB);
  XrBaseOutStructure unknown{static_cast<XrStructureType>(123456),
                             reinterpret_cast<XrBaseOutStructure*>(&hands)};
  props.next = &unknown;
  hands.supportsHandTracking = XR_FALSE;
  CHECK(xg::xrGetSystemProperties(instance, 1, &props) == XR_SUCCESS);
  CHECK(props.next == &unknown);
  CHECK(unknown.type == static_cast<XrStructureType>(123456));
  CHECK(unknown.next == reinterpret_cast<XrBaseOutStructure*>(&hands));
  CHECK(hands.supportsHandTracking == XR_TRUE);
  CHECK(hands.next == &color);
  xg::Timespec ts{venture::monotonic_ns() / 1'000'000'000, 123456789}, back{};
  XrTime time{};
  CHECK(xg::xrConvertTimespecTimeToTimeKHR(instance, &ts, &time) == XR_SUCCESS);
  CHECK(xg::xrConvertTimeToTimespecTimeKHR(instance, time, &back) == XR_SUCCESS);
  CHECK(back.sec == ts.sec);
  CHECK(back.nsec == ts.nsec);
  ts.nsec = 1'000'000'000;
  CHECK(xg::xrConvertTimespecTimeToTimeKHR(instance, &ts, &time) == XR_ERROR_TIME_INVALID);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &si, &session) == XR_SUCCESS);
  XrSwapchainCreateInfo sc{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  sc.format = 0x8058;
  sc.width = sc.height = 32;
  sc.arraySize = sc.sampleCount = sc.mipCount = sc.faceCount = 1;
  sc.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
  XrSwapchain chain{};
  XrSwapchainCreateInfoFoveationFB duplicateFoveation{XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB};
  duplicateFoveation.flags = UINT64_MAX;
  XrSwapchainCreateInfoFoveationFB disabledFoveation{XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB, &duplicateFoveation};
  disabledFoveation.flags = UINT64_MAX; // A disabled payload must never be read.
  struct UnknownSwapchainInfo {
    XrStructureType type;
    const void* next;
    std::uint64_t sentinel;
  } unknownSwapchain{static_cast<XrStructureType>(0x6fff1234), &disabledFoveation, UINT64_MAX};
  sc.next = &unknownSwapchain;
  duplicateFoveation.next = &unknownSwapchain;
  CHECK(xg::xrCreateSwapchain(session, &sc, &chain) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(chain == XR_NULL_HANDLE);
  duplicateFoveation.next = &hands; // Enabled hand properties have the wrong parent.
  CHECK(xg::xrCreateSwapchain(session, &sc, &chain) == XR_ERROR_VALIDATION_FAILURE);
  duplicateFoveation.next = nullptr;
  sc.width = sc.height = 0;  // OVRPlugin's unnegotiated space-warp swapchains: rejected, never sent to the host
  CHECK(xg::xrCreateSwapchain(session, &sc, &chain) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(chain == XR_NULL_HANDLE);
  sc.width = sc.height = 32;
  REQUIRE(xg::xrCreateSwapchain(session, &sc, &chain) == XR_SUCCESS);
  CHECK(sc.next == &unknownSwapchain);
  CHECK(unknownSwapchain.next == &disabledFoveation);
  CHECK(unknownSwapchain.sentinel == UINT64_MAX);
  CHECK(disabledFoveation.next == &duplicateFoveation);
  CHECK(disabledFoveation.flags == UINT64_MAX);
  CHECK(duplicateFoveation.next == nullptr);
  CHECK(duplicateFoveation.flags == UINT64_MAX);
  xg::GlesImage gl[3]{{XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR},
                      {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR},
                      {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR}};
  std::uint32_t count{};
  REQUIRE(xg::xrEnumerateSwapchainImages(
              chain, 3, &count, reinterpret_cast<XrSwapchainImageBaseHeader *>(gl)) == XR_SUCCESS);
  std::uint32_t acquired{};
  REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &acquired) == XR_SUCCESS);
  XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
  REQUIRE(xg::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
  REQUIRE(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
  CHECK(interop.last_texture == gl[acquired].image);
  CHECK(interop.copies == 1);
  // A blocked destination fence must not serialize unrelated OpenXR calls.
  REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &acquired) == XR_SUCCESS);
  REQUIRE(xg::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
  std::promise<void> copying, resume;
  auto copying_started = copying.get_future();
  auto resumed = resume.get_future().share();
  interop.before_copy = [&] { copying.set_value(); resumed.wait(); };
  auto release = std::async(std::launch::async, [&] {
    return xg::xrReleaseSwapchainImage(chain, nullptr);
  });
  copying_started.wait();
  auto query = std::async(std::launch::async, [&] {
    std::uint32_t images = 0;
    return xg::xrEnumerateSwapchainImages(chain, 0, &images, nullptr);
  });
  const auto query_ready = query.wait_for(venture::test::hang_timeout);
  // Never leave a test worker blocked if a lock regression occurs.
  if (query_ready != std::future_status::ready) resume.set_value();
  INFO("enumeration ready while destination copy is blocked=", query_ready == std::future_status::ready);
  CHECK(query_ready == std::future_status::ready);
  CHECK(query.get() == XR_SUCCESS);
  if (query_ready == std::future_status::ready) {
    CHECK(xg::xrDestroySwapchain(chain) == XR_ERROR_CALL_ORDER_INVALID);
    CHECK(xg::xrDestroySession(session) == XR_ERROR_CALL_ORDER_INVALID);
    resume.set_value();
  }
  CHECK(release.get() == XR_SUCCESS);
  interop.before_copy = {};

  auto pixel = interop.read_pixel();
  CHECK(pixel[0] == 64);
  CHECK((pixel[1] == 127 || pixel[1] == 128));
  CHECK(pixel[2] == 191);
  CHECK(pixel[3] == 255); // 0.5 maps to the UNORM midpoint 127.5.
  std::uint32_t indices[3]{};
  for (auto &index : indices)
    REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
  CHECK(xg::xrAcquireSwapchainImage(chain, nullptr, &acquired) == XR_ERROR_CALL_ORDER_INVALID);
  for (auto index : indices) {
    REQUIRE(xg::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
    CHECK(xg::xrWaitSwapchainImage(chain, &wait) == XR_ERROR_CALL_ORDER_INVALID);
    REQUIRE(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
    CHECK(interop.last_texture == gl[index].image);
  }
  XrReferenceSpaceCreateInfo ri{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
  ri.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
  ri.poseInReferenceSpace.orientation.w = 1;
  XrSpace local{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &ri, &local) == XR_SUCCESS);
  XrSpacesLocateInfo batch{XR_TYPE_SPACES_LOCATE_INFO, nullptr, local, time, 1, &local};
  XrSpaceLocationData location{};
  XrSpaceVelocityData speed{};
  XrSpaceVelocities speeds{XR_TYPE_SPACE_VELOCITIES, nullptr, 1, &speed};
  XrSpaceLocations batch_out{XR_TYPE_SPACE_LOCATIONS, &speeds, 1, &location};
  REQUIRE(xg::xrLocateSpacesKHR(session, &batch, &batch_out) == XR_SUCCESS);
  CHECK(location.locationFlags == 15);
  CHECK(speed.velocityFlags == 3);
  // OVRPlugin supplies this unrecognized optional structure. Its
  // presence must not disable the otherwise supported hand-tracking path.
  struct OptionalHandInfo {
    XrStructureType type;
    const void* next;
    std::uint64_t sentinel;
  } optionalHand{static_cast<XrStructureType>(1000539000), nullptr, 0xabcdef1234567890ULL};
  XrHandTrackerCreateInfoEXT hi{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT, &optionalHand, XR_HAND_LEFT_EXT,
                                XR_HAND_JOINT_SET_DEFAULT_EXT};
  XrHandTrackerEXT tracker{};
  // OVRPlugin 1.88 supplies this private, unrecognized next-chain node.
  XrBaseInStructure hand_hint{static_cast<XrStructureType>(1000294000), nullptr};
  hi.next = &hand_hint;
  hand_hint.next = &hand_hint;
  CHECK(xg::xrCreateHandTrackerEXT(session, &hi, &tracker) == XR_ERROR_VALIDATION_FAILURE);
  hand_hint.next = nullptr;
  REQUIRE(xg::xrCreateHandTrackerEXT(session, &hi, &tracker) == XR_SUCCESS);
  CHECK(hi.next == &hand_hint);
  CHECK(hand_hint.next == nullptr);
  REQUIRE(xg::xrDestroyHandTrackerEXT(tracker) == XR_SUCCESS);
  tracker = XR_NULL_HANDLE;
  hi.next = &optionalHand;
  optionalHand.next = &optionalHand;
  CHECK(xg::xrCreateHandTrackerEXT(session, &hi, &tracker) == XR_ERROR_VALIDATION_FAILURE);
  optionalHand.next = &hands; // Recognized, enabled, but wrong parent remains invalid.
  CHECK(xg::xrCreateHandTrackerEXT(session, &hi, &tracker) == XR_ERROR_VALIDATION_FAILURE);
  XrHandTrackingDataSourceInfoEXT disabledSource{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT};
  disabledSource.requestedDataSourceCount = UINT32_MAX; // Disabled payload must never be read.
  optionalHand.next = &disabledSource;
  disabledSource.next = &disabledSource;
  CHECK(xg::xrCreateHandTrackerEXT(session, &hi, &tracker) == XR_ERROR_VALIDATION_FAILURE);
  XrHandTrackingDataSourceInfoEXT duplicateSource{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT};
  duplicateSource.requestedDataSourceCount = UINT32_MAX;
  disabledSource.next = &duplicateSource;
  REQUIRE(xg::xrCreateHandTrackerEXT(session, &hi, &tracker) == XR_SUCCESS);
  CHECK(optionalHand.sentinel == 0xabcdef1234567890ULL);
  CHECK(hi.next == &optionalHand);
  CHECK(optionalHand.next == &disabledSource);
  CHECK(disabledSource.requestedDataSourceCount == UINT32_MAX);
  CHECK(disabledSource.next == &duplicateSource);
  CHECK(duplicateSource.requestedDataSourceCount == UINT32_MAX);
  CHECK(duplicateSource.next == nullptr);
  XrHandJointLocationEXT joints[26]{};
  XrHandTrackingCapsulesStateFB capsules{XR_TYPE_HAND_TRACKING_CAPSULES_STATE_FB};
  XrHandTrackingAimStateFB aim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB, &capsules};
  XrHandJointLocationsEXT locations{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, &aim, XR_FALSE, 26, joints};
  XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, nullptr, local, time};
  XrHandTrackingDataSourceStateEXT disabledState{XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT};
  disabledState.isActive = XR_TRUE;
  disabledState.dataSource = XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT;
  unknown.next = reinterpret_cast<XrBaseOutStructure*>(&disabledState);
  locations.next = &unknown;
  disabledState.next = &disabledState;
  CHECK(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_ERROR_VALIDATION_FAILURE);
  disabledState.next = &hands; // An enabled structure with the wrong parent is still invalid.
  CHECK(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_ERROR_VALIDATION_FAILURE);
  XrHandTrackingAimStateFB duplicateAim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
  duplicateAim.status = UINT64_MAX;
  capsules.next = &duplicateAim;
  disabledState.next = &aim;
  REQUIRE(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
  CHECK(locations.next == &unknown);
  CHECK(unknown.next == reinterpret_cast<XrBaseOutStructure*>(&disabledState));
  CHECK(disabledState.next == &aim);
  CHECK(disabledState.isActive == XR_TRUE);
  CHECK(disabledState.dataSource == XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT);
  CHECK(duplicateAim.status == UINT64_MAX);
  CHECK(duplicateAim.next == nullptr);
  locations.next = &aim;
  capsules.next = nullptr;
  REQUIRE(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
  CHECK(locations.isActive);
  CHECK((aim.status & XR_HAND_TRACKING_AIM_VALID_BIT_FB) != 0);
  // The first velocity buffer wins even if a later duplicate is invalid.
  XrHandJointVelocityEXT handSpeeds[XR_HAND_JOINT_COUNT_EXT]{};
  XrHandJointVelocitiesEXT ignoredSpeeds{XR_TYPE_HAND_JOINT_VELOCITIES_EXT};
  XrHandJointVelocitiesEXT firstSpeeds{XR_TYPE_HAND_JOINT_VELOCITIES_EXT, &ignoredSpeeds,
                                       XR_HAND_JOINT_COUNT_EXT, handSpeeds};
  capsules.next = &firstSpeeds;
  CHECK(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
  CHECK(firstSpeeds.next == &ignoredSpeeds);
  CHECK(ignoredSpeeds.jointCount == 0);
  CHECK(ignoredSpeeds.jointVelocities == nullptr);
  capsules.next = nullptr;
  std::array<XrBaseOutStructure, 64> ignoredNodes{};
  for (std::size_t i = 1; i < ignoredNodes.size(); ++i) ignoredNodes[i - 1].next = &ignoredNodes[i];
  locations.next = ignoredNodes.data();
  CHECK(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
  ignoredNodes.back().next = reinterpret_cast<XrBaseOutStructure*>(&aim);
  CHECK(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_ERROR_VALIDATION_FAILURE);
  locations.next = &aim;
  // XR_EXT_hand_joints_motion_range is accepted on this host without it; an invalid range is refused.
  XrHandJointsMotionRangeInfoEXT range{XR_TYPE_HAND_JOINTS_MOTION_RANGE_INFO_EXT, nullptr,
                                       XR_HAND_JOINTS_MOTION_RANGE_CONFORMING_TO_CONTROLLER_EXT};
  li.next = &range;
  CHECK(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
  CHECK(locations.isActive);
  XrHandJointsMotionRangeInfoEXT duplicateRange{XR_TYPE_HAND_JOINTS_MOTION_RANGE_INFO_EXT, nullptr,
                                                XrHandJointsMotionRangeEXT(9)};
  XrBaseInStructure futureRange{static_cast<XrStructureType>(0x7ffe1234),
                                reinterpret_cast<const XrBaseInStructure*>(&range)};
  li.next = &futureRange;
  range.next = &duplicateRange;
  CHECK(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
  CHECK(li.next == &futureRange);
  CHECK(range.next == &duplicateRange);
  duplicateRange.next = &futureRange;
  CHECK(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_ERROR_VALIDATION_FAILURE);
  range.next = nullptr;
  range.handJointsMotionRange = XrHandJointsMotionRangeEXT(9);
  CHECK(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_ERROR_VALIDATION_FAILURE);
  li.next = nullptr;
  CHECK(capsules.capsules[0].radius > 0);
  // Hand joints follow the scripted STAGE wrist and the caller's base space.
  MockXrScript positioned{};
  positioned.left_hand = {{0, 0, 1, 0}, {-0.2f, 1.3f, -0.4f}};
  ventureMockXrSetScript(&positioned);
  XrSpace stage{};
  ri.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
  REQUIRE(xg::xrCreateReferenceSpace(session, &ri, &stage) == XR_SUCCESS);
  li.baseSpace = stage;
  REQUIRE(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
  CHECK(joints[XR_HAND_JOINT_WRIST_EXT].pose.position.x == doctest::Approx(-0.2));
  CHECK(joints[XR_HAND_JOINT_WRIST_EXT].pose.position.y == doctest::Approx(1.3));
  CHECK(joints[XR_HAND_JOINT_INDEX_TIP_EXT].pose.position.x == doctest::Approx(-0.227));
  positioned.left_hand_joints = venture::xr::hand_model(true).joints;
  (*positioned.left_hand_joints)[XR_HAND_JOINT_INDEX_TIP_EXT].position.z = -0.07f;
  ventureMockXrSetScript(&positioned);
  REQUIRE(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
  CHECK(joints[XR_HAND_JOINT_INDEX_TIP_EXT].pose.position.z == doctest::Approx(-0.47));
  li.baseSpace = local;
  REQUIRE(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
  CHECK(joints[XR_HAND_JOINT_WRIST_EXT].pose.position.y == doctest::Approx(-0.3));
  positioned.hand_tracking_active = false;
  ventureMockXrSetScript(&positioned);
  REQUIRE(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
  CHECK_FALSE(locations.isActive);
  CHECK(joints[XR_HAND_JOINT_WRIST_EXT].locationFlags == 0);
  // The mock leaves an inactive hand's joints NaN; the guest sees neutral values.
  for (const auto& joint : joints) {
    CHECK(joint.pose.orientation.w == 1);
    CHECK(joint.pose.position.x == 0);
    CHECK(joint.radius == 0);
  }
  CHECK(xg::xrDestroySpace(stage) == XR_SUCCESS);
  XrHandTrackingMeshFB mesh{XR_TYPE_HAND_TRACKING_MESH_FB};
  CHECK(xg::xrGetHandMeshFB(tracker, &mesh) == XR_SUCCESS);
  CHECK(mesh.jointCountOutput == 26);
  CHECK(mesh.vertexCountOutput > 0);
  mesh.jointCapacityInput = 1;
  CHECK(xg::xrGetHandMeshFB(tracker, &mesh) == XR_SUCCESS); // another capacity is zero
  mesh.vertexCapacityInput = 1;
  mesh.indexCapacityInput = 1;
  CHECK(xg::xrGetHandMeshFB(tracker, &mesh) == XR_ERROR_SIZE_INSUFFICIENT);
  mesh.jointCapacityInput = mesh.jointCountOutput;
  mesh.vertexCapacityInput = mesh.vertexCountOutput;
  mesh.indexCapacityInput = 0;
  // All arrays may remain null in a size query, including ones with nonzero
  // capacities. A real Quest must accept the same enumeration contract.
  CHECK(xg::xrGetHandMeshFB(tracker, &mesh) == XR_SUCCESS);
  struct FutureMeshOutput {
    XrStructureType type;
    void* next;
    std::uint64_t untouched;
  } future{static_cast<XrStructureType>(0x7ffe1234), nullptr, 0x123456789abcdef0ull};
  mesh.next = &future;
  CHECK(xg::xrGetHandMeshFB(tracker, &mesh) == XR_SUCCESS);
  CHECK(mesh.next == &future);
  CHECK(future.type == static_cast<XrStructureType>(0x7ffe1234));
  CHECK(future.next == nullptr);
  CHECK(future.untouched == 0x123456789abcdef0ull);
  std::vector<XrPosef> bind(mesh.jointCountOutput);
  std::vector<float> radii(mesh.jointCountOutput);
  std::vector<XrHandJointEXT> parents(mesh.jointCountOutput);
  std::vector<XrVector3f> vertices(mesh.vertexCountOutput), normals(mesh.vertexCountOutput);
  std::vector<XrVector2f> uv(mesh.vertexCountOutput);
  std::vector<XrVector4sFB> blends(mesh.vertexCountOutput);
  std::vector<XrVector4f> weights(mesh.vertexCountOutput);
  std::vector<std::int16_t> mesh_indices(mesh.indexCountOutput);
  mesh.indexCapacityInput = mesh.indexCountOutput;
  mesh.jointBindPoses = bind.data(); mesh.jointRadii = radii.data(); mesh.jointParents = parents.data();
  mesh.vertexPositions = vertices.data(); mesh.vertexNormals = normals.data(); mesh.vertexUVs = uv.data();
  mesh.vertexBlendIndices = blends.data(); mesh.vertexBlendWeights = weights.data(); mesh.indices = mesh_indices.data();
  CHECK(xg::xrGetHandMeshFB(tracker, &mesh) == XR_SUCCESS);
  CHECK(bind[XR_HAND_JOINT_WRIST_EXT].orientation.w == doctest::Approx(1));
  // Every blend slot names a joint, weighted or not, as on Quest (Meta Spatial SDK reads all four).
  for (std::uint32_t v = 0; v < mesh.vertexCountOutput; ++v)
    for (auto index : {blends[v].x, blends[v].y, blends[v].z, blends[v].w})
      CHECK((index >= 0 && index < std::int16_t(mesh.jointCountOutput)));
  CHECK(future.untouched == 0x123456789abcdef0ull);
  MockXrScript lost{};
  lost.active = false;
  ventureMockXrSetScript(&lost);
  REQUIRE(xg::xrLocateHandJointsEXT(tracker, &li, &locations) == XR_SUCCESS);
  CHECK_FALSE(locations.isActive);
  CHECK((aim.status & XR_HAND_TRACKING_AIM_VALID_BIT_FB) == 0);
  MockXrScript active{};
  ventureMockXrSetScript(&active);
  CHECK(xg::xrDestroyHandTrackerEXT(tracker) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(local) == XR_SUCCESS);
  CHECK(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

namespace {
struct UnfocusedSync {
  void* previous = venture::xr::host_xr().get_instance_proc_addr;
  inline static PFN_xrGetInstanceProcAddr fallback{};
  static XrResult XRAPI_CALL sync(XrSession, const XrActionsSyncInfo*) { return XR_SESSION_NOT_FOCUSED; }
  static XrResult XRAPI_CALL get(XrInstance instance, const char* name, PFN_xrVoidFunction* out) {
    if (std::strcmp(name, "xrSyncActions") != 0) return fallback(instance, name, out);
    *out = reinterpret_cast<PFN_xrVoidFunction>(sync); return XR_SUCCESS;
  }
  UnfocusedSync() { fallback = reinterpret_cast<PFN_xrGetInstanceProcAddr>(previous); venture::xr::host_xr().get_instance_proc_addr = reinterpret_cast<void*>(get); }
  ~UnfocusedSync() { venture::xr::host_xr().get_instance_proc_addr = previous; }
};
struct EnableMenuChord {
  std::string previous;
  bool present;
  EnableMenuChord() : present(std::getenv("VENTURE_MENU_CHORD") != nullptr) {
    if (present) previous = std::getenv("VENTURE_MENU_CHORD");
#ifdef _WIN32
    _putenv_s("VENTURE_MENU_CHORD", "stick-clicks");
#else
    setenv("VENTURE_MENU_CHORD", "stick-clicks", 1);
#endif
    venture::environment::refresh();
    venture::xr::invalidate_host_procedures();
  }
  ~EnableMenuChord() {
#ifdef _WIN32
    _putenv_s("VENTURE_MENU_CHORD", present ? previous.c_str() : "");
#else
    if (present) setenv("VENTURE_MENU_CHORD", previous.c_str(), 1); else unsetenv("VENTURE_MENU_CHORD");
#endif
    venture::environment::refresh();
    venture::xr::invalidate_host_procedures();
  }
};
}
TEST_CASE("XR sampler extension dependencies and unsupported requests are rejected") {
  const char* names[]{"XR_FB_swapchain_update_state_vulkan"};
  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  ci.enabledExtensionCount = 1;
  ci.enabledExtensionNames = names;
  XrInstance instance{};
  CHECK(xg::xrCreateInstance(&ci, &instance) == XR_ERROR_EXTENSION_DEPENDENCY_NOT_ENABLED);
  names[0] = "XR_VENTURE_nonexistent";
  CHECK(xg::xrCreateInstance(&ci, &instance) == XR_ERROR_EXTENSION_NOT_PRESENT);
  CHECK(instance == XR_NULL_HANDLE);
}
TEST_CASE("XR Vulkan instance accepts both sampler declarations without GLES graphics") {
  const char* names[]{"XR_FB_swapchain_update_state", "XR_KHR_vulkan_enable",
    "XR_FB_swapchain_update_state_vulkan", "XR_FB_swapchain_update_state_opengl_es"};
  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  ci.enabledExtensionCount = 4; ci.enabledExtensionNames = names;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&ci, &instance) == XR_SUCCESS);
  CHECK_FALSE(venture::hle::openxr::enabled("XR_KHR_opengl_es_enable"));
  CHECK(venture::hle::openxr::enabled("XR_FB_swapchain_update_state_opengl_es"));
  REQUIRE(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}
TEST_CASE("XR sampler states match session bindings with base-only acceptance") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  auto& host = venture::xr::host_xr();
  struct Restore {
    venture::xr::HostXr& host;
    std::set<std::string> saved;
    ~Restore() { host.enabled_extensions = saved; }
  } restore{host, host.enabled_extensions};
  bool gles = false, sampler_extensions = true;
  SUBCASE("Vulkan session, both sampler extensions") { gles = false; }
  SUBCASE("Vulkan session, base extension only") { gles = false; sampler_extensions = false; }
  SUBCASE("GLES session, both sampler extensions") { gles = true; }
  SUBCASE("GLES session, base extension only") { gles = true; sampler_extensions = false; }
  const char* extensions[]{"XR_FB_swapchain_update_state", "XR_KHR_opengl_es_enable",
    "XR_KHR_vulkan_enable", "XR_FB_swapchain_update_state_opengl_es", "XR_FB_swapchain_update_state_vulkan"};
  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  ci.enabledExtensionCount = sampler_extensions ? 5 : 3; ci.enabledExtensionNames = extensions;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&ci, &instance) == XR_SUCCESS);
  xg::GlesBinding gl_binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  auto& gpu = venture::gfx::gpu_device();
  XrGraphicsBindingVulkanKHR vk_binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr,
    gpu.instance, gpu.physical_device, gpu.device, gpu.queue_family, gpu.queue_index};
  XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, gles ? static_cast<const void*>(&gl_binding) : &vk_binding,
    0, host.system};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &si, &session) == XR_SUCCESS);
  CHECK(venture::hle::openxr::state().gles == gles);
  XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
  sci.format = gles ? 0x8058 : VK_FORMAT_R8G8B8A8_UNORM;
  sci.width = sci.height = 32;
  sci.sampleCount = sci.faceCount = sci.arraySize = sci.mipCount = 1;
  XrSwapchain chain{}, second{};
  REQUIRE(xg::xrCreateSwapchain(session, &sci, &chain) == XR_SUCCESS);
  REQUIRE(xg::xrCreateSwapchain(session, &sci, &second) == XR_SUCCESS);
  // Creation must initialize application texture defaults for base-only guests.
  CHECK(interop.sampler_updates == (gles ? 2u : 0u));
  if (gles) {
    CHECK(interop.last_sampler.minFilter == 0x2601);
    CHECK(interop.last_sampler.wrapModeS == 0x812f);
    CHECK(interop.last_sampler.swizzleAlpha == 0x1906);
    CHECK(interop.last_sampler.maxAnisotropy == 1);
  }
  // Materialize the lazily allocated host resources for the forwarding part
  // of this test. Before presentation, sampler state belongs to the guest.
  for (auto value : {chain, second}) {
    std::uint32_t index{};
    REQUIRE(xg::xrAcquireSwapchainImage(value, nullptr, &index) == XR_SUCCESS);
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    REQUIRE(xg::xrWaitSwapchainImage(value, &wait) == XR_SUCCESS);
    REQUIRE(xg::xrReleaseSwapchainImage(value, nullptr) == XR_SUCCESS);
  }
  venture::hle::openxr::FrameSwapchains submitted;
  submitted.insert(chain);
  submitted.insert(second);
  REQUIRE(venture::hle::openxr::prepare_swapchains(submitted) == XR_SUCCESS);
  auto header = [](auto& s) { return reinterpret_cast<XrSwapchainStateBaseHeaderFB*>(&s); };
  XrSwapchainStateSamplerVulkanFB vk = venture::xr::default_sampler();
  XrSwapchainStateSamplerOpenGLESFB gl{XR_TYPE_SWAPCHAIN_STATE_SAMPLER_OPENGL_ES_FB};
  REQUIRE(xg::xrGetSwapchainStateFB(chain, gles ? header(gl) : header(vk)) == XR_SUCCESS);
  // Mismatched structs are rejected with both sampler extensions or only the base.
  CHECK(xg::xrGetSwapchainStateFB(chain, gles ? header(vk) : header(gl)) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(xg::xrUpdateSwapchainFB(chain, gles ? header(vk) : header(gl)) == XR_ERROR_VALIDATION_FAILURE);
  for (auto name : {"XR_FB_swapchain_update_state_vulkan", "XR_FB_swapchain_update_state_opengl_es"})
    venture::hle::openxr::state().enabled.erase(name);
  CHECK(xg::xrGetSwapchainStateFB(chain, gles ? header(vk) : header(gl)) == XR_ERROR_VALIDATION_FAILURE);
  CHECK(xg::xrUpdateSwapchainFB(chain, gles ? header(vk) : header(gl)) == XR_ERROR_VALIDATION_FAILURE);
  auto exercise = [&]<class T>(T sampler) {
    constexpr bool is_gl = std::is_same_v<T, XrSwapchainStateSamplerOpenGLESFB>;
    REQUIRE(xg::xrGetSwapchainStateFB(chain, header(sampler)) == XR_SUCCESS);
    CHECK(sampler.minFilter == (is_gl ? 0x2601 : VK_FILTER_LINEAR));
    CHECK(sampler.maxAnisotropy == 1);
    CHECK(sampler.swizzleAlpha == (is_gl ? 0x1906 : VK_COMPONENT_SWIZZLE_IDENTITY));
    CHECK(sampler.wrapModeS == (is_gl ? 0x812f : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE));
    auto fresh = sampler;
    REQUIRE(xg::xrGetSwapchainStateFB(second, header(fresh)) == XR_SUCCESS);
    CHECK(fresh.maxAnisotropy == 1);
    auto fields = [](const T& s) {
      auto common = std::tuple{s.type, s.next, s.minFilter, s.magFilter, s.wrapModeS, s.wrapModeT,
        s.swizzleRed, s.swizzleGreen, s.swizzleBlue, s.swizzleAlpha, s.maxAnisotropy,
        s.borderColor.r, s.borderColor.g, s.borderColor.b, s.borderColor.a};
      if constexpr (is_gl) return common;
      else return std::tuple_cat(common, std::tuple{s.mipmapMode});
    };
    for (bool forward : {false, true}) {
      if (forward) {
        host.enabled_extensions.insert("XR_FB_swapchain_update_state");
        host.enabled_extensions.insert("XR_FB_swapchain_update_state_vulkan");
      } else host.enabled_extensions.erase("XR_FB_swapchain_update_state_vulkan");
      if constexpr (is_gl) {
        sampler.minFilter = 0x2703; sampler.magFilter = 0x2600;
        sampler.wrapModeS = 0x2901; sampler.wrapModeT = 0x8370;
        sampler.swizzleRed = 1; sampler.swizzleGreen = 0;
        sampler.swizzleBlue = 0x1906; sampler.swizzleAlpha = 0x1903;
      } else {
        sampler.minFilter = VK_FILTER_NEAREST; sampler.magFilter = VK_FILTER_LINEAR;
        sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sampler.wrapModeS = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        sampler.wrapModeT = VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        sampler.swizzleRed = VK_COMPONENT_SWIZZLE_ONE; sampler.swizzleGreen = VK_COMPONENT_SWIZZLE_ZERO;
        sampler.swizzleBlue = VK_COMPONENT_SWIZZLE_A; sampler.swizzleAlpha = VK_COMPONENT_SWIZZLE_R;
      }
      sampler.maxAnisotropy = 8; sampler.borderColor = {.5f, .6f, .7f, .8f};
      REQUIRE(xg::xrUpdateSwapchainFB(chain, header(sampler)) == XR_SUCCESS);
      auto got = fresh;
      REQUIRE(xg::xrGetSwapchainStateFB(chain, header(got)) == XR_SUCCESS);
      CHECK(fields(got) == fields(sampler));
      XrSwapchainStateSamplerVulkanFB native{XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB};
      REQUIRE(venture::xr::host_call<PFN_xrGetSwapchainStateFB, "xrGetSwapchainStateFB">(venture::hle::openxr::presented_handle(venture::hle::openxr::state().swapchains.at(chain)), header(native)) == XR_SUCCESS);
      CHECK(native.maxAnisotropy == (forward ? 8 : 1));
      if (forward) {
        CHECK(native.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR);
        CHECK(native.wrapModeT == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT);
        CHECK(native.swizzleRed == VK_COMPONENT_SWIZZLE_ONE);
        CHECK(native.swizzleAlpha == VK_COMPONENT_SWIZZLE_R);
        CHECK(native.borderColor.a == sampler.borderColor.a);
        REQUIRE(venture::xr::host_call<PFN_xrGetSwapchainStateFB, "xrGetSwapchainStateFB">(venture::hle::openxr::presented_handle(venture::hle::openxr::state().swapchains.at(second)), header(native)) == XR_SUCCESS);
        CHECK(native.maxAnisotropy == 1); // unrelated swapchain retains its own sampler
        MockXrScript script{}; script.sampler_update_result = XR_ERROR_RUNTIME_FAILURE;
        ventureMockXrSetScript(&script);
        auto failed = sampler; failed.maxAnisotropy = 16;
        CHECK(xg::xrUpdateSwapchainFB(chain, header(failed)) == XR_ERROR_RUNTIME_FAILURE);
        REQUIRE(xg::xrGetSwapchainStateFB(chain, header(got)) == XR_SUCCESS);
        CHECK(fields(got) == fields(sampler));
        if constexpr (is_gl) CHECK(interop.last_sampler.maxAnisotropy == 8);
        script.sampler_update_result = XR_SUCCESS; ventureMockXrSetScript(&script);
      }
      if constexpr (is_gl) {
        CHECK(interop.last_sampler.swizzleAlpha == sampler.swizzleAlpha);
        CHECK_FALSE(interop.sampler_textures.empty());
        interop.sampler_result = XR_ERROR_GRAPHICS_DEVICE_INVALID;
        CHECK(xg::xrUpdateSwapchainFB(chain, header(sampler)) == XR_ERROR_GRAPHICS_DEVICE_INVALID);
        interop.sampler_result = XR_SUCCESS;
        auto bad = sampler; bad.magFilter = 0x2703;
        CHECK(xg::xrUpdateSwapchainFB(chain, header(bad)) == XR_ERROR_VALIDATION_FAILURE);
      }
      auto invalid = sampler;
      if constexpr (is_gl) invalid.swizzleBlue = 999;
      else invalid.swizzleBlue = VkComponentSwizzle(-1);
      CHECK(xg::xrUpdateSwapchainFB(chain, header(invalid)) == XR_ERROR_VALIDATION_FAILURE);
      invalid = sampler;
      invalid.maxAnisotropy = std::numeric_limits<float>::quiet_NaN();
      CHECK(xg::xrUpdateSwapchainFB(chain, header(invalid)) == XR_ERROR_VALIDATION_FAILURE);
      invalid = sampler; invalid.next = &vk;
      CHECK(xg::xrGetSwapchainStateFB(chain, header(invalid)) == XR_ERROR_VALIDATION_FAILURE);
      CHECK(xg::xrUpdateSwapchainFB(chain, header(invalid)) == XR_ERROR_VALIDATION_FAILURE);
      // Sampler sub-extensions remain absent throughout these round trips.
      CHECK_FALSE(venture::hle::openxr::enabled("XR_FB_swapchain_update_state_vulkan"));
      CHECK_FALSE(venture::hle::openxr::enabled("XR_FB_swapchain_update_state_opengl_es"));
    }
    venture::hle::openxr::state().enabled.erase("XR_FB_swapchain_update_state");
    CHECK(xg::xrGetSwapchainStateFB(chain, header(sampler)) == XR_ERROR_FUNCTION_UNSUPPORTED);
    CHECK(xg::xrUpdateSwapchainFB(chain, header(sampler)) == XR_ERROR_FUNCTION_UNSUPPORTED);
  };
  if (gles) exercise(gl); else exercise(vk);
  CHECK(xg::xrGetSwapchainStateFB(chain, gles ? header(vk) : header(gl)) == XR_ERROR_FUNCTION_UNSUPPORTED);
  REQUIRE(xg::xrDestroySwapchain(second) == XR_SUCCESS);
  REQUIRE(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  REQUIRE(xg::xrDestroySession(session) == XR_SUCCESS);
  REQUIRE(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR GLES sampler conversion covers every filter wrap and swizzle") {
  venture::xr::SamplerOpenGLES gl;
  XrSwapchainStateSamplerVulkanFB vk{};
  for (auto filter : {0x2600u, 0x2601u, 0x2700u, 0x2701u, 0x2702u, 0x2703u}) {
    gl.minFilter = filter;
    REQUIRE(venture::xr::gles_sampler(gl, vk));
    CHECK(vk.minFilter == ((filter == 0x2600 || filter == 0x2700 || filter == 0x2702) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR));
    CHECK(vk.mipmapMode == ((filter == 0x2702 || filter == 0x2703) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST));
  }
  for (const auto [gl_wrap, vk_wrap] : {
      std::pair{0x2901u, VK_SAMPLER_ADDRESS_MODE_REPEAT},
      std::pair{0x8370u, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT},
      std::pair{0x812fu, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE},
      std::pair{0x812du, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER}}) {
    gl.wrapModeS = gl.wrapModeT = gl_wrap;
    REQUIRE(venture::xr::gles_sampler(gl, vk));
    CHECK(vk.wrapModeS == vk_wrap); CHECK(vk.wrapModeT == vk_wrap);
  }
  for (const auto [gl_swizzle, vk_swizzle] : {
      std::pair{0u, VK_COMPONENT_SWIZZLE_ZERO}, std::pair{1u, VK_COMPONENT_SWIZZLE_ONE},
      std::pair{0x1903u, VK_COMPONENT_SWIZZLE_R}, std::pair{0x1904u, VK_COMPONENT_SWIZZLE_G},
      std::pair{0x1905u, VK_COMPONENT_SWIZZLE_B}, std::pair{0x1906u, VK_COMPONENT_SWIZZLE_A}}) {
    gl.swizzleRed = gl.swizzleGreen = gl.swizzleBlue = gl.swizzleAlpha = gl_swizzle;
    REQUIRE(venture::xr::gles_sampler(gl, vk));
    CHECK(vk.swizzleRed == vk_swizzle); CHECK(vk.swizzleGreen == vk_swizzle);
    CHECK(vk.swizzleBlue == vk_swizzle); CHECK(vk.swizzleAlpha == vk_swizzle);
  }
}

TEST_CASE("XR GLES cubic sampler enums remain cubic on the Vulkan host") {
  venture::xr::SamplerOpenGLES gl;
  gl.magFilter = 0x9139;
  for (auto filter : {0x9139u, 0x913au, 0x913bu}) {
    gl.minFilter = filter;
    XrSwapchainStateSamplerVulkanFB vk{};
    REQUIRE(venture::xr::gles_sampler(gl, vk));
    CHECK(vk.minFilter == VK_FILTER_CUBIC_EXT); CHECK(vk.magFilter == VK_FILTER_CUBIC_EXT);
    CHECK(vk.mipmapMode == (filter == 0x913b ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST));
  }
}

namespace {
// A host runtime offering XR_FB_space_warp: the mock lists it and the host
// connection treats it as enabled for the duration.
struct SpaceWarpHost {
  bool available = venture::xr::host_xr().available_extensions.contains("XR_FB_space_warp");
  bool enabled = venture::xr::host_xr().enabled_extensions.contains("XR_FB_space_warp");
  SpaceWarpHost() {
    set("1");
    venture::xr::host_xr().available_extensions.emplace("XR_FB_space_warp", 2);
    venture::xr::host_xr().enabled_extensions.insert("XR_FB_space_warp");
  }
  ~SpaceWarpHost() {
    set("");
    if (!available) venture::xr::host_xr().available_extensions.erase("XR_FB_space_warp");
    if (!enabled) venture::xr::host_xr().enabled_extensions.erase("XR_FB_space_warp");
  }
  static void set(const char* value) {
#ifdef _WIN32
    _putenv_s("VENTURE_MOCK_SPACE_WARP", value);
#else
    if (*value) setenv("VENTURE_MOCK_SPACE_WARP", value, 1); else unsetenv("VENTURE_MOCK_SPACE_WARP");
#endif
    venture::environment::refresh();
    ventureMockXrRefreshEnvironment();
  }
};
}  // namespace

// One stereo frame whose projection views carry XrCompositionLayerSpaceWarpInfoFB;
// returns how many views reached the host with the node.
static std::uint32_t space_warp_frame(bool negotiated, bool validate_full_rate = false,
                                     std::uint32_t explicit_depth_order = 0, bool invalid_depth = false) {
  std::vector<const char*> extensions{"XR_KHR_vulkan_enable2"};
  if (negotiated) extensions.push_back("XR_FB_space_warp");
  if (explicit_depth_order) extensions.push_back("XR_KHR_composition_layer_depth");
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions.data();
  create.enabledExtensionCount = std::uint32_t(extensions.size());
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  XrSystemSpaceWarpPropertiesFB warp{XR_TYPE_SYSTEM_SPACE_WARP_PROPERTIES_FB};
  XrSystemProperties system{XR_TYPE_SYSTEM_PROPERTIES, &warp};
  REQUIRE(xg::xrGetSystemProperties(instance, venture::xr::host_xr().system, &system) == XR_SUCCESS);
  CHECK(warp.next == nullptr);
  CHECK((warp.recommendedMotionVectorImageRectWidth > 0) == negotiated);
  CHECK((warp.recommendedMotionVectorImageRectHeight > 0) == negotiated);
  auto& gpu = venture::gfx::gpu_device();
  XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr, gpu.instance,
      gpu.physical_device, gpu.device, gpu.queue_family, gpu.queue_index};
  XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, venture::xr::host_xr().system};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &sessionInfo, &session) == XR_SUCCESS);
  std::uint32_t count{};
  REQUIRE(xg::xrEnumerateSwapchainFormats(session, 0, &count, nullptr) == XR_SUCCESS);
  std::vector<std::int64_t> formats(count);
  REQUIRE(xg::xrEnumerateSwapchainFormats(session, count, &count, formats.data()) == XR_SUCCESS);
  // Desktop runtimes list the motion-vector format with or without depth (HITMAN
  // ends with an invalid image when its motion chain is refused).
  CHECK(std::ranges::count(formats, VK_FORMAT_R16G16B16A16_SFLOAT) == 1);
  // Vulkan guests always see Quest's depth formats, whatever the host lists (the
  // mock lists none here without space warp); unoffered chains stay the guest's.
  for (auto depth : {VK_FORMAT_D16_UNORM, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT})
    CHECK(std::ranges::count(formats, depth) == 1);
  auto swapchain = [&](std::int64_t format, XrSwapchainUsageFlags usage, std::uint32_t size) {
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO, nullptr, 0, usage, format, 1, size, size, 1, 2, 1};
    XrSwapchain chain{};
    REQUIRE(xg::xrCreateSwapchain(session, &info, &chain) == XR_SUCCESS);
    return chain;
  };
  const auto mv_size = negotiated ? warp.recommendedMotionVectorImageRectWidth : 64;
  auto color = swapchain(VK_FORMAT_R8G8B8A8_SRGB, XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT, 64);
  auto motion = swapchain(VK_FORMAT_R16G16B16A16_SFLOAT, XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT, mv_size);
  // Quest's depth format; where the GPU attaches no D24S8 (RADV), Venture backs it with a D32S8 chain.
  // A host listing neither (SteamVR on AMD) still gets OVRPlugin's D24S8 request.
  const auto depth_format = std::ranges::count(formats, VK_FORMAT_D24_UNORM_S8_UINT) ||
                                    !std::ranges::count(formats, VK_FORMAT_D32_SFLOAT_S8_UINT)
      ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
  auto depth = swapchain(depth_format, XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, mv_size);
  XrReferenceSpaceCreateInfo spaceInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace local{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &spaceInfo, &local) == XR_SUCCESS);
  auto poll = [&] {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
  };
  poll();
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  poll();
  XrCompositionLayerSpaceWarpInfoFB infos[2]{{XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB},
                                             {XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB}};
  XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                           {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  XrCompositionLayerDepthInfoKHR depths[2]{};
  const XrExtent2Di mv_extent{std::int32_t(mv_size), std::int32_t(mv_size)};
  for (std::uint32_t eye = 0; eye < 2; ++eye) {
    infos[eye].motionVectorSubImage = {motion, {{0, 0}, mv_extent}, eye};
    infos[eye].depthSubImage = {depth, {{0, 0}, mv_extent}, eye};
    infos[eye].appSpaceDeltaPose.orientation.w = 1;
    infos[eye].maxDepth = 1;
    infos[eye].nearZ = 0.1f;
    infos[eye].farZ = 100;
    views[eye].next = &infos[eye];
    views[eye].pose.orientation.w = 1;
    views[eye].fov = {-0.5f, 0.5f, 0.5f, -0.5f};
    views[eye].subImage = {color, {{0, 0}, {64, 64}}, eye};
    if (explicit_depth_order) {
      depths[eye] = {XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR, nullptr,
          infos[eye].depthSubImage, 0, 1, 0.1f, 100};
      if (explicit_depth_order == 1) {
        depths[eye].next = &infos[eye];
        views[eye].next = &depths[eye];
      } else {
        infos[eye].next = &depths[eye];
      }
    }
  }
  XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 0, local, 2, views};
  const auto* layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
  const auto before = ventureMockXrStats().space_warp;
  XrBaseInStructure unknown{XR_STRUCTURE_TYPE_MAX_ENUM,
      reinterpret_cast<const XrBaseInStructure*>(views[0].next)};
  if (validate_full_rate) views[0].next = &unknown;
  const auto depth_before = ventureMockXrStats().projection_depth;
  XrFrameState timing{XR_TYPE_FRAME_STATE};
  REQUIRE(xg::xrWaitFrame(session, nullptr, &timing) == XR_SUCCESS);
  if (validate_full_rate) CHECK(timing.predictedDisplayPeriod == 8'333'333);
  REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
  for (auto chain : {color, motion, depth}) {
    std::uint32_t index{};
    REQUIRE(xg::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    REQUIRE(xg::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
    REQUIRE(xg::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
  }
  XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, timing.predictedDisplayTime,
                     XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 1, &layer};
  if (validate_full_rate) {
    // Motion payloads are unused on full-rate hosts; malformed orientation,
    // flags or motion subimage must not reject valid color/depth submission.
    for (auto& info : infos) {
      info.appSpaceDeltaPose.orientation = {};
      info.motionVectorSubImage.imageArrayIndex = 99;
      info.layerFlags = 2;
      if (invalid_depth) info.nearZ = info.farZ;
    }
  }
  CHECK(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  if (validate_full_rate) {
    CHECK(ventureMockXrStats().projection_depth - depth_before == (invalid_depth ? 0 : 2));
    CHECK(infos[0].depthSubImage.swapchain == depth);
    CHECK(infos[0].motionVectorSubImage.imageArrayIndex == 99);
    CHECK(infos[0].layerFlags == 2);
    CHECK(infos[0].appSpaceDeltaPose.orientation.w == 0);
  }
  const auto forwarded = ventureMockXrStats().space_warp - before;
  CHECK(views[0].next == (validate_full_rate ? static_cast<const void*>(&unknown) : &infos[0]));
  for (auto chain : {color, motion, depth}) REQUIRE(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  REQUIRE(xg::xrDestroySpace(local) == XR_SUCCESS);
  REQUIRE(xg::xrDestroySession(session) == XR_SUCCESS);
  REQUIRE(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  return forwarded;
}

TEST_CASE("XR offers Vulkan guests D24 depth chains on hosts that attach only D32") {
  // Unity's space warp ends the session unless D24S8 is offered; RADV has none.
  struct Radv {
    std::string previous;
    bool present = false;
    Radv() {
      if (const auto* value = venture::environment::getenv("VENTURE_MOCK_DEPTH_FORMATS")) { previous = value; present = true; }
      set("radv");
      venture::vulkan::force_depth_alias(true);
    }
    ~Radv() {
      venture::vulkan::force_depth_alias(false);
      set(present ? previous.c_str() : "");
    }
    static void set(const char* value) {
#ifdef _WIN32
      _putenv_s("VENTURE_MOCK_DEPTH_FORMATS", value);
#else
      if (*value) setenv("VENTURE_MOCK_DEPTH_FORMATS", value, 1);
      else unsetenv("VENTURE_MOCK_DEPTH_FORMATS");
#endif
      venture::environment::refresh();
      ventureMockXrRefreshEnvironment();
    }
  } radv;
  const char* extensions[]{"XR_KHR_vulkan_enable2"};
  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  ci.enabledExtensionCount = std::size(extensions);
  ci.enabledExtensionNames = extensions;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&ci, &instance) == XR_SUCCESS);
  venture::test::VulkanDevice gpu;
  if (venture::vulkan::host_depth_format(gpu.physical, VK_FORMAT_D24_UNORM_S8_UINT) != VK_FORMAT_D32_SFLOAT_S8_UINT) {
    xg::xrDestroyInstance(instance);
    return;
  }
  XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr,
      gpu.instance, gpu.physical, gpu.device, gpu.family, 0};
  XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, venture::xr::host_xr().system};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &si, &session) == XR_SUCCESS);
  std::uint32_t count{};
  REQUIRE(xg::xrEnumerateSwapchainFormats(session, 0, &count, nullptr) == XR_SUCCESS);
  std::vector<std::int64_t> formats(count);
  REQUIRE(xg::xrEnumerateSwapchainFormats(session, count, &count, formats.data()) == XR_SUCCESS);
  const auto listed = [&](VkFormat f) { return std::find(formats.begin(), formats.end(), f) != formats.end(); };
  CHECK(listed(VK_FORMAT_D32_SFLOAT_S8_UINT));
  CHECK(listed(VK_FORMAT_D24_UNORM_S8_UINT));
  CHECK(listed(VK_FORMAT_X8_D24_UNORM_PACK32));
  XrSwapchainCreateInfo create{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  create.usageFlags = XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  create.format = VK_FORMAT_D24_UNORM_S8_UINT;
  create.width = create.height = 64;
  create.sampleCount = create.faceCount = create.mipCount = 1;
  create.arraySize = 2;
  XrSwapchain chain{};
  REQUIRE(xg::xrCreateSwapchain(session, &create, &chain) == XR_SUCCESS);
  REQUIRE(xg::xrEnumerateSwapchainImages(chain, 0, &count, nullptr) == XR_SUCCESS);
  CHECK(count > 0);
  CHECK(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("XR keeps a depth chain the host has no format for, and leaves its depth out of host frames") {
  // Vampire: The Masquerade - Justice (OVRPlugin) asks for D24S8 depth chains
  // without checking the list; SteamVR on an RX 5700 XT offers no D24S8 or
  // D32S8, refused them, and every frame then failed: a black screen.
  struct NoStencil {
    std::string previous;
    bool present = false;
    NoStencil() {
      if (const auto* value = venture::environment::getenv("VENTURE_MOCK_DEPTH_FORMATS")) { previous = value; present = true; }
      set("nostencil");
    }
    ~NoStencil() { set(present ? previous.c_str() : ""); }
    static void set(const char* value) {
#ifdef _WIN32
      _putenv_s("VENTURE_MOCK_DEPTH_FORMATS", value);
#else
      if (*value) setenv("VENTURE_MOCK_DEPTH_FORMATS", value, 1);
      else unsetenv("VENTURE_MOCK_DEPTH_FORMATS");
#endif
      venture::environment::refresh();
      ventureMockXrRefreshEnvironment();
    }
  } host;
  const auto depth_before = ventureMockXrStats().projection_depth;
  CHECK(space_warp_frame(false, false, 2) == 0);
  CHECK(ventureMockXrStats().projection_depth == depth_before);
}

TEST_CASE("XR space warp forwards only when the host offers it and the guest enables it") {
  // Payload negotiation is independent of descriptor support. Advertise the
  // auxiliary formats even in the unnegotiated-payload case below.
  struct Formats {
    Formats() { MockXrScript script; script.depth_formats = true; ventureMockXrSetScript(&script); }
    ~Formats() { MockXrScript script; ventureMockXrSetScript(&script); }
  } formats;
  std::uint32_t count{};
  auto advertised = [&] {
    REQUIRE(xg::xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr) == XR_SUCCESS);
    std::vector<XrExtensionProperties> properties(count, {XR_TYPE_EXTENSION_PROPERTIES});
    REQUIRE(xg::xrEnumerateInstanceExtensionProperties(nullptr, count, &count, properties.data()) == XR_SUCCESS);
    for (const auto& p : properties)
      if (std::string_view(p.extensionName) == "XR_FB_space_warp") return true;
    return false;
  };
  // OVRPlugin attaches space-warp info to its projection views without
  // enabling the extension; the frame must succeed and the host never sees it.
  CHECK(advertised() == ox::full_rate_composition());
  CHECK(space_warp_frame(false) == 0);
  SpaceWarpHost host;
  REQUIRE(advertised());
  CHECK(space_warp_frame(false) == 0);
  CHECK(space_warp_frame(true) == 2);
}

TEST_CASE("XR native-rate motion inputs preserve cadence, depth and guest structures") {
  struct Experiment {
    std::string previous_formats;
    bool formats_present = false;
    Experiment() {
      if (const auto* value = venture::environment::getenv("VENTURE_MOCK_DEPTH_FORMATS")) {
        previous_formats = value; formats_present = true;
      }
      formats("1");
      MockXrScript script;
      script.display_period = 8'333'333;
      ventureMockXrSetScript(&script);
    }
    ~Experiment() {
      formats(formats_present ? previous_formats.c_str() : "");
      MockXrScript script;
      ventureMockXrSetScript(&script);
    }
    static void formats(const char* value) {
#ifdef _WIN32
      _putenv_s("VENTURE_MOCK_DEPTH_FORMATS", value);
#else
      if (*value) setenv("VENTURE_MOCK_DEPTH_FORMATS", value, 1);
      else unsetenv("VENTURE_MOCK_DEPTH_FORMATS");
#endif
      venture::environment::refresh();
      ventureMockXrRefreshEnvironment();
    }
  } experiment;
  REQUIRE_FALSE(venture::xr::host_xr().enabled_extensions.contains("XR_FB_space_warp"));
  REQUIRE(venture::xr::host_xr().enabled_extensions.contains("XR_KHR_composition_layer_depth"));
  REQUIRE(venture::hle::openxr::capabilities().contains("XR_FB_space_warp"));
  REQUIRE(venture::hle::openxr::capabilities().contains("XR_FB_foveation_vulkan") ==
          venture::hle::openxr::full_rate_composition());
  // The native host sees ordinary depth, no unsupported mobile structure.
  CHECK(space_warp_frame(true, true) == 0);
  CHECK(space_warp_frame(true, true, 1) == 0);
  CHECK(space_warp_frame(true, true, 2) == 0);
  CHECK(space_warp_frame(true, true, 0, true) == 0);
}

TEST_CASE("XR_META_vulkan_swapchain_create_info flags become core swapchain usage") {
  XrVulkanSwapchainCreateInfoMETA meta{XR_TYPE_VULKAN_SWAPCHAIN_CREATE_INFO_META};
  meta.additionalCreateFlags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  meta.additionalUsageFlags = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                              VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
  XrSwapchainUsageFlags usage = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
  CHECK(ox::guest::vulkan_swapchain_flags(meta, usage) == XR_SUCCESS);
  CHECK(usage == (XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT |
                  XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT |
                  XR_SWAPCHAIN_USAGE_INPUT_ATTACHMENT_BIT_KHR));
  // Without negotiated density maps, a subsampled request keeps full-rate images.
  meta.additionalCreateFlags = VK_IMAGE_CREATE_SUBSAMPLED_BIT_EXT | VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  meta.additionalUsageFlags = 0;
  usage = 0;
  CHECK(ox::guest::vulkan_swapchain_flags(meta, usage) == XR_SUCCESS);
  CHECK(usage == XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT);
  // No core usage expresses other create flags, such as sparse binding.
  meta.additionalCreateFlags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT;
  CHECK(ox::guest::vulkan_swapchain_flags(meta, usage) == XR_ERROR_FEATURE_UNSUPPORTED);
  meta.additionalCreateFlags = 0;
  meta.additionalUsageFlags = VK_IMAGE_USAGE_FRAGMENT_DENSITY_MAP_BIT_EXT;
  CHECK(ox::guest::vulkan_swapchain_flags(meta, usage) == XR_ERROR_FEATURE_UNSUPPORTED);
}


TEST_CASE("XR host swapchains keep input-attachment usage through the host extension") {
  // Monado refuses the usage bit unless XR_KHR_swapchain_usage_input_attachment_bit is enabled
  // (HITMAN's eye chains), and so does the mock.
  const char* extensions[]{"XR_KHR_vulkan_enable2"};
  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  ci.enabledExtensionCount = std::size(extensions);
  ci.enabledExtensionNames = extensions;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&ci, &instance) == XR_SUCCESS);
  CHECK(venture::xr::host_xr().enabled_extensions.contains("XR_KHR_swapchain_usage_input_attachment_bit"));
  venture::test::VulkanDevice gpu;
  XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr,
      gpu.instance, gpu.physical, gpu.device, gpu.family, 0};
  XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, venture::xr::host_xr().system};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &si, &session) == XR_SUCCESS);
  XrSwapchainCreateInfo create{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  create.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT |
                      XR_SWAPCHAIN_USAGE_INPUT_ATTACHMENT_BIT_KHR;
  create.format = VK_FORMAT_R8G8B8A8_SRGB;
  create.width = create.height = 64;
  create.sampleCount = create.faceCount = create.mipCount = 1;
  create.arraySize = 2;
  XrSwapchain host{};
  REQUIRE(venture::xr::create_host_swapchain(venture::xr::session().handle, create, &host) == XR_SUCCESS);
  CHECK((create.usageFlags & XR_SWAPCHAIN_USAGE_INPUT_ATTACHMENT_BIT_KHR));
  CHECK(::xrDestroySwapchain(host) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}

TEST_CASE("XR startup preserves host render requests and discarded-frame semantics") {
  struct Timing {
    std::string delay, pulse, completion;
    bool had_delay = false, had_pulse = false, had_completion = false;
    static void set(const char* key, const char* value) {
#ifdef _WIN32
      _putenv_s(key, value);
#else
      if (*value) setenv(key, value, 1); else unsetenv(key);
#endif
      venture::environment::refresh();
      ventureMockXrRefreshEnvironment();
    }
    Timing() {
      if (auto value = std::getenv("VENTURE_MOCK_SESSION_EVENT_STEP_MS")) { delay = value; had_delay = true; }
      if (auto value = std::getenv("VENTURE_MOCK_INITIAL_RENDER_PULSE")) { pulse = value; had_pulse = true; }
      if (auto value = std::getenv("VENTURE_MOCK_REQUIRE_INITIAL_END_FRAME")) { completion = value; had_completion = true; }
      set("VENTURE_MOCK_REQUIRE_INITIAL_END_FRAME", "1");
      set("VENTURE_MOCK_SESSION_EVENT_STEP_MS", "5");
      set("VENTURE_MOCK_INITIAL_RENDER_PULSE", "1");
    }
    ~Timing() {
      set("VENTURE_MOCK_REQUIRE_INITIAL_END_FRAME", had_completion ? completion.c_str() : "");
      set("VENTURE_MOCK_SESSION_EVENT_STEP_MS", had_delay ? delay.c_str() : "");
      set("VENTURE_MOCK_INITIAL_RENDER_PULSE", had_pulse ? pulse.c_str() : "");
      MockXrScript script;
      ventureMockXrSetScript(&script);
      venture::xr::install_xr_images(nullptr);
    }
  } timing;
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  MockXrScript script;
  script.display_period = 8'333'333;
  ventureMockXrSetScript(&script);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &info, &session) == XR_SUCCESS);
  auto poll = [&](XrSessionState wanted) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
      XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
      const auto result = xg::xrPollEvent(instance, &event);
      if (result == XR_SUCCESS && event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
        const auto state = reinterpret_cast<const XrEventDataSessionStateChanged&>(event).state;
        if (state == wanted) return true;
        if (int(state) > int(wanted)) return false;
      } else if (result != XR_EVENT_UNAVAILABLE && result != XR_SUCCESS) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  };
  REQUIRE(poll(XR_SESSION_STATE_READY));
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  auto frame = [&](bool renderable) {
    XrFrameState next{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &next) == XR_SUCCESS);
    CHECK(bool(next.shouldRender) == renderable);
    CHECK(next.predictedDisplayPeriod == script.display_period);
    CHECK(next.predictedDisplayTime > 0);
    CHECK(venture::xr::session().pending_frame.shouldRender == next.shouldRender);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, next.predictedDisplayTime,
                      XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 0, nullptr};
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  };
  SUBCASE("one invalid host period cannot become the shortest period for this session") {
    Timing::set("VENTURE_MOCK_INITIAL_RENDER_PULSE", "");
    script.display_period = 1;
    ventureMockXrSetScript(&script);
    frame(true);
    const auto& lead = venture::xr::session().lead;
    CHECK_FALSE(lead.host_valid);
    CHECK(lead.base_period_ns == 0);
    script.display_period = 8'333'333;
    ventureMockXrSetScript(&script);
    REQUIRE(poll(XR_SESSION_STATE_SYNCHRONIZED));
    REQUIRE(poll(XR_SESSION_STATE_VISIBLE));
    REQUIRE(poll(XR_SESSION_STATE_FOCUSED));
    frame(true);
    CHECK(lead.host_valid);
    CHECK(lead.base_period_ns == script.display_period);
  }
  SUBCASE("delayed event delivery does not suppress the native render request") {
    Timing::set("VENTURE_MOCK_INITIAL_RENDER_PULSE", "");
    frame(true);
    CHECK(venture::xr::session().state == XR_SESSION_STATE_READY);
    REQUIRE(poll(XR_SESSION_STATE_SYNCHRONIZED));
    frame(true);
    REQUIRE(poll(XR_SESSION_STATE_VISIBLE));
    frame(true);
    REQUIRE(poll(XR_SESSION_STATE_FOCUSED));
    frame(true);
  }
  SUBCASE("normally completed startup frames") {
    // The host's first wait really emits a pulse while READY, before the
    // application consumes any SYNCHRONIZED/VISIBLE/FOCUSED events.
    const auto waits_before = ventureMockXrStats().waits;
    frame(true);
    CHECK(ventureMockXrStats().waits == waits_before + 1);
    CHECK(venture::xr::session().state == XR_SESSION_STATE_READY);
    REQUIRE(poll(XR_SESSION_STATE_SYNCHRONIZED));
    frame(false);
    REQUIRE(poll(XR_SESSION_STATE_VISIBLE));
    frame(true);
    REQUIRE(poll(XR_SESSION_STATE_FOCUSED));
    frame(true);
    script.should_render = false;
    ventureMockXrSetScript(&script);
    frame(false); // Visibility never turns a real host false into true.
  }
  SUBCASE("discarded startup frames still let the compositor synchronize") {
    const auto ends_before = ventureMockXrStats().ends;
    const auto frames_before = venture::xr::session().frame_index;
    XrFrameState first{XR_TYPE_FRAME_STATE}, second{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &first) == XR_SUCCESS);
    CHECK(first.shouldRender); // The real host request wins even while READY.
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    // With no completed frame, the host really does stay READY.
    XrEventDataBuffer unavailable{XR_TYPE_EVENT_DATA_BUFFER};
    CHECK(xg::xrPollEvent(instance, &unavailable) == XR_EVENT_UNAVAILABLE);
    REQUIRE(xg::xrWaitFrame(session, nullptr, &second) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_FRAME_DISCARDED);
    CHECK(ventureMockXrStats().ends == ends_before + 1);
    CHECK(venture::xr::session().frame_index == frames_before); // No fake guest frame.
    REQUIRE(poll(XR_SESSION_STATE_SYNCHRONIZED));
    REQUIRE(poll(XR_SESSION_STATE_VISIBLE));
    REQUIRE(poll(XR_SESSION_STATE_FOCUSED));
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, second.predictedDisplayTime,
                      XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 0, nullptr};
    REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    CHECK(ventureMockXrStats().ends == ends_before + 2);
    CHECK(venture::xr::session().frame_index == frames_before + 1);
    frame(true);
    // A visible compositor keeps its ordinary discard contract: no blank
    // host completion replaces the previously displayed image.
    const auto visible_ends = ventureMockXrStats().ends;
    XrFrameState visible_first{XR_TYPE_FRAME_STATE}, visible_second{XR_TYPE_FRAME_STATE};
    REQUIRE(xg::xrWaitFrame(session, nullptr, &visible_first) == XR_SUCCESS);
    REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    REQUIRE(xg::xrWaitFrame(session, nullptr, &visible_second) == XR_SUCCESS);
    CHECK(xg::xrBeginFrame(session, nullptr) == XR_FRAME_DISCARDED);
    CHECK(ventureMockXrStats().ends == visible_ends);
    end.displayTime = visible_second.predictedDisplayTime;
    CHECK(xg::xrEndFrame(session, &end) == XR_SUCCESS);
  }
  REQUIRE(xg::xrRequestExitSession(session) == XR_SUCCESS);
  REQUIRE(poll(XR_SESSION_STATE_STOPPING));
  CHECK(xg::xrEndSession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
}
// The shared device is created through XR_KHR_vulkan_enable2. The Oculus PC
// runtime does not add its own extensions there and later called through a null
// Vulkan entry point in host xrDestroySwapchain (Job Simulator, Beat Saber on
// Meta Link). The mock behaves the same; Venture must enable the runtime's
// legacy enable lists itself, minus names this Vulkan does not list. Run as its
// own process (xr_vulkan_legacy_requirements), before anything creates the device.
TEST_CASE("XR shared Vulkan device enables the runtime's legacy enable requirements") {
  const char* device_list = venture::environment::getenv("VENTURE_MOCK_VULKAN_DEVICE_EXTENSIONS");
  const char* instance_list = venture::environment::getenv("VENTURE_MOCK_VULKAN_INSTANCE_EXTENSIONS");
  if (!device_list || !instance_list) {
    MESSAGE("runs in the dedicated legacy Vulkan tests");
    return;
  }
  auto& gpu = venture::gfx::gpu_device();
  REQUIRE(gpu.device);
  CHECK(venture::gfx::gpu_device_through_xr());
  auto get = gpu.get_instance_proc_addr;
  auto enumerate_device = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
      get(gpu.instance, "vkEnumerateDeviceExtensionProperties"));
  auto enumerate_instance = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
      get(nullptr, "vkEnumerateInstanceExtensionProperties"));
  REQUIRE(enumerate_device);
  REQUIRE(enumerate_instance);
  std::uint32_t count = 0;
  REQUIRE(enumerate_device(gpu.physical_device, nullptr, &count, nullptr) == VK_SUCCESS);
  std::vector<VkExtensionProperties> device_available(count);
  REQUIRE(enumerate_device(gpu.physical_device, nullptr, &count, device_available.data()) == VK_SUCCESS);
  REQUIRE(enumerate_instance(nullptr, &count, nullptr) == VK_SUCCESS);
  std::vector<VkExtensionProperties> instance_available(count);
  REQUIRE(enumerate_instance(nullptr, &count, instance_available.data()) == VK_SUCCESS);
  auto check = [](const char* list, const std::vector<VkExtensionProperties>& available,
                  const std::vector<std::string>& enabled) {
    std::size_t supported = 0;
    std::istringstream stream(list);
    for (std::string name; stream >> name;) {
      const bool offered = std::ranges::any_of(available, [&](const auto& e) { return name == e.extensionName; });
      const bool on = std::ranges::find(enabled, name) != enabled.end();
      INFO(name);
      CHECK(on == offered);
      supported += offered;
    }
    return supported;
  };
  CHECK(check(device_list, device_available, venture::gfx::enabled_gpu_device_extensions()) > 0);
  CHECK(check(instance_list, instance_available, venture::gfx::enabled_gpu_instance_extensions()) > 0);
}

namespace {
// The launcher's Display settings as the runtime receives them; empty restores the default.
struct DisplaySettingsEnv {
  DisplaySettingsEnv(const char* resolution, const char* rate) { set(resolution, rate); }
  ~DisplaySettingsEnv() { set("", ""); }
  static void set(const char* resolution, const char* rate) {
#ifdef _WIN32
    _putenv_s("VENTURE_RESOLUTION", resolution);
    _putenv_s("VENTURE_FRAME_RATE", rate);
#else
    if (*resolution) setenv("VENTURE_RESOLUTION", resolution, 1); else unsetenv("VENTURE_RESOLUTION");
    if (*rate) setenv("VENTURE_FRAME_RATE", rate, 1); else unsetenv("VENTURE_FRAME_RATE");
#endif
    venture::environment::refresh();
  }
};
}  // namespace

TEST_CASE("desktop mirror settings and crop axis") {
  using venture::xr::MirrorMode;
  CHECK(venture::xr::parse_mirror_mode("cropped") == MirrorMode::cropped);
  CHECK(venture::xr::parse_mirror_mode("full") == MirrorMode::full);
  CHECK(venture::xr::parse_mirror_mode("off") == MirrorMode::off);
  CHECK(venture::xr::parse_mirror_mode("") == MirrorMode::off);
  CHECK(venture::xr::parse_mirror_mode("1") == MirrorMode::off);
  float x = 0, y = 0;
  // A Quest 3 left eye looks further outward than inward: its axis sits right of centre.
  venture::xr::mirror_axis({-0.907f, 0.716f, 0.873f, -0.873f}, x, y);
  CHECK(x == doctest::Approx(1.28 / (1.28 + 0.87)).epsilon(0.01));
  CHECK(y == doctest::Approx(0.5));
  venture::xr::mirror_axis({}, x, y);
  CHECK(x == 0.5f);
  CHECK(y == 0.5f);
  // The right eye mirrors it: its axis sits left of centre.
  venture::xr::mirror_axis({-0.716f, 0.907f, 0.873f, -0.873f}, x, y);
  CHECK(x == doctest::Approx(0.87 / (1.28 + 0.87)).epsilon(0.01));
}
TEST_CASE("the desktop mirror shows the chosen eye of the first projection layer") {
  CHECK(venture::xr::parse_mirror_eye("left") == 0);
  CHECK(venture::xr::parse_mirror_eye("right") == 1);
  CHECK(venture::xr::parse_mirror_eye("") == 0);
  CHECK(venture::xr::parse_mirror_eye("both") == 0);
  CHECK(venture::xr::mirror_view(2, 1) == 1);
  CHECK(venture::xr::mirror_view(1, 1) == 0);  // a mono projection's only view
  const auto left_chain = reinterpret_cast<XrSwapchain>(std::uintptr_t{0x10});
  const auto right_chain = reinterpret_cast<XrSwapchain>(std::uintptr_t{0x20});
  XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                            {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  views[0].subImage = {left_chain, {{0, 0}, {1680, 1760}}, 0};
  views[0].fov = {-0.907f, 0.716f, 0.873f, -0.873f};
  views[1].subImage = {right_chain, {{0, 0}, {1680, 1760}}, 1};
  views[1].fov = {-0.716f, 0.907f, 0.873f, -0.873f};
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
  XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
  projection.viewCount = 2;
  projection.views = views;
  XrCompositionLayerProjection later = projection;
  later.views = nullptr;
  const XrCompositionLayerBaseHeader* layers[] = {
      reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad),
      reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection),
      reinterpret_cast<const XrCompositionLayerBaseHeader*>(&later)};
  namespace hx = venture::hle::openxr;
  const auto left = hx::mirror_eye(layers, 0), right = hx::mirror_eye(layers, 1);
  REQUIRE(left);
  REQUIRE(right);
  CHECK(left->sub.swapchain == left_chain);
  CHECK(left->fov.angleLeft == -0.907f);
  CHECK(right->sub.swapchain == right_chain);
  CHECK(right->sub.imageArrayIndex == 1);
  // The crop centres on the mirrored eye's own axis.
  CHECK(right->fov.angleLeft == -0.716f);
  CHECK(right->fov.angleRight == 0.907f);
  projection.viewCount = 1;
  CHECK(hx::mirror_eye(layers, 1)->sub.swapchain == left_chain);
  CHECK_FALSE(hx::mirror_eye(std::span(layers, 1), 0));
}
TEST_CASE("XR Android display covers both eyes with a Quest's panel headroom") {
  using venture::xr::android_display_size;
  // Quest 3: 1680x1760 eyes on 2064x2208 panels (4128x2208 display); close to 5/4.
  auto size = android_display_size({1680, 1760});
  CHECK(size.width == 4200);
  CHECK(size.height == 2200);
  // A PC VR eye larger than 1920x1080 (Star Wars: Tales from the Galaxy's Edge
  // drew only the bottom-left 1920x1080 of its 2800x2864 eye): the display
  // covers the eye and the rows an engine rounds it up by.
  size = android_display_size({2800, 2856});
  CHECK(size.width == 7000);
  CHECK(size.height == 3570);
  CHECK(size.height >= 2864);
  // Odd sides round up to even pixels.
  size = android_display_size({2801, 1001});
  CHECK(size.width == 2 * 3502);
  CHECK(size.height == 1252);
  // No host views: the previous fixed window.
  size = android_display_size({});
  CHECK(size.width == 1920);
  CHECK(size.height == 1080);
}
TEST_CASE("XR display overrides parse the launcher's settings, clamp sizes and pick only listed rates") {
  using venture::xr::parse_display_override;
  auto o = parse_display_override("1680x1760", "90");
  CHECK(o.width == 1680);
  CHECK(o.height == 1760);
  CHECK(o.rate == doctest::Approx(90));
  o = parse_display_override("150%", "runtime");
  CHECK(o.pixel_scale == doctest::Approx(1.5));
  CHECK(o.rate == 0);
  for (const char* bad : {"", "runtime", "x", "15x1760", "1680x", "1680x99999", "5%", "500%", "abc%", "1680x1760x2"})
    CHECK_FALSE(parse_display_override(bad, "").resizes());
  for (const char* bad : {"", "runtime", "quest3", "10", "5000", "90hz", "nan"})
    CHECK(parse_display_override("", bad).rate == 0);

  // Recommended 2000x2400, at most 2000x2400.
  XrViewConfigurationView host{XR_TYPE_VIEW_CONFIGURATION_VIEW, nullptr, 2000, 2000, 2400, 2400, 1, 1};
  // A percent scales the pixel count: each side by its square root.
  auto size = venture::xr::override_view_size(parse_display_override("50%", ""), host);
  CHECK(size.width == 1414);
  CHECK(size.height == 1697);
  // Clamped to the maximum, keeping the aspect ratio.
  size = venture::xr::override_view_size(parse_display_override("200%", ""), host);
  CHECK(size.width == 2000);
  CHECK(size.height == 2400);
  size = venture::xr::override_view_size(parse_display_override("4000x2000", ""), host);
  CHECK(size.width == 2000);
  CHECK(size.height == 1000);
  size = venture::xr::override_view_size(parse_display_override("1680x1760", ""), host);
  CHECK(size.width == 1680);
  CHECK(size.height == 1760);

  const float rates[]{72, 90, 120.0001f};
  CHECK(venture::xr::supported_override_rate(120, rates, 3) == doctest::Approx(120.0001f));
  CHECK(venture::xr::supported_override_rate(90, rates, 3) == doctest::Approx(90));
  CHECK_FALSE(venture::xr::supported_override_rate(144, rates, 3));
  CHECK_FALSE(venture::xr::supported_override_rate(0, rates, 3));
  CHECK_FALSE(venture::xr::supported_override_rate(90, nullptr, 0));
}

TEST_CASE("XR display overrides resize the views a game sees and record the host's display") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  // The host connection recorded the mock's views for the launcher.
  REQUIRE(venture::xr::host_xr().instance);
  const auto recorded = venture::library::load_host_display(venture::paths::data_dir());
  REQUIRE(recorded);
  CHECK(recorded->width == 1024);
  CHECK(recorded->height == 1024);
  CHECK(recorded->max_width == 4096);
  CHECK(recorded->max_height == 4096);

  const char* extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  auto views = [&] {
    std::array<XrViewConfigurationView, 2> out{};
    out.fill({XR_TYPE_VIEW_CONFIGURATION_VIEW});
    std::uint32_t count = 0;
    const auto type = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    REQUIRE(xg::xrEnumerateViewConfigurationViews(instance, venture::xr::host_xr().system, type, 0, &count,
                                                  nullptr) == XR_SUCCESS);
    REQUIRE(count == 2);
    REQUIRE(xg::xrEnumerateViewConfigurationViews(instance, venture::xr::host_xr().system, type, 2, &count,
                                                  out.data()) == XR_SUCCESS);
    CHECK(out[0].recommendedImageRectWidth == out[1].recommendedImageRectWidth);
    // The recommendation is also the maximum, following the Display setting.
    CHECK(out[0].maxImageRectWidth == out[0].recommendedImageRectWidth);
    CHECK(out[0].maxImageRectHeight == out[0].recommendedImageRectHeight);
    return std::pair{out[0].recommendedImageRectWidth, out[0].recommendedImageRectHeight};
  };
  CHECK(views() == std::pair{1024u, 1024u});
  {
    DisplaySettingsEnv env("150%", "");
    CHECK(views() == std::pair{1254u, 1254u});
  }
  {
    DisplaySettingsEnv env("1680x1760", "");
    CHECK(views() == std::pair{1680u, 1760u});
  }
  {
    DisplaySettingsEnv env("8192x4096", "");
    CHECK(views() == std::pair{4096u, 2048u});
  }
  {
    DisplaySettingsEnv env("not-a-size", "");
    CHECK(views() == std::pair{1024u, 1024u});
  }
  CHECK(views() == std::pair{1024u, 1024u});
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR eye scale learns a multiplier, confirms it and stops for fixed-size games") {
  namespace es = venture::xr::eye_scale;
  const VkExtent2D target{2800, 2856};
  // Uncompensated, rendering 1.2x of the target: learned, compensated next time.
  auto first = es::learn(std::nullopt, 1, target, target, {3360, 3427});
  CHECK(first.state == es::State::learned);
  CHECK(first.multiplier == doctest::Approx(1.2).epsilon(0.01));
  CHECK(es::compensation_for(first) == doctest::Approx(1.2).epsilon(0.01));
  // Told 1/1.2 of the target, it renders the target: confirmed, still compensated.
  const VkExtent2D told{2333, 2380};
  auto second = es::learn(first, first.multiplier, told, target, {2800, 2856});
  CHECK(second.state == es::State::confirmed);
  CHECK(es::compensation_for(second) == doctest::Approx(1.2).epsilon(0.01));
  // A game that keeps 3360x3427 whatever it is told is fixed: no compensation.
  auto fixed = es::learn(first, first.multiplier, told, target, {3360, 3427});
  CHECK(fixed.state == es::State::fixed);
  CHECK(es::compensation_for(fixed) == 1);
  // A bundled multiplier (no earlier eye) that misses the target is relearned, not fixed.
  es::Record seeded;
  seeded.multiplier = 1.6;
  seeded.state = es::State::learned;
  auto relearned = es::learn(seeded, 1.6, {1750, 1785}, target, {2450, 2499});
  CHECK(relearned.state == es::State::learned);
  CHECK(relearned.multiplier == doctest::Approx(1.4).epsilon(0.01));
  // At or below the size it is told: nothing to compensate.
  CHECK(es::compensation_for(es::learn(std::nullopt, 1, target, target, {2800, 2864})) == 1);
  CHECK(es::compensation_for(es::learn(std::nullopt, 1, target, target, {2000, 2040})) == 1);
  // Within 10% (rounding, padding, quantized scales) counts as the target.
  const auto close = es::learn(std::nullopt, 1, target, target, {3024, 3080});
  CHECK(close.state == es::State::native);
  CHECK(es::compensation_for(close) == 1);
  // The bundled table seeds H3VR2 from its debug report.
  const auto h3 = es::bundled("com.rustltd.h3vr2");
  REQUIRE(h3);
  CHECK(h3->multiplier == doctest::Approx(1.6));
  CHECK(es::compensation_for(*h3) == doctest::Approx(1.6));
  CHECK_FALSE(es::bundled("com.example.unknown"));
}

TEST_CASE("XR eye scale tells a compensated game less and keeps the target as its maximum") {
  namespace es = venture::xr::eye_scale;
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  struct Reset { ~Reset() { venture::xr::eye_scale::reset_for_tests(); } } reset;
  const auto learned = venture::paths::data_dir() / "eye-scale.json";
  std::filesystem::remove(learned);
  // The mock recommends 1024x1024; H3VR2's bundled multiplier is 1.6.
  es::begin("com.rustltd.h3vr2");
  CHECK(es::compensation() == doctest::Approx(1.6));
  XrViewConfigurationView views[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
  std::uint32_t count = 0;
  REQUIRE(xrEnumerateViewConfigurationViews(venture::xr::host_xr().instance, venture::xr::host_xr().system,
                                            XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &count, views) == XR_SUCCESS);
  venture::xr::apply_display_override(views, count);
  CHECK(views[0].recommendedImageRectWidth == 640);
  CHECK(views[0].recommendedImageRectHeight == 640);
  CHECK(views[0].maxImageRectWidth == 1024);
  const auto eye = venture::xr::reported_eye();
  CHECK(eye.told.width == 640);
  CHECK(eye.target.width == 1024);
  // Rendering 1.6x of what it was told reaches the target: confirmed and recorded.
  es::observe(eye.told, eye.target, {1024, 1024});
  REQUIRE(std::filesystem::exists(learned));
  const auto all = venture::paths::read_json(learned);
  CHECK(all["com.rustltd.h3vr2"]["state"] == "confirmed");
  CHECK(!all["com.rustltd.h3vr2"].contains("version"));
  // Off tells the target and keeps learning.
#ifdef _WIN32
  _putenv_s("VENTURE_EYE_SCALE", "off");
#else
  setenv("VENTURE_EYE_SCALE", "off", 1);
#endif
  venture::environment::refresh();
  es::begin("com.rustltd.h3vr2");
  CHECK(es::compensation() == 1);
#ifdef _WIN32
  _putenv_s("VENTURE_EYE_SCALE", "");
#else
  unsetenv("VENTURE_EYE_SCALE");
#endif
  venture::environment::refresh();
  std::filesystem::remove(learned);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR recommends a compensated game the target as its render size, not the size it was told") {
  // H3VR2 allocates 1.6x the size it is told and renders the recommended layer
  // resolution into that allocation; answering the told size drew 900x990 of 1440x1584.
  namespace es = venture::xr::eye_scale;
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  struct Reset { ~Reset() { venture::xr::eye_scale::reset_for_tests(); } } reset;
  const auto learned = venture::paths::data_dir() / "eye-scale.json";
  std::filesystem::remove(learned);
  es::begin("com.rustltd.h3vr2");
  REQUIRE(es::compensation() == doctest::Approx(1.6));
  const char* extensions[]{"XR_KHR_opengl_es_enable", "XR_META_recommended_layer_resolution"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 2;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
      XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
  XrSpace space{};
  REQUIRE(xg::xrCreateReferenceSpace(session, &space_info, &space) == XR_SUCCESS);
  // Told 640x640 of the mock's 1024x1024; the game allocates 1.6x that.
  const auto eye = venture::xr::reported_eye();
  CHECK(eye.told.width == 640);
  XrSwapchainCreateInfo image_info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  image_info.format = 0x8058;
  image_info.width = image_info.height = 1024;
  image_info.arraySize = 2;
  image_info.sampleCount = image_info.mipCount = image_info.faceCount = 1;
  image_info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
  XrSwapchain chain{};
  REQUIRE(xg::xrCreateSwapchain(session, &image_info, &chain) == XR_SUCCESS);
  XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                           {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  views[0].subImage.swapchain = views[1].subImage.swapchain = chain;
  XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 0, space, 2, views};
  XrRecommendedLayerResolutionGetInfoMETA info{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_GET_INFO_META,
      nullptr, reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection), 1};
  XrRecommendedLayerResolutionMETA out{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META};
  REQUIRE(xg::xrGetRecommendedLayerResolutionMETA(session, &info, &out) == XR_SUCCESS);
  CHECK(out.isValid == XR_TRUE);
  CHECK(out.recommendedImageDimensions.width == 1024);
  CHECK(out.recommendedImageDimensions.height == 1024);
  CHECK(xg::xrDestroySwapchain(chain) == XR_SUCCESS);
  CHECK(xg::xrDestroySpace(space) == XR_SUCCESS);
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  std::filesystem::remove(learned);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("XR frame rate setting switches to a listed host rate, keeps the host's otherwise and caps hosts without rates") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char* extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionNames = extensions;
  create.enabledExtensionCount = 1;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &session_info, &session) == XR_SUCCESS);
  auto poll = [&](XrSessionState wanted) {
    bool seen = false;
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xg::xrPollEvent(instance, &event) == XR_SUCCESS) {
      if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED &&
          reinterpret_cast<XrEventDataSessionStateChanged &>(event).state == wanted)
        seen = true;
      event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    return seen;
  };
  REQUIRE(poll(XR_SESSION_STATE_READY));
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, 0, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 0, nullptr};
  // Runs `frames` frames; returns the last frame state and the mean display interval.
  auto run = [&](int frames) {
    XrFrameState frame{XR_TYPE_FRAME_STATE};
    XrTime first = 0;
    for (int i = 0; i < frames; ++i) {
      REQUIRE(xg::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
      if (!i) first = frame.predictedDisplayTime;
      REQUIRE(xg::xrBeginFrame(session, nullptr) == XR_SUCCESS);
      end.displayTime = frame.predictedDisplayTime;
      REQUIRE(xg::xrEndFrame(session, &end) == XR_SUCCESS);
    }
    return std::pair{frame, frames > 1 ? double(frame.predictedDisplayTime - first) / (frames - 1) : 0.0};
  };
  // Stops and begins the session again so the setting applies.
  auto restart = [&] {
    ventureMockXrRestartSession();
    REQUIRE(poll(XR_SESSION_STATE_STOPPING));
    REQUIRE(xg::xrEndSession(session) == XR_SUCCESS);
    REQUIRE(poll(XR_SESSION_STATE_READY));
    REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  };
  REQUIRE(xg::xrBeginSession(session, &begin) == XR_SUCCESS);
  run(2);
  {
    // A host listing 72/90/144 Hz (at 144): a listed rate is requested once.
    RefreshHost host;
    DisplaySettingsEnv env("", "90");
    restart();
    CHECK(RefreshHost::requests == 1);
    CHECK(venture::xr::session().cap.period_ns == 0);
    run(2);
    // Its own rate needs no request; an unlisted one keeps it and the session runs on.
    DisplaySettingsEnv::set("", "144");
    restart();
    CHECK(RefreshHost::requests == 1);
    DisplaySettingsEnv::set("", "100");
    restart();
    CHECK(RefreshHost::requests == 1);
    CHECK(venture::xr::session().cap.period_ns == 0);
    run(3);
    const auto recorded = venture::library::load_host_display(venture::paths::data_dir());
    REQUIRE(recorded);
    CHECK(recorded->rate == doctest::Approx(144));
    CHECK(recorded->rates == std::vector<double>{72, 90, 144});
  }
  {
    // A host without refresh rates (the mock, 90 Hz) paces the game to the setting.
    DisplaySettingsEnv env("", "45");
    restart();
    CHECK(venture::xr::session().cap.period_ns == 22'222'222);
    run(4);  // past the mock's prediction from before the restart
    const auto [frame, interval] = run(5);
    CHECK(frame.predictedDisplayPeriod == 22'222'222);
    CHECK(interval >= 18e6);
    // Above the host's rate there is nothing to cap: the host's period stays.
    DisplaySettingsEnv::set("", "240");
    restart();
    CHECK(run(2).first.predictedDisplayPeriod == 11'111'111);
  }
  restart();
  CHECK(venture::xr::session().cap.period_ns == 0);
  const auto [frame, interval] = run(4);
  CHECK(frame.predictedDisplayPeriod == 11'111'111);
  CHECK(interval < 18e6);
  venture::xr::session().display_timing.reset();
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}

TEST_CASE("Frame hitches separate one stall from scattered misses per report window") {
  constexpr std::int64_t period = 8'333'333;  // 120 Hz
  venture::xr::FrameHitches hitches;
  std::int64_t now = 1'000'000'000;
  hitches.submitted(now, period);  // the first frame has no interval
  CHECK(hitches.worst_ns == 0);
  for (int i = 0; i < 10; ++i) hitches.submitted(now += period, period);
  CHECK(hitches.long_frames == 0);
  CHECK(hitches.worst_ns == period);
  // A frame 1.4 periods apart still makes its display; two periods miss one.
  hitches.submitted(now += period * 14 / 10, period);
  CHECK(hitches.long_frames == 0);
  hitches.submitted(now += 2 * period, period);
  CHECK(hitches.long_frames == 1);
  CHECK(hitches.excess_ns == period);
  // A 150 ms stall dominates the window.
  hitches.submitted(now += 150'000'000, period);
  CHECK(hitches.long_frames == 2);
  CHECK(hitches.worst_ns == 150'000'000);
  CHECK(hitches.excess_ns == 150'000'000);
  // The next window starts clean but keeps the last submission, so the gap
  // across the boundary counts in the window it ends in.
  hitches.next_window();
  CHECK(hitches.worst_ns == 0);
  CHECK(hitches.long_frames == 0);
  hitches.submitted(now += 3 * period, period);
  CHECK(hitches.long_frames == 1);
  CHECK(hitches.worst_ns == 3 * period);
  // A new session has no previous frame: its first submission is no hitch.
  hitches.restart();
  hitches.submitted(now += 5'000'000'000, period);
  CHECK(hitches.worst_ns == 0);
  CHECK(hitches.long_frames == 0);
}

TEST_CASE("Brief host focus dips stay hidden from the game; long ones and session ends reach it in order") {
  using venture::xr::FocusDips;
  const auto session = reinterpret_cast<XrSession>(std::uintptr_t{0x51});
  const auto other = reinterpret_cast<XrSession>(std::uintptr_t{0x52});
  std::deque<XrEventDataBuffer> host;
  auto state = [](XrSession s, XrSessionState st, XrTime time = 0) {
    XrEventDataBuffer e{XR_TYPE_EVENT_DATA_BUFFER};
    auto& c = reinterpret_cast<XrEventDataSessionStateChanged&>(e);
    c = {XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED, nullptr, s, st, time};
    return e;
  };
  auto state_of = [](const XrEventDataBuffer& e) {
    return reinterpret_cast<const XrEventDataSessionStateChanged&>(e).state;
  };
  auto pull = [&](XrEventDataBuffer& e) {
    if (host.empty()) return XR_EVENT_UNAVAILABLE;
    e = host.front();
    host.pop_front();
    return XR_SUCCESS;
  };
  FocusDips dips;
  XrEventDataBuffer out{};
  std::int64_t now = 1'000'000'000;
  // Start-up transitions always pass, focus included.
  for (auto st : {XR_SESSION_STATE_READY, XR_SESSION_STATE_SYNCHRONIZED, XR_SESSION_STATE_VISIBLE, XR_SESSION_STATE_FOCUSED})
    host.push_back(state(session, st));
  for (auto st : {XR_SESSION_STATE_READY, XR_SESSION_STATE_SYNCHRONIZED, XR_SESSION_STATE_VISIBLE, XR_SESSION_STATE_FOCUSED}) {
    REQUIRE(dips.poll(session, now, out, pull) == XR_SUCCESS);
    CHECK(state_of(out) == st);
  }
  // A dip in the first second of focus still reaches the game.
  host.push_back(state(session, XR_SESSION_STATE_VISIBLE));
  REQUIRE(dips.poll(session, now += 500'000'000, out, pull) == XR_SUCCESS);
  CHECK(state_of(out) == XR_SESSION_STATE_VISIBLE);
  host.push_back(state(session, XR_SESSION_STATE_FOCUSED));
  REQUIRE(dips.poll(session, now, out, pull) == XR_SUCCESS);
  CHECK(state_of(out) == XR_SESSION_STATE_FOCUSED);
  // Focused for a while: a 523 ms dip through SYNCHRONIZED is hidden whole.
  now += 2'000'000'000;
  host.push_back(state(session, XR_SESSION_STATE_VISIBLE));
  host.push_back(state(session, XR_SESSION_STATE_SYNCHRONIZED));
  CHECK(dips.poll(session, now, out, pull) == XR_EVENT_UNAVAILABLE);
  CHECK(dips.holding());
  host.push_back(state(session, XR_SESSION_STATE_VISIBLE));
  host.push_back(state(session, XR_SESSION_STATE_FOCUSED));
  FocusDips::Hidden hidden;
  CHECK(dips.poll(session, now + 523'000'000, out, pull, &hidden) == XR_EVENT_UNAVAILABLE);
  CHECK_FALSE(dips.holding());
  CHECK(hidden.ns == 523'000'000);
  CHECK(hidden.changes == 4);
  // Other events and other sessions' states pass during a dip.
  now += 2'000'000'000;
  host.push_back(state(session, XR_SESSION_STATE_VISIBLE));
  host.push_back(state(other, XR_SESSION_STATE_STOPPING));
  REQUIRE(dips.poll(session, now, out, pull) == XR_SUCCESS);
  CHECK(reinterpret_cast<XrEventDataSessionStateChanged&>(out).session == other);
  CHECK(dips.holding());
  // Away past the limit: the game sees it late, in order.
  bool late = false;
  CHECK(dips.poll(session, now + FocusDips::kMaxDipNs - 1, out, pull, nullptr, &late) == XR_EVENT_UNAVAILABLE);
  CHECK_FALSE(late);
  REQUIRE(dips.poll(session, now + FocusDips::kMaxDipNs + 1, out, pull, nullptr, &late) == XR_SUCCESS);
  CHECK(late);
  CHECK(state_of(out) == XR_SESSION_STATE_VISIBLE);
  host.push_back(state(session, XR_SESSION_STATE_FOCUSED));
  REQUIRE(dips.poll(session, now += 3'000'000'000, out, pull) == XR_SUCCESS);
  CHECK(state_of(out) == XR_SESSION_STATE_FOCUSED);
  // No empty poll between the timeout and focus returning after sleep.
  constexpr XrDuration half_hour = 1'800'000'000'000;
  now += 2'000'000'000;
  host.push_back(state(session, XR_SESSION_STATE_VISIBLE));
  REQUIRE(dips.poll(session, now, out, pull) == XR_EVENT_UNAVAILABLE);
  host.push_back(state(session, XR_SESSION_STATE_FOCUSED));
  now += half_hour;
  for (auto st : {XR_SESSION_STATE_VISIBLE, XR_SESSION_STATE_FOCUSED}) {
    REQUIRE(dips.poll(session, now, out, pull) == XR_SUCCESS);
    CHECK(state_of(out) == st);
  }
  // Both edges queued while the game was blocked. Only host time advanced.
  now += 2'000'000'000;
  host.push_back(state(session, XR_SESSION_STATE_VISIBLE, 100));
  host.push_back(state(session, XR_SESSION_STATE_SYNCHRONIZED, 200));
  host.push_back(state(session, XR_SESSION_STATE_VISIBLE, 100 + half_hour));
  host.push_back(state(session, XR_SESSION_STATE_FOCUSED, 200 + half_hour));
  late = false;
  for (auto st : {XR_SESSION_STATE_VISIBLE, XR_SESSION_STATE_SYNCHRONIZED, XR_SESSION_STATE_VISIBLE, XR_SESSION_STATE_FOCUSED}) {
    REQUIRE(dips.poll(session, now, out, pull, nullptr, &late) == XR_SUCCESS);
    CHECK(state_of(out) == st);
  }
  CHECK(late);
  // Stopping during a dip delivers everything at once.
  now += 2'000'000'000;
  host.push_back(state(session, XR_SESSION_STATE_VISIBLE));
  host.push_back(state(session, XR_SESSION_STATE_SYNCHRONIZED));
  host.push_back(state(session, XR_SESSION_STATE_STOPPING));
  for (auto st : {XR_SESSION_STATE_VISIBLE, XR_SESSION_STATE_SYNCHRONIZED, XR_SESSION_STATE_STOPPING}) {
    REQUIRE(dips.poll(session, now, out, pull) == XR_SUCCESS);
    CHECK(state_of(out) == st);
  }
  CHECK_FALSE(dips.holding());
}

TEST_CASE("A vibration renewed every frame is cut to a few frames; a one-off rumble keeps its length") {
  using venture::xr::RenewalCap;
  RenewalCap cap;
  std::int64_t now = 5'000'000'000;
  constexpr XrDuration two_s = 2'000'000'000;
  CHECK(cap.duration(two_s, now) == two_s);  // first request
  CHECK(cap.duration(two_s, now += 11'111'111) == two_s);
  CHECK(cap.duration(two_s, now += 11'111'111) == two_s);
  // The third renewal in a row: cut to the 100 ms floor (4 frames at 90 Hz are less).
  CHECK(cap.duration(two_s, now += 11'111'111) == RenewalCap::kCapMinNs);
  CHECK(cap.duration(50'000'000, now += 11'111'111) == 50'000'000);  // short requests pass
  CHECK(cap.duration(XR_MIN_HAPTIC_DURATION, now += 11'111'111) == XR_MIN_HAPTIC_DURATION);
  // Renewed every 200 ms: about four intervals (the interval is smoothed).
  for (int i = 0; i < 12; ++i) cap.duration(two_s, now += 200'000'000);
  const auto slow = cap.duration(two_s, now += 200'000'000);
  CHECK(slow > 780'000'000);
  CHECK(slow <= 800'000'000);
  // After a gap the streak starts over: a one-off rumble plays whole.
  CHECK(cap.duration(two_s, now += 1'000'000'000) == two_s);
  CHECK(cap.duration(1'500'000'000, now += 400'000'000) == 1'500'000'000);
}
#ifdef _WIN32
TEST_CASE("XR a VR runtime that faults inside xrDestroySession ends the session, not the game") {
  venture::test::XrImageFixture interop;
  venture::xr::install_xr_images(&interop);
  const char *extensions[]{"XR_KHR_opengl_es_enable"};
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};
  create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
  create.enabledExtensionCount = 1;
  create.enabledExtensionNames = extensions;
  XrInstance instance{};
  REQUIRE(xg::xrCreateInstance(&create, &instance) == XR_SUCCESS);
  xg::GlesBinding graphics{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, 1, 2, 3};
  XrSessionCreateInfo ci{XR_TYPE_SESSION_CREATE_INFO, &graphics, 0, 1};
  XrSession session{};
  REQUIRE(xg::xrCreateSession(instance, &ci, &session) == XR_SUCCESS);
  // Dead and Buried on Meta Horizon 1.208: the runtime's menu quit, then a null call inside its xrDestroySession.
  const auto host = venture::xr::session().handle;
  ventureMockXrFaultNextDestroySession();
  CHECK(xg::xrDestroySession(session) == XR_SUCCESS);
  CHECK(venture::xr::host_teardown_faulted());
  CHECK(venture::xr::session().handle == XR_NULL_HANDLE);
  CHECK(venture::xr::session().owner == venture::xr::SessionOwner::none);
  CHECK(venture::xr::guarded_host_teardown("xrDestroySwapchain", [] { return XR_SUCCESS; }) == XR_ERROR_RUNTIME_FAILURE);
  CHECK(xg::xrDestroyInstance(instance) == XR_SUCCESS);
  venture::xr::reset_host_teardown_fault();
  // The mock never got past its fault; later cases need its session slot.
  CHECK(::xrDestroySession(host) == XR_SUCCESS);
  venture::xr::install_xr_images(nullptr);
}
#endif
