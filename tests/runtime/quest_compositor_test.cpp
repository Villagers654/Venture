// SPDX-License-Identifier: GPL-3.0-or-later
#include "pico_runtime.h"
#include "quest_layer/surface.h"
#include "runtime/xr/sampler_types.h"
#include "runtime/xr/subimage_rect.h"

#include <cmath>
#include <limits>
#include <string_view>
#include <doctest/doctest.h>

namespace {
using namespace pico_test;
using namespace venture::quest_layer;

TEST_CASE("OpenXR subimage intersections cannot wrap or turn a missing image into a valid crop") {
  using venture::xr::clipped_subimage;
  constexpr auto large = std::numeric_limits<std::int32_t>::max();
  auto crop = clipped_subimage({{large - 2, 1}, {large, large}}, large, 640);
  REQUIRE(crop.has_value());
  CHECK(crop->extent.width == 2);
  CHECK(crop->extent.height == 639);
  // The two-pixel overrun reported in Venture issue #5.
  crop = clipped_subimage({{859, 0}, {3175, 2048}}, 4032, 2048);
  REQUIRE(crop.has_value());
  CHECK(crop->offset.x == 859);
  CHECK(crop->extent.width == 3173);
  CHECK_FALSE(clipped_subimage({{0, 0}, {8, 8}}, 8, 8));
  CHECK_FALSE(clipped_subimage({{-8, 0}, {8, 8}}, 8, 8));
  CHECK_FALSE(clipped_subimage({{0, 0}, {0, 8}}, 8, 8));
  CHECK_FALSE(clipped_subimage({{0, 0}, {8, -1}}, 8, 8));
  const auto largest = std::numeric_limits<std::int32_t>::max();
  crop = clipped_subimage({{largest - 4, 0}, {largest, 1}}, largest, 1);
  REQUIRE(crop.has_value());
  CHECK(crop->extent.width == 4);
  const XrFovf original{-1.f, 1.f, 0.9f, -0.9f};
  const auto narrow = venture::xr::clipped_fov(original, {{largest - 4, 0}, {largest, 1}}, *crop, true);
  CHECK(narrow.angleLeft < narrow.angleRight);  // rounding must never collapse the view
  CHECK(narrow.angleUp == original.angleUp);
}

TEST_CASE("PICO receives each graphics prerequisite once when engine plug-ins omit dependencies") {
  host = {};
  host.surface = host.partial_graphics = true;
  host.native_hints = true;
  XrInstance xr{};
  const auto proc = start_layer(xr);
  XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO};
  XrSession game{};
  REQUIRE(reinterpret_cast<PFN_xrCreateSession>(proc("xrCreateSession"))(xr, &info, &game) == XR_SUCCESS);
  CHECK(reinterpret_cast<PFN_xrDestroySession>(proc("xrDestroySession"))(game) == XR_SUCCESS);
  CHECK(reinterpret_cast<PFN_xrDestroyInstance>(proc("xrDestroyInstance"))(xr) == XR_SUCCESS);
}

