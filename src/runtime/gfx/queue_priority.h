#pragma once
// Global queue priority for Venture's host devices (VK_KHR/EXT_global_priority).
// VENTURE_VK_QUEUE_PRIORITY: high, medium, low, or default (the driver's own,
// which is medium). The compositor diagnostic build defaults to high: on the
// Steam Frame (Turnip, msm) medium shares the kernel's ring 2 with the desktop's
// clients (kwin, Xwayland, browsers), where GPU hangs were reported; high runs
// on SteamVR's compositor's ring. A queue the game already gave a priority
// keeps it. A driver that refuses the priority gets the device without it.
#include <vulkan/vulkan.h>

#include <cstring>
#include <span>
#include <string_view>
#include <vector>

#include "common/environment.h"

namespace venture::gfx {
struct QueuePriority {
  std::vector<VkDeviceQueueCreateInfo> queues;
  std::vector<VkDeviceQueueGlobalPriorityCreateInfoKHR> priorities;
  const VkDeviceQueueCreateInfo* original_queues = nullptr;
  const char* extension = nullptr;  // added to the device's extensions, or null
  VkQueueGlobalPriorityKHR level = VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR;
  bool applied = false;
};

inline const char* queue_priority_name(VkQueueGlobalPriorityKHR level) {
  switch (level) {
    case VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR: return "low";
    case VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR: return "medium";
    case VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR: return "high";
    case VK_QUEUE_GLOBAL_PRIORITY_REALTIME_KHR: return "realtime";
    default: return "?";
  }
}

// Chains the priority into info's queues (storage keeps them alive) and names
// the extension to enable; false when nothing is asked or the driver has no
// global priority extension.
inline bool apply_queue_priority(VkDeviceCreateInfo& info, std::span<const VkExtensionProperties> extensions,
                                 QueuePriority& storage) {
  const auto* setting = venture::environment::getenv("VENTURE_VK_QUEUE_PRIORITY");
#ifdef VENTURE_XR_TRACE_BUILD
  std::string_view wanted = setting && *setting ? setting : "high";
#else
  std::string_view wanted = setting && *setting ? setting : "default";
#endif
  if (wanted == "high") storage.level = VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR;
  else if (wanted == "medium") storage.level = VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR;
  else if (wanted == "low") storage.level = VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR;
  else return false;
  auto offered = [&](const char* name) {
    for (const auto& e : extensions)
      if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
  };
  storage.extension = offered(VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME)  ? VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME
                      : offered(VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME) ? VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME
                                                                       : nullptr;
  if (!storage.extension || !info.queueCreateInfoCount) return false;
  storage.original_queues = info.pQueueCreateInfos;
  storage.queues.assign(info.pQueueCreateInfos, info.pQueueCreateInfos + info.queueCreateInfoCount);
  storage.priorities.assign(storage.queues.size(),
                            VkDeviceQueueGlobalPriorityCreateInfoKHR{
                                VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR, nullptr, storage.level});
  for (std::size_t i = 0; i < storage.queues.size(); ++i) {
    bool chained = false;
    for (auto* n = static_cast<const VkBaseInStructure*>(storage.queues[i].pNext); n; n = n->pNext)
      chained |= n->sType == VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR;
    if (chained) continue;
    storage.priorities[i].pNext = storage.queues[i].pNext;
    storage.queues[i].pNext = &storage.priorities[i];
  }
  info.pQueueCreateInfos = storage.queues.data();
  storage.applied = true;
  return true;
}

// Undoes apply_queue_priority on info, for a retry without it.
inline void drop_queue_priority(VkDeviceCreateInfo& info, std::vector<const char*>& names, QueuePriority& storage) {
  if (!storage.applied) return;
  info.pQueueCreateInfos = storage.original_queues;
  std::erase_if(names, [&](const char* n) { return std::strcmp(n, storage.extension) == 0; });
  info.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
  info.ppEnabledExtensionNames = names.data();
  storage.applied = false;
}
}  // namespace venture::gfx
