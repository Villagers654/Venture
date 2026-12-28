#pragma once
#include <span>
#include "vulkan.h"

namespace venture::vulkan {
// The guest externally synchronizes the whole command pool during reset.
// Drop each subsystem's records in batches, without nesting their locks.
void release_texture_commands(VkDevice device, std::span<const VkCommandBuffer> commands);
void release_render_commands(std::span<const VkCommandBuffer> commands);
void forget_command_layouts(std::span<const VkCommandBuffer> commands);
}  // namespace venture::vulkan
