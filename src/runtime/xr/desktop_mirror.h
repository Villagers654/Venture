// The desktop mirror: a normal resizable window showing one of the game's eyes
// (the left unless VENTURE_MIRROR_EYE picks the right), like the spectator
// window of a native PC VR game (Unreal's default SingleEyeCroppedToFill,
// Unity's left-eye mirror). VENTURE_MIRROR selects it (xr/display_override.h);
// off creates nothing.
//
// The window lives in a process of its own (xr/mirror_process.h), with its own
// Vulkan device on the same GPU: programs that inject into processes to hook
// window presentation (GPU Tweak III's and other overlays, capture tools)
// then hook only that process. In the game's process they crashed the game
// inside the driver; in the window's they can at most end the mirror. The
// game's process creates no window, surface or swapchain.
//
// The render thread records one GPU blit from the host swapchain image it just
// filled (after the copy and color conversion, before xrReleaseSwapchainImage,
// on the binding queue) into one of two images exported to the window process
// at the window's size, and releases it there. The mirror thread hands the
// finished image over; the window process copies it to its swapchain,
// presents and returns it. Nothing is read back to the CPU. Frames are paced
// to the desktop refresh rate, the XR loop never waits for the window, and
// with no image returned a frame is simply not mirrored. If the window
// process ends, the mirror stops and the game keeps running.
//
// Closing the window hides the mirror for the rest of the run; the game keeps
// running. A minimized window costs nothing.
#pragma once
#include "xr/api.h"

namespace venture::xr {
struct MirrorSource {
  VkImage image = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  std::uint32_t layer = 0;
  // The eye's pixels in `image`, row 0 at the top (what the host samples).
  XrRect2Di rect{};
  // The eye's optical axis within `rect`, 0..1 from its left and top edges;
  // a cropped mirror centres on it.
  float axis_x = 0.5f, axis_y = 0.5f;
  std::uint32_t samples = 1;
};
// The optical axis of a view with this field of view.
void mirror_axis(const XrFovf& fov, float& x, float& y);
// True while the mirror takes a frame now: a shared image is free and a frame
// is due, or the mirror has yet to start. Cheap; false whenever the mirror is
// off, closed, minimized or waiting for the window process.
bool mirror_ready();
// Render thread, with `source.image` in COLOR_ATTACHMENT_OPTIMAL (an acquired
// and filled color swapchain image) and no Vulkan work of its
// own pending. Never blocks on the window. The first call starts the window.
void mirror_capture(const XrGraphicsBindingVulkanKHR& binding, bool shared_queue, const MirrorSource& source);
} // namespace venture::xr
