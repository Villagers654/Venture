// Zero-copy eye chains (docs/design/zero-copy-eyes.md): a guest chain that can
// be the host's gets the host runtime's images and is presented without a copy.
#include "../mock_openxr_runtime/control.h"
#include "common/environment.h"
#include "gfx/gpu_device.h"
#include "hle/openxr/openxr.h"
#include "hle/openxr/state.h"
#include "hle/vulkan/internal.h"
#include "xr/capture.h"
#include "xr/guest_images.h"
#include "xr/host_xr.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <set>
#include <span>
#include <thread>
#include <doctest/doctest.h>
#include "xr_zero_copy_setting.h"
#include <string>
#include <vector>

namespace {
using venture::test::ZeroCopySetting;

struct SteamVrRuntime {
  std::string& name = venture::xr::host_xr().runtime_name;
  std::string previous = name;
  SteamVrRuntime() { name = "SteamVR/OpenXR"; }
  ~SteamVrRuntime() { name = previous; }
};

// One guest session on the mock runtime, presenting a two-slice chain as a
// projection or quad layer, each slice cleared to its own color.
struct ZeroCopyScene {
  XrInstance instance{};
  XrSession session{};
  XrSpace space{};
  XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
  PFN_vkGetInstanceProcAddr get{};
  VkCommandPool pool{};
  template <class T> T fn(const char* name) { return reinterpret_cast<T>(get(binding.instance, name)); }
  // `color_space`: the game enables XR_FB_color_space.
  explicit ZeroCopyScene(bool color_space = false, bool layer_extensions = false) {
    namespace g = venture::hle::openxr::guest;
    std::vector<const char*> names{"XR_KHR_vulkan_enable2", "XR_FB_composition_layer_image_layout"};
    if (color_space) names.push_back("XR_FB_color_space");
    if (layer_extensions) {
      names.push_back("XR_KHR_composition_layer_color_scale_bias");
      names.push_back("XR_KHR_composition_layer_cube");
    }
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    ci.enabledExtensionCount = std::uint32_t(names.size());
    ci.enabledExtensionNames = names.data();
    REQUIRE(g::xrCreateInstance(&ci, &instance) == XR_SUCCESS);
    auto& gpu = venture::gfx::gpu_device();
    binding = {XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr, gpu.instance, gpu.physical_device, gpu.device,
               gpu.queue_family, gpu.queue_index};
    get = gpu.get_instance_proc_addr;
    XrSessionCreateInfo sc{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, venture::xr::host_xr().system};
    REQUIRE(g::xrCreateSession(instance, &sc, &session) == XR_SUCCESS);
    XrReferenceSpaceCreateInfo reference{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr,
                                         XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
    REQUIRE(g::xrCreateReferenceSpace(session, &reference, &space) == XR_SUCCESS);
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (g::xrPollEvent(instance, &event) == XR_SUCCESS) event = {XR_TYPE_EVENT_DATA_BUFFER};
    XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
    REQUIRE(g::xrBeginSession(session, &begin) == XR_SUCCESS);
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cp.queueFamilyIndex = gpu.queue_family;
    REQUIRE(fn<PFN_vkCreateCommandPool>("vkCreateCommandPool")(gpu.device, &cp, nullptr, &pool) == VK_SUCCESS);
  }
  ~ZeroCopyScene() {
    namespace g = venture::hle::openxr::guest;
    fn<PFN_vkDestroyCommandPool>("vkDestroyCommandPool")(binding.device, pool, nullptr);
    CHECK(g::xrDestroySession(session) == XR_SUCCESS);
    // Every host chain, parked or not, went with the session.
    CHECK(ventureMockXrStats().live_swapchains == 0);
    CHECK(g::xrDestroyInstance(instance) == XR_SUCCESS);
  }
  static XrSwapchainCreateInfo info() {
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.format = VK_FORMAT_R8G8B8A8_SRGB;
    info.width = info.height = 8;
    info.sampleCount = info.faceCount = info.mipCount = 1;
    info.arraySize = 2;
    info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    return info;
  }
  // The game's rendering: slice l of `image` cleared to (seed, .25 + .5 l, .6, .8).
  void render(VkImage image, float seed, std::uint32_t layers = 2) {
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                   VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer command{};
    REQUIRE(fn<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(binding.device, &ai, &command) == VK_SUCCESS);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    REQUIRE(fn<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(command, &bi) == VK_SUCCESS);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.image = image;
    barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    const auto transition = fn<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    transition(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
               nullptr, 1, &barrier);
    for (std::uint32_t layer = 0; layer < layers; ++layer) {
      const VkClearColorValue color{{seed, .25f + .5f * float(layer), .6f, .8f}};
      const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, layer, 1};
      fn<PFN_vkCmdClearColorImage>("vkCmdClearColorImage")(command, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                                           &color, 1, &range);
    }
    barrier.oldLayout = barrier.newLayout;
    barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    transition(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
               nullptr, 1, &barrier);
    REQUIRE(fn<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(command) == VK_SUCCESS);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    auto& gpu = venture::gfx::gpu_device();
    REQUIRE(fn<PFN_vkQueueSubmit>("vkQueueSubmit")(gpu.queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
    REQUIRE(fn<PFN_vkQueueWaitIdle>("vkQueueWaitIdle")(gpu.queue) == VK_SUCCESS);
    fn<PFN_vkFreeCommandBuffers>("vkFreeCommandBuffers")(binding.device, pool, 1, &command);
  }
  // Acquire, wait, render and release one image; returns its index.
  std::uint32_t draw(XrSwapchain chain, float seed) {
    namespace g = venture::hle::openxr::guest;
    std::uint32_t index{};
    REQUIRE(g::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    REQUIRE(g::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
    auto& record = venture::hle::openxr::state().swapchains.at(chain);
    render(record.images.at(index).image, seed, record.info.arraySize * record.info.faceCount);
    REQUIRE(g::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
    return index;
  }
  // One frame presenting `chain`: both slices as a projection, or slice 1 as
  // a quad (flipped if asked), followed by any overlay quads.
  XrResult present(XrSwapchain chain, bool quad = false, bool flip = false,
                   std::span<const XrCompositionLayerQuad> overlays = {}) {
    namespace g = venture::hle::openxr::guest;
    XrFrameState frame{XR_TYPE_FRAME_STATE};
    REQUIRE(g::xrWaitFrame(session, nullptr, &frame) == XR_SUCCESS);
    REQUIRE(g::xrBeginFrame(session, nullptr) == XR_SUCCESS);
    XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                              {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    for (std::uint32_t i = 0; i < 2; ++i) {
      views[i].pose.orientation.w = 1;
      views[i].fov = {-.5f, .5f, .5f, -.5f};
      views[i].subImage = {chain, {{0, 0}, {8, 8}}, i};
    }
    XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 0, space, 2, views};
    XrCompositionLayerImageLayoutFB layout{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB, nullptr,
                                           XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB};
    XrCompositionLayerQuad layer{XR_TYPE_COMPOSITION_LAYER_QUAD, flip ? &layout : nullptr, 0, space,
                                 XR_EYE_VISIBILITY_BOTH, {chain, {{0, 0}, {8, 8}}, 1},
                                 {{0, 0, 0, 1}, {0, 0, -1}}, {1, 1}};
    const auto* header = quad ? reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer)
                              : reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection);
    std::vector<const XrCompositionLayerBaseHeader*> layers{header};
    for (const auto& overlay : overlays)
      layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&overlay));
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, frame.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, std::uint32_t(layers.size()), layers.data()};
    return g::xrEndFrame(session, &end);
  }
  std::vector<unsigned char> read(VkImage image, XrSwapchain chain, std::uint32_t slice) {
    std::vector<unsigned char> pixels;
    std::string error;
    const XrSwapchainSubImage sub{chain, {{0, 0}, {8, 8}}, slice};
    REQUIRE(venture::xr::read_eye(binding, get, image, VK_FORMAT_R8G8B8A8_SRGB, sub, pixels, &error));
    return pixels;
  }
};
} // namespace

