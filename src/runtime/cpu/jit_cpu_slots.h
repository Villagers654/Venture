#pragma once
#include "cpu/invalidation_gate.h"
#include <algorithm>
#include <cstddef>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace venture {
// Exclusive monitors use stable slot indices even when workers finish out
// of order. Only visit up to the last occupied slot for each code edit.
// A pooled worker keeps its slot and must still see every invalidation.
template<class Worker>
class JitCpuSlots {
 public:
  explicit JitCpuSlots(std::size_t capacity) : slots_(capacity) {}
  std::size_t size() const { return slots_.size(); }

  // Backend lock held by the caller. Publish only fully constructed CPUs.
  std::size_t next() const {
    return std::find(slots_.begin(), slots_.begin() + end_, nullptr) - slots_.begin();
  }
  std::size_t insert(std::size_t slot, Worker* cpu) {
    slots_[slot] = cpu;
    end_ = std::max(end_, slot + 1);
    return ++live_;
  }
  void erase(std::size_t slot) {
    slots_[slot] = nullptr;
    --live_;
    while (end_ && !slots_[end_ - 1]) --end_;
  }

  // Queue under the backend lock, wait outside it. A stopped CPU will
  // apply its edits on entry. Only active runs need a lifetime pin.
  void invalidate(std::mutex& mutex, GuestAddr p, std::uint64_t n, InvalidationCause cause) const {
    const auto begin = profile::invalidation_tracing ? monotonic_ns() : 0;
    std::vector<std::pair<std::shared_ptr<InvalidationGate>, std::uint64_t>> waits;
    std::size_t live;
    {
      std::lock_guard lock(mutex);
      live = live_;
      for (std::size_t slot = 0; slot < end_; ++slot) {
        if (!slots_[slot]) continue;
        auto ticket = slots_[slot]->queue_invalidation(p, n);
        if (ticket.second) waits.push_back(std::move(ticket));
      }
    }
    for (const auto& [gate, epoch] : waits) gate->wait(epoch);
    if (profile::invalidation_tracing)
      profile::record_invalidation(cause, n, static_cast<unsigned>(live), static_cast<unsigned>(waits.size()),
                                   begin, static_cast<std::uint64_t>(monotonic_ns() - begin));
  }

 private:
  std::vector<Worker*> slots_;
  std::size_t live_ = 0, end_ = 0;
};
}  // namespace venture
