#include "xr/haptic_sequence.h"
#include "xr/haptic_output.h"
#include "xr/host_xr.h"
#include "common/log.h"
#include "core/error.h"
#include "core/wait.h"
#include "core/av_telemetry.h"
#include "platform/timed_wait.h"
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <format>
#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#endif
#include <map>
#include <limits>
#include <mutex>
#include <string>
#include <tuple>
#include <thread>

namespace venture::xr {
std::vector<HapticSample> pcm_envelope(std::span<const float> input, float rate,
                                      std::size_t capacity, std::uint32_t &consumed) {
  consumed = 0;
  std::vector<HapticSample> out;
  if (!std::isfinite(rate) || rate <= 0 || input.empty() || !capacity) return out;
  const auto duration = [rate](std::size_t count) {
    return std::max<XrDuration>(1, std::llround(double(count) * 1e9 / rate));
  };
  const auto magnitude = [](float sample) { return std::min(std::abs(sample), 1.f); };
  if (rate <= haptic_emulation_rate) {
    // The RMS of one signed sample is its magnitude.
    const auto windows = std::min(capacity, input.size());
    out.reserve(windows);
    const auto step = duration(1);
    for (float sample : input.first(windows))
      out.push_back({magnitude(sample), step});
    consumed = static_cast<std::uint32_t>(windows);
    return out;
  }
  // Fractional strides alternate between two window lengths, plus a possible
  // short tail. Round absolute sample boundaries so the error never accumulates.
  const double stride = std::min(double(input.size()), double(rate) / haptic_emulation_rate);
  out.reserve(std::min(capacity, std::size_t(std::ceil(double(input.size()) / stride))));
  const auto whole = std::size_t(stride);
  const bool fixed = stride == double(whole);
  const auto step = duration(whole);
  const auto longer = fixed ? step : duration(whole + 1);
  const auto rms = [](auto samples) {
    double energy = 0;
    for (std::size_t i = 0; i < samples.size(); ++i) {
      const double sample = samples[i];
      // A float squared fits in a double. Clip the energy after squaring
      // so both signs share one limit and accumulation stays in input order.
      energy += std::min(sample * sample, 1.0);
    }
    return float(std::sqrt(energy / samples.size()));
  };
  if (whole == 1) {
    // At 250–500 Hz only one or two samples can fit. Compare the next
    // boundary directly, leaving a possible single-sample tail below.
    std::uint32_t offset = 0;
    for (std::uint32_t i = 0; offset < input.size() - 1 && i < capacity; ++i) {
      if (double(offset + 1) < double(i + 1) * stride) {
        out.push_back({rms(input.subspan(offset).first<2>()), longer});
        offset += 2;
      } else {
        out.push_back({magnitude(input[offset++]), step});
      }
    }
    consumed = offset;
  } else if (fixed) {
    // Expose short full windows to the compiler for unrolling. Division
    // by 2, 4 or 8 can use exact power-of-two scaling. Other widths keep
    // their ordinary division.
    const auto full = [&]<std::size_t width>() {
      const auto count = std::min(capacity, input.size() / width);
      out.assign(count, {0, step});
      std::size_t i = 0;
#if defined(__x86_64__) || defined(_M_X64)
      if constexpr (width == 2 || width == 4 || width == 8) {
        // Transpose four independent windows so each lane accumulates
        // in its original order. Clipping before conversion is exact for
        // floats, and the energy and square root stay in double precision.
        const auto square = [](__m128 pair) {
          const auto x = _mm_cvtps_pd(pair);
          return _mm_mul_pd(x, x);
        };
        for (; i + 4 <= count; i += 4) {
          auto lo = _mm_setzero_pd(), hi = _mm_setzero_pd();
          const auto add = [&](__m128 four) {
            four = _mm_min_ps(_mm_set1_ps(1.f), _mm_andnot_ps(_mm_set1_ps(-0.f), four));
            lo = _mm_add_pd(lo, square(four));
            hi = _mm_add_pd(hi, square(_mm_movehl_ps(four, four)));
          };
          const float* p = input.data() + i * width;
          if constexpr (width == 2) {
            const auto a = _mm_loadu_ps(p), b = _mm_loadu_ps(p + 4);
            add(_mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0)));
            add(_mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 3, 1)));
          } else {
            for (std::size_t j = 0; j < width; j += 4) {
              auto a = _mm_loadu_ps(p + j);
              auto b = _mm_loadu_ps(p + width + j);
              auto c = _mm_loadu_ps(p + width * 2 + j);
              auto e = _mm_loadu_ps(p + width * 3 + j);
              _MM_TRANSPOSE4_PS(a, b, c, e);
              add(a);
              add(b);
              add(c);
              add(e);
            }
          }
          const auto save = [&](__m128d pair, std::size_t k) {
            const auto x = _mm_cvtpd_ps(_mm_sqrt_pd(_mm_mul_pd(pair, _mm_set1_pd(1.0 / width))));
            out[k].amplitude = _mm_cvtss_f32(x);
            out[k + 1].amplitude = _mm_cvtss_f32(_mm_shuffle_ps(x, x, 1));
          };
          save(lo, i);
          save(hi, i + 2);
        }
      }
