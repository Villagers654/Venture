#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vulkan/vulkan.h>

namespace venture::vulkan {
// Barriers on unrelated images should not have to lock the texture registry
// just because one mutable compressed texture has a second decoded plane.
// A possible match always goes through the real registry. Writers hold
// texture_lock and clear the filter only once the entire registry is empty,
// so even a removed handle that shares its bit with a live one is harmless.
class CompanionFilter {
  static constexpr unsigned index_bits = 16;
  std::array<std::atomic<std::uint64_t>, 1u << (index_bits - 6)> words{};
  std::atomic<bool> populated{false};

  static auto index(VkImage image) {
    std::uint64_t key = 0;
    std::memcpy(&key, &image, sizeof(image));
    return (key * 0x9e3779b97f4a7c15ULL) >> (64 - index_bits);
  }

 public:
  void add(VkImage image) {
    const auto i = index(image);
    words[i / 64].fetch_or(1ULL << (i % 64), std::memory_order_release);
    populated.store(true, std::memory_order_release);
  }
  void clear() {
    if (!populated.load(std::memory_order_relaxed)) return;
    for (auto& word : words) word.store(0, std::memory_order_relaxed);
    populated.store(false, std::memory_order_release);
  }
  bool empty() const { return !populated.load(std::memory_order_acquire); }
  bool may_contain(VkImage image) const {
    const auto i = index(image);
    return (words[i / 64].load(std::memory_order_acquire) & (1ULL << (i % 64))) != 0;
  }
};

// Admission only. Keep WSI and texture processing in the call chain.
bool jit_barriers(std::uint32_t count, const VkImageMemoryBarrier* images);
bool jit_barriers(const VkDependencyInfo* info);
}  // namespace venture::vulkan