TEST_CASE("XR draws fades and loading cubes without host layer extensions") {
  namespace g = venture::hle::openxr::guest;
  namespace ox = venture::hle::openxr;
  ZeroCopySetting setting("0");
  auto& host = venture::xr::host_xr().enabled_extensions;
  struct Restore {
    std::set<std::string>& host;
    std::set<std::string>::node_type node;
    ~Restore() { if (node) host.insert(std::move(node)); }
  };
  const char* color = "XR_KHR_composition_layer_color_scale_bias";
  const char* cube = "XR_KHR_composition_layer_cube";
  Restore restore_color{host, host.extract(color)}, restore_cube{host, host.extract(cube)};
  REQUIRE(ox::capabilities().contains(color));
  REQUIRE(ox::capabilities().contains(cube));
  ZeroCopyScene scene(false, true);
  auto info = scene.info();
  XrSwapchain chain{};
  auto submit = [&](const XrCompositionLayerBaseHeader* layer) {
    XrFrameState frame{XR_TYPE_FRAME_STATE};
    REQUIRE(g::xrWaitFrame(scene.session, nullptr, &frame) == XR_SUCCESS);
    REQUIRE(g::xrBeginFrame(scene.session, nullptr) == XR_SUCCESS);
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, frame.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 1, &layer};
    REQUIRE(g::xrEndFrame(scene.session, &end) == XR_SUCCESS);
  };
  auto check_eyes = [&](bool black) {
    XrSwapchainSubImage eyes[2]{};
    REQUIRE(ventureMockXrLastSubImages(eyes, 2) == 2);
    for (auto eye : eyes) {
      auto image = reinterpret_cast<VkImage>(ventureMockXrReleasedImage(eye.swapchain));
      REQUIRE(image);
      eye.imageRect.offset = {eye.imageRect.extent.width / 2, eye.imageRect.extent.height / 2};
      eye.imageRect.extent = {1, 1};
      std::vector<unsigned char> pixel;
      std::string error;
      REQUIRE(venture::xr::read_eye(scene.binding, scene.get, image, VK_FORMAT_R8G8B8A8_SRGB, eye, pixel, &error));
      REQUIRE(pixel.size() == 4);
      CHECK((pixel[0] == 0 && pixel[1] == 0 && pixel[2] == 0) == black);
      CHECK(pixel[3] == 255);
    }
  };
  SUBCASE("projection colour changes without another image release") {
    REQUIRE(g::xrCreateSwapchain(scene.session, &info, &chain) == XR_SUCCESS);
    scene.draw(chain, .5f);
    XrCompositionLayerProjectionView views[2]{};
    for (std::uint32_t i = 0; i < 2; ++i)
      views[i] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW, nullptr, {{0, 0, 0, 1}, {}},
                  {-.7f, .7f, .7f, -.7f}, {chain, {{0, 0}, {8, 8}}, i}};
    XrCompositionLayerColorScaleBiasKHR fade{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR};
    XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION, &fade, 0, scene.space, 2, views};
    fade.colorScale = {0, 0, 0, 1};
    submit(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection));
    check_eyes(true);
    fade.colorBias.r = .5f;
    submit(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection));
    check_eyes(false);
    fade.colorScale = {1, 1, 1, 1};
    fade.colorBias = {};
    submit(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projection));
    XrSwapchainSubImage eyes[2]{};
    REQUIRE(ventureMockXrLastSubImages(eyes, 2) == 2);
    CHECK(eyes[0].swapchain == ox::state().swapchains.at(chain).host_handle);
  }
  SUBCASE("a loading panel with no projection on an overlay compositor") {
    SteamVrRuntime steamvr;
    REQUIRE(g::xrCreateSwapchain(scene.session, &info, &chain) == XR_SUCCESS);
    scene.draw(chain, .5f);
    REQUIRE(scene.present(chain, true) == XR_SUCCESS);
    CHECK(ventureMockXrLastQuads(nullptr, 0) == 0);
    check_eyes(false);
  }
  SUBCASE("six-face loading backdrop") {
    info.faceCount = 6;
    info.arraySize = 1;
    REQUIRE(g::xrCreateSwapchain(scene.session, &info, &chain) == XR_SUCCESS);
    scene.draw(chain, .5f);
    XrCompositionLayerCubeKHR backdrop{XR_TYPE_COMPOSITION_LAYER_CUBE_KHR, nullptr, 0, scene.space,
                                      XR_EYE_VISIBILITY_BOTH, chain, 0, {0, 0, 0, 1}};
    submit(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&backdrop));
    check_eyes(false);
  }
  CHECK(g::xrDestroySwapchain(chain) == XR_SUCCESS);
}