TEST_CASE("PICO 4 Ultra keeps fixed foveation and skips the unsupported eye tracking query") {
  host = {};
  host.surface = host.partial_graphics = host.hands = true;
  XrInstance xr{};
  const auto proc = start_layer(xr);
  auto get = reinterpret_cast<PFN_xrGetSystemProperties>(proc("xrGetSystemProperties"));
  XrSystemHandTrackingPropertiesEXT hands{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
  XrSystemFoveationEyeTrackedPropertiesMETA eye{XR_TYPE_SYSTEM_FOVEATION_EYE_TRACKED_PROPERTIES_META, &hands};
  eye.supportsFoveationEyeTracked = host.ultra ? XR_TRUE : XR_FALSE;
  XrSystemProperties props{XR_TYPE_SYSTEM_PROPERTIES, &eye};
  XrSystemColorSpacePropertiesFB color{XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB, &eye};
  SUBCASE("first output structure") {}
  SUBCASE("between unrelated outputs") { props.next = &color; }
  auto* first = props.next;
  REQUIRE(get(xr, 1, &props) == XR_SUCCESS);
  CHECK(props.next == first);
  CHECK(color.next == &eye);
  CHECK(eye.next == &hands);
  CHECK(hands.supportsHandTracking == XR_TRUE);
  CHECK(eye.supportsFoveationEyeTracked == (host.ultra ? XR_FALSE : XR_TRUE));
  CHECK(host.saw_eye_foveation == !host.ultra);
  host.system_result = XR_ERROR_SYSTEM_INVALID;
  CHECK(get(xr, 1, &props) == XR_ERROR_SYSTEM_INVALID);
  CHECK(props.next == first);
  CHECK(color.next == &eye);
  CHECK(eye.next == &hands);
  XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO};
  XrSession game{};
  REQUIRE(reinterpret_cast<PFN_xrCreateSession>(proc("xrCreateSession"))(xr, &info, &game) == XR_SUCCESS);
  auto state = reinterpret_cast<PFN_xrGetFoveationEyeTrackedStateMETA>(proc("xrGetFoveationEyeTrackedStateMETA"));
  XrFoveationEyeTrackedStateMETA output{XR_TYPE_FOVEATION_EYE_TRACKED_STATE_META};
  CHECK(state(game, &output) == (host.ultra ? XR_ERROR_FEATURE_UNSUPPORTED : XR_SUCCESS));
  auto make = reinterpret_cast<PFN_xrCreateFoveationProfileFB>(proc("xrCreateFoveationProfileFB"));
  XrFoveationEyeTrackedProfileCreateInfoMETA tracking{XR_TYPE_FOVEATION_EYE_TRACKED_PROFILE_CREATE_INFO_META};
  XrFoveationLevelProfileCreateInfoFB level{XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB, &tracking,
                                            XR_FOVEATION_LEVEL_HIGH_FB, 0.25f};
  const XrFoveationProfileCreateInfoFB profile{XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB, &level};
  XrFoveationProfileFB result{};
  CHECK(make(game, &profile, &result) == XR_SUCCESS);
  CHECK(result == reinterpret_cast<XrFoveationProfileFB>(std::uintptr_t{121}));
  CHECK(level.next == &tracking);
  CHECK(profile.next == &level);
  CHECK(reinterpret_cast<PFN_xrDestroySession>(proc("xrDestroySession"))(game) == XR_SUCCESS);
  CHECK(reinterpret_cast<PFN_xrDestroyInstance>(proc("xrDestroyInstance"))(xr) == XR_SUCCESS);
}

