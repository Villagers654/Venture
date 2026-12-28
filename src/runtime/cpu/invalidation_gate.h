#pragma once
#include "core/invalidation_stats.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace venture {
// Cross-thread code invalidation for one JIT thread. The owning thread enters
// and leaves Jit::Run with atomics only, and locks just to apply ranges that
// are pending. Other threads queue ranges, halt the JIT, and wait for the run
// they caught to end.
//
// The epoch is odd while the owner runs; entry and exit each add one. All
// operations are sequentially consistent, so a queue() that reads an even
// epoch is ordered before the next entry, which then sees the pending flag.
class InvalidationGate {
 public:
  // Owner, before Jit::Run: apply and clear the pending ranges.
  template <class Apply>
  void enter(Apply&& apply) {
    epoch_.fetch_add(1);
    if (!pending_.load()) return;
    const auto begin = profile::invalidation_tracing ? monotonic_ns() : 0;
    try {
      std::lock_guard lock(mutex_);
      for (const auto& [p, n] : ranges_) apply(p, n);
      if (profile::invalidation_tracing)
        profile::record_invalidation_apply(static_cast<unsigned>(ranges_.size()), static_cast<std::uint64_t>(monotonic_ns() - begin));
      ranges_.clear();
      pending_.store(false);
    } catch (...) {
      // Applying cache ranges can allocate. Retain the work for retry and
      // finish the epoch even when the caller never gets as far as Run.
      leave();
      throw;
    }
  }
  // Owner, after Jit::Run returns or throws.
  void leave() {
    epoch_.fetch_add(1);
    // A waiter registers under the mutex before testing the epoch, so either
    // it sees this exit or this exit sees it and wakes it after it sleeps.
    if (waiters_.load()) {
      { std::lock_guard lock(mutex_); }
      stopped_.notify_all();
    }
  }
  // Owner, inside Run, around a host call that may block (a futex wait): while
  // parked the run counts as stopped, so invalidators do not wait for the
  // thread to wake. The owner must not execute or compile guest code until
  // unpark(). A range queued meanwhile has halted the run, so it ends at the
  // next block boundary and the next enter() applies it.
  void park() { leave(); }
  void unpark() { epoch_.fetch_add(1); }
  // Under the backend lock, outside Run. Keep the epoch and outstanding
  // tickets across thread lifetimes. Idle JITs cannot run, so they need no
  // halt. Bound an idle backlog by invalidating the whole guest address
  // space after many changes (e.g. while unloading a library).
  void retire(std::uint64_t address_space_size) {
    std::lock_guard lock(mutex_);
    idle_span_ = address_space_size;
    owner_ = {};
  }
  void adopt() {
    std::lock_guard lock(mutex_);
    idle_span_ = 0;
    owner_ = std::this_thread::get_id();
  }
  // Any thread: queue [p, p + n); `halt` stops a running JIT. Returns the
  // epoch to wait for, or 0 when the owner is outside Run (the next entry
  // applies the range).
  template <class Halt>
  std::uint64_t queue(std::uint64_t p, std::uint64_t n, Halt&& halt) {
    std::lock_guard lock(mutex_);
    if (idle_span_ && !ranges_.empty() && extend_idle_range(p, n)) return 0;
    if (idle_span_ && ranges_.size() >= 256) {
      ranges_.resize(1);
      ranges_.front() = {0, idle_span_};
    } else {
      ranges_.emplace_back(p, n);
    }
    pending_.store(true);
    if (idle_span_) return 0;
    halt();
    const auto epoch = epoch_.load();
    return epoch & 1 ? epoch + 1 : 0;
  }
  // Any thread: block until the run that queue() caught has ended. The owner
  // never waits for itself.
  void wait(std::uint64_t epoch) {
    if (!epoch) return;
    std::unique_lock lock(mutex_);
    if (owner_ == std::this_thread::get_id()) return;
    waiters_.fetch_add(1);
    stopped_.wait(lock, [&] { return epoch_.load() >= epoch; });
    waiters_.fetch_sub(1);
  }

 private:
  // Repeated writes to one code range, including consecutive cache lines,
  // should not evict unrelated translations from a sleeping worker. A
  // queued range already has pending_ set. Never change a running epoch.
  bool extend_idle_range(std::uint64_t p, std::uint64_t n) {
    auto& [start, size] = ranges_.back();
    if (p > idle_span_ || n > idle_span_ - p ||
        start > idle_span_ || size > idle_span_ - start) return false;
    if (p > start + size || start > p + n) return false;
    const auto end = std::max(start + size, p + n);
    start = std::min(start, p);
    size = end - start;
    return true;
  }
  std::mutex mutex_;
  std::condition_variable stopped_;
  std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges_;
  std::atomic<bool> pending_{false};
  std::atomic<std::uint64_t> epoch_{0};
  std::atomic<unsigned> waiters_{0};
  std::uint64_t idle_span_ = 0;
  std::thread::id owner_ = std::this_thread::get_id();
};
}  // namespace venture
