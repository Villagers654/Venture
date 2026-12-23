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
};
// Quest simple haptics set a level until the next change, zero, or two
// seconds from the last write. Reissuing the same level every game frame
// should extend it without repeatedly starting the host motor.
// https://developers.meta.com/vr/documentation/unity/unity-haptics-apis/
struct Level {
  static constexpr std::int64_t timeout = 2'000'000'000;
  XrSession session{};
  XrHapticActionInfo action{};
  float amplitude = 0;
  std::int64_t until = 0, onset = 0, sent_until = 0;
  bool released = false;

  void send(std::int64_t now, std::string_view stage) {
    XrHapticVibration pulse{XR_TYPE_HAPTIC_VIBRATION, nullptr, until - now,
                            XR_FREQUENCY_UNSPECIFIED, amplitude};
    venture::xr::queue_vibration("vrapi_simple", session, action, pulse, stage);
    sent_until = until;
  }
  void refresh(std::int64_t now, std::int64_t& delay) {
    if (until <= sent_until || now >= until) return;
    // Renew just before expiry. A stop or changed strength cancels this timer.
    const auto due = sent_until - venture::xr::host_pulse_spacing;
    if (now >= due) send(now, "host_pulse");
    else delay = std::min(delay, due - now);
  }
};
// Ordinary debug reports can distinguish a title asking for full strength
// from one losing variation in the host. Avoid logging every frame.
struct InputStats {
  unsigned levels = 0, repeats = 0, overdrive = 0, stops = 0, clips = 0;
  float low = std::numeric_limits<float>::max(), high = 0;
  void report(int hand) const {
    if (!levels && !clips) return;
    log::info("haptics", "VrApi {} input: {} positive levels ({} unchanged, {} above 1), "
              "range {:.4f}..{:.4f}, {} simple stops, {} buffers",
              hand ? "right" : "left", levels, repeats, overdrive, levels ? low : 0, high, stops, clips);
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
  void run(std::stop_token stop) {
    std::unique_lock lock(mutex);
    constexpr auto idle = std::numeric_limits<std::int64_t>::max();
    bool use_timer = true;
    while (!stop.stop_requested()) {
      auto delay = idle;
      const auto now = monotonic_ns();
      for (unsigned hand = 0; hand < 2; ++hand) {
        auto& queue = buffers[hand];
        auto& level = levels[hand];
        // A slow wake can cross more than one scheduled start. Only the
        // latest due clip should reach the motor.
        while (queue.size() > 1 && queue[1].start <= now) queue.pop_front();
        if (queue.empty() || queue.front().start > now) level.refresh(now, delay);
        if (queue.empty())
          continue;
        auto &b = queue.front();
        auto due = b.start + std::int64_t(b.played) * sample_ns;
        if (now < due) {
          delay = std::min(delay, due - now);
          continue;
        }
        if (b.samples.empty()) {
          // A timestamped end marker must stop the motor at its own time.
          level = {};
          venture::xr::queue_stop("vrapi_buffer", b.session, b.action, "host_stop");
          queue.pop_front();
          delay = 0;
          continue;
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
          delay = 0;
          continue;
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
          queue.pop_front();
          delay = 0;
          continue;
        }
        // A host call per sample overwhelms some PC drivers. Keep even the
        // lightest nonzero VrApi taps when shaping the core fallback.
        const auto output = venture::xr::next_host_pulse(remaining, venture::xr::PulseSource::vrapi);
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
          if (!queue.empty()) delay = 0;
        } else {
          delay = std::min(delay, std::max<std::int64_t>(0, b.start + std::int64_t(b.played) * sample_ns - now));
        }
      }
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
  h.buffers[hand].clear();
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
    h.wake();
    return result(XR_SUCCESS, "StopHaptic");
  }
  ++stats.levels;
  if (amplitude > 1) ++stats.overdrive;
  stats.low = std::min(stats.low, amplitude);
  stats.high = std::max(stats.high, amplitude);
  const auto now = monotonic_ns();
  if (now < level.until && std::min(level.amplitude, 1.f) == std::min(amplitude, 1.f)) {
    ++stats.repeats;
    const bool renewal_pending = level.until > level.sent_until;
    level.until = now + Level::timeout;
    // Only the first repeat needs to arm the timer. Further writes extend
    // the eventual renewal without changing its wake time.
    if (renewal_pending) return success;
  } else {
    // Only a new onset can form a short tap. A strength change during an
    // already playing effect must stop normally on release.
    const auto onset = now >= level.until ? now : 0;
    level = {session().handle, ai, amplitude, now + Level::timeout, onset};
    level.send(now, "guest_request");
  }
  h.wake();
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
  b.samples.reserve(buffer->count);
  for (std::uint32_t i = 0; i < buffer->count; ++i)
    b.samples.push_back({float(buffer->samples[i]) / 255, sample_ns});
  queue.push_back(std::move(b));
  if (buffer->count) ++h.stats[hand].clips;
  if (av::enabled()) {
    float amplitude = 0;
    for (const auto &sample : queue.back().samples) amplitude = std::max(amplitude, sample.amplitude);
    venture::xr::haptic_event("vrapi_buffer", session().handle, info, amplitude,
        int64_t(buffer->count) * sample_ns, 0, "enqueue_core_sequence", XR_SUCCESS,
        {{"stage", "guest_request"}, {"submit_ns", now}, {"scheduled_start_ns", start}, {"buffer_size", buffer->count}});
  }
  h.wake();
  return success;
}
} // namespace guest
} // namespace venture::hle::vrapi
