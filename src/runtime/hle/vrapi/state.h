#pragma once
#include "hle/vrapi/vrapi.h"
#include "xr/math.h"
#include "xr/bindings.h"
#include "xr/session.h"
#include "xr/xr_images.h"
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
namespace venture::hle::vrapi {
using namespace abi;
using namespace venture::xr;
struct HostChain {
  XrSwapchain handle{};
  std::vector<XrSwapchainImageVulkanKHR> images;
  bool sampler_current = false;
  bool encoded_srgb = false;
  VkFormat format{};  // actual host image format after negotiation
  std::uint32_t width = 0, height = 0;  // host image size; smaller than the ring's for a scaled eye
};
struct Ring {
  ImageDesc desc;
  std::vector<std::uint32_t> textures;
  std::vector<bool> owned;
  // The application's own texture in that slot (XrImages::adopt_texture).
  std::vector<bool> adopted;
  // An application texture whose format no host image takes (RGB565: Easter Rising): its slot
  // keeps the ring's own RGBA8 texture, which each frame takes a converting blit of it. 0: none.
  std::vector<std::uint32_t> converted;
  // Host images are created on first use. The same slot may be submitted
  // with different row orders, sampling requirements or color encodings.
  std::vector<HostChain> host;
  // Size of the displayed (unsampled) host chains, chosen at the ring's first
  // displayed use: smaller than the ring for an eye past the reported eye size
  // (presentation_size in swapchains.cpp). Zero until then.
  VkExtent2D present{};
  static constexpr std::size_t sampled = 2, encoded = 4, chains_per_slot = 8;
  std::size_t host_chain(int slot, bool bottom_up, bool sample = false, bool inhibit_srgb = false) const {
    const bool encoded_bytes = inhibit_srgb && desc.srgb_format() != desc.vk_format;
    return std::size_t(slot) * chains_per_slot + (bottom_up ? 1 : 0) +
           (sample ? sampled : 0) + (encoded_bytes ? encoded : 0);
  }
  // VrApi does not document initial sampler values. Use linear/edge sampling
  // for a fresh compositor texture, transparent border and no anisotropy.
  TextureSamplerState sampler{TextureFilter::linear, TextureFilter::linear,
      TextureWrap::clamp_edge, TextureWrap::clamp_edge, {0, 0, 0, 0}, 1};
};
struct Input {
  LateBindings late;
  XrActionSet set{};
  XrPath hands[2]{};
  XrSpace grip[2]{}, aim[2]{};
  // VrApi owns the handles and reads them only with the two hand paths.
  // The VrApi state mutex protects each raw host state through its input sync.
  template<class T> struct Action {
    XrAction handle{};
    std::uint64_t sampled[2]{};
    T value[2]{};
    operator XrAction() const { return handle; }
  };
  std::uint64_t snapshot = 0;
  Action<XrActionStatePose> grip_action;
  XrAction aim_action{}, haptic{};
  Action<XrActionStateFloat> trigger, squeeze;
  Action<XrActionStateVector2f> stick, pad;
  Action<XrActionStateBoolean> a, b, click, menu, touch_trigger, touch_stick, touch_a, touch_b, touch_rest;
  // The player's buttons for the stick's directions (controls::push_stick).
  Action<XrActionStateBoolean> stick_up, stick_down, stick_left, stick_right;
  Action<XrActionStateBoolean> other_stick_up, other_stick_down, other_stick_left, other_stick_right;
  // Without XR_EXT_dpad_binding: the pad and its press, split into halves here.
  Action<XrActionStateBoolean> pad_press;
  // Each hand's host profile (its offset and halves), refreshed when the host
  // reports a change; the grip and aim spaces carry that controller's offset.
  XrPath profiles[2]{};
  std::string profile_names[2];
  bool profiles_stale = true;
  XrHandTrackerEXT trackers[2]{};
  bool hands_supported = false;
  bool hands_required = false;
};
struct State {
  std::recursive_mutex mutex;
  bool initialized = false;
  Init init{};
  bool srgb_front_buffer = false;
  Mobile *mobile{};
  std::uintptr_t generation = 0x51500000;
  XrSpace local{}, stage{}, view{}, app{};
  std::int32_t tracking_space = 0;
  XrPosef transform{{0, 0, 0, 1}, {0, 0, 0}};
  Input input;
  bool token = false;
  bool frame_bound = false; // Wait/begin/submission binds the index; prediction never does.
  bool next_token = false, wait_in_progress = false;
  std::uint64_t next_frame_index = 0;
  XrTime predicted_time = 0, next_predicted_time = 0;
  XrDuration predicted_period = 0, next_predicted_period = 0;
  // Monotonic time the current waited frame became the renderer's next frame:
  // its host wait returned or the previous frame completed.
  std::int64_t frame_ready_ns = 0;
  bool final_frame = false;
  std::deque<std::int64_t> submissions;
  std::uint64_t frame_index = 0;
  std::uint64_t prediction_index = 0; // Index associated with the prediction origin.
  std::int64_t input_frame_index = -1; // Latest frame whose prediction sampled input.
  bool prediction_input_sampled = false; // One legacy input sample until the next actual wait.
  std::uint32_t recenter_count = 0;
  // vrapi_SetRemoteEmulation: a Gear VR-era app's controller also acts as the
  // headset's touchpad and back button (on until the app turns it off).
  bool remote_emulation = true;
  // The app read a controller's state itself (vrapi_GetCurrentInputState): it
  // has their trigger, and remote emulation taps only for A and stick clicks.
  bool app_reads_controllers = false;
  // A Gear VR era app's one controller: the hand (0 left, 1 right) last pressed with.
  int gear_hand = 1;
  std::map<TextureSwapChain *, std::unique_ptr<Ring>> rings;
  std::map<std::int32_t, std::int32_t> properties;
  std::map<std::int32_t, float> float_properties;
  std::deque<std::int32_t> events;
  std::int32_t cpu_level = 2, gpu_level = 2, latency_mode = 0;
  std::uint32_t perf_threads[2]{}; // Last tid hinted per vrapi_SetPerfThread type.
};
State &state();
bool valid(Mobile *);
// An app built for VrApi before 1.16, when Quest support came, knew only Gear VR
// and Go: square eye buffers and one field of view for both axes. Such apps
// derive their projection from that (Annie Amber, Smash Hit). State lock held.
bool gear_vr_era();
// The hand behind VrApi controller id 1 or 2: for a Gear VR era app, whose one
// controller follows the hand last pressed with (state().gear_hand), always that
// hand, except for remote emulation's own reads, which see both hands.
int controller_hand(std::uint32_t id);
std::int32_t result(XrResult, const char *operation);
void failure(const char *, std::int32_t);
XrResult pump_events();
enum class FrameUse { submit, wait };
// A waited frame still unbegun this long after its predicted display time, its
// predecessor's completion and the next wait finding it unbegun was abandoned
// by the application. A slow renderer begins its next frame within it once the
// previous one completes, and so does a renderer after a simulation stall.
inline constexpr std::int64_t abandoned_frame_ns = 2'000'000'000;
XrResult ensure_frame(std::uint64_t, Mobile *expected = nullptr, FrameUse = FrameUse::submit);
void complete_frame(); // Both API/session locks held; successful end or empty discard.
void wake_frame_waiters();
XrResult initialize_input();
void destroy_input();
void forget_haptic_level(int hand);
void cancel_haptics();
std::uint64_t expired_haptic_buffers();
XrResult sync_input();
XrTime time_from_seconds(double);
double seconds_from_time(XrTime);
Pose pose(XrPosef);
XrPosef pose(Pose);
Tracking tracking_at(XrTime, XrSpace target);
XrResult destroy_host_chains();
XrResult set_app_space(XrPosef);
// Set while Venture itself reads controller state, which is not the app's read.
inline thread_local bool internal_input_read = false;
} // namespace venture::hle::vrapi
