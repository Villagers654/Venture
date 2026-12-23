#include "xr/haptic_output.h"
#include "xr/haptic_sequence.h"
#include "xr/host_xr.h"
#include "common/log.h"
#include "core/av_telemetry.h"
#include "core/error.h"
#include "core/wait.h"
#include "hle/vrapi/state.h"
#include "platform/timed_wait.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <limits>
#include <span>
#include <thread>
#include <vector>

namespace venture::hle::vrapi {
namespace {
// VrApi_Input.h exposes an amplitude byte stream with a capability-selected
// sample duration. It is a level envelope, not a signed PCM waveform.
constexpr std::int64_t sample_ns = 4'000'000;
std::atomic<std::uint64_t> expired_buffers{0};
struct Buffer {
  XrSession session;
  XrHapticActionInfo action;
  std::int64_t start;
  std::vector<venture::xr::HapticSample> samples;
  std::size_t played = 0;
  std::int64_t submitted = 0;
  bool native_envelope = false;
  venture::xr::PulseSource source = venture::xr::PulseSource::vrapi;
};
// VrApi_Input.h specifies at most one simple write per frame and supplies
// no duration. An isolated write must finish on its own. Only another
// game write may extend it, including when the host ignores a later stop.
struct Level {
  float amplitude = 0;
  std::int64_t onset = 0, until = 0, frame = -1;
  bool released = false;
};
// Ordinary debug reports can distinguish a title asking for full strength
// from one losing variation in the host. Avoid logging every frame.
struct InputStats {
  unsigned levels = 0, repeats = 0, overdrive = 0, stops = 0, clips = 0;
  float low = std::numeric_limits<float>::max(), high = 0;
  unsigned envelopes = 0, lowest_byte = 255, highest_byte = 0;
  std::uint64_t samples = 0, zeros = 0;
  void report(int hand) const {
    if (!levels && !clips) return;
    log::info("haptics", "VrApi {} input: {} positive levels ({} unchanged, {} above 1), "
              "range {:.4f}..{:.4f}, {} simple stops, {} buffers",
              hand ? "right" : "left", levels, repeats, overdrive, levels ? low : 0, high, stops, clips);
    if (samples)
      log::info("haptics", "VrApi {} buffers: {} samples ({} silent), nonzero levels {}..{}/255, {} native envelopes queued",
                hand ? "right" : "left", samples, zeros, highest_byte ? lowest_byte : 0, highest_byte, envelopes);
  }
};
struct Haptics {
  std::mutex mutex;
  std::condition_variable changed;
  platform::TimedWait timer;
  bool timed = false;
  std::deque<Buffer> buffers[2];
  Level levels[2];
  InputStats stats[2];
  std::jthread worker;
  Haptics() {
    // Construct the host consumer first so it outlives this producer.
    venture::xr::start_haptic_worker();
    (void)av::enabled();
    av::emit({{"kind", "haptic_buffer_monitor"}, {"api", "vrapi_buffer"}, {"version", 1}});
    worker = std::jthread([this](std::stop_token stop) { run(stop); });
  }
  // Called under mutex. Both an earlier replacement and a cancellation
  // must wake a pending timed wait, even if it was for the other hand.
  void wake() {
    if (timed) timer.notify();
    else changed.notify_one();
  }
  ~Haptics() {
    std::lock_guard lock(mutex);
    worker.request_stop();
    wake();
  }
  static constexpr auto idle = std::numeric_limits<std::int64_t>::max();
  // Under mutex. Queue the next due output without ever calling the host
  // here. Return how long the producer can wait before checking again.
  std::int64_t dispatch(unsigned hand, std::int64_t now) {
    auto& queue = buffers[hand];
    auto& level = levels[hand];
    // A slow wake can cross more than one scheduled start. Only the
    // latest due clip should reach the motor.
    while (queue.size() > 1 && queue[1].start <= now) queue.pop_front();
    if (queue.empty()) return idle;
    auto &b = queue.front();
    const auto due = b.start + std::int64_t(b.played) * sample_ns;
    if (now < due) return due - now;
    if (b.samples.empty()) {
      // A timestamped end marker must stop the motor at its own time.
      level = {};
      venture::xr::queue_stop("vrapi_buffer", b.session, b.action, "host_stop");
      queue.pop_front();
      return queue.empty() ? idle : 0;
    }
    auto late = std::size_t((now - due) / sample_ns);
    // A single 4 ms tap can expire before the worker wakes up. Apply the
    // same first-window grace as a longer buffer before testing expiry.
    if (!b.played && now - due < venture::xr::host_pulse_spacing) late = 0;
    auto remaining = std::span<const venture::xr::HapticSample>(b.samples).subspan(b.played);
    if (late >= remaining.size()) {
      if (!remaining.empty()) {
        expired_buffers.fetch_add(1, std::memory_order_relaxed);
        if (av::enabled()) {
          const auto peak = std::ranges::max_element(remaining, {}, &venture::xr::HapticSample::amplitude);
          av::emit({{"kind", "haptic_buffer_drop"}, {"api", "vrapi_buffer"}, {"reason", "expired"},
              {"hand", hand == 0 ? "/user/hand/left" : "/user/hand/right"},
              {"submit_ns", b.submitted}, {"scheduled_start_ns", b.start}, {"worker_ns", now},
              {"buffer_samples", b.samples.size()}, {"played_samples", b.played},
              {"expired_samples", remaining.size()}, {"amplitude", peak->amplitude}});
        }
      }
      queue.pop_front();
      return queue.empty() ? idle : 0;
    }
    level = {};
    remaining = remaining.subspan(late);
    // Meta's envelope extension can play each original 4 ms level, including
    // brief peaks and gaps that a single core vibration cannot represent.
    if (b.native_envelope && remaining.size() > 1 &&
        std::ranges::any_of(remaining, [](const auto& s) { return s.amplitude > 0; })) {
      std::vector<float> amplitudes;
      amplitudes.reserve(remaining.size());
      for (const auto &sample : remaining) amplitudes.push_back(sample.amplitude);
      venture::xr::queue_native_envelope(b.session, b.action, amplitudes,
                                         std::int64_t(amplitudes.size()) * sample_ns, "vrapi_buffer");
      ++stats[hand].envelopes;
      queue.pop_front();
      return queue.empty() ? idle : 0;
    }
    // A host call per sample overwhelms some PC drivers. Keep even the
    // lightest nonzero VrApi taps when shaping the core fallback.
    const auto output = venture::xr::next_host_pulse(remaining, b.source);
    if (output.duration) {
      XrHapticVibration pulse{XR_TYPE_HAPTIC_VIBRATION, nullptr, output.duration,
                              XR_FREQUENCY_UNSPECIFIED, output.amplitude};
      venture::xr::queue_vibration("vrapi_buffer", b.session, b.action, pulse, "host_pulse");
    } else if (!b.played) {
      // Leading silence replaces any still-playing pulse from the previous stream.
      venture::xr::queue_stop("vrapi_buffer", b.session, b.action, "host_stop");
    }
    b.played = b.samples.size() - remaining.size();
    // A submitted pulse already has a finite lifetime on the host. Never
    // leave an exhausted buffer at the front until that pulse ends: a
    // replacement may be due much earlier, even during a long silence.
    if (remaining.empty()) {
      queue.pop_front();
      return queue.empty() ? idle : 0;
    }
    return std::max<std::int64_t>(0, b.start + std::int64_t(b.played) * sample_ns - now);
  }
  void run(std::stop_token stop) {
    std::unique_lock lock(mutex);
    bool use_timer = true;
    while (!stop.stop_requested()) {
      const auto now = monotonic_ns();
      const auto left = dispatch(0, now);
      const auto delay = std::min(left, dispatch(1, now));
      // Use an absolute deadline and Windows' high-resolution timer: the
      // normal Windows scheduler tick can be longer than several samples.
      if (delay == idle) {
        changed.wait(lock);
      } else if (delay > 0 && use_timer) {
        timed = true;
        const auto r = timer.wait_until(lock, now + delay);
        timed = false;
        if (r != 0 && r != -err::kETIMEDOUT) use_timer = false;
      } else if (delay > 0) {
        changed.wait_for(lock, std::chrono::nanoseconds(delay));
      }
    }
  }
};
Haptics &haptics() {
  static Haptics h;
  return h;
}
} // namespace
std::uint64_t expired_haptic_buffers() { return expired_buffers.load(std::memory_order_relaxed); }
void forget_haptic_level(int hand) {
  auto &h = haptics();
  std::lock_guard lock(h.mutex);
  h.levels[hand] = {};
  h.wake();
}
void cancel_haptics() {
  auto &h = haptics();
  std::lock_guard lock(h.mutex);
  for (int i = 0; i < 2; ++i) {
    h.buffers[i].clear();
    h.levels[i] = {};
    h.stats[i].report(i);
    h.stats[i] = {};
    if (session().handle && state().input.haptic) {
      XrHapticActionInfo ai{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, state().input.haptic,
                            state().input.hands[i]};
      venture::xr::queue_stop("vrapi_buffer", session().handle, ai, "host_stop");
    }
  }
  h.wake();
}
namespace guest {
std::int32_t vrapi_SetHapticVibrationSimple(Mobile *mobile, std::uint32_t id, float amplitude) {
  std::lock_guard lock(state().mutex);
  if (!valid(mobile) || id < 1 || id > 2 || !std::isfinite(amplitude)) {
    XrHapticActionInfo ai{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, state().input.haptic,
        id >= 1 && id <= 2 ? state().input.hands[controller_hand(id)] : XR_NULL_PATH};
    venture::xr::haptic_event("vrapi_simple", session().handle, ai, amplitude, 0, 0,
        "validate_guest_request", XR_ERROR_VALIDATION_FAILURE,
        {{"stage", "guest_request"}, {"host_query_safe", false}, {"device_id", id}, {"guest_result", invalid},
         {"hand", id == 1 ? "/user/hand/left" : id == 2 ? "/user/hand/right" : "invalid"}});
    return invalid;
  }
  // OpenXR ignores haptics without focus. Remembering the request would
  // suppress the first matching level when the session becomes focused.
  if (session().state != XR_SESSION_STATE_FOCUSED) return success;
  const auto hand = controller_hand(id);
  auto &h = haptics();
  std::lock_guard queue_lock(h.mutex);
  if (!h.buffers[hand].empty()) {
    h.buffers[hand].clear();
    h.wake();
  }
  auto &level = h.levels[hand];
  auto &stats = h.stats[hand];
  XrHapticActionInfo ai{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, state().input.haptic, state().input.hands[hand]};
  if (amplitude <= 0) {
    ++stats.stops;
    // Some titles write zero every frame. A second zero must not erase the
    // finite tap that the first release left waiting for a busy host.
    if (level.released) return success;
    venture::xr::release_level("vrapi_simple", session().handle, ai, level.onset);
    level = {};
    level.released = true;
    return result(XR_SUCCESS, "StopHaptic");
  }
  ++stats.levels;
  if (amplitude > 1) ++stats.overdrive;
  stats.low = std::min(stats.low, amplitude);
  stats.high = std::max(stats.high, amplitude);
  const auto now = monotonic_ns();
  const auto period = session().display_timing.period.load(std::memory_order_relaxed);
  const auto duration = std::min(venture::xr::host_pulse_spacing,
      DisplayTiming::valid_period(period) ? period : DisplayTiming::default_period);
  const auto strength = std::min(amplitude, 1.f);
  // Use the game's input frame when available. A slow render can leave one
  // frame open for longer than the motor pulse, or two frames can arrive
  // close together. Before the first wait/prediction only time is available.
  const auto frame = state().token || state().prediction_input_sampled ? state().input_frame_index : -1;
  if (level.amplitude == strength) {
    ++stats.repeats;
    if (frame >= 0 && level.frame >= 0 ? frame == level.frame : level.until - now > duration / 2)
      return success;
  }
  const auto onset = now >= level.until ? now : 0;
  level = {strength, onset, now + duration, frame};
  XrHapticVibration pulse{XR_TYPE_HAPTIC_VIBRATION, nullptr, duration, XR_FREQUENCY_UNSPECIFIED, amplitude};
  venture::xr::queue_vibration("vrapi_simple", session().handle, ai, pulse);
  return result(XR_SUCCESS, "Haptic");
}
std::int32_t vrapi_SetHapticVibrationBuffer(Mobile *mobile, std::uint32_t id,
                                            const HapticBuffer *buffer) {
  std::lock_guard lock(state().mutex);
  auto rejected = [&](std::int32_t value) {
    if (!av::enabled()) return value;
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
  const std::int64_t start = buffer->time ? std::llround(buffer->time * 1e9) : now;
  if (!buffer->count && !buffer->terminated) return success;
  if (session().state != XR_SESSION_STATE_FOCUSED) return success;
  const auto hand = controller_hand(id);
  auto &h = haptics();
  std::lock_guard queue_lock(h.mutex);
  auto &queue = h.buffers[hand];
  XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, state().input.haptic, state().input.hands[hand]};
  if (!buffer->count && start <= now) {
    queue.clear();
    h.levels[hand] = {};
    venture::xr::queue_stop("vrapi_buffer", session().handle, info);
    h.wake();
    return result(XR_SUCCESS, "EndHapticBuffer");
  }
  // Never truncate a pending clip on a rejected submission.
  if (queue.size() >= 8 && queue.back().start < start) return rejected(invalid_operation);
  // The new start replaces all later work, including the unsent part of
  // an older clip. Keep a partial last sample up to the replacement time.
  while (!queue.empty() && queue.back().start >= start)
    queue.pop_back();
  if (!queue.empty() && !queue.back().samples.empty()) {
    auto &tail = queue.back();
    const auto keep = std::size_t((start - tail.start + sample_ns - 1) / sample_ns);
    if (keep <= tail.played) queue.pop_back();
    else if (keep < tail.samples.size()) tail.samples.resize(keep);
  }
  Buffer b{session().handle, info, start, {}};
  b.submitted = now;
  b.native_envelope = buffer->count > 1 &&
      host_xr().enabled_extensions.contains(XR_FB_HAPTIC_AMPLITUDE_ENVELOPE_EXTENSION_NAME);
  // Keep the 50 Hz fallback for the Index lighthouse driver. Sending every
  // short gap in a dense clip can stall tracking on those controllers.
  if (state().input.profile_names[hand] == "/interaction_profiles/valve/index_controller")
    b.source = venture::xr::PulseSource::vrapi_limited;
  b.samples.reserve(buffer->count);
  auto &stats = h.stats[hand];
  for (std::uint32_t i = 0; i < buffer->count; ++i) {
    const unsigned byte = buffer->samples[i];
    b.samples.push_back({float(byte) / 255, sample_ns});
    if (byte) {
      stats.lowest_byte = std::min(stats.lowest_byte, byte);
      stats.highest_byte = std::max(stats.highest_byte, byte);
    } else ++stats.zeros;
  }
  queue.push_back(std::move(b));
  stats.samples += buffer->count;
  if (buffer->count) ++stats.clips;
  if (av::enabled()) {
    float amplitude = 0;
    for (const auto &sample : queue.back().samples) amplitude = std::max(amplitude, sample.amplitude);
    venture::xr::haptic_event("vrapi_buffer", session().handle, info, amplitude,
        int64_t(buffer->count) * sample_ns, 0, "enqueue_core_sequence", XR_SUCCESS,
        {{"stage", "guest_request"}, {"submit_ns", now}, {"scheduled_start_ns", start}, {"buffer_size", buffer->count}});
  }
  // Start immediate clips on the same host queue as simple vibrations.
  // A separate producer wake can cost more than the entire first attack.
  if (start <= now) h.dispatch(hand, now);
  h.wake();
  return success;
}
} // namespace guest
} // namespace venture::hle::vrapi
