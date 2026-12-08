// The process-wide host GPU device shared by every graphics path.
//
// Venture uses Vulkan as its only host graphics API (Windows and Linux, any
// vendor). One VkInstance/VkPhysicalDevice/VkDevice and one graphics queue are
// shared by:
//   * guest GLES/EGL, implemented by ANGLE's Vulkan backend running on this
//     device (ANGLE is patched so its instance/device creation goes through
//     Venture callbacks),
//   * guest Vulkan (forwarded to this device's instance/physical device; the
//     guest's own VkDevice is created on the same physical device),
//   * the host OpenXR session (XR_KHR_vulkan_enable2), which is why the device
//     is created through xrCreateVulkanInstanceKHR / xrCreateVulkanDeviceKHR
//     using the physical device chosen by xrGetVulkanGraphicsDevice2KHR.
// When no XR runtime is available (flat/debug mode) the device is created
// directly with the Vulkan loader.
#pragma once

#include <cstdint>
#include <mutex>

// Vulkan handles are declared opaquely here so this header does not force
// vulkan.h on every includer.
typedef struct VkInstance_T* VkInstance;
typedef struct VkPhysicalDevice_T* VkPhysicalDevice;
typedef struct VkDevice_T* VkDevice;
typedef struct VkQueue_T* VkQueue;
// The calling convention vulkan.h gives these (aapcs-vfp on 32-bit Android ARM).
#if __has_include(<vulkan/vk_platform.h>)
#include <vulkan/vk_platform.h>
#endif
#ifndef VKAPI_PTR
#define VKAPI_PTR
#endif
typedef void (VKAPI_PTR *PFN_vkVoidFunction)(void);
typedef PFN_vkVoidFunction (VKAPI_PTR *PFN_vkGetInstanceProcAddr)(VkInstance, const char*);

namespace venture::gfx {

struct GpuDevice {
  VkInstance instance = nullptr;
  VkPhysicalDevice physical_device = nullptr;
  VkDevice device = nullptr;
  VkQueue queue = nullptr;
  std::uint32_t queue_family = 0;
  std::uint32_t queue_index = 0;
  std::uint32_t api_version = 0;
  PFN_vkGetInstanceProcAddr get_instance_proc_addr = nullptr;  // host loader entry

  // External synchronization for this queue shared with ANGLE and XR. Guest
  // Vulkan holds it only when submitting to this exact queue. Other queues use
  // queue_sync.h's per-queue mutex; never serialize independent native submits
  // with this mutex, since one may wait for another queue to progress.
  std::recursive_mutex queue_lock;
};

// Creates the device on first use (after host_xr() is initialized when XR is
// available). Thread-safe; returns the same object afterwards.
GpuDevice& gpu_device();
bool shutdown_for_os_quit();
// The device was created through the host XR runtime (XR_KHR_vulkan_enable2),
// so a host session may use it; false for a device made without a runtime.
bool gpu_device_through_xr();
// After a device loss on the shared device (ANGLE's GL_CONTEXT_LOST): logs the
// GPU and driver, GPU memory in use, Venture's foveation on it, and the
// driver's fault records (VK_EXT_device_fault) where it keeps them. Once.
void log_device_loss();
// Whether optimal-tiling images of `format` (a VkFormat; this header keeps
// vulkan.h out) blit both ways with linear filtering on this device: what a
// scaled presentation copy needs. False before the device exists.
bool supports_filtered_blit(std::int64_t format);

}  // namespace venture::gfx
