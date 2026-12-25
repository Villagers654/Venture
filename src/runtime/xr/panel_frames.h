#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace venture::xr::panel {
// Layoutlib supplies premultiplied ARGB words (BGRA bytes on our hosts).
// The borrowed plane can be reused as soon as present returns.
struct PanelFrame {
  int width = 0, height = 0;
  std::uint64_t generation = 0;
  std::vector<std::uint32_t> argb;
};

// The panel mutex protects publication and lookup. The desktop and headset
// can finish with their snapshots on different threads, in either order.
class PanelFrames {
  struct Cache {
    std::mutex mutex;
    std::unique_ptr<PanelFrame> spare;
  };
  std::shared_ptr<Cache> cache_ = std::make_shared<Cache>();
  std::shared_ptr<const PanelFrame> current_;

 public:
  // The JNI boundary validates the dimensions and packed buffer size.
  void publish(const std::uint8_t* bgra, int width, int height) {
    std::unique_ptr<PanelFrame> frame;
    {
      std::lock_guard lock(cache_->mutex);
      frame = std::move(cache_->spare);
    }
    if (!frame) frame = std::make_unique<PanelFrame>();
    frame->argb.resize(std::size_t(width) * height);
    std::memcpy(frame->argb.data(), bgra, frame->argb.size() * sizeof(std::uint32_t));
    frame->width = width;
    frame->height = height;
    frame->generation = current_ ? current_->generation + 1 : 1;
    // Recycle at most one retired image, only after the last reader lets go.
    current_ = {frame.release(), [cache = cache_](PanelFrame* retired) {
      std::lock_guard lock(cache->mutex);
      cache->spare.reset(retired);
    }};
  }

  std::shared_ptr<const PanelFrame> latest(std::uint64_t seen = 0) const {
    return current_ && current_->generation != seen ? current_ : nullptr;
  }
};
}  // namespace venture::xr::panel
