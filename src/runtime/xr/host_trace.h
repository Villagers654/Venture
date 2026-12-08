#pragma once
#include <cstdint>
#include <string_view>

// The host XR trace, the compositor diagnostic build's recorder
// (VENTURE_XR_TRACE_BUILD turns it on; VENTURE_XR_TRACE=0 or 1 overrides). It
// writes what Venture asks of the host VR runtime to a file beside the runtime
// log (<log>.xrtrace, the previous 64 MB in <log>.xrtrace.1), flushed every
// frame, so it survives the runtime or its compositor going down:
//
// - every frame call (xrWaitFrame, xrBeginFrame, xrEndFrame with each layer's
//   type, swapchain, image rectangle, pose and size), every swapchain call and
//   every session call, with its result and how long the runtime took;
// - every event the runtime sends (session states, interaction profiles,
//   reference spaces, instance loss);
// - layers that name a swapchain that was destroyed or has no released image,
//   poses that are not finite, and empty rectangles, marked BAD;
// - once a second: memory (available, swap, pressure), Venture's own memory,
//   the GPU's memory, the per-second counts of the frequent calls left out of
//   the file (input and space queries), and any runtime call still running.
//
// The calls are reached through the linker (host_trace_wrap.cpp, Linux only),
// so every call site is covered; elsewhere nothing is written.
namespace venture::xr::host_trace {
bool enabled() noexcept;
// Monotonic nanoseconds, the trace's clock.
std::int64_t now() noexcept;
// A call that returned. `detail` describes its arguments or results.
void call(const char* name, int result, std::int64_t begin_ns, std::int64_t end_ns, std::string_view detail = {});
// A frequent call, counted for the once-a-second line unless it failed.
void quiet_call(const char* name, int result, std::int64_t begin_ns, std::int64_t end_ns);
// A call in progress, shown by the once-a-second line when it runs a second or
// more (a runtime that stopped answering). Returns a slot for finished().
int started(const char* name, std::int64_t begin_ns) noexcept;
void finished(int slot) noexcept;
// Swapchain bookkeeping for the layer checks.
void swapchain_created(std::uint64_t handle, std::string_view description);
void swapchain_destroyed(std::uint64_t handle);
void swapchain_released(std::uint64_t handle);
// A swapchain's state for a layer: empty when fine, else why it is BAD.
std::string_view swapchain_problem(std::uint64_t handle);
// A free-form line.
void note(std::string_view text);
}  // namespace venture::xr::host_trace
