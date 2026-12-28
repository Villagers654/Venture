// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>

namespace venture::pretranslate::detail {
// Lower levels run first, in FIFO order within each level. All operations
// run under the same worker mutex as the progress table.
class BlockQueue {
 public:
  static constexpr unsigned kLastLevel = 63;
  struct Item {
    std::uint64_t value;  // a descriptor, or a PC for a root (the current mode is added)
    bool root;
  };

  void push(Item item, unsigned level) {
    level = std::min(level, kLastLevel);
    levels_[level].push_back(item);
    active_ |= std::uint64_t{1} << level;
    ++size_;
  }

  // Requires a nonempty queue. The lowest set bit is the highest priority.
  std::pair<Item, unsigned> pop() {
    const unsigned level = std::countr_zero(active_);
    auto& queue = levels_[level];
    const auto item = queue.front();
    queue.pop_front();
    if (queue.empty()) active_ &= active_ - 1;
    --size_;
    return {item, level};
  }

  bool empty() const { return !active_; }
  std::size_t size() const { return size_; }

 private:
  std::array<std::deque<Item>, kLastLevel + 1> levels_;
  std::uint64_t active_ = 0;
  std::size_t size_ = 0;
};

// One entry per descriptor, accessed under the worker queue mutex.
// A successor can also be reported by a guest while queued or in flight.
class BlockProgress {
 public:
  enum class Result { failed, retry, follow, promote };

  // Return true to add one priority entry. Any previous, deeper queue
  // entry will be ignored when popped.
  bool reach() {
    if (stage_ == Stage::busy) stage_ = Stage::busy_reached;
    if (stage_ != Stage::queued && stage_ != Stage::failed) return false;
    stage_ = Stage::reached;
    return true;
  }

  bool claim(bool priority) {
    if (stage_ != (priority ? Stage::reached : Stage::queued)) return false;
    stage_ = Stage::busy;
    return true;
  }

  Result finish(bool ready) {
    const bool reached = stage_ == Stage::busy_reached;
    if (ready) {
      stage_ = Stage::done;
      return reached ? Result::promote : Result::follow;
    }
    // Only a new guest report can retry a failed inspection.
    stage_ = reached ? Stage::reached : Stage::failed;
    return reached ? Result::retry : Result::failed;
  }

  bool done() const { return stage_ == Stage::done; }

 private:
  enum class Stage : std::uint8_t { queued, reached, busy, busy_reached, failed, done };
  Stage stage_ = Stage::queued;
};
} // namespace venture::pretranslate::detail
