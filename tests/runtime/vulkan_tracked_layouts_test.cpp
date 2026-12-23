#include "hle/vulkan/internal.h"

#include <doctest/doctest.h>

#include <array>
#include <memory>
#include <vector>

using namespace venture::vulkan;

TEST_CASE("Vulkan eye layout tracking survives a colliding image's removal and handle reuse") {
  // The two aligned handles share a bucket. Only the registry establishes
  // identity, even when an untracked barrier matches a live bucket.
  const auto left = reinterpret_cast<VkImage>(0x3000);
  const auto right = reinterpret_cast<VkImage>(0x7d000);
  const auto cmd = reinterpret_cast<VkCommandBuffer>(0x1000);
  const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  track_layouts(left, 1, 1, VK_IMAGE_LAYOUT_GENERAL);
  track_layouts(right, 1, 1, VK_IMAGE_LAYOUT_GENERAL);
  note_layout(cmd, right, range, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  untrack_layouts(right);
  untrack_layouts(right);
  CHECK(layouts_tracked(left));
  CHECK_FALSE(layouts_tracked(right));

  VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barrier.image = right;
  barrier.subresourceRange = range;
  std::array batch{barrier, barrier};
  batch[1].image = left;
  note_layouts(cmd, batch.size(), batch.data());
  track_layouts(right, 1, 1, VK_IMAGE_LAYOUT_GENERAL);
  auto owner = std::make_shared<ImageOwnership>();
  watch_ownership(right, owner);
  VkSubmitInfo submission{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submission.commandBufferCount = 1;
  submission.pCommandBuffers = &cmd;
  guest_submitting_layouts(1, &submission);
  CHECK_FALSE(owner->violated.load());
  submitted_layouts(1, &submission);
  CHECK(tracked_layouts(left) == std::vector<VkImageLayout>{VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL});
  CHECK(tracked_layouts(right) == std::vector<VkImageLayout>{VK_IMAGE_LAYOUT_GENERAL});
  forget_command_layouts(cmd);
  untrack_layouts(left);

  VkImageMemoryBarrier2 transition{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  transition.image = right;
  transition.subresourceRange = range;
  transition.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
  transition.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  dependency.imageMemoryBarrierCount = 1;
  dependency.pImageMemoryBarriers = &transition;
  note_layouts(cmd, &dependency);
  CHECK_FALSE(owner->violated.load());
  guest_submitting_layouts(1, &submission);
  CHECK(owner->violated.load());
  CHECK(owner->violation_layout.load() == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  submitted_layouts(1, &submission);
  CHECK(tracked_layouts(right) == std::vector<VkImageLayout>{VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
  forget_command_layouts(cmd);
  untrack_layouts(right);
}
