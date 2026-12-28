// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "common/dynamic_resolution.h"
#include "core/gpu_frames.h"
#include <openxr/openxr.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <span>

namespace venture::xr {
// The PC runtime can suggest a smaller viewport inside already allocated
// eye buffers. A game has to keep asking and presenting those rectangles.
// All accesses are under the guest OpenXR state lock.
class AdaptiveResolution {
 public:
  int percent() const { return scale_; }
  bool tracking() const { return eyes_[0] && !stopped_; }
  bool stopped() const { return stopped_; }

  void recommend(XrTime time, std::span<const XrSwapchain> eyes, XrExtent2Di& size) {
    if (stopped_ || eyes.size() != 2 || !eyes[0] || !eyes[1] || size.width < 256 || size.height < 256) return;
    if (tracking() && (eyes_[0] != eyes[0] || eyes_[1] != eyes[1] ||
                       native_.width != size.width || native_.height != size.height)) {
      // An engine replacing its eye buffers after a suggestion can turn
      // viewport changes into repeated allocation stalls.
      if (scale_ != 100) return stop();
      *this = {};
    }
    eyes_ = {eyes[0], eyes[1]};
    native_ = size;
    for (const auto& r : requests_) {
      if (r.time == time) {
        size = r.size;  // repeat queries for the same frame are stable
        return;
      }
    }
    if (scale_ != 100) {
      auto scaled = [&](std::int32_t pixels) { return std::int32_t(std::int64_t(pixels) * scale_ / 100) & ~1; };
      size = {scaled(size.width), scaled(size.height)};
    }
    requests_[next_++ % requests_.size()] = {time, size, scale_};
  }

  void retire(XrSwapchain image) {
    if (!tracking() || (image != eyes_[0] && image != eyes_[1])) return;
    if (scale_ != 100) stop();
    else *this = {};
  }

  // Called once for each validated frame before guest layers are replaced
  // with host copies. Pipelined games can have two display times outstanding.
  void observe(const XrFrameEndInfo& frame, std::int64_t period, gpu_frames::Sample sample,
               DynamicResolution tuning = {}) {
    if (!tracking() || frame.displayTime <= submitted_) return;
    submitted_ = frame.displayTime;
    if (period < 1'000'000 || period > 1'000'000'000 || period_ != period) {
      period_ = period;
      reset_quality();
      return;
    }
    const auto request = std::ranges::find(requests_, frame.displayTime, &Request::time);
    if (request == requests_.end()) {
      if (++idle_ >= 6) *this = {};
      return;
    }
    idle_ = 0;
    if (request->percent != scale_) return;
    if (!presented(frame, request->size)) {
      window_ = cool_ = 0;
      if (++mismatch_ >= 6 && scale_ != 100) stop();
      return;
    }
    mismatch_ = 0;
    if (sample.frame <= last_sample_ || sample.gpu_ns <= 0) {
      if (++missing_ >= 8) reset_quality();
      return;
    }
    last_sample_ = sample.frame;
    missing_ = 0;
    if (settle_) {
      --settle_;
      return;
    }
    // Use a full window to reject loading spikes and CPU-side misses.
    // Require 75% over budget at every speed. Normal uses 18 of 24 samples.
    const unsigned count = tuning.samples == 12 || tuning.samples == 48 ? tuning.samples : 24;
    samples_[window_++] = sample.gpu_ns;
    if (window_ < count) return;
    window_ = 0;
    std::ranges::sort(std::span(samples_).first(count));
    const auto median = samples_[count / 2];
    if (samples_[count / 4] > period) {
      cool_ = 0;
      // Work independent of pixel count can remain GPU-bound. Restore
      // clarity if two cuts bought less than 3% or the floor didn't help.
      if (scale_ <= tuning.minimum || (scale_ <= 90 && before_ && double(median) > double(before_) * .97))
        return stop();
      if (scale_ == 100) before_ = median;
      scale_ -= DynamicResolution::step;
      settle_ = 6;
    } else if (scale_ < 100 && samples_[count * 5 / 6] < period * 4 / 5) {
      // Recover more slowly. Leave room for the cost of the next step.
      if (++cool_ == 3) {
        scale_ += DynamicResolution::step;
        settle_ = 6;
        cool_ = 0;
      }
    } else cool_ = 0;
  }

 private:
  struct Request { XrTime time{}; XrExtent2Di size{}; int percent{}; };
  std::array<Request, 2> requests_{};
  std::array<XrSwapchain, 2> eyes_{};
  XrExtent2Di native_{};
  XrTime submitted_{};
  std::array<std::int64_t, 48> samples_{};
  int scale_ = 100;
  unsigned next_{}, window_{}, settle_{}, cool_{}, idle_{}, mismatch_{}, missing_{};
  std::int64_t before_{}, period_{};
  std::uint64_t last_sample_{};
  bool stopped_{};

  void reset_quality() {
    scale_ = 100;
    window_ = settle_ = cool_ = missing_ = 0;
    before_ = 0;
  }
  void stop() {
    reset_quality();
    stopped_ = true;
  }
  bool presented(const XrFrameEndInfo& frame, XrExtent2Di expected) const {
    // Allow a few pixels of alignment by the rendering engine.
    auto close = [](int actual, int desired) { return std::abs(std::int64_t(actual) - desired) <= 8; };
    for (std::uint32_t i = 0; i < frame.layerCount; ++i) {
      const auto* layer = frame.layers[i];
      if (!layer || layer->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) continue;
      const auto* projection = reinterpret_cast<const XrCompositionLayerProjection*>(layer);
      if (projection->viewCount != 2 || !projection->views) continue;
      const auto& a = projection->views[0].subImage;
      const auto& b = projection->views[1].subImage;
      if (a.swapchain != eyes_[0] || b.swapchain != eyes_[1]) continue;
      return close(a.imageRect.extent.width, expected.width) && close(a.imageRect.extent.height, expected.height) &&
             close(b.imageRect.extent.width, expected.width) && close(b.imageRect.extent.height, expected.height);
    }
    return false;
  }
};
}  // namespace venture::xr
