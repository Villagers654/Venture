#include <doctest/doctest.h>

#include "hle/openxr/state.h"
#include "xr/host_xr.h"
#include <array>
#include <cstdlib>
#include <string_view>

namespace {
using namespace venture;
namespace api = venture::hle::openxr;
constexpr std::int64_t period = 11'111'111;
constexpr XrExtent2Di native{2000, 1800};
template <class T> T handle(std::uintptr_t v) { return reinterpret_cast<T>(v); }
bool adaptive_enabled() {
  const auto* setting = std::getenv("VENTURE_XR_ADAPTIVE_RESOLUTION");
  return gpu_frames::enabled() && (!setting || std::string_view(setting) != "0");
}

struct Scene {
  XrCompositionLayerProjectionView views[2]{{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                             {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
  const XrCompositionLayerBaseHeader* header = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer);
  XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
  std::array<XrSwapchain, 2> eyes{handle<XrSwapchain>(101), handle<XrSwapchain>(102)};
  xr::AdaptiveResolution controller;
  DynamicResolution tuning;
  std::uint64_t index{};

  Scene() {
    layer.views = views;
    layer.viewCount = 2;
    layer.space = handle<XrSpace>(103);
    end.layerCount = 1;
    end.layers = &header;
    for (unsigned i = 0; i < 2; ++i) views[i].subImage.swapchain = eyes[i];
  }
  XrExtent2Di size(XrTime when) {
    auto result = native;
    controller.recommend(when, eyes, result);
    return result;
  }
  void present(XrExtent2Di extent) {
    for (auto& view : views) view.subImage.imageRect.extent = extent;
  }
  void step(std::int64_t gpu, std::int64_t display = period, bool ignore = false) {
    ++index;
    end.displayTime += period;
    auto recommended = size(end.displayTime);
    present(ignore ? native : recommended);
    controller.observe(end, display, {index, gpu}, tuning);
  }
  void repeat(unsigned count, std::int64_t gpu) {
    while (count--) step(gpu);
  }
};

TEST_CASE("Adaptive viewports bring a synthetic GPU-limited scene under the 90 Hz budget and recover") {
  Scene app;
  const bool adaptive = adaptive_enabled();
  unsigned over = 0, changes = 0;
  int lowest = 100;
  // 3 ms of fixed work plus 11 ms proportional to pixels for four seconds.
  // Then return to a quiet scene. All frames are still rendered.
  for (int n = 0; n < 720; ++n) {
    const auto scale = app.controller.percent();
    const auto viewport = adaptive ? app.size(app.end.displayTime + period) : native;
    const auto pixel_cost = 11'000'000LL * viewport.width * viewport.height / (native.width * native.height);
    const auto gpu = n < 360 ? 3'000'000 + pixel_cost : 6'000'000;
    over += gpu > period;
    if (adaptive) app.step(gpu);
    changes += app.controller.percent() != scale;
    lowest = std::min(lowest, app.controller.percent());
    if (n == 359) CHECK(app.controller.percent() == (adaptive ? 85 : 100));
  }
  MESSAGE("90 Hz model, 720 frames, over-budget GPU samples 360 -> ", over,
          ", lowest linear resolution ", lowest, "%, changes ", changes);
  CHECK(over == (adaptive ? 85 : 360));
  CHECK(changes == (adaptive ? 6 : 0));
  CHECK(lowest == (adaptive ? 85 : 100));
  CHECK(app.controller.percent() == 100);
  CHECK_FALSE(app.controller.stopped());
}

TEST_CASE("Custom response speed changes the sample window for both reductions and recovery") {
  for (const auto& [speed, samples] : {std::pair{"fast", 12}, {"normal", 24}, {"slow", 48}}) {
    Scene app;
    app.tuning = DynamicResolution::parse("90", speed);
    app.repeat(samples, 14'000'000);  // First frame establishes the display period.
    CHECK(app.controller.percent() == 100);
    app.step(14'000'000);
    CHECK(app.controller.percent() == 95);
    app.repeat(6 + 3 * samples - 1, 5'000'000);
    CHECK(app.controller.percent() == 95);
    app.step(5'000'000);
    CHECK(app.controller.percent() == 100);
  }
}

TEST_CASE("Custom minimum limits each dimension and retains the ineffective scaling fallback") {
  for (const auto* minimum : {"50", "65", "95"}) {
    Scene app;
    app.tuning = DynamicResolution::parse(minimum, "fast");
    int lowest = 100;
    for (int i = 0; i < 240; ++i) {
      const auto scale = app.controller.percent();
      app.step(12'000'000 + 1000 * scale * scale);
      lowest = std::min(lowest, app.controller.percent());
    }
    CHECK(lowest == std::atoi(minimum));
    CHECK(app.controller.stopped());
    CHECK(app.controller.percent() == 100);
  }
}

TEST_CASE("Adaptive viewports reject timing gaps, isolated hitches and CPU stalls") {
  Scene app;
  for (int i = 0; i < 180; ++i) app.step(i % 6 ? 5'000'000 : 30'000'000);
  CHECK(app.controller.percent() == 100);
  app.repeat(60, 0);
  CHECK(app.controller.percent() == 100);
  for (int i = 0; i < 90; ++i) app.step(13'000'000, 0);
  CHECK(app.controller.percent() == 100);
  app.repeat(30, 13'000'000);
  CHECK(app.controller.percent() == 95);
  SUBCASE("missing timestamps") { app.repeat(8, -1); }
  SUBCASE("unknown display period") { app.step(14'000'000, 0); }
  SUBCASE("slower frame cap") {
    for (int i = 0; i < 90; ++i) app.step(13'000'000, 16'666'667);
  }
  CHECK(app.controller.percent() == 100);
}

TEST_CASE("Adaptive viewports stop on reallocation, ignored hints or no return on lower resolution") {
  Scene app;
  app.repeat(26, 13'000'000);
  REQUIRE(app.controller.percent() == 95);
  SUBCASE("replacement") {
    app.eyes[0] = handle<XrSwapchain>(200);
    app.step(13'000'000);
  }
  SUBCASE("retirement") { app.controller.retire(app.eyes[1]); }
  SUBCASE("ignoring the requested size") {
    for (int i = 0; i < 6; ++i) app.step(13'000'000, period, true);
  }
  SUBCASE("pixel-independent workload") { app.repeat(70, 13'000'000); }
  CHECK(app.controller.stopped());
  CHECK(app.controller.percent() == 100);
  app.repeat(120, 15'000'000);
  CHECK(app.controller.percent() == 100);
}

TEST_CASE("Adaptive viewports preserve pipelined requests and never count a GPU sample twice") {
  Scene app;
  app.repeat(24, 13'000'000);
  const auto next = app.end.displayTime + 2 * period;
  CHECK(app.size(next).width == native.width);
  app.step(13'000'000);
  CHECK(app.controller.percent() == 95);
  CHECK(app.size(next).width == native.width);
  CHECK(app.size(next + period).width == 1900);
  for (unsigned i = 0; i < 40; ++i) {
    app.end.displayTime += period;
    app.present(app.size(app.end.displayTime));
    app.controller.observe(app.end, period, {app.index, 16'000'000});
  }
  CHECK(app.controller.percent() == 100);
}

TEST_CASE("A scene that improves but cannot meet its budget at the floor gets full quality back") {
  Scene app;
  int lowest = 100;
  for (int i = 0; i < 180; ++i) {
    const auto scale = app.controller.percent();
    app.step(4'000'000 + 1400 * scale * scale);
    lowest = std::min(lowest, app.controller.percent());
  }
  CHECK(lowest == 80);
  CHECK(app.controller.stopped());
  CHECK(app.controller.percent() == 100);
}

XrResult XRAPI_CALL views(XrInstance, XrSystemId, XrViewConfigurationType, std::uint32_t capacity,
                          std::uint32_t* count, XrViewConfigurationView* entries) {
  *count = 2;
  if (capacity >= 2) for (int i = 0; i < 2; ++i) {
    entries[i].recommendedImageRectWidth = native.width;
    entries[i].recommendedImageRectHeight = native.height;
    entries[i].maxImageRectWidth = entries[i].maxImageRectHeight = 4096;
  }
  return XR_SUCCESS;
}
XrResult XRAPI_CALL system_properties(XrInstance, XrSystemId, XrSystemProperties* out) {
  out->graphicsProperties.maxSwapchainImageWidth = out->graphicsProperties.maxSwapchainImageHeight = 4096;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL resolve(XrInstance, const char* name, PFN_xrVoidFunction* out) {
  if (std::string_view(name) == "xrEnumerateViewConfigurationViews") *out = reinterpret_cast<PFN_xrVoidFunction>(views);
  else if (std::string_view(name) == "xrGetSystemProperties") *out = reinterpret_cast<PFN_xrVoidFunction>(system_properties);
  else return XR_ERROR_FUNCTION_UNSUPPORTED;
  return XR_SUCCESS;
}

TEST_CASE("Guest OpenXR keeps allocation and quad recommendations fixed during sustained GPU load") {
  Scene app;
  auto session = handle<XrSession>(100);
  auto& host = xr::host_xr();
  struct Restore {
    void* original;
    ~Restore() {
      xr::host_xr().get_instance_proc_addr = original;
      xr::invalidate_host_procedures();
    }
  } restore{host.get_instance_proc_addr};
  host.get_instance_proc_addr = reinterpret_cast<void*>(resolve);
  xr::invalidate_host_procedures();
  api::state().enabled.insert("XR_META_recommended_layer_resolution");
  api::track_handle(session, "XrSession", host.instance);
  api::track_handle(app.layer.space, "XrSpace", session);
  for (auto eye : app.eyes) {
    api::track_handle(eye, "XrSwapchain", session);
    auto& chain = api::state().swapchains[eye];
    chain.info.width = native.width;
    chain.info.height = native.height;
  }
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
  quad.space = app.layer.space;
  quad.size = {1, 1};
  quad.subImage.swapchain = app.eyes[0];
  XrRecommendedLayerResolutionGetInfoMETA query{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_GET_INFO_META};
  auto get = [&](const XrCompositionLayerBaseHeader* layer) {
    query.layer = layer;
    XrRecommendedLayerResolutionMETA answer{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META};
    REQUIRE(api::guest::xrGetRecommendedLayerResolutionMETA(session, &query, &answer) == XR_SUCCESS);
    REQUIRE(answer.isValid);
    return answer.recommendedImageDimensions;
  };
  query.predictedDisplayTime = period;
  auto ui = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
  const auto start = get(ui);
  CHECK(get(app.header).width == native.width);
  auto& controller = api::state().adaptive_resolution;
  for (unsigned n = 1; n <= 28; ++n) {
    query.predictedDisplayTime = n * period;
    app.present(get(app.header));
    app.end.displayTime = query.predictedDisplayTime;
    if (gpu_frames::enabled()) {
      gpu_frames::submission_timed(gpu_frames::submission_begins(), 14'000'000);
      // Use the same delayed signal and frame boundary as the real end path.
      controller.observe(app.end, period, gpu_frames::completed_sample());
      gpu_frames::frame_ended(query.predictedDisplayTime, period);
    }
  }
  query.predictedDisplayTime += period;
  const auto scaled = adaptive_enabled();
  CHECK(get(app.header).width == (scaled ? 1900 : 2000));
  CHECK(get(app.header).height == (scaled ? 1710 : 1800));
  app.views[0].subImage.swapchain = XR_NULL_HANDLE;
  CHECK(get(app.header).width == native.width);
  app.views[1].subImage.swapchain = XR_NULL_HANDLE;
  CHECK(get(app.header).height == native.height);
  CHECK(get(ui).width == start.width);
  CHECK(get(ui).height == start.height);
  api::state().swapchains.clear();
  api::state().objects.clear();
  api::state().enabled.clear();
  controller = {};
}
}  // namespace