#endif
      for (; i < count; ++i)
        out[i].amplitude = rms(input.subspan(i * width).first<width>());
      consumed = static_cast<std::uint32_t>(count * width);
    };
    switch (whole) {
      case 2: full.operator()<2>(); break;
      case 3: full.operator()<3>(); break;
      case 4: full.operator()<4>(); break;
      case 5: full.operator()<5>(); break;
      case 6: full.operator()<6>(); break;
      case 7: full.operator()<7>(); break;
      case 8: full.operator()<8>(); break;
    }
  }
  // Other rates and any short final window use the exact sample count.
  while (consumed < input.size() && out.size() < capacity) {
    const auto end = fixed
        ? std::min(input.size(), consumed + whole)
        : std::size_t(std::min(double(input.size()), std::ceil(double(out.size() + 1) * stride)));
    const auto count = end - consumed;
    const auto span = count == whole ? step : count == whole + 1 ? longer : duration(count);
    out.push_back({rms(input.subspan(consumed, count)), span});
    consumed = static_cast<std::uint32_t>(end);
  }
  return out;
}
namespace {
template <class Samples>
HostPulse consume_pulse(Samples &samples, PulseSource source = PulseSource::pcm) {
  const bool levels = source != PulseSource::pcm;
  const float silence = levels ? 0.f : host_pulse_silent;
  const float step = levels ? 1.f / 255 : host_pulse_step;
  HostPulse out{0, 0, 0};
  if (samples.empty()) return out;
  if (samples.front().amplitude <= silence) {
    while (!samples.empty() && samples.front().amplitude <= silence) {
      out.span += samples.front().duration;
      samples.pop_front();
    }
    return out;
  }
  double energy = 0;
  float peak = 0;
  const auto level = [&] {
    return std::max(float(std::sqrt(energy / double(out.duration))), host_pulse_peak_kept * peak);
  };
  while (!samples.empty()) {
    const auto next = samples.front();
    const bool silent = next.amplitude <= silence;
    // A zero VrApi byte is an explicit motor-off interval. A second hit
    // can fall within the same 20 ms window and must not fill that gap.
    if (source == PulseSource::vrapi && silent) break;
    if (out.span >= host_pulse_spacing) {
      const auto current = level();
      if (silent || std::abs(next.amplitude - current) > std::max(step, host_pulse_step_fraction * current))
        break;
    }
    out.span += next.duration;
    samples.pop_front();
    if (silent) continue;  // time passes; the pulse grows only if sound follows in the window
    out.duration = out.span;
    energy += double(next.amplitude) * next.amplitude * double(next.duration);
    peak = std::max(peak, next.amplitude);
  }
  out.amplitude = level();
  // The peak floor keeps a sharp transient perceptible. If it raises the
  // output above RMS, shorten the motor-on time to keep the requested sum
  // of amplitude² × time. The next window still starts on the original beat.
  if (levels && out.amplitude > float(std::sqrt(energy / double(out.duration)))) {
    const double power = double(out.amplitude) * out.amplitude;
    out.duration = std::clamp<XrDuration>(std::llround(energy / power), 1, out.duration);
  }
  return out;
}
}
HostPulse next_host_pulse(std::deque<HapticSample> &samples, PulseSource source) {
  return consume_pulse(samples, source);
}
HostPulse next_host_pulse(std::span<const HapticSample> &samples, PulseSource source) {
  struct Cursor {
    std::span<const HapticSample> &samples;
    bool empty() const { return samples.empty(); }
    const HapticSample &front() const { return samples.front(); }
    void pop_front() { samples = samples.subspan(1); }
  } cursor{samples};
  return consume_pulse(cursor, source);
}
namespace {
using Key = std::tuple<XrSession, XrAction, XrPath>;
Key key_of(XrSession session, const XrHapticActionInfo &info) { return {session, info.action, info.subactionPath}; }
bool matches(const Key &key, XrSession session, const XrHapticActionInfo *info) {
  return std::get<0>(key) == session && (!info || (std::get<1>(key) == info->action &&
      (!info->subactionPath || !std::get<2>(key) || std::get<2>(key) == info->subactionPath)));
}
// Emulated pulses this far behind their schedule (the host's calls took longer than the
// pulses they play) are dropped rather than played late, so output never lags further.
constexpr std::int64_t kLateNs = 50'000'000;
// A partly consumed native PCM buffer is offered again after this long.
constexpr std::int64_t kPcmRetryNs = 4'000'000;
// Waiting one-shot requests (vibrations, stops, envelopes) beyond this drop the oldest.
constexpr std::size_t kMaxOps = 64;
constexpr std::int64_t kSlowCallNs = 50'000'000;

struct Op {
  enum class Kind { vibrate, stop, envelope } kind;
  Key key;
  XrHapticActionInfo action;
  std::string api, stage;
  XrHapticVibration pulse{XR_TYPE_HAPTIC_VIBRATION};
  std::vector<float> amplitudes;
  XrDuration duration = 0;
  std::int64_t queued_ns = 0;
};
// Take ownership of the generated PCM block. The producer can check its
// remaining duration at each append without walking every queued sample.
// Access, including late drops, stays under the existing worker lock.
class PulseQueue {
 public:
  bool empty() const { return next_ == samples_.size(); }
  std::size_t size() const { return samples_.size() - next_; }
  XrDuration duration() const { return duration_; }
  const HapticSample &front() const { return samples_[next_]; }
  void pop_front() {
    duration_ -= front().duration;
    ++next_;
  }
  void append(std::vector<HapticSample> block) {
    if (block.empty()) return;
    XrDuration added = 0;
    for (const auto &sample : block) added += sample.duration;
    if (empty()) {
      samples_ = std::move(block);
      next_ = 0;
    } else {
      // Compact only when at least half the block has played. This bounds
      // retained history without shifting a long tail on every short append.
      if (next_ >= size()) {
        samples_.erase(samples_.begin(), samples_.begin() + next_);
        next_ = 0;
      }
      samples_.insert(samples_.end(), block.begin(), block.end());
    }
    duration_ += added;
  }
  HostPulse take() { return consume_pulse(*this); }

