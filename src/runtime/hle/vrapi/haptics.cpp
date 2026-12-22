#include "xr/haptic_output.h"
#include "xr/haptic_sequence.h"
#include "core/wait.h"
#include "core/av_telemetry.h"
#include "hle/vrapi/state.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <thread>

namespace venture::hle::vrapi {
namespace {
// VrApi_Input.h exposes an amplitude byte stream with a capability-selected
// sample duration. Approximate that envelope with timed core OpenXR pulses;
// no claim of PCM carrier reproduction or hardware sample-rate control.
constexpr std::int64_t sample_ns = 4'000'000;
std::atomic<std::uint64_t> expired_buffers{0};
struct Buffer {
  XrSession session;
  XrHapticActionInfo action;
  std::int64_t start;
  std::deque<venture::xr::HapticSample> samples;
  std::size_t played = 0;
  std::int64_t submitted = 0;
};
struct Haptics {
  std::mutex mutex;
  std::condition_variable_any changed;
  std::deque<Buffer> buffers[2];
  std::jthread worker;
  Haptics() {
    (void)av::enabled();
    av::emit({{"kind", "haptic_buffer_monitor"}, {"api", "vrapi_buffer"}, {"version", 1}});
    worker = std::jthread([this](std::stop_token stop) { run(stop); });
  }
  ~Haptics() {
    worker.request_stop();
    changed.notify_all();
  }
  void run(std::stop_token stop) {
    std::unique_lock lock(mutex);
    while (!stop.stop_requested()) {
      std::int64_t delay = 1'000'000'000;
      auto now = monotonic_ns();
      for (unsigned hand = 0; hand < 2; ++hand) {
        auto& queue = buffers[hand];
        if (queue.empty())
          continue;
        auto &b = queue.front();
        auto due = b.start + std::int64_t(b.played) * sample_ns;
        if (now < due) {
          delay = std::min(delay, due - now);
          continue;
        }
        // A short scheduling delay should not erase the attack. A genuinely
        // expired buffer is still dropped and subsequent windows stay on time.
        auto late = std::size_t((now - due) / sample_ns);
        if (late >= b.samples.size()) {
          if (!b.samples.empty()) {
            expired_buffers.fetch_add(1, std::memory_order_relaxed);
            const auto peak = std::ranges::max_element(b.samples, {}, &venture::xr::HapticSample::amplitude);
            av::emit({{"kind", "haptic_buffer_drop"}, {"api", "vrapi_buffer"}, {"reason", "expired"},
                {"hand", hand == 0 ? "/user/hand/left" : "/user/hand/right"},
                {"submit_ns", b.submitted}, {"scheduled_start_ns", b.start}, {"worker_ns", now},
                {"buffer_samples", b.played + b.samples.size()}, {"played_samples", b.played},
                {"expired_samples", b.samples.size()}, {"amplitude", peak->amplitude}});
          }
          queue.pop_front();
          delay = 0;
          continue;
        }
        if (!b.played && now - due < venture::xr::host_pulse_spacing) late = 0;
        // Use the same envelope as emulated OpenXR PCM. Sending each 4 ms
        // sample separately can overwrite a short hit before the host plays it.
        for (std::size_t i = 0; i < late; ++i) b.samples.pop_front();
        const auto output = venture::xr::next_host_pulse(b.samples);
        if (output.duration) {
          XrHapticVibration pulse{XR_TYPE_HAPTIC_VIBRATION, nullptr, output.duration,
                                  XR_FREQUENCY_UNSPECIFIED, output.amplitude};
          venture::xr::queue_vibration("vrapi_buffer", b.session, b.action, pulse, "host_pulse");
        } else if (!b.played) {
          // Leading silence replaces any still-playing pulse from the previous stream.
          venture::xr::queue_stop("vrapi_buffer", b.session, b.action, "host_stop");
        }
        b.played += late + std::size_t(output.span / sample_ns);
        delay = std::min(delay,
                         std::max<std::int64_t>(0, b.start + std::int64_t(b.played) * sample_ns - now));
      }
      // Woken by new buffers, cancellation or shutdown; only haptics run on
      // this worker. Frame pacing remains on the application's render thread.
      changed.wait_for(lock, std::chrono::nanoseconds(delay));
    }
  }
};
Haptics &haptics() {
  static Haptics h;
  return h;
}
} // namespace
std::uint64_t expired_haptic_buffers() { return expired_buffers.load(std::memory_order_relaxed); }
// A simple vibration supersedes the buffered stream on this hand. OpenXR
// replaces its output directly, so a separate host stop would interrupt it.
void clear_haptic_buffer(int hand) {
  auto &h = haptics();
  std::lock_guard lock(h.mutex);
  h.buffers[hand].clear();
  h.changed.notify_all();
}
void cancel_haptics() {
  auto &h = haptics();
  std::lock_guard lock(h.mutex);
  for (int i = 0; i < 2; ++i) {
    h.buffers[i].clear();
    if (session().handle && state().input.haptic) {
      XrHapticActionInfo ai{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, state().input.haptic,
                            state().input.hands[i]};
      venture::xr::queue_stop("vrapi_buffer", session().handle, ai, "host_stop");
    }
  }
  h.changed.notify_all();
}
namespace guest {
std::int32_t vrapi_SetHapticVibrationBuffer(Mobile *mobile, std::uint32_t id,
                                            const HapticBuffer *buffer) {
  std::lock_guard lock(state().mutex);
  auto rejected = [&](std::int32_t value) {
    XrHapticActionInfo ai{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, state().input.haptic,
        id >= 1 && id <= 2 ? state().input.hands[controller_hand(id)] : XR_NULL_PATH};
    venture::xr::haptic_event("vrapi_buffer", session().handle, ai, 0, 0, 0,
        "validate_guest_buffer", XR_ERROR_VALIDATION_FAILURE,
        {{"stage", "guest_request"}, {"host_query_safe", false}, {"device_id", id}, {"guest_result", value},
         {"buffer_present", buffer != nullptr},
         {"hand", id == 1 ? "/user/hand/left" : id == 2 ? "/user/hand/right" : "invalid"}});
    return value;
  };
  if (!valid(mobile) || id < 1 || id > 2 || !buffer || !std::isfinite(buffer->time) ||
      buffer->time < 0 || buffer->count > 256 || (buffer->count && !buffer->samples))
    return rejected(invalid);
  auto now = monotonic_ns();
  if (buffer->time > double(now) * 1e-9 + 2)
    return rejected(invalid);
  auto start = buffer->time ? std::int64_t(buffer->time * 1e9) : now;
  auto &h = haptics();
  std::lock_guard queue_lock(h.mutex);
  auto &queue = h.buffers[controller_hand(id)];
  // A new stream at or before the old tail replaces that tail. Explicit end
  // markers cancel any later work; already submitted finite pulses expire.
  while (!queue.empty() && queue.back().start >= start)
    queue.pop_back();
  if (buffer->count && queue.size() >= 8) return rejected(invalid_operation);
  if (!queue.empty()) {
    auto &tail = queue.back();
    const auto keep = std::size_t((start - tail.start) / sample_ns);
    if (keep < tail.played + tail.samples.size())
      tail.samples.resize(keep > tail.played ? keep - tail.played : 0);
  }
  if (buffer->count) {
    Buffer b{
        session().handle,
        {XR_TYPE_HAPTIC_ACTION_INFO, nullptr, state().input.haptic, state().input.hands[controller_hand(id)]},
        start, {}};
    for (std::uint32_t i = 0; i < buffer->count; ++i)
      b.samples.push_back({float(buffer->samples[i]) / 255, sample_ns});
    b.submitted = now;
    queue.push_back(std::move(b));
  } else if (buffer->terminated) {
    queue.clear();
    XrHapticActionInfo ai{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, state().input.haptic,
                          state().input.hands[controller_hand(id)]};
    venture::xr::queue_stop("vrapi_buffer", session().handle, ai);
    return result(XR_SUCCESS, "EndHapticBuffer");
  }
  float amplitude = 0;
  for (uint32_t i = 0; i < buffer->count; ++i) amplitude = std::max(amplitude, float(buffer->samples[i]) / 255);
  XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, state().input.haptic, state().input.hands[controller_hand(id)]};
  venture::xr::haptic_event("vrapi_buffer", session().handle, info, amplitude,
      int64_t(buffer->count) * sample_ns, 0, "enqueue_core_sequence", XR_SUCCESS,
      {{"stage", "guest_request"}, {"submit_ns", now}, {"scheduled_start_ns", start}, {"buffer_size", buffer->count}});
  h.changed.notify_all();
  return success;
}
} // namespace guest
} // namespace venture::hle::vrapi
