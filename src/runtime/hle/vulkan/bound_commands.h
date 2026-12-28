#pragma once
#include <cstddef>
#include <span>

#include "vulkan.h"

namespace venture::vulkan {
// Allocation, free and pool destruction are dispatch overrides. They never
// enter the descriptor layer. Retire its lazy records before the driver can
// recycle a handle and use the dispatcher's per-pool list for pool destruction.
void release_bound_commands(std::span<const VkCommandBuffer> buffers);
std::size_t bound_command_count();
}  // namespace venture::vulkan