 private:
  std::vector<HapticSample> samples_;
  std::size_t next_ = 0;
  XrDuration duration_ = 0;
};
struct Stream {
  XrHapticActionInfo action;
  std::uint64_t id;
  bool native = false;
  // Emulated (core pulses): samples still to play and when the next one starts.
  PulseQueue samples;
  std::int64_t due = 0;
  bool pcm = true;
  // Native PCM: samples the host has not taken yet.
  std::deque<float> pending;
  float rate = 0;
  bool append_next = false;
  bool sending = false;
};
struct Pulse { Key key; std::uint64_t id; XrHapticActionInfo action; bool pcm; XrHapticVibration pulse; };
struct Send { Key key; std::uint64_t id; XrHapticActionInfo action; std::vector<float> samples; float rate; bool append; };

class Worker {
 public:
  std::mutex mutex;
  std::condition_variable changed, settled;
  platform::TimedWait timer;
  bool timed_wait = false;
  struct End { std::int64_t due; Op stop; };
  std::vector<End> ends;
  std::deque<Op> ops;
  std::map<Key, Stream> streams;
  std::map<Key, RenewalCap> renewals;  // plain vibrations per target (queue_vibration)
  int capped_logged = 0;
  std::vector<Key> active;  // targets with a host call running now
  std::uint64_t next_id = 1;
  bool stopping = false;
  std::uint64_t dropped = 0, slow_calls = 0, late_pulses = 0;
  std::int64_t worst_call_ns = 0, last_report_ns = 0;
  std::thread thread;