TEST_CASE("XR reconnect replaces a host lost just after SYNCHRONIZED and preserves guest rendering") {
  namespace g = venture::hle::openxr::guest;
  bool direct = false, retained = false;
  SUBCASE("Guest images stay live") {}
  SUBCASE("A retained direct image prevents unsafe host destruction") { direct = retained = true; }
  SUBCASE("The game releases its direct swapchain at STOPPING") { direct = true; }
  ZeroCopySetting setting(direct ? "1" : "0");
  ZeroCopyScene scene;
  auto next = [&](XrSessionState expected) {
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    for (;;) {
      REQUIRE(g::xrPollEvent(scene.instance, &event) == XR_SUCCESS);
      if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) break;
      event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    const auto& change = reinterpret_cast<XrEventDataSessionStateChanged&>(event);
    CHECK(change.session == scene.session);
    REQUIRE(change.state == expected);
  };
  next(XR_SESSION_STATE_SYNCHRONIZED);
  next(XR_SESSION_STATE_VISIBLE);
  next(XR_SESSION_STATE_FOCUSED);
  XrSwapchain chain{};
  const auto info = ZeroCopyScene::info();
  REQUIRE(g::xrCreateSwapchain(scene.session, &info, &chain) == XR_SUCCESS);
  XrActionSetCreateInfo set_info{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strcpy(set_info.actionSetName, "resume");
  std::strcpy(set_info.localizedActionSetName, "Resume");
  XrActionSet set{};
  REQUIRE(g::xrCreateActionSet(scene.instance, &set_info, &set) == XR_SUCCESS);
  XrActionCreateInfo action_info{XR_TYPE_ACTION_CREATE_INFO};
  action_info.actionType = XR_ACTION_TYPE_POSE_INPUT;
  std::strcpy(action_info.actionName, "pose");
  std::strcpy(action_info.localizedActionName, "Pose");
  XrAction action{};
  REQUIRE(g::xrCreateAction(set, &action_info, &action) == XR_SUCCESS);
  XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1, &set};
  REQUIRE(g::xrAttachSessionActionSets(scene.session, &attach) == XR_SUCCESS);
  XrActionSpaceCreateInfo pose{XR_TYPE_ACTION_SPACE_CREATE_INFO, nullptr, action};
  pose.poseInActionSpace.orientation.w = 1;
  XrSpace controller{};
  REQUIRE(g::xrCreateActionSpace(scene.session, &pose, &controller) == XR_SUCCESS);
  scene.draw(chain, .25f);
  REQUIRE(scene.present(chain) == XR_SUCCESS);
  auto& chains = venture::hle::openxr::state().swapchains;
  const auto image = chains.at(chain).images.front().image;
  XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
  for (int i = 0; i < 2; ++i) {
    const auto old = venture::xr::session().handle;
    ventureMockXrRestartSession();
    next(XR_SESSION_STATE_STOPPING);
    REQUIRE(g::xrEndSession(scene.session) == XR_SUCCESS);
    next(XR_SESSION_STATE_IDLE);
    next(XR_SESSION_STATE_READY);
    REQUIRE(g::xrBeginSession(scene.session, &begin) == XR_SUCCESS);
    next(XR_SESSION_STATE_SYNCHRONIZED);
    ventureMockXrLoseSession();
    next(XR_SESSION_STATE_STOPPING);
    if (direct && !retained) REQUIRE(g::xrDestroySwapchain(chain) == XR_SUCCESS);
    REQUIRE(g::xrEndSession(scene.session) == XR_SUCCESS);
    next(XR_SESSION_STATE_IDLE);
    if (retained) {
      next(XR_SESSION_STATE_LOSS_PENDING);
      CHECK(venture::xr::session().handle == old);
      CHECK_FALSE(venture::xr::session().host_ended.load());
      CHECK(chains.at(chain).images.front().image == image);
      return;
    }
    if (i == 0) {
      MockXrScript script{};
      script.hmd = false;
      ventureMockXrSetScript(&script);
      XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
      CHECK(g::xrPollEvent(scene.instance, &event) == XR_EVENT_UNAVAILABLE);
      CHECK(venture::xr::session().handle == old);
      XrFrameState frame{XR_TYPE_FRAME_STATE};
      CHECK(g::xrWaitFrame(scene.session, nullptr, &frame) == XR_ERROR_SESSION_NOT_RUNNING);
      script.hmd = true;
      ventureMockXrSetScript(&script);
      std::this_thread::sleep_for(std::chrono::milliseconds(260));
    }
    next(XR_SESSION_STATE_READY);
    CHECK(venture::xr::session().handle != old);
    CHECK_FALSE(venture::xr::session().host_ended.load());
    REQUIRE(g::xrBeginSession(scene.session, &begin) == XR_SUCCESS);
    next(XR_SESSION_STATE_SYNCHRONIZED);
    next(XR_SESSION_STATE_VISIBLE);
    next(XR_SESSION_STATE_FOCUSED);
    if (direct) {
      REQUIRE(g::xrCreateSwapchain(scene.session, &info, &chain) == XR_SUCCESS);
      CHECK(chains.at(chain).direct_handle != XR_NULL_HANDLE);
    } else {
      CHECK(chains.at(chain).images.front().image == image);
    }
    XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
    CHECK(g::xrLocateSpace(scene.space, scene.space, 1, &location) == XR_SUCCESS);
    XrActiveActionSet active{set, XR_NULL_PATH};
    XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO, nullptr, 1, &active};
    REQUIRE(g::xrSyncActions(scene.session, &sync) == XR_SUCCESS);
    CHECK(g::xrLocateSpace(controller, scene.space, 1, &location) == XR_SUCCESS);
    scene.draw(chain, .55f);
    REQUIRE(scene.present(chain) == XR_SUCCESS);
  }
  REQUIRE(g::xrRequestExitSession(scene.session) == XR_SUCCESS);
  next(XR_SESSION_STATE_STOPPING);
  REQUIRE(g::xrEndSession(scene.session) == XR_SUCCESS);
  next(XR_SESSION_STATE_IDLE);
  next(XR_SESSION_STATE_EXITING);
}

