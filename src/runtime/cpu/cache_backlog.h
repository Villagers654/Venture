#pragma once
#include "cpu/portable_cache.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace venture::detail {
// Pending and in-flight payloads share one byte budget. Only threshold
// crossings synchronize with sleepers. Neither side waits with a shard,
// file writer or pretranslation queue locked.
class CacheBacklog {
 public:
  static constexpr auto kBatch = PortableBlockCache::kUnwrittenLimit / 4;
  static constexpr auto kResume = PortableBlockCache::kUnwrittenLimit / 2;

  std::uint64_t bytes() const noexcept { return bytes_.load(std::memory_order_relaxed); }

  // Called under the pending record's shard lock or once per drained batch.
  // Use the fetch_add result, since stores on other shards can race the
  // admission check and replacements can shrink the backlog.
  void replace(std::uint64_t removed, std::uint64_t added) {
    const auto before = bytes_.fetch_add(added - removed, std::memory_order_relaxed);
    const auto after = before + added - removed;
    if (before < kBatch && after >= kBatch) {
      std::lock_guard lock(mutex_);
      batch_.notify_one();
    } else if (before > kResume && after <= kResume) {
      std::lock_guard lock(mutex_);
      room_.notify_all();
    }
  }

  void wait_for_batch() {
    std::unique_lock lock(mutex_);
    batch_.wait_for(lock, std::chrono::milliseconds(500), [&] { return bytes() >= kBatch; });
  }

  // Limit how long a worker can go without checking for stop or memory pressure.
  bool wait_for_room() {
    std::unique_lock lock(mutex_);
    return room_.wait_for(lock, std::chrono::milliseconds(10), [&] { return bytes() <= kResume; });
  }

 private:
  std::atomic<std::uint64_t> bytes_{0};
  std::mutex mutex_;
  std::condition_variable batch_, room_;
};
}  // namespace venture::detail