TEST_CASE("PICO never receives eye-tracked system properties when the game did not enable that extension") {
  host = {};
  host.hands = true;
  host.request_eye_foveation = false;
  SUBCASE("advertised by the runtime") { host.partial_graphics = true; }
  SUBCASE("absent from the runtime") {}
  XrInstance xr{};
  const auto proc = start_layer(xr);
  const auto get = reinterpret_cast<PFN_xrGetSystemProperties>(proc("xrGetSystemProperties"));
  XrSystemHandTrackingPropertiesEXT hands{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
  XrSystemFoveationEyeTrackedPropertiesMETA eye{XR_TYPE_SYSTEM_FOVEATION_EYE_TRACKED_PROPERTIES_META, &hands, XR_TRUE};
  XrSystemProperties props{XR_TYPE_SYSTEM_PROPERTIES, &eye};
  CHECK(get(xr, 1, &props) == XR_SUCCESS);
  CHECK_FALSE(host.saw_eye_foveation);
  CHECK(eye.supportsFoveationEyeTracked == XR_FALSE);
  CHECK(hands.supportsHandTracking == XR_TRUE);
  CHECK(props.next == &eye);
  CHECK(eye.next == &hands);
  CHECK(reinterpret_cast<PFN_xrDestroyInstance>(proc("xrDestroyInstance"))(xr) == XR_SUCCESS);
}

TEST_CASE("Spatial SDK video uses the native Android Surface and preserves runtime errors") {
  host = {};
  host.surface = true;
  SUBCASE("PICO handles the KHR Surface and the layer consumes only the queue hints") {}
  SUBCASE("the plug-in omitted the KHR Surface and sampler prerequisites") { host.partial_graphics = true; }
  SUBCASE("a runtime that implements Meta's extension receives the entire chain") { host.native_hints = true; }
  XrInstance xr{};
  const auto proc = start_layer(xr);
  XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
  XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO, &binding};
  XrSession game{};
  REQUIRE(reinterpret_cast<PFN_xrCreateSession>(proc("xrCreateSession"))(xr, &info, &game) == XR_SUCCESS);
  const auto create = reinterpret_cast<CreateSurface>(proc("xrCreateSwapchainAndroidSurfaceKHR"));
  const auto destroy = reinterpret_cast<PFN_xrDestroySwapchain>(proc("xrDestroySwapchain"));
  const auto update = reinterpret_cast<PFN_xrUpdateSwapchainFB>(proc("xrUpdateSwapchainFB"));
  XrBaseInStructure tail{XR_TYPE_UNKNOWN};
  SurfaceHints hints{XR_TYPE_ANDROID_SURFACE_SWAPCHAIN_CREATE_INFO_FB, &tail};
  XrSwapchainCreateInfo image{XR_TYPE_SWAPCHAIN_CREATE_INFO, &hints};
  image.width = 6528;
  image.height = 2048;
  image.arraySize = image.faceCount = image.sampleCount = image.mipCount = 1;
  host.surface_next = host.native_hints ? image.next : hints.next;
  XrSwapchain chain{};
  SurfaceHandle window{};
  for (XrFlags64 flags : {0, 1, 2, 3}) {
    hints.createFlags = flags;
    REQUIRE(create(game, &image, &chain, &window) == XR_SUCCESS);
    CHECK(window != nullptr);
    CHECK(image.next == &hints);
    CHECK(hints.next == &tail);
    CHECK(hints.createFlags == flags);
    auto sampler = venture::xr::default_sampler();
    CHECK(update(chain, reinterpret_cast<const XrSwapchainStateBaseHeaderFB*>(&sampler)) == XR_SUCCESS);
    CHECK(host.native_updates == 0);
    CHECK(destroy(chain) == XR_SUCCESS);
  }
  host.surface_result = XR_ERROR_RUNTIME_FAILURE;
  CHECK(create(game, &image, &chain, &window) == XR_ERROR_RUNTIME_FAILURE);
  CHECK(host.surface_calls == 5);
  hints.createFlags = 4;
  CHECK(create(game, &image, &chain, &window) ==
        (host.native_hints ? XR_ERROR_RUNTIME_FAILURE : XR_ERROR_VALIDATION_FAILURE));
  CHECK(host.surface_calls == (host.native_hints ? 6 : 5));
  CHECK(reinterpret_cast<PFN_xrDestroySession>(proc("xrDestroySession"))(game) == XR_SUCCESS);
  CHECK(reinterpret_cast<PFN_xrDestroyInstance>(proc("xrDestroyInstance"))(xr) == XR_SUCCESS);
}