TEST_CASE("XR zero-copy chains give the game the host's images and present them without a copy") {
  namespace g = venture::hle::openxr::guest;
  auto& state = venture::hle::openxr::state();
  // What each path shows the host for the same rendering, per slice.
  std::array<std::vector<std::vector<unsigned char>>, 2> shown;
  for (const bool zero_copy : {true, false}) {
    CAPTURE(zero_copy);
    ZeroCopySetting setting(zero_copy ? "1" : "0");
    ZeroCopyScene scene;
    const auto live = ventureMockXrStats().live_swapchains;
    XrSwapchain chain{};
    const auto info = ZeroCopyScene::info();
    REQUIRE(g::xrCreateSwapchain(scene.session, &info, &chain) == XR_SUCCESS);
    auto& record = state.swapchains.at(chain);
    std::uint32_t count{};
    REQUIRE(g::xrEnumerateSwapchainImages(chain, 0, &count, nullptr) == XR_SUCCESS);
    std::vector<XrSwapchainImageVulkanKHR> guest(count, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
    REQUIRE(g::xrEnumerateSwapchainImages(chain, count, &count,
                                          reinterpret_cast<XrSwapchainImageBaseHeader*>(guest.data())) == XR_SUCCESS);
    if (zero_copy) {
      // The host chain exists from creation and its images are the game's.
      REQUIRE(record.direct_handle != XR_NULL_HANDLE);
      CHECK(record.backing->external());
      CHECK(ventureMockXrStats().live_swapchains == live + 1);
      std::uint32_t host_count{};
      REQUIRE(::xrEnumerateSwapchainImages(record.direct_handle, 0, &host_count, nullptr) == XR_SUCCESS);
      std::vector<XrSwapchainImageVulkanKHR> host(host_count, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
      REQUIRE(::xrEnumerateSwapchainImages(record.direct_handle, host_count, &host_count,
                                           reinterpret_cast<XrSwapchainImageBaseHeader*>(host.data())) == XR_SUCCESS);
      REQUIRE(host_count == count);
      for (std::uint32_t i = 0; i < count; ++i) CHECK(host[i].image == guest[i].image);
    } else {
      CHECK(record.direct_handle == XR_NULL_HANDLE);
      CHECK_FALSE(record.backing->external());
      CHECK(ventureMockXrStats().live_swapchains == live);
    }
    for (int frame = 0; frame < 5; ++frame) {
      CAPTURE(frame);
      const auto index = scene.draw(chain, .1f + .1f * float(frame));
      REQUIRE(scene.present(chain) == XR_SUCCESS);
      XrSwapchainSubImage host[2]{};
      REQUIRE(ventureMockXrLastSubImages(host, 2) == 2);
      for (std::uint32_t slice = 0; slice < 2; ++slice) {
        CHECK(host[slice].imageArrayIndex == slice);
        CHECK(host[slice].imageRect.offset.y == 0);
        CHECK(host[slice].imageRect.extent.height == 8);
      }
      if (zero_copy) {
        // Presented as it is: the host chain is the game's, and there is no
        // presentation chain to copy into.
        CHECK(record.present_direct);
        CHECK(host[0].swapchain == record.direct_handle);
        CHECK(record.host_handle == XR_NULL_HANDLE);
        CHECK(record.direct_frames == std::uint64_t(frame + 1));
        CHECK(ventureMockXrStats().live_swapchains == live + 1);
        // The image went back to the host before the frame was ended.
        CHECK_FALSE(record.held);
        CHECK_FALSE(record.backing->owned(index));
      } else {
        CHECK(host[0].swapchain == record.host_handle);
      }
      if (frame == 4) {
        const auto rendered = scene.read(guest[index].image, chain, 0);
        const auto source = zero_copy ? guest[index].image : record.host_images.at(record.host_index).image;
        const auto presented = zero_copy ? record.direct_handle : record.host_handle;
        for (std::uint32_t slice = 0; slice < 2; ++slice)
          shown[zero_copy].push_back(scene.read(source, presented, slice));
        CHECK(shown[zero_copy][0] == rendered);
        CHECK(shown[zero_copy][0] != shown[zero_copy][1]);
      }
    }
    // Destroying a chain whose image the game holds gives every image back
    // to the host chain, which is parked for reuse (dev_dump.cpp): a chain
    // like it takes it back and runs as before.
    std::uint32_t index{};
    REQUIRE(g::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    REQUIRE(g::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
    REQUIRE(g::xrDestroySwapchain(chain) == XR_SUCCESS);
    const auto parked = ventureMockXrStats().live_swapchains;
    REQUIRE(g::xrCreateSwapchain(scene.session, &info, &chain) == XR_SUCCESS);
    CHECK(ventureMockXrStats().live_swapchains == parked);
    for (int frame = 0; frame < 4; ++frame) {
      scene.draw(chain, .9f);
      REQUIRE(scene.present(chain) == XR_SUCCESS);
    }
    CHECK(state.swapchains.at(chain).present_direct == zero_copy);
    REQUIRE(g::xrDestroySwapchain(chain) == XR_SUCCESS);
  }
  // What the host gets does not depend on the path.
  CHECK(shown[0] == shown[1]);
}

TEST_CASE("XR zero-copy chains copy for a frame that needs it, and for good after a late write") {
  namespace g = venture::hle::openxr::guest;
  auto& state = venture::hle::openxr::state();
  ZeroCopySetting setting("1");
  ZeroCopyScene scene;
  const auto live = ventureMockXrStats().live_swapchains;
  XrSwapchain chain{};
  const auto info = ZeroCopyScene::info();
  REQUIRE(g::xrCreateSwapchain(scene.session, &info, &chain) == XR_SUCCESS);
  auto& record = state.swapchains.at(chain);
  REQUIRE(record.direct_handle != XR_NULL_HANDLE);
  XrSwapchainSubImage host{}, views[2]{};

  SUBCASE("a flipped layer presents through a copy, the next frame directly again") {
    auto index = scene.draw(chain, .3f);
    const auto rendered = scene.read(record.images.at(index).image, chain, 1);
    REQUIRE(scene.present(chain, true, true) == XR_SUCCESS);
    REQUIRE(ventureMockXrLastSubImages(&host, 1) == 1);
    CHECK_FALSE(record.present_direct);
    REQUIRE(record.host_handle != XR_NULL_HANDLE);
    CHECK(host.swapchain == record.host_handle);
    CHECK(ventureMockXrStats().live_swapchains == live + 2);
    // The copy was made before the image went back to the host.
    CHECK_FALSE(record.held);
    // Every row of a clear is the same, so the flipped copy matches.
    CHECK(scene.read(record.host_images.at(record.host_index).image, record.host_handle, 1) == rendered);
    index = scene.draw(chain, .4f);
    REQUIRE(scene.present(chain, true) == XR_SUCCESS);
    REQUIRE(ventureMockXrLastSubImages(&host, 1) == 1);
    CHECK(record.present_direct);
    CHECK(host.swapchain == record.direct_handle);
    CHECK(record.direct_frames == 1);
  }

  SUBCASE("two releases in one frame present the second") {
    // The first goes back to the host before the second's wait.
    const auto first = scene.draw(chain, .2f);
    const auto second = scene.draw(chain, .7f);
    CHECK(first != second);
    CHECK(record.held == second);
    REQUIRE(scene.present(chain) == XR_SUCCESS);
    REQUIRE(ventureMockXrLastSubImages(views, 2) == 2);
    CHECK(record.present_direct);
    CHECK(views[0].swapchain == record.direct_handle);
    CHECK_FALSE(record.held);
    // The game's next frame waits as usual.
    scene.draw(chain, .8f);
    REQUIRE(scene.present(chain) == XR_SUCCESS);
    CHECK(record.direct_frames == 2);
  }

  SUBCASE("a game that changes an image the host has presents through copies from then on") {
    const auto index = scene.draw(chain, .5f);
    REQUIRE(scene.present(chain) == XR_SUCCESS);
    CHECK(record.present_direct);
    // The frame went to the host with the image. The game then submits a
    // layout change on it, and one back (so the copies below read it in its
    // attachment layout).
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.image = record.images.at(index).image;
    barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2};
    const auto command = reinterpret_cast<VkCommandBuffer>(std::uintptr_t(0x5eed));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    for (int pass = 0; pass < 2; ++pass) {
      venture::vulkan::note_layouts(command, 1, &barrier);
      venture::vulkan::guest_submitting_layouts(1, &submit);
      venture::vulkan::submitted_layouts(1, &submit);
      venture::vulkan::forget_command_layouts(command);
      std::swap(barrier.oldLayout, barrier.newLayout);
    }
    scene.draw(chain, .55f);
    REQUIRE(scene.present(chain) == XR_SUCCESS);
    CHECK(record.copy_always);
    CHECK_FALSE(record.present_direct);
    REQUIRE(ventureMockXrLastSubImages(views, 2) == 2);
    CHECK(views[0].swapchain == record.host_handle);
    // From now on every frame is copied and the zero-copy chain is never
    // composited, so a late write cannot reach what the host shows.
    for (int frame = 0; frame < 4; ++frame) {
      CAPTURE(frame);
      const auto next = scene.draw(chain, .6f + .05f * float(frame));
      REQUIRE(scene.present(chain) == XR_SUCCESS);
      REQUIRE(ventureMockXrLastSubImages(views, 2) == 2);
      CHECK(views[0].swapchain == record.host_handle);
      CHECK(scene.read(record.host_images.at(record.host_index).image, record.host_handle, 0) ==
            scene.read(record.images.at(next).image, chain, 0));
    }
  }

  SUBCASE("work the game submits after its release, before the frame ends, keeps zero-copy") {
    // Engines that submit at the end of their frame, and a deferred queue
    // facade, reach the queue after xrReleaseSwapchainImage. The image is
    // still Venture's, and the game's work is flushed before the host gets it.
    namespace g = venture::hle::openxr::guest;
    std::uint32_t index{};
    REQUIRE(g::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    REQUIRE(g::xrWaitSwapchainImage(chain, &wait) == XR_SUCCESS);
    scene.render(record.images.at(index).image, .5f);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.image = record.images.at(index).image;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2};
    const auto command = reinterpret_cast<VkCommandBuffer>(std::uintptr_t(0x5eee));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    venture::vulkan::note_layouts(command, 1, &barrier);
    REQUIRE(g::xrReleaseSwapchainImage(chain, nullptr) == XR_SUCCESS);
    venture::vulkan::guest_submitting_layouts(1, &submit);
    venture::vulkan::submitted_layouts(1, &submit);
    venture::vulkan::forget_command_layouts(command);
    REQUIRE(scene.present(chain) == XR_SUCCESS);
    CHECK_FALSE(record.copy_always);
    CHECK(record.present_direct);
  }

  SUBCASE("acquiring more images than the chain has is refused before it reaches the host") {
    std::uint32_t count{};
    REQUIRE(g::xrEnumerateSwapchainImages(chain, 0, &count, nullptr) == XR_SUCCESS);
    std::vector<std::uint32_t> held;
    for (std::uint32_t i = 0; i < count; ++i) {
      std::uint32_t index{};
      REQUIRE(g::xrAcquireSwapchainImage(chain, nullptr, &index) == XR_SUCCESS);
      held.push_back(index);
    }
    std::uint32_t extra{};
    CHECK(XR_FAILED(g::xrAcquireSwapchainImage(chain, nullptr, &extra)));
    std::sort(held.begin(), held.end());
    CHECK(std::unique(held.begin(), held.end()) == held.end());
  }
  REQUIRE(g::xrDestroySwapchain(chain) == XR_SUCCESS);
}

TEST_CASE("XR SteamVR idle panels leave room for a stereo projection and fourteen quads") {
  namespace g = venture::hle::openxr::guest;
  ZeroCopySetting setting("1");
  MockXrScript script{};
  script.swapchain_limit = 16;
  ventureMockXrSetScript(&script);
  struct ResetScript {
    ~ResetScript() {
      MockXrScript defaults{};
      ventureMockXrSetScript(&defaults);
    }
  } reset;
  ZeroCopyScene scene;
  SteamVrRuntime steamvr;

  // Keep enough unused panels alive to exhaust the host if allocated eagerly.
  auto panel = ZeroCopyScene::info();
  panel.arraySize = 1;
  XrSwapchain panels[30]{};
  for (auto& chain : panels)
    REQUIRE(g::xrCreateSwapchain(scene.session, &panel, &chain) == XR_SUCCESS);
  auto stereo = ZeroCopyScene::info();
  XrSwapchain eyes{};
  REQUIRE(g::xrCreateSwapchain(scene.session, &stereo, &eyes) == XR_SUCCESS);
  scene.draw(eyes, .5f);
  std::array<XrCompositionLayerQuad, 14> overlays{};
  for (std::size_t i = 0; i < overlays.size(); ++i) {
    const auto chain = panels[16 + i];
    scene.draw(chain, .3f);
    overlays[i] = {XR_TYPE_COMPOSITION_LAYER_QUAD, nullptr, 0, scene.space,
                   XR_EYE_VISIBILITY_BOTH, {chain, {{0, 0}, {8, 8}}, 0},
                   {{0, 0, 0, 1}, {0, 0, -1}}, {1, 1}};
  }
  REQUIRE(scene.present(eyes, false, false, overlays) == XR_SUCCESS);
  CHECK(ventureMockXrLastSubImages(nullptr, 0) == 16);
  CHECK(ventureMockXrLastQuads(nullptr, 0) == overlays.size());
  CHECK(venture::hle::openxr::state().swapchains.at(eyes).present_direct);
  REQUIRE(g::xrDestroySwapchain(eyes) == XR_SUCCESS);
  for (auto chain : panels) REQUIRE(g::xrDestroySwapchain(chain) == XR_SUCCESS);
}

TEST_CASE("XR chains that cannot be the host's keep private images") {
  namespace g = venture::hle::openxr::guest;
  ZeroCopySetting setting("1");
  ZeroCopyScene scene;
  auto& state = venture::hle::openxr::state();
  auto direct = [&](XrSwapchainCreateInfo info) {
    XrSwapchain chain{};
    REQUIRE(g::xrCreateSwapchain(scene.session, &info, &chain) == XR_SUCCESS);
    const bool result = state.swapchains.at(chain).direct_handle != XR_NULL_HANDLE;
    REQUIRE(g::xrDestroySwapchain(chain) == XR_SUCCESS);
    return result;
  };
  const auto info = ZeroCopyScene::info();
  CHECK(direct(info));
  auto mips = info;
  mips.mipCount = 3;  // the host keeps one level
  CHECK_FALSE(direct(mips));
  auto still = info;
  still.createFlags = XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT;
  CHECK_FALSE(direct(still));
  auto large = info;
  large.width = 8192;  // past the mock's 4096 maximum
  CHECK_FALSE(direct(large));
}

TEST_CASE("XR a game's color space keeps zero-copy with or without the host's XR_FB_color_space") {
  namespace g = venture::hle::openxr::guest;
  // The host instance is the process's: its enabled list is set as if the
  // mock had offered the extension at startup.
  struct HostColorSpace {
    explicit HostColorSpace(const char* value) {
      set(value);
      if (*value) venture::xr::host_xr().enabled_extensions.insert("XR_FB_color_space");
    }
    ~HostColorSpace() {
      venture::xr::host_xr().enabled_extensions.erase("XR_FB_color_space");
      set("");
    }
    static void set(const char* value) {
#ifdef _WIN32
      _putenv_s("VENTURE_MOCK_COLOR_SPACE", value);
#else
      if (*value) setenv("VENTURE_MOCK_COLOR_SPACE", value, 1); else unsetenv("VENTURE_MOCK_COLOR_SPACE");
#endif
      venture::environment::refresh();
      ventureMockXrRefreshEnvironment();
    }
  };
  ZeroCopySetting setting("1");
  auto& state = venture::hle::openxr::state();
  for (const bool host_has_it : {true, false}) {
    CAPTURE(host_has_it);
    HostColorSpace host(host_has_it ? "1" : "");
    ZeroCopyScene scene(true);
    REQUIRE(g::xrSetColorSpaceFB(scene.session, XR_COLOR_SPACE_P3_FB) == XR_SUCCESS);
    XrSwapchain chain{};
    const auto info = ZeroCopyScene::info();
    REQUIRE(g::xrCreateSwapchain(scene.session, &info, &chain) == XR_SUCCESS);
    auto& record = state.swapchains.at(chain);
    // The host shows P3 itself, or has no colour management and is given the
    // game's colours as they are: either way nothing converts the eye.
    CHECK(record.direct_handle != XR_NULL_HANDLE);
    scene.draw(chain, .5f);
    REQUIRE(scene.present(chain) == XR_SUCCESS);
    CHECK(record.present_direct);
    REQUIRE(g::xrDestroySwapchain(chain) == XR_SUCCESS);
  }
}
