// SPDX-License-Identifier: GPL-3.0-or-later
// Compiled only into the restricted test loader. The real loader's two
// public functions have private names in this build. Keep the extension
// list consistent for direct imports and xrGetInstanceProcAddr clients.
#undef xrEnumerateInstanceExtensionProperties
#undef xrGetInstanceProcAddr
#include <openxr/openxr.h>
#include <android/log.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" XRAPI_ATTR XrResult XRAPI_CALL ventureUnfilteredExtensions(
    const char*, uint32_t, uint32_t*, XrExtensionProperties*);
extern "C" XRAPI_ATTR XrResult XRAPI_CALL ventureUnfilteredProcAddr(
    XrInstance, const char*, PFN_xrVoidFunction*);

namespace {
bool hidden(const XrExtensionProperties& property) {
  const char* name = property.extensionName;
  if (!std::strcmp(name, "XR_EXT_hand_tracking")) return std::getenv("VENTURE_MOCK_TRACKED_HANDS") == nullptr;
  // The implicit Venture layer implements these on non-Meta hosts.
  if (!std::strcmp(name, "XR_FB_touch_controller_pro") ||
      !std::strcmp(name, "XR_META_touch_controller_plus") ||
      !std::strcmp(name, "XR_EXT_performance_settings") ||
      !std::strcmp(name, "XR_META_performance_metrics") ||
      !std::strcmp(name, "XR_META_recommended_layer_resolution") ||
      !std::strcmp(name, "XR_META_boundary_visibility")) return false;
  if (!std::strcmp(name, "XR_META_headset_id") ||
      !std::strcmp(name, "XR_META_spatial_entity_discovery")) return false;
  if (!std::strcmp(name, "XR_EXT_local_floor") || !std::strcmp(name, "XR_BD_controller_interaction")) return false;
  if (!std::strcmp(name, "XR_FB_swapchain_update_state") || !std::strcmp(name, "XR_FB_foveation") ||
      !std::strcmp(name, "XR_FB_foveation_configuration")) return false;
  if (!std::strcmp(name, "XR_FB_display_refresh_rate") || !std::strcmp(name, "XR_FB_color_space")) return false;
  return std::strncmp(name, "XR_KHR_", 7) != 0;
}
}  // namespace

#define TEST_EXPORT extern "C" __attribute__((visibility("default"))) XRAPI_ATTR XrResult XRAPI_CALL
TEST_EXPORT xrEnumerateInstanceExtensionProperties(const char* layer, uint32_t capacity, uint32_t* count,
                                                   XrExtensionProperties* out) {
  if (!count || (capacity && !out)) return XR_ERROR_VALIDATION_FAILURE;
  uint32_t size = 0;
  auto result = ventureUnfilteredExtensions(layer, 0, &size, nullptr);
  if (XR_FAILED(result)) return result;
  std::vector<XrExtensionProperties> list(size);
  for (auto& property : list) property.type = XR_TYPE_EXTENSION_PROPERTIES;
  result = ventureUnfilteredExtensions(layer, size, &size, list.data());
  if (XR_FAILED(result)) return result;
  if (size > list.size()) return XR_ERROR_RUNTIME_FAILURE;
  list.resize(size);
  list.erase(std::remove_if(list.begin(), list.end(), hidden), list.end());
  __android_log_print(ANDROID_LOG_INFO, "VentureQuestLayer", "Venture portable loader: %u of %u extensions",
                      static_cast<unsigned>(list.size()), size);
  *count = static_cast<uint32_t>(list.size());
  if (!capacity) return XR_SUCCESS;
  if (capacity < *count) return XR_ERROR_SIZE_INSUFFICIENT;
  for (uint32_t i = 0; i < *count; ++i) {
    if (out[i].type != XR_TYPE_EXTENSION_PROPERTIES) return XR_ERROR_VALIDATION_FAILURE;
    list[i].next = out[i].next;
    out[i] = list[i];
  }
  return XR_SUCCESS;
}

TEST_EXPORT xrGetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function) {
  if (!name || !function) return XR_ERROR_VALIDATION_FAILURE;
  auto result = ventureUnfilteredProcAddr(instance, name, function);
  if (XR_SUCCEEDED(result)) {
    if (!std::strcmp(name, "xrEnumerateInstanceExtensionProperties"))
      *function = reinterpret_cast<PFN_xrVoidFunction>(xrEnumerateInstanceExtensionProperties);
    if (!std::strcmp(name, "xrGetInstanceProcAddr"))
      *function = reinterpret_cast<PFN_xrVoidFunction>(xrGetInstanceProcAddr);
  }
  return result;
}