TEST_CASE("the PICO compositor keeps its default camera view and Vulkan color channels") {
  for (const auto* name : {"Pico XRRuntime()", "PICO XR Runtime", "Other runtime"}) {
    host = {};
    host.runtime_name = name;
    const bool pico = std::string_view(name) != "Other runtime";
    INFO("Runtime " << name);
    XrInstance xr{};
    const auto proc = start_layer(xr);
    XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
    XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO, &binding};
    XrSession game{};
    REQUIRE(reinterpret_cast<PFN_xrCreateSession>(proc("xrCreateSession"))(xr, &info, &game) == XR_SUCCESS);

    const auto create = reinterpret_cast<PFN_xrCreatePassthroughLayerFB>(proc("xrCreatePassthroughLayerFB"));
    const auto destroy = reinterpret_cast<PFN_xrDestroyPassthroughLayerFB>(proc("xrDestroyPassthroughLayerFB"));
    const auto set = reinterpret_cast<PFN_xrPassthroughLayerSetStyleFB>(proc("xrPassthroughLayerSetStyleFB"));
    XrPassthroughLayerCreateInfoFB setup{XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB};
    XrPassthroughLayerFB view{};
    REQUIRE(create(game, &setup, &view) == XR_SUCCESS);
    XrPassthroughStyleFB style{XR_TYPE_PASSTHROUGH_STYLE_FB, nullptr, 1, {}};
    const auto plain = pico ? XR_SUCCESS : XR_ERROR_FEATURE_UNSUPPORTED;
    CHECK(set(view, &style) == plain);
    CHECK(host.styles == 1);
    XrPassthroughBrightnessContrastSaturationFB color{
        XR_TYPE_PASSTHROUGH_BRIGHTNESS_CONTRAST_SATURATION_FB, nullptr, 0, 1, 1};
    style.next = &color;
    CHECK(set(view, &style) == plain);
    color.contrast = 2;
    CHECK(set(view, &style) == XR_ERROR_FEATURE_UNSUPPORTED);
    color.contrast = 1;
    XrBaseInStructure unknown{XR_TYPE_UNKNOWN};
    color.next = &unknown;
    CHECK(set(view, &style) == XR_ERROR_FEATURE_UNSUPPORTED);
    style.next = nullptr;
    style.edgeColor.a = 1;
    CHECK(set(view, &style) == XR_ERROR_FEATURE_UNSUPPORTED);
    style.edgeColor.a = 0;
    style.textureOpacityFactor = 0;
    CHECK(set(view, &style) == XR_ERROR_FEATURE_UNSUPPORTED);
    style.textureOpacityFactor = 1;
    for (const auto result : {XR_ERROR_PERMISSION_INSUFFICIENT, XR_ERROR_HANDLE_INVALID, XR_ERROR_RUNTIME_FAILURE}) {
      host.style_result = result;
      CHECK(set(view, &style) == result);
    }
    host.style_result = XR_SUCCESS;
    style.textureOpacityFactor = 0.4f;
    CHECK(set(view, &style) == XR_SUCCESS);
    // The previous style is now custom. A rejected reset must remain visible.
    style.textureOpacityFactor = 1;
    host.style_result = XR_ERROR_FEATURE_UNSUPPORTED;
    CHECK(set(view, &style) == XR_ERROR_FEATURE_UNSUPPORTED);
    CHECK(destroy(view) == XR_SUCCESS);
    REQUIRE(create(game, &setup, &view) == XR_SUCCESS);
    CHECK(set(view, &style) == plain);
    CHECK(destroy(view) == XR_SUCCESS);

    const auto make = reinterpret_cast<PFN_xrCreateSwapchain>(proc("xrCreateSwapchain"));
    const auto release = reinterpret_cast<PFN_xrDestroySwapchain>(proc("xrDestroySwapchain"));
    const auto update = reinterpret_cast<PFN_xrUpdateSwapchainFB>(proc("xrUpdateSwapchainFB"));
    const auto read = reinterpret_cast<PFN_xrGetSwapchainStateFB>(proc("xrGetSwapchainStateFB"));
    XrSwapchainCreateInfo image{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    image.width = 6528;
    image.height = 4992;
    image.arraySize = image.faceCount = image.sampleCount = image.mipCount = 1;
    image.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    XrSwapchain chain{};
    REQUIRE(make(game, &image, &chain) == XR_SUCCESS);
    auto sampler = venture::xr::default_sampler();
    auto* state = reinterpret_cast<XrSwapchainStateBaseHeaderFB*>(&sampler);
    CHECK(update(chain, state) == XR_SUCCESS);
    CHECK(host.native_updates == (pico ? 0 : 1));
    CHECK(sampler.swizzleRed == VK_COMPONENT_SWIZZLE_IDENTITY);
    XrSwapchainStateSamplerVulkanFB saved{XR_TYPE_SWAPCHAIN_STATE_SAMPLER_VULKAN_FB};
    const auto get = [&] { return read(chain, reinterpret_cast<XrSwapchainStateBaseHeaderFB*>(&saved)); };
    CHECK(get() == plain);
    if (pico) CHECK(saved.minFilter == VK_FILTER_LINEAR);
    CHECK(host.native_reads == (pico ? 0 : 1));
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    CHECK(update(chain, state) == XR_SUCCESS);
    CHECK(host.native_updates == (pico ? 0 : 2));
    CHECK(get() == plain);
    if (pico) CHECK(saved.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR);
    // Leave custom channel mappings, invalid requests and other state to the runtime.
    const auto native = host.native_updates;
    sampler.swizzleRed = VK_COMPONENT_SWIZZLE_B;
    host.update_result = XR_ERROR_VALIDATION_FAILURE;
    CHECK(update(chain, state) == XR_ERROR_VALIDATION_FAILURE);
    CHECK(get() == plain);
    sampler.swizzleRed = VK_COMPONENT_SWIZZLE_IDENTITY;
    sampler.maxAnisotropy = 0;
    CHECK(update(chain, state) == XR_ERROR_VALIDATION_FAILURE);
    XrSwapchainStateFoveationFB foveation{XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB};
    CHECK(update(chain, reinterpret_cast<XrSwapchainStateBaseHeaderFB*>(&foveation)) == XR_ERROR_VALIDATION_FAILURE);
    CHECK(host.native_updates == native + 3);
    sampler = venture::xr::default_sampler();
    sampler.next = &unknown;
    CHECK(update(chain, state) == XR_ERROR_VALIDATION_FAILURE);
    sampler.next = nullptr;
    sampler.minFilter = VK_FILTER_NEAREST;
    CHECK(update(chain, state) == XR_ERROR_VALIDATION_FAILURE);
    CHECK(get() == plain);
    host.update_result = XR_SUCCESS;
    sampler = venture::xr::default_sampler();
    sampler.swizzleRed = VK_COMPONENT_SWIZZLE_G;
    CHECK(update(chain, state) == XR_SUCCESS);
    CHECK(get() == XR_ERROR_FEATURE_UNSUPPORTED);
    sampler = venture::xr::default_sampler();
    const auto after_custom = host.native_updates;
    CHECK(update(chain, state) == XR_SUCCESS);
    CHECK(host.native_updates == after_custom + 1);
    CHECK(release(chain) == XR_SUCCESS);
    image.mipCount = 2;
    REQUIRE(make(game, &image, &chain) == XR_SUCCESS);
    CHECK(get() == XR_ERROR_FEATURE_UNSUPPORTED);
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    CHECK(update(chain, state) == XR_SUCCESS);
    CHECK(host.native_updates == after_custom + 2);
    CHECK(release(chain) == XR_SUCCESS);
    CHECK(reinterpret_cast<PFN_xrDestroySession>(proc("xrDestroySession"))(game) == XR_SUCCESS);
    // Reuse the handles with a GLES session. A Vulkan update in the wrong
    // graphics API belongs to the runtime's validation path.
    XrBaseInStructure gles{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
    info.next = &gles;
    REQUIRE(reinterpret_cast<PFN_xrCreateSession>(proc("xrCreateSession"))(xr, &info, &game) == XR_SUCCESS);
    REQUIRE(make(game, &image, &chain) == XR_SUCCESS);
    host.update_result = XR_ERROR_VALIDATION_FAILURE;
    sampler = venture::xr::default_sampler();
    CHECK(update(chain, state) == XR_ERROR_VALIDATION_FAILURE);
    CHECK(release(chain) == XR_SUCCESS);
    CHECK(reinterpret_cast<PFN_xrDestroySession>(proc("xrDestroySession"))(game) == XR_SUCCESS);
    CHECK(reinterpret_cast<PFN_xrDestroyInstance>(proc("xrDestroyInstance"))(xr) == XR_SUCCESS);
  }
}

TEST_CASE("clipping a menu and one eye in the same frame preserves the other eye and queued layers") {
  host = {};
  XrInstance xr{};
  XrSession game{};
  XrBaseInStructure binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
  SUBCASE("Vulkan uses the top row as origin") { host.mutable_fov = true; }
  SUBCASE("the GLES image origin is at the opposite edge") {
    host.mutable_fov = true;
    binding.type = XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR;
  }
  SUBCASE("the runtime requires its original field of view") {}
  SUBCASE("other runtimes retain their own field of view") {
    host.runtime_name = "Other runtime";
    host.mutable_fov = true;
  }
  const bool adjust = host.mutable_fov && std::string_view(host.runtime_name) != "Other runtime";
  const auto resolve_game = start_layer(xr);
  XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO, &binding};
  REQUIRE(reinterpret_cast<PFN_xrCreateSession>(resolve_game("xrCreateSession"))(xr, &info, &game) == XR_SUCCESS);
  CHECK(host.starts == 0);
  {
    const auto make = reinterpret_cast<PFN_xrCreateSwapchain>(resolve_game("xrCreateSwapchain"));
    const auto destroy = reinterpret_cast<PFN_xrDestroySwapchain>(resolve_game("xrDestroySwapchain"));
    const auto end = reinterpret_cast<PFN_xrEndFrame>(resolve_game("xrEndFrame"));
    XrSwapchainCreateInfo image{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    image.width = image.height = 80;
    image.arraySize = 2;
    image.faceCount = image.sampleCount = image.mipCount = 1;
    XrSwapchain chain{};
    REQUIRE(make(game, &image, &chain) == XR_SUCCESS);
    const XrSwapchainSubImage overshoot{chain, {{-20, 0}, {100, 100}}, 1};
    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerCylinderKHR curved{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR};
    XrCompositionLayerEquirectKHR sphere{XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR};
    XrCompositionLayerEquirect2KHR sky{XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR};
    quad.subImage = curved.subImage = sphere.subImage = sky.subImage = overshoot;
    XrCompositionLayerImageLayoutFB layout{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB};
    XrCompositionLayerProjection eyes{XR_TYPE_COMPOSITION_LAYER_PROJECTION, &layout};
    XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                               {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
    const float edge = std::atan(1.0f);
    views[0].fov = views[1].fov = {-edge, edge, edge, -edge};
    views[0].subImage = {chain, {{0, 0}, {80, 80}}, 0};
    views[1].subImage = overshoot;
    eyes.viewCount = 2;
    eyes.views = views;
    const auto header = [](const auto& layer) { return reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer); };
    const XrCompositionLayerBaseHeader* layers[]{header(quad), header(curved), header(sphere), header(sky), header(eyes)};
    const XrFrameEndInfo frame{XR_TYPE_FRAME_END_INFO, nullptr, 1, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 5, layers};
    host.original = &frame;
    for (bool flip : {false, true}) {
      layout.flags = flip ? XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB : 0;
      host.inspect = [&](const XrFrameEndInfo& received) {
        REQUIRE(received.layerCount == 5);
        const auto check = [&](const XrSwapchainSubImage& sub) {
          CHECK(sub.swapchain == chain);
          CHECK(sub.imageArrayIndex == 1);
          CHECK(sub.imageRect.offset.x == 0);
          CHECK(sub.imageRect.extent.width == 80);
          CHECK(sub.imageRect.extent.height == 80);
        };
        check(reinterpret_cast<const XrCompositionLayerQuad*>(received.layers[0])->subImage);
        check(reinterpret_cast<const XrCompositionLayerCylinderKHR*>(received.layers[1])->subImage);
        check(reinterpret_cast<const XrCompositionLayerEquirectKHR*>(received.layers[2])->subImage);
        check(reinterpret_cast<const XrCompositionLayerEquirect2KHR*>(received.layers[3])->subImage);
        const auto& projection = *reinterpret_cast<const XrCompositionLayerProjection*>(received.layers[4]);
        CHECK(projection.next == &layout);
        check(projection.views[1].subImage);
        CHECK(projection.views[0].fov.angleLeft == -edge);
        const auto& fov = projection.views[1].fov;
        const bool up_low = (binding.type == XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR) != flip;
        CHECK(std::tan(fov.angleLeft) == doctest::Approx(adjust ? -0.6 : -1.0));
        CHECK(fov.angleRight == edge);
        CHECK(std::tan(fov.angleUp) == doctest::Approx(adjust && !up_low ? 0.6 : 1.0));
        CHECK(std::tan(fov.angleDown) == doctest::Approx(adjust && up_low ? -0.6 : -1.0));
      };
      CHECK(end(game, &frame) == XR_SUCCESS);
      CHECK(views[1].fov.angleLeft == -edge);
      CHECK(quad.subImage.imageRect.offset.x == -20);
    }
    host.inspect = {};
    REQUIRE(destroy(chain) == XR_SUCCESS);
  }
  CHECK(reinterpret_cast<PFN_xrDestroySession>(resolve_game("xrDestroySession"))(game) == XR_SUCCESS);
  CHECK(reinterpret_cast<PFN_xrDestroyInstance>(resolve_game("xrDestroyInstance"))(xr) == XR_SUCCESS);
}
}  // namespace
