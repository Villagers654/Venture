// Layouts of images that Venture itself reads at a point of the guest's queue
// timeline: VrApi eye images, which the guest renders and Venture copies to the
// XR runtime. VrApi on a Quest does not constrain the layout a guest leaves its
// images in (its compositor imports them outside Vulkan's layout rules), so a
// guest may submit an image in COLOR_ATTACHMENT_OPTIMAL as well as in
// SHADER_READ_ONLY_OPTIMAL. Venture's copy must name the layout the image is
// actually in. The guest's layout changes (barriers and render pass final
// layouts) are noted per command buffer as recorded and applied, in order,
// when a submission is accepted. A filter lets most barriers on unrelated
// images skip the tracking mutex.
//
// OpenXR zero-copy eye images (hle/openxr/graphics.cpp) are tracked too: they
// alternate between the game and the host runtime, and a submission that
// changes one's layout or ends a render pass on it while it is not the game's
// marks its ImageOwnership violated. That is judged when the game calls
// vkQueueSubmit (guest_submitting_layouts), in its own call order: a deferred
// queue facade issues the submission to the driver later, possibly after the
// game released the image.
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <iterator>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "command_pool_reset.h"
#include "internal.h"

namespace venture::vulkan {
namespace {
struct Tracked {
  std::uint32_t mips = 1, layers = 1;
  std::vector<VkImageLayout> layouts;  // mip-major: [mip * layers + layer]
};
struct Note {
  VkImage image;
  VkImageSubresourceRange range;
  VkImageLayout layout;
};
std::mutex mutex;
std::atomic<std::size_t> tracked_count{0};
std::unordered_map<VkImage, Tracked> tracked;
std::unordered_map<VkCommandBuffer, std::vector<Note>> notes;
std::unordered_map<VkImage, std::shared_ptr<ImageOwnership>> owners;
// Most layout transitions in a frame are unrelated to the eye images. A
// nonzero bucket only means "check the map". Count distinct registrations
// under mutex so removing a colliding handle never hides a tracked image.
constexpr unsigned bucket_bits = 10;
std::array<std::atomic<std::size_t>, 1u << bucket_bits> buckets{};
auto& bucket(VkImage image) {
  std::uint64_t key = 0;
  std::memcpy(&key, &image, sizeof(image));
  // Multiplicative hashing uses the high bits of the product even for
  // sequential or strongly aligned handles.
  return buckets[(key * 0x9e3779b97f4a7c15ULL) >> (64 - bucket_bits)];
}
bool maybe_tracked(VkImage image) {
  return bucket(image).load(std::memory_order_acquire) != 0;
}

void apply(Tracked& t, const VkImageSubresourceRange& r, VkImageLayout layout) {
  const auto mips = r.levelCount == VK_REMAINING_MIP_LEVELS ? t.mips - std::min(t.mips, r.baseMipLevel) : r.levelCount;
  const auto layers =
      r.layerCount == VK_REMAINING_ARRAY_LAYERS ? t.layers - std::min(t.layers, r.baseArrayLayer) : r.layerCount;
  for (std::uint32_t m = r.baseMipLevel; m < t.mips && m < r.baseMipLevel + mips; ++m)
    for (std::uint32_t l = r.baseArrayLayer; l < t.layers && l < r.baseArrayLayer + layers; ++l)
      t.layouts[std::size_t(m) * t.layers + l] = layout;
}
template <class Barrier>
void note_barriers(VkCommandBuffer command, std::uint32_t count, const Barrier* barriers) {
  if (!tracked_count.load(std::memory_order_acquire) || !barriers) return;
  const auto* end = barriers + count;
  auto* first = std::find_if(barriers, end, [](const Barrier& b) {
    return b.oldLayout != b.newLayout && maybe_tracked(b.image);
  });
  if (first == end) return;
  std::lock_guard lock(mutex);
  std::vector<Note>* pending = nullptr;
  for (; first != end; ++first) {
    const auto& b = *first;
    // A barrier without a layout transition leaves the layout.
    if (b.oldLayout == b.newLayout || !tracked.contains(b.image)) continue;
    if (!pending) pending = &notes[command];
    pending->push_back({b.image, b.subresourceRange, b.newLayout});
  }
}
void submit(VkCommandBuffer command) {
  auto it = notes.find(command);
  if (it == notes.end()) return;
  for (const auto& n : it->second)
    if (auto t = tracked.find(n.image); t != tracked.end()) apply(t->second, n.range, n.layout);
}
// Caller holds mutex.
void check_owners(VkCommandBuffer command) {
  auto it = notes.find(command);
  if (it == notes.end()) return;
  for (const auto& n : it->second)
    if (auto o = owners.find(n.image); o != owners.end() && !o->second->guest.load(std::memory_order_acquire)) {
      o->second->violation_layout.store(int(n.layout), std::memory_order_relaxed);
      o->second->violated.store(true, std::memory_order_release);
    }
}
}  // namespace

void track_layouts(VkImage image, std::uint32_t mips, std::uint32_t layers, VkImageLayout layout) {
  std::lock_guard lock(mutex);
  auto [it, inserted] = tracked.try_emplace(image);
  if (inserted) bucket(image).fetch_add(1, std::memory_order_release);
  auto& t = it->second;
  t.mips = std::max(1u, mips);
  t.layers = std::max(1u, layers);
  t.layouts.assign(std::size_t(t.mips) * t.layers, layout);
  tracked_count.store(tracked.size(), std::memory_order_release);
}
void untrack_layouts(VkImage image) {
  std::lock_guard lock(mutex);
  if (tracked.erase(image)) bucket(image).fetch_sub(1, std::memory_order_release);
  owners.erase(image);
  tracked_count.store(tracked.size(), std::memory_order_release);
  for (auto it = notes.begin(); it != notes.end();) {
    std::erase_if(it->second, [&](const Note& n) { return n.image == image; });
    it = it->second.empty() ? notes.erase(it) : std::next(it);
  }
}
bool layouts_tracked(VkImage image) {
  if (!tracked_count.load(std::memory_order_acquire) || !maybe_tracked(image)) return false;
  std::lock_guard lock(mutex);
  return tracked.contains(image);
}
void note_layout(VkCommandBuffer command, VkImage image, const VkImageSubresourceRange& range, VkImageLayout layout) {
  if (!tracked_count.load(std::memory_order_acquire) || !maybe_tracked(image)) return;
  std::lock_guard lock(mutex);
  if (tracked.contains(image)) notes[command].push_back({image, range, layout});
}
void note_layouts(VkCommandBuffer command, std::uint32_t count, const VkImageMemoryBarrier* barriers) {
  note_barriers(command, count, barriers);
}
void note_layouts(VkCommandBuffer command, const VkDependencyInfo* info) {
  if (info) note_barriers(command, info->imageMemoryBarrierCount, info->pImageMemoryBarriers);
}
void note_executed_layouts(VkCommandBuffer primary, std::uint32_t count, const VkCommandBuffer* secondaries) {
  if (!tracked_count.load(std::memory_order_acquire) || !secondaries) return;
  std::lock_guard lock(mutex);
  for (std::uint32_t i = 0; i < count; ++i) {
    auto it = notes.find(secondaries[i]);
    if (it == notes.end()) continue;
    // Copied: the secondary may run again, here or in another primary.
    auto copy = it->second;
    auto& into = notes[primary];
    into.insert(into.end(), copy.begin(), copy.end());
  }
}
void forget_command_layouts(VkCommandBuffer command) {
  forget_command_layouts({&command, 1});
}
void forget_command_layouts(std::span<const VkCommandBuffer> commands) {
  if (!tracked_count.load(std::memory_order_acquire)) return;
  std::lock_guard lock(mutex);
  if (notes.empty()) return;
  for (auto command : commands) notes.erase(command);
}
void submitted_layouts(std::uint32_t count, const VkSubmitInfo* submits) {
  if (!tracked_count.load(std::memory_order_acquire) || !submits) return;
  std::lock_guard lock(mutex);
  if (notes.empty()) return;
  for (std::uint32_t i = 0; i < count; ++i)
    for (std::uint32_t j = 0; submits[i].pCommandBuffers && j < submits[i].commandBufferCount; ++j)
      submit(submits[i].pCommandBuffers[j]);
}
void submitted_layouts(std::uint32_t count, const VkSubmitInfo2* submits) {
  if (!tracked_count.load(std::memory_order_acquire) || !submits) return;
  std::lock_guard lock(mutex);
  if (notes.empty()) return;
  for (std::uint32_t i = 0; i < count; ++i)
    for (std::uint32_t j = 0; submits[i].pCommandBufferInfos && j < submits[i].commandBufferInfoCount; ++j)
      submit(submits[i].pCommandBufferInfos[j].commandBuffer);
}
void guest_submitting_layouts(std::uint32_t count, const VkSubmitInfo* submits) {
  if (!tracked_count.load(std::memory_order_acquire) || !submits) return;
  std::lock_guard lock(mutex);
  if (notes.empty() || owners.empty()) return;
  for (std::uint32_t i = 0; i < count; ++i)
    for (std::uint32_t j = 0; submits[i].pCommandBuffers && j < submits[i].commandBufferCount; ++j)
      check_owners(submits[i].pCommandBuffers[j]);
}
void guest_submitting_layouts(std::uint32_t count, const VkSubmitInfo2* submits) {
  if (!tracked_count.load(std::memory_order_acquire) || !submits) return;
  std::lock_guard lock(mutex);
  if (notes.empty() || owners.empty()) return;
  for (std::uint32_t i = 0; i < count; ++i)
    for (std::uint32_t j = 0; submits[i].pCommandBufferInfos && j < submits[i].commandBufferInfoCount; ++j)
      check_owners(submits[i].pCommandBufferInfos[j].commandBuffer);
}
void watch_ownership(VkImage image, std::shared_ptr<ImageOwnership> owner) {
  std::lock_guard lock(mutex);
  if (owner) owners[image] = std::move(owner);
  else owners.erase(image);
}
std::vector<VkImageLayout> tracked_layouts(VkImage image) {
  std::lock_guard lock(mutex);
  auto it = tracked.find(image);
  return it == tracked.end() ? std::vector<VkImageLayout>{} : it->second.layouts;
}
}  // namespace venture::vulkan
