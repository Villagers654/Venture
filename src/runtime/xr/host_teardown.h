#pragma once
#include <openxr/openxr.h>
#include <functional>
namespace venture::xr {
// Runs a host teardown call (xrDestroySession, xrDestroySwapchain) under a
// fault guard. The Oculus PC runtime (Meta Horizon 1.208) has called through a
// null pointer inside xrDestroySwapchain and, with no swapchain destroyed,
// inside xrDestroySession after its menu quit a game (Dead and Buried). A
// fault ends the call with XR_ERROR_RUNTIME_FAILURE instead of the game: the
// handle counts as gone, and no further host teardown call is made (the
// runtime releases a process's objects when it exits).
XrResult guarded_host_teardown(const char *call, const std::function<XrResult()> &teardown);
bool host_teardown_faulted();
// A new host instance starts with teardown calls allowed again.
void reset_host_teardown_fault();
void note_host_teardown_fault();
}  // namespace venture::xr
