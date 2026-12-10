// The host XR trace through the linker (VENTURE_XR_TRACE_BUILD, Linux): this
// test links with the same --wrap options as venture-runtime, so its calls to
// the loader reach xr/host_trace_wrap.cpp. With no instance the loader refuses
// them, which the trace records; the layers are described before the call.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "common/log.h"
#include "xr/host_trace.h"

#include <doctest/doctest.h>
#include <openxr/openxr.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace venture;

TEST_CASE("host XR trace: frames, their layers, failures and a stalled call") {
  const auto dir = fs::temp_directory_path() / ("venture-xr-trace-" + std::to_string(getpid()));
  fs::remove_all(dir);
  fs::create_directories(dir);
  log::set_file((dir / "runtime.log").string());
  REQUIRE(xr::host_trace::enabled());

  // 0x10 exists but has no released image; 0x30 was never created.
  xr::host_trace::swapchain_created(0x10, "test swapchain");
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
  quad.space = reinterpret_cast<XrSpace>(std::uintptr_t(0x20));
  quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
  quad.subImage.swapchain = reinterpret_cast<XrSwapchain>(std::uintptr_t(0x10));
  quad.subImage.imageRect = {{0, 0}, {64, 32}};
  quad.pose.orientation.w = 1;
  quad.size = {1.0f, 0.5f};
  XrCompositionLayerQuad broken = quad;
  broken.pose.position.x = NAN;
  broken.subImage.swapchain = reinterpret_cast<XrSwapchain>(std::uintptr_t(0x30));
  const XrCompositionLayerBaseHeader* layers[] = {reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad),
                                                  reinterpret_cast<const XrCompositionLayerBaseHeader*>(&broken)};
  XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
  end.displayTime = 123;
  end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
  end.layerCount = 2;
  end.layers = layers;
  CHECK(XR_FAILED(xrEndFrame(XR_NULL_HANDLE, &end)));
  XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
  CHECK(XR_FAILED(xrPollEvent(XR_NULL_HANDLE, &event)));

  // A call the runtime does not answer shows in the once-a-second line.
  const int slot = xr::host_trace::started("xrWaitFrame", xr::host_trace::now());
  std::this_thread::sleep_for(std::chrono::milliseconds(2300));
  xr::host_trace::finished(slot);

  std::ifstream in(dir / "runtime.log.xrtrace", std::ios::binary);
  const std::string text{std::istreambuf_iterator<char>(in), {}};
  CHECK(text.starts_with("# Venture host XR trace, pid "));
  const auto frame = text.find(" xrEndFrame ");
  REQUIRE(frame != std::string::npos);
  const auto line = text.substr(frame, text.find('\n', frame) - frame);
  CHECK(line.find(" FAIL ") != std::string::npos);
  CHECK(line.find("BAD(") != std::string::npos);
  CHECK(line.find("swapchain with no released image 0x10") != std::string::npos);
  CHECK(line.find("unknown swapchain 0x30") != std::string::npos);
  CHECK(line.find(" pose") != std::string::npos);
  CHECK(line.find("display=123 blend=1 layers=2 | L0 quad space=0x20") != std::string::npos);
  CHECK(line.find("rect=0,0 64x32") != std::string::npos);
  CHECK(text.find(" xrPollEvent ") != std::string::npos);
  CHECK(text.find(" SECOND ") != std::string::npos);
  CHECK(text.find(" STALL xrWaitFrame running ") != std::string::npos);
  // The first GPU scan says what it saw, whether or not it found a GPU client.
  CHECK(text.find(" gpu_scan=procs:") != std::string::npos);
  in.close();
  log::set_file("");
  fs::remove_all(dir);
}
