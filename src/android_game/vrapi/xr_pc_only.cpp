// The PC runtime's eye gaze (for its own foveated rendering) and performance
// overlay, which the shared XR session code calls, have nothing to do in a
// game on the headset: the headset's runtime foveates and the overlay draws
// with Venture's Vulkan device, which a native headset session does not have
// (stats_overlay.h: extend is null there). A 2D app's panel in the headset is
// the PC runtime's too (xr/panel_window.h): on a headset the system shows 2D
// apps, so a VR session never has a panel session to release first.
#include "core/capture.h"
#include "xr/eye_gaze.h"
#include "xr/host_teardown.h"
#include "xr/panel_window.h"
#include "xr/stats_overlay.h"

namespace venture::xr::eye_gaze {
bool requested() { return false; }
bool available() { return false; }
XrActionSet action_set(XrInstance) { return XR_NULL_HANDLE; }
void add_binding(XrInstance, std::string_view, std::vector<XrActionSuggestedBinding>&) {}
void before_attach(XrInstance) {}
void attached(XrSession) {}
void forget_session(XrSession) {}
std::optional<XrVector3f> direction(XrTime) { return std::nullopt; }
}  // namespace venture::xr::eye_gaze

namespace venture::xr::stats_overlay {
void set_enabled(bool) {}
std::shared_ptr<const Frame> extend(XrSession, const XrFrameEndInfo&, std::shared_ptr<const void>) { return nullptr; }
void reset_session(XrSession) {}
}  // namespace venture::xr::stats_overlay

namespace venture::xr::panel {
void release_headset() {}
}  // namespace venture::xr::panel

// The guard against a PC runtime that faults in its own teardown (xr/host_teardown.h) is
// a Windows one; the headset's runtime is called directly.
namespace venture::xr {
XrResult guarded_host_teardown(const char*, const std::function<XrResult()>& teardown) { return teardown(); }
bool host_teardown_faulted() { return false; }
void reset_host_teardown_fault() {}
void note_host_teardown_fault() {}
}  // namespace venture::xr

// The diagnostic build's session recorder (core/capture.h) is the PC runtime's;
// the stall watcher and the XR session report to it, and a headset game records nothing.
namespace venture::capture {
bool enabled() noexcept { return false; }
void host_call(std::int32_t, std::uint8_t, const char*, std::uint64_t, std::int64_t, std::int64_t) noexcept {}
void frame(std::int32_t, std::int64_t, std::int64_t) noexcept {}
}  // namespace venture::capture
