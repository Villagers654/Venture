#pragma once
// Bounds-checked buffer access (robustBufferAccess) on the device Venture creates for
// ANGLE. Games built for Quest read and write past the end of a buffer; Adreno lets
// them, a desktop GPU takes a page fault and the device is lost (FitXR on NVIDIA: the
// avatars' skinning compute shader, on its first dispatch when a workout starts). ANGLE
// leaves the feature off unless a context asks for robust access, so Venture turns it
// on where the GPU has it, as hle/vulkan does for a game's own Vulkan device.
#include <vulkan/vulkan.h>

namespace venture::gfx {
// The copies of the device's core features that carry the change. The features the
// caller listed (ANGLE's own storage) are read, never written.
struct RobustAccess {
  VkPhysicalDeviceFeatures features{};
  VkPhysicalDeviceFeatures2 features2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  bool asked = false;        // the caller had the feature on itself
  bool on = false;           // on in the device the create info now describes
  bool replaceable = true;   // false: the caller's features could not be replaced (below)
};

// Whether the device turns on a buffer descriptor type that is updated after bind.
// VUID-VkDeviceCreateInfo-robustBufferAccess-10247: robustBufferAccess then also needs
// the GPU's robustBufferAccessUpdateAfterBind.
inline bool buffer_update_after_bind(const VkDeviceCreateInfo& info) {
  bool found = false;
  for (auto* next = static_cast<const VkBaseInStructure*>(info.pNext); next; next = next->pNext) {
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES) {
      const auto& f = *reinterpret_cast<const VkPhysicalDeviceDescriptorIndexingFeatures*>(next);
      found |= f.descriptorBindingUniformBufferUpdateAfterBind || f.descriptorBindingStorageBufferUpdateAfterBind ||
               f.descriptorBindingUniformTexelBufferUpdateAfterBind || f.descriptorBindingStorageTexelBufferUpdateAfterBind;
    } else if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
      const auto& f = *reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(next);
      found |= f.descriptorBindingUniformBufferUpdateAfterBind || f.descriptorBindingStorageBufferUpdateAfterBind ||
               f.descriptorBindingUniformTexelBufferUpdateAfterBind || f.descriptorBindingStorageTexelBufferUpdateAfterBind;
    }
  }
  return found;
}

// Turns robustBufferAccess on in `info` when `enable`, by pointing info at a copy of the
// core features in `storage`; storage must stay alive, at the same address, for as long
// as info or a copy of it is used (device creation and its retries).
//  - pEnabledFeatures (ANGLE's way), or no core features at all: pEnabledFeatures becomes
//    storage.features. The pNext chain is not touched.
//  - VkPhysicalDeviceFeatures2 at the head of the pNext chain: the head becomes
//    storage.features2, with the rest of the chain behind it as before.
//  - VkPhysicalDeviceFeatures2 behind other structures: replacing it would mean writing
//    to, or copying, the structures in front of it. Nothing is changed (replaceable = false).
// With `enable` false nothing is changed either; `asked` and `on` are still reported.
inline void apply_robust_access(VkDeviceCreateInfo& info, bool enable, RobustAccess& storage) {
  storage.asked = storage.on = false;
  storage.replaceable = true;
  const VkPhysicalDeviceFeatures2* chained = nullptr;
  if (!info.pEnabledFeatures)
    for (auto* next = static_cast<const VkBaseInStructure*>(info.pNext); next && !chained; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
        chained = reinterpret_cast<const VkPhysicalDeviceFeatures2*>(next);
  const VkPhysicalDeviceFeatures* listed = info.pEnabledFeatures ? info.pEnabledFeatures
                                                                  : chained ? &chained->features : nullptr;
  storage.asked = storage.on = listed && listed->robustBufferAccess;
  if (!enable) return;
  if (chained) {
    if (info.pNext != chained) {
      storage.replaceable = false;
      return;
    }
    storage.features2 = *chained;  // its pNext keeps the rest of the chain
    storage.features2.features.robustBufferAccess = VK_TRUE;
    info.pNext = &storage.features2;
  } else {
    storage.features = listed ? *listed : VkPhysicalDeviceFeatures{};
    storage.features.robustBufferAccess = VK_TRUE;
    info.pEnabledFeatures = &storage.features;
  }
  storage.on = true;
}
}  // namespace venture::gfx