  Worker() {
    // Ensure diagnostics outlive any producer during static shutdown.
    (void)av::enabled();
    thread = std::thread([this] { run(); });
  }
  ~Worker() {
    { std::lock_guard lock(mutex); stopping = true; wake(); }
    thread.join();
  }
  // --- under mutex ---------------------------------------------------------------------------
  void wake() {
    if (timed_wait) timer.notify();
    else changed.notify_one();
  }
  void push(Op op) {
    op.action.next = nullptr;  // the caller's chain does not outlive its call
    if (op.kind == Op::Kind::stop) {
      std::erase_if(ops, [&](const Op &old) {
        return old.kind == Op::Kind::stop ? old.key == op.key : matches(old.key, std::get<0>(op.key), &op.action);
      });
    } else {
      std::erase_if(ops, [&](const Op &old) { return old.kind != Op::Kind::stop && old.key == op.key; });
      if (op.api == "vrapi_buffer" || (op.api == "vrapi_simple" && op.stage == "guest_request"))
        op.queued_ns = monotonic_ns();
    }
    if (ops.size() >= kMaxOps) {
      auto oldest = std::find_if(ops.begin(), ops.end(), [](const Op &o) { return o.kind != Op::Kind::stop; });
      ops.erase(oldest == ops.end() ? ops.begin() : oldest);
      ++dropped;
    }
    ops.push_back(std::move(op));
    wake();
  }
  void stop(std::string_view api, std::string_view stage, XrSession session, const XrHapticActionInfo &action) {
    push(Op{Op::Kind::stop, key_of(session, action), action, std::string(api), std::string(stage)});
  }
  // Ends the sequences `keep` does not name that match, stopping their output.
  template <class Keep> void withdraw(XrSession session, const XrHapticActionInfo *info, Keep keep) {
    // Replacing a pulse also replaces its end. A stale deadline must never
    // cut off the new effect, including a handoff to a native envelope.
    std::erase_if(ends, [&](const End &end) { return matches(end.stop.key, session, info); });
    for (auto it = streams.begin(); it != streams.end();) {
      if (matches(it->first, session, info) && !keep(it->first, it->second)) {
        const auto action = it->second.action;
        const char *api = it->second.native ? "xr_pcm" : it->second.pcm ? "xr_pcm" : "xr_envelope";
        it = streams.erase(it);
        stop(api, "host_stop", session, action);
      } else ++it;
    }
  }
  void withdraw(XrSession session, const XrHapticActionInfo *info) {
    withdraw(session, info, [](const Key &, const Stream &) { return false; });
  }
  bool busy(XrSession session, const XrHapticActionInfo *info) const {
    for (const auto &op : ops)
      if (matches(op.key, session, info)) return true;
    for (const auto &key : active)
      if (matches(key, session, info)) return true;
    return false;
  }
  // --- worker --------------------------------------------------------------------------------
  void run() {
    std::unique_lock lock(mutex);
    std::vector<Op> batch;
    while (!stopping) {
      // Until a host call starts, a release or replacement on that hand
      // must still be able to reach it while the other hand is blocked.
      // VrApi uses only one-shots. For OpenXR streams, drain preceding
      // operations (including stops) before submitting the next samples.
      batch.clear();
      const auto now = monotonic_ns();
      std::int64_t delay = 1'000'000'000;
      for (auto it = ends.begin(); it != ends.end();) {
        if (it->due <= now) {
          batch.push_back(std::move(it->stop));
          it = ends.erase(it);
        } else {
          delay = std::min(delay, it->due - now);
          ++it;
        }
      }
      while (!ops.empty()) {
        if (ops.front().queued_ns && !batch.empty()) break;
        if (ops.front().queued_ns) prepare_vrapi(ops.front(), now);
        batch.push_back(std::move(ops.front()));
        ops.pop_front();
        if (streams.empty()) break;
      }
      std::vector<Pulse> pulses;
      std::vector<Send> sends;
      for (auto it = streams.begin(); it != streams.end();) {
        auto &s = it->second;
        if (s.native) {
          if (s.sending) { ++it; continue; }
          if (s.pending.empty()) { it = streams.erase(it); continue; }
          if (s.due > now) { delay = std::min(delay, s.due - now); ++it; continue; }
          const auto count = std::min<std::size_t>(s.pending.size(), XR_MAX_HAPTIC_PCM_BUFFER_SIZE_FB);
          sends.push_back({it->first, s.id, s.action, std::vector<float>(s.pending.begin(), s.pending.begin() + count),
                           s.rate, s.append_next});
          s.sending = true;
          ++it;
          continue;
        }
        while (!s.samples.empty() && s.due < now && now - s.due - kLateNs >= s.samples.front().duration) {
          s.due += s.samples.front().duration;
          s.samples.pop_front();
          ++late_pulses;
        }
        if (s.due <= now && s.samples.empty()) { it = streams.erase(it); continue; }
        if (s.due <= now) {
          const auto pulse = s.samples.take();
          if (pulse.amplitude > 0)
            pulses.push_back({it->first, s.id, s.action, s.pcm,
                              {XR_TYPE_HAPTIC_VIBRATION, nullptr, pulse.duration, XR_FREQUENCY_UNSPECIFIED, pulse.amplitude}});
          // The next pulse starts where the stream this one covered ends.
          s.due = pulse.span > std::numeric_limits<std::int64_t>::max() - s.due
              ? std::numeric_limits<std::int64_t>::max() : s.due + pulse.span;
        }
        delay = std::min(delay, std::max<std::int64_t>(1, s.due - now));
        ++it;
      }
      if (batch.empty() && pulses.empty() && sends.empty()) {
        report(now);
        // Windows' ordinary scheduler tick can exceed an entire VrApi tap.
        if (!ends.empty()) {
          timed_wait = true;
          const auto result = timer.wait_until(lock, now + delay);
          timed_wait = false;
          if (!result || result == -err::kETIMEDOUT) continue;
        }
        changed.wait_for(lock, std::chrono::nanoseconds(delay));
        continue;
      }
      active.clear();
      for (const auto &op : batch) active.push_back(op.key);
      for (const auto &p : pulses) active.push_back(p.key);
      for (const auto &s : sends) active.push_back(s.key);
      lock.unlock();
      // Host calls: none of the worker's state is locked while they run.
      for (auto &op : batch) timed([&] { execute(op); });
      std::vector<std::pair<Key, std::uint64_t>> failed;
      for (const auto &p : pulses) {
        XrResult r = XR_SUCCESS;
        timed([&] { r = apply_haptic(p.pcm ? "xr_pcm" : "xr_envelope", std::get<0>(p.key), p.action, p.pulse); });
        if (r != XR_SUCCESS) failed.emplace_back(p.key, p.id);
      }
      std::vector<std::tuple<Key, std::uint64_t, XrResult, std::uint32_t>> sent;
      for (auto &s : sends) {
        std::uint32_t consumed = 0;
        XrResult r = XR_SUCCESS;
        timed([&] { r = send(s, consumed); });
        sent.emplace_back(s.key, s.id, r, consumed);
      }
      lock.lock();
      for (const auto &[key, id] : failed)
        if (auto it = streams.find(key); it != streams.end() && it->second.id == id) streams.erase(it);
      const auto after = monotonic_ns();
      for (const auto &[key, id, r, consumed] : sent) {
        auto it = streams.find(key);
        if (it == streams.end() || it->second.id != id) continue;
        auto &s = it->second;
        s.sending = false;
        if (XR_FAILED(r)) { streams.erase(it); continue; }
        const auto taken = std::min<std::size_t>(consumed, s.pending.size());
        s.pending.erase(s.pending.begin(), s.pending.begin() + std::ptrdiff_t(taken));
        if (taken) s.append_next = true;
        // The host's buffer is full: offer the rest again shortly.
        s.due = taken ? after : after + kPcmRetryNs;
      }
      active.clear();
      settled.notify_all();
    }
  }
  template <class F> void timed(F &&call) {
    const auto start = monotonic_ns();
    call();
    const auto spent = monotonic_ns() - start;
    if (spent < kSlowCallNs) return;
    std::lock_guard lock(mutex);
    ++slow_calls;
    worst_call_ns = std::max(worst_call_ns, spent);
  }
  // At most every ten seconds, under mutex.
  void report(std::int64_t now) {
    if (!slow_calls && !dropped && !late_pulses) return;
    if (now - last_report_ns < 10'000'000'000) return;
    last_report_ns = now;
    std::string parts;
    auto add = [&](std::string part) { parts += (parts.empty() ? "" : "; ") + part; };
    if (slow_calls)
      add(std::format("{} host call(s) took {} ms or more (worst {} ms)", slow_calls, kSlowCallNs / 1'000'000,
                      worst_call_ns / 1'000'000));
    if (late_pulses) add(std::format("{} emulated pulse(s) skipped as too late", late_pulses));
    if (dropped) add(std::format("{} waiting request(s) dropped for newer ones", dropped));
    log::warn("xr", "Haptics behind a slow host since the last report: {}", parts);
    slow_calls = dropped = late_pulses = 0;
    worst_call_ns = 0;
  }
  // Under the worker lock, immediately before this pulse becomes active.
  void prepare_vrapi(Op &op, std::int64_t now) {
    // One controller can block the host while the other is playing a clip.
    // Timestamped buffers get their first-window grace. A simple request
    // has no guest timestamp, so use the normal worker lateness limit. This
    // affects whether it is still useful, never how long the motor runs.
    const auto late = now - op.queued_ns;
    auto &duration = op.kind == Op::Kind::vibrate ? op.pulse.duration : op.duration;
    if (late >= (op.api == "vrapi_buffer" ? host_pulse_spacing : kLateNs)) {
      if (late >= duration) {
        ++late_pulses;
        if (av::enabled() && op.api == "vrapi_buffer")
          av::emit({{"kind", "haptic_buffer_drop"}, {"api", op.api}, {"reason", "host_queue"},
                    {"submit_ns", op.queued_ns}, {"duration_ns", duration}, {"late_ns", late}});
        op.kind = Op::Kind::stop;
        op.stage = "host_stop";
        return;
      }
      if (op.kind == Op::Kind::envelope) {
        const auto skip = late * std::int64_t(op.amplitudes.size()) / duration;
        op.amplitudes.erase(op.amplitudes.begin(), op.amplitudes.begin() + skip);
      }
      duration -= late;
    }
    // VirtualDesktopXR's core path rounds short requests up to 20 ms and
    // checks for expiry at xrSyncActions. End the pulse ourselves so a short
    // tap survives as a tap even if the game misses its next input frame.
    if (op.kind == Op::Kind::vibrate && host_xr().runtime_name == "VirtualDesktopXR") {
      ends.push_back({now + duration, Op{Op::Kind::stop, op.key, op.action, op.api, "host_stop"}});
    }
  }
  static void execute(Op &op) {
    const auto session = std::get<0>(op.key);
    switch (op.kind) {
      case Op::Kind::vibrate:
        apply_haptic(op.api, session, op.action, op.pulse, op.stage);
        break;
      case Op::Kind::stop: stop_haptic(op.api, session, op.action, op.stage); break;
      case Op::Kind::envelope: {
        const float scale = vibration_scale(session, op.action);
        if (scale <= 0) break;
        // This one-shot operation owns its amplitudes. Capture the unscaled
        // peak for tracing, then adjust the worker's private copy in place.
        const bool trace = av::enabled();
        float peak = 0;
        if (trace)
          for (auto a : op.amplitudes) peak = std::max(peak, a);
        for (auto &a : op.amplitudes) a *= std::min(scale, 1.f);
        XrHapticAmplitudeEnvelopeVibrationFB envelope{XR_TYPE_HAPTIC_AMPLITUDE_ENVELOPE_VIBRATION_FB, nullptr,
            op.duration, std::uint32_t(op.amplitudes.size()), op.amplitudes.data()};
        const auto r = ::xrApplyHapticFeedback(session, &op.action, reinterpret_cast<const XrHapticBaseHeader *>(&envelope));
        if (trace) {
          haptic_event(op.api, session, op.action, peak * std::min(scale, 1.f), op.duration, 0,
              "xrApplyHapticFeedback_native", r, {{"payload_type", int(XR_TYPE_HAPTIC_AMPLITUDE_ENVELOPE_VIBRATION_FB)},
              {"stage", op.stage}, {"buffer_size", op.amplitudes.size()}, {"input_amplitude", peak}});
        }
        break;
      }
    }
  }
  static XrResult send(Send &s, std::uint32_t &consumed) {
    const auto session = std::get<0>(s.key);
    const float scale = vibration_scale(session, s.action);
    // Vibration off: taken and dropped, as for an unbound output.
    if (scale <= 0) { consumed = std::uint32_t(s.samples.size()); return XR_SUCCESS; }
    // Mixed PCM clips can overshoot their nominal [-1,1] range; the host gets them bounded.
    // Send owns a snapshot. The pending stream stays unscaled for retries.
    auto &samples = s.samples;
    const bool trace = av::enabled();
    float peak = 0;
    if (trace)
      for (auto sample : samples) peak = std::max(peak, std::abs(sample));
    for (auto &sample : samples) sample = std::clamp(sample, -1.f, 1.f) * std::min(scale, 1.f);
    XrHapticPcmVibrationFB pcm{XR_TYPE_HAPTIC_PCM_VIBRATION_FB, nullptr, std::uint32_t(samples.size()), samples.data(),
                               s.rate, XrBool32(s.append ? XR_TRUE : XR_FALSE), &consumed};
    const auto r = ::xrApplyHapticFeedback(session, &s.action, reinterpret_cast<const XrHapticBaseHeader *>(&pcm));
    if (trace) {
      nlohmann::json fields;
      fields["payload_type"] = int(XR_TYPE_HAPTIC_PCM_VIBRATION_FB);
      fields["stage"] = "guest_request";
      fields["buffer_size"] = samples.size();
      fields["sample_rate"] = s.rate;
      fields["append"] = s.append;
      fields["samples_consumed"] = consumed;
      haptic_event("xr_pcm", session, s.action, peak, XrDuration(double(samples.size()) * 1e9 / s.rate), 0,
          "xrApplyHapticFeedback_native", r, std::move(fields));
    }
    return r;
  }
};
Worker &worker() { static Worker w; return w; }
}  // namespace

void start_haptic_worker() { (void)worker(); }
void cancel_sequence(XrSession session, const XrHapticActionInfo *info, bool wait) {
  auto &w = worker();
  std::unique_lock lock(w.mutex);
  std::erase_if(w.ops, [&](const Op &op) { return op.kind != Op::Kind::stop && matches(op.key, session, info); });
  for (const auto &end : w.ends)
    if (matches(end.stop.key, session, info)) w.push(end.stop);
  w.withdraw(session, info);
  w.wake();
  if (wait) w.settled.wait(lock, [&] { return !w.busy(session, info); });
}
bool haptics_settled(std::chrono::milliseconds timeout) {
  auto &w = worker();
  std::unique_lock lock(w.mutex);
  return w.settled.wait_for(lock, timeout, [&] { return w.ops.empty() && w.active.empty() && w.ends.empty(); });
}
void queue_vibration(std::string_view api, XrSession session, const XrHapticActionInfo &action,
                     const XrHapticVibration &pulse, std::string_view stage) {
  auto &w = worker();
  std::lock_guard lock(w.mutex);
  w.withdraw(session, &action);
  const Key key = key_of(session, action);
  // The stall cap is for repeatedly renewed OpenXR buzzes. VrApi already
  // has bounded frame pulses and exact lengths for buffered effects.
  const auto duration = api == "xr_core" ? w.renewals[key].duration(pulse.duration, monotonic_ns())
                                          : pulse.duration;
  if (!(pulse.amplitude > 0)) {  // validated finite and >= 0 by the caller
    w.stop(api, stage, session, action);
    return;
  }
  Op op{Op::Kind::vibrate, key, action, std::string(api), std::string(stage)};
  op.pulse = pulse;
  op.pulse.next = nullptr;
  if (duration != pulse.duration && w.capped_logged < 3) {
    ++w.capped_logged;
    log::info("xr", "Haptics: a vibration renewed every {:.0f} ms is cut from {} ms to {} ms, so a stalled game stops buzzing",
              w.renewals[key].interval / 1e6, pulse.duration / 1'000'000, duration / 1'000'000);
  }
  op.pulse.duration = duration;
  w.push(std::move(op));
}
void queue_stop(std::string_view api, XrSession session, const XrHapticActionInfo &action, std::string_view stage) {
  auto &w = worker();
  std::lock_guard lock(w.mutex);
  w.withdraw(session, &action);
  w.stop(api, stage, session, action);
}
void release_level(std::string_view api, XrSession session, const XrHapticActionInfo &action, std::int64_t onset_ns) {
  auto &w = worker();
  std::lock_guard lock(w.mutex);
  const auto now = monotonic_ns();
  const auto length = now - onset_ns;
  if (onset_ns && length >= 1'000'000 && length <= host_pulse_spacing) {
    for (auto &op : w.ops) {
      if (op.kind != Op::Kind::vibrate || op.key != key_of(session, action) || op.api != api ||
          op.stage != "guest_request") continue;
      // Shorten a pending tap on early release. Never extend it or reset its deadline.
      // A further stop, handoff or teardown can still withdraw this operation.
      op.pulse.duration = std::min(op.pulse.duration, length);
      return;
    }
  }
  w.withdraw(session, &action);
  w.stop(api, "guest_request", session, action);
}
XrResult queue_haptic(XrSession session, const XrHapticActionInfo &action,
                      std::span<const float> input, float rate, bool append, std::uint32_t &consumed) {
  auto &w = worker();
  std::lock_guard lock(w.mutex);
  const Key key = key_of(session, action);
  // Append only preserves the exact preceding PCM stream. Wildcard-hand
  // streams and non-PCM effects that overlap this request must be replaced.
  w.withdraw(session, &action, [&](const Key &k, const Stream &s) { return append && k == key && s.pcm && !s.native; });
  const auto now = monotonic_ns();
  auto it = w.streams.find(key);
  if (it == w.streams.end()) {
    // A process has bounded active streams as well as bounded samples.
    if (w.streams.size() >= 64) { consumed = 0; return XR_ERROR_LIMIT_REACHED; }
    it = w.streams.emplace(key, Stream{action, w.next_id++}).first;
    it->second.due = now;
  } else if (it->second.samples.empty()) {
    // A drained stream continues from now, not from where it ran out.
    it->second.due = std::max(it->second.due, now);
  }
  // As a host paces PCM: a whole buffer when nothing waits, and otherwise only up to
  // native_pcm_backlog waiting, so a game that keeps appending (H3VR2's Haptics SDK)
  // re-offers the rest later instead of queueing seconds of buzz behind the player.
  // Waiting is time: the rest of the pulse playing now (identical samples play as one
  // long pulse) and the pulses still queued.
  const auto waiting = std::max<std::int64_t>(0, it->second.due - now) + it->second.samples.duration();
  constexpr auto pulse_ns = std::int64_t(1e9 / haptic_emulation_rate);
  const auto room = 4000 - it->second.samples.size();
  const std::size_t capacity = waiting == 0 ? room
      : waiting >= native_pcm_backlog ? 0
      : std::min<std::size_t>(room, std::size_t((native_pcm_backlog - waiting + pulse_ns - 1) / pulse_ns));
  it->second.samples.append(pcm_envelope(input, rate, capacity, consumed));
  w.wake();
  return XR_SUCCESS;
}
XrResult queue_envelope(XrSession session, const XrHapticActionInfo &action,
                        std::span<const float> input, XrDuration duration) {
  auto &w = worker();
  std::lock_guard lock(w.mutex);
  std::erase_if(w.ops, [&](const Op &op) { return op.kind != Op::Kind::stop && matches(op.key, session, &action); });
  w.withdraw(session, &action);
  if (w.streams.size() >= 64) return XR_ERROR_LIMIT_REACHED;
  Stream stream{action, w.next_id++};
  stream.due = monotonic_ns();
  stream.pcm = false;
  // Downsample dense envelopes to the emulation cadence, retaining energy.
  // Sparse/long envelopes keep their whole duration without unbounded storage.
  auto count = std::min(input.size(), std::size_t(std::max<XrDuration>(1,
      duration / 4'000'000 + (duration % 4'000'000 != 0))));
  std::vector<HapticSample> samples;
  samples.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    auto first = i * input.size() / count;
    auto last = (i + 1) * input.size() / count;
    double energy = 0;
    for (auto j = first; j < last; ++j) energy += double(input[j]) * input[j];
    auto begin = XrDuration((long double)duration * i / count);
    auto end = XrDuration((long double)duration * (i + 1) / count);
    samples.push_back({float(std::sqrt(energy / (last - first))), end - begin});
  }
  stream.samples.append(std::move(samples));
  w.streams[key_of(session, action)] = std::move(stream);
  w.wake();
  return XR_SUCCESS;
}
std::uint32_t queue_native_pcm(XrSession session, const XrHapticActionInfo &action, std::span<const float> input,
                               float rate, bool append) {
  auto &w = worker();
  std::lock_guard lock(w.mutex);
  const Key key = key_of(session, action);
  // The hand's own native stream is continued or, without append, replaced below: no stop
  // between two clips, as a host replaces its own buffer.
  w.withdraw(session, &action, [&](const Key &k, const Stream &s) { return k == key && s.native; });
  auto it = w.streams.find(key);
  if (it == w.streams.end() || !append) {
    // A new clip replaces what waits (and, sent without append, what the host plays).
    if (it != w.streams.end()) w.streams.erase(it);
    Stream stream{action, w.next_id++};
    stream.native = true;
    stream.append_next = append;
    it = w.streams.emplace(key, std::move(stream)).first;
  }
  auto &s = it->second;
  s.rate = rate;
  const auto offered = std::min<std::size_t>(input.size(), XR_MAX_HAPTIC_PCM_BUFFER_SIZE_FB);
  const auto backlog = std::max<std::size_t>(1, std::size_t(std::ceil(double(rate) * native_pcm_backlog / 1e9)));
  // Pending includes a buffer the worker is offering the host now.
  const auto room = s.pending.empty() ? offered
      : s.pending.size() >= backlog ? 0 : std::min(offered, backlog - s.pending.size());
  s.pending.insert(s.pending.end(), input.begin(), input.begin() + std::ptrdiff_t(room));
  if (room) {
    s.due = std::min(s.due, monotonic_ns());
    w.wake();
  }
  return std::uint32_t(room);
}
void queue_native_envelope(XrSession session, const XrHapticActionInfo &action, std::span<const float> input,
                           XrDuration duration, std::string_view api) {
  auto &w = worker();
  std::lock_guard lock(w.mutex);
  w.withdraw(session, &action);
  Op op{Op::Kind::envelope, key_of(session, action), action, std::string(api),
        api == "vrapi_buffer" ? "host_pulse" : "guest_request"};
  op.amplitudes.assign(input.begin(), input.end());
  op.duration = duration;
  w.push(std::move(op));
}
}
