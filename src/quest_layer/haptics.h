#pragma once

#include <openxr/openxr.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <mutex>
#include <tuple>

namespace venture::quest_layer {
// A core vibration controller has one amplitude and duration per pulse.
// Preserve the clip's energy and timing without retaining game buffers or
// scheduling work on handles that may have been destroyed by the next frame.
class Haptics {
 public:
  bool pcm = false, envelope = false;
  PFN_xrApplyHapticFeedback vibrate = nullptr;
  PFN_xrStopHapticFeedback cancel = nullptr;

  XrResult apply(XrSession session, const XrHapticActionInfo* action, const XrHapticBaseHeader* payload) {
    if (!vibrate) return XR_ERROR_FUNCTION_UNSUPPORTED;
    if (!action || action->type != XR_TYPE_HAPTIC_ACTION_INFO || !payload) return XR_ERROR_VALIDATION_FAILURE;
    const bool samples = pcm && payload->type == XR_TYPE_HAPTIC_PCM_VIBRATION_FB;
    const bool levels = envelope && payload->type == XR_TYPE_HAPTIC_AMPLITUDE_ENVELOPE_VIBRATION_FB;
    if (!samples && !levels) {
      const auto result = vibrate(session, action, payload);
      if (result == XR_SUCCESS) forget(session, action);
      return result;
    }

    const float* data;
    std::uint32_t count;
    XrDuration duration = 0;
    std::uint32_t* consumed = nullptr;
    double rate = 0;
    bool append = false;
    if (samples) {
      const auto& clip = *reinterpret_cast<const XrHapticPcmVibrationFB*>(payload);
      consumed = clip.samplesConsumed;
      if (!consumed) return XR_ERROR_VALIDATION_FAILURE;
      *consumed = 0;
      data = clip.buffer;
      count = clip.bufferSize;
      if (!data || !count || count > XR_MAX_HAPTIC_PCM_BUFFER_SIZE_FB || clip.append > XR_TRUE ||
          !std::isfinite(clip.sampleRate) || clip.sampleRate <= 0)
        return XR_ERROR_VALIDATION_FAILURE;
      rate = clip.sampleRate;
      append = clip.append == XR_TRUE;
    } else {
      const auto& clip = *reinterpret_cast<const XrHapticAmplitudeEnvelopeVibrationFB*>(payload);
      data = clip.amplitudes;
      count = clip.amplitudeCount;
      duration = clip.duration;
      if (!data || !count || count > XR_MAX_HAPTIC_AMPLITUDE_ENVELOPE_SAMPLES_FB || duration <= 0)
        return XR_ERROR_VALIDATION_FAILURE;
    }
    std::lock_guard lock(mutex);
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(pulses, [&](const auto& entry) { return entry.second.end <= now; });
    const Key key{session, action->action, action->subactionPath};
    // Core pulses replace one another. Include the unplayed tail only
    // when appending to the same action and hand. Report exactly the PCM
    // prefix that fits, so the game can retry the rest on its next frame.
    XrDuration left = 0;
    double energy = 0;
    if (samples) {
      constexpr XrDuration backlog = 100'000'000;
      if (const auto it = pulses.find(key); append && it != pulses.end()) {
        left = std::chrono::duration_cast<std::chrono::nanoseconds>(it->second.end - now).count();
        energy = it->second.power * left;
      }
      const auto room = backlog - left;
      const auto capacity = static_cast<std::uint32_t>(std::min<double>(count, room * rate / 1e9));
      if (!capacity && left) return XR_SUCCESS;
      count = std::max(1u, capacity);
      duration = std::max<XrDuration>(1, std::llround(std::min<double>(room, count * 1e9 / rate)));
    }
    double sum = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
      const double value = data[i];
      if (!std::isfinite(value) || value < (samples ? -1 : 0) || value > 1) return XR_ERROR_VALIDATION_FAILURE;
      sum += value * value;
    }
    const double power = (energy + sum / count * duration) / (duration + left);
    duration += left;
    XrHapticVibration pulse{XR_TYPE_HAPTIC_VIBRATION, nullptr, duration, XR_FREQUENCY_UNSPECIFIED,
                            static_cast<float>(std::sqrt(power))};
    const auto result = vibrate(session, action, reinterpret_cast<const XrHapticBaseHeader*>(&pulse));
    if (result == XR_SUCCESS) {
      forget_locked(session, action);
      if (consumed) {
        *consumed = count;
        pulses[key] = {now + std::chrono::nanoseconds(duration), power};
      }
    }
    return result;
  }

  XrResult stop(XrSession session, const XrHapticActionInfo* action) {
    if (!cancel) return XR_ERROR_FUNCTION_UNSUPPORTED;
    const auto result = cancel(session, action);
    if (result == XR_SUCCESS) forget(session, action);
    return result;
  }

  void forget(XrSession session, const XrHapticActionInfo* action = nullptr) {
    std::lock_guard lock(mutex);
    forget_locked(session, action);
  }

 private:
  void forget_locked(XrSession session, const XrHapticActionInfo* action) {
    std::erase_if(pulses, [&](const auto& entry) {
      const auto& [owner, handle, path] = entry.first;
      return owner == session && (!action || (handle == action->action &&
          (!action->subactionPath || !path || action->subactionPath == path)));
    });
  }

  using Key = std::tuple<XrSession, XrAction, XrPath>;
  struct Pulse {
    std::chrono::steady_clock::time_point end;
    double power;
  };
  std::map<Key, Pulse> pulses;
  std::mutex mutex;
};
}  // namespace venture::quest_layer
