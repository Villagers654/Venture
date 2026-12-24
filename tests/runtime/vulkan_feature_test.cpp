#include <doctest/doctest.h>
#include "common/environment.h"
#include "core/process.h"
#include "gfx/gpu_device.h"
#include "gfx/queue_sync.h"
#include "hle/vulkan/vulkan.h"
#include "vulkan_test_support.h"
#include <cstdint>
#include <cstring>
#include <atomic>
#include <chrono>
#include <thread>

namespace {
VkPhysicalDeviceProperties host_properties{};
std::atomic<unsigned> driver_queries{0};
VkResult VKAPI_CALL reject_framebuffer(VkDevice, const VkFramebufferCreateInfo*, const VkAllocationCallbacks*,
                                     VkFramebuffer*) {
  return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}
void VKAPI_CALL properties(VkPhysicalDevice, VkPhysicalDeviceProperties* value) { *value = host_properties; }
void VKAPI_CALL properties2(VkPhysicalDevice, VkPhysicalDeviceProperties2* value) {
  value->properties = host_properties;
  for (auto* next = static_cast<VkBaseOutStructure*>(value->pNext); next; next = next->pNext)
    if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES) {
      ++driver_queries;
      reinterpret_cast<VkPhysicalDeviceDriverProperties*>(next)->driverID = VK_DRIVER_ID_GOOGLE_SWIFTSHADER;
    }
}
struct FormatProbe {
  unsigned legacy = 0, extended = 0, features = 0;
  unsigned hdr_queries = 0;
  unsigned images = 0;
  VkResult image_result = VK_SUCCESS;
  VkFormat image_format{};
  VkImageCreateFlags image_flags{};
  bool missing_r32 = false, missing_eac = false, missing_core = false;
};
thread_local FormatProbe formats_seen;
struct ForceDecode {
  ForceDecode() { venture::vulkan::force_texture_emulation(true); }
  ~ForceDecode() { venture::vulkan::force_texture_emulation(false); }
};
void VKAPI_CALL features(VkPhysicalDevice, VkPhysicalDeviceFeatures* out) {
  ++formats_seen.features;
  *out = {};
  out->robustBufferAccess = VK_TRUE;
}
void VKAPI_CALL formats(VkPhysicalDevice, VkFormat f, VkFormatProperties* value) {
  ++formats_seen.legacy;
  if (f == VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK) ++formats_seen.hdr_queries;
  *value = {};
  if ((formats_seen.missing_r32 && f == VK_FORMAT_R32_SFLOAT) ||
      (formats_seen.missing_eac && f == VK_FORMAT_EAC_R11_SNORM_BLOCK)) return;
  value->optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
}
void VKAPI_CALL formats2(VkPhysicalDevice, VkFormat, VkFormatProperties2* value) {
  ++formats_seen.extended;
  value->formatProperties = {};
  value->formatProperties.optimalTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
  for (auto* next = static_cast<VkBaseOutStructure*>(value->pNext); next; next = next->pNext)
    if (next->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3)
      reinterpret_cast<VkFormatProperties3*>(next)->optimalTilingFeatures =
          VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT;
}
void VKAPI_CALL formats2_khr(VkPhysicalDevice p, VkFormat f, VkFormatProperties2* value) {
  formats2(p, f, value);
}
void VKAPI_CALL destroy_instance(VkInstance, const VkAllocationCallbacks*) {}
// SwiftShader's color sample counts; a created image records its sample count.
int created_images = 0;
std::atomic<VkResult> quit_idle_result{VK_SUCCESS};
std::atomic<unsigned> quit_idle_calls{0}, quit_destroy_calls{0};
// A driver may return a freshly released template handle to another creation
// before its previous destroy callback unwinds.
struct TemplateProbe {
  static inline const VkDescriptorUpdateTemplateCreateInfo* recreate{};
  static inline VkDescriptorUpdateTemplate replacement{};
  static inline VkImageView updated{};
  static VkResult VKAPI_CALL view(VkDevice, const VkImageViewCreateInfo* info,
                                 const VkAllocationCallbacks*, VkImageView* out) {
    const std::uintptr_t id = info->viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY ? 0x9600 : 0x9500;
    *out = reinterpret_cast<VkImageView>(id);
    return VK_SUCCESS;
  }
  static void VKAPI_CALL destroy_view(VkDevice, VkImageView, const VkAllocationCallbacks*) {}
  static VkResult VKAPI_CALL create(VkDevice, const VkDescriptorUpdateTemplateCreateInfo*,
                                   const VkAllocationCallbacks*, VkDescriptorUpdateTemplate* out) {
    *out = reinterpret_cast<VkDescriptorUpdateTemplate>(std::uintptr_t{0x9100});
    return VK_SUCCESS;
  }
  static void VKAPI_CALL destroy(VkDevice device, VkDescriptorUpdateTemplate, const VkAllocationCallbacks*) {
    if (!recreate) return;
    const auto* info = recreate;
    recreate = nullptr;
    const auto create_template = reinterpret_cast<PFN_vkCreateDescriptorUpdateTemplate>(
        venture::vulkan::texture_proc("vkCreateDescriptorUpdateTemplate"));
    create_template(device, info, nullptr, &replacement);
  }
  static void VKAPI_CALL update(VkDevice, VkDescriptorSet, VkDescriptorUpdateTemplate t, const void* data) {
    VkDescriptorImageInfo image{};
    std::memcpy(&image, data, sizeof(image));
    if (t == replacement) updated = image.imageView;
  }
};
VkResult VKAPI_CALL quit_idle(VkDevice) {
  ++quit_idle_calls;
  return quit_idle_result.load();
}
void VKAPI_CALL quit_destroy(VkDevice, const VkAllocationCallbacks*) { ++quit_destroy_calls; }
VkResult VKAPI_CALL image_formats(VkPhysicalDevice, VkFormat format, VkImageType, VkImageTiling, VkImageUsageFlags,
                                  VkImageCreateFlags flags, VkImageFormatProperties* value) {
  ++formats_seen.images;
  formats_seen.image_format = format;
  formats_seen.image_flags = flags;
  if (formats_seen.image_result != VK_SUCCESS) return formats_seen.image_result;
  *value = {};
  value->maxExtent = {4096, 4096, 1};
  value->maxMipLevels = 13;
  value->maxArrayLayers = 2048;
  value->sampleCounts = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;
  value->maxResourceSize = VkDeviceSize{1} << 31;
  return VK_SUCCESS;
}
VkResult VKAPI_CALL create_image(VkDevice, const VkImageCreateInfo*, const VkAllocationCallbacks*, VkImage* out) {
  ++created_images;
  *out = reinterpret_cast<VkImage>(std::uintptr_t{0x2000});
  return VK_SUCCESS;
}
thread_local std::uint32_t api_version = VK_API_VERSION_1_3;
bool submitted_khr = false;
VkQueue test_queue() { return reinterpret_cast<VkQueue>(std::uintptr_t{0x7b00}); }
void VKAPI_CALL get_queue(VkDevice, std::uint32_t, std::uint32_t, VkQueue* out) { *out = test_queue(); }
VkResult VKAPI_CALL submit_core(VkQueue, std::uint32_t, const VkSubmitInfo2*, VkFence) {
  submitted_khr = false;
  return VK_SUCCESS;
}
VkResult VKAPI_CALL submit_khr(VkQueue, std::uint32_t, const VkSubmitInfo2*, VkFence) {
  submitted_khr = true;
  return VK_SUCCESS;
}
PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice, const char* name) {
  if (std::strcmp(name, "vkGetDeviceQueue") == 0) return reinterpret_cast<PFN_vkVoidFunction>(get_queue);
  if (std::strcmp(name, "vkQueueSubmit2") == 0) return reinterpret_cast<PFN_vkVoidFunction>(submit_core);
  if (std::strcmp(name, "vkQueueSubmit2KHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(submit_khr);
  if (std::strcmp(name, "vkDeviceWaitIdle") == 0) return reinterpret_cast<PFN_vkVoidFunction>(quit_idle);
  if (std::strcmp(name, "vkCreateFramebuffer") == 0) return reinterpret_cast<PFN_vkVoidFunction>(reject_framebuffer);
  if (std::strcmp(name, "vkDestroyDevice") == 0) return reinterpret_cast<PFN_vkVoidFunction>(quit_destroy);
  if (std::strcmp(name, "vkCreateImage") == 0) return reinterpret_cast<PFN_vkVoidFunction>(create_image);
  if (std::strcmp(name, "vkCreateImageView") == 0) return reinterpret_cast<PFN_vkVoidFunction>(TemplateProbe::view);
  if (std::strcmp(name, "vkDestroyImageView") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(TemplateProbe::destroy_view);
  if (std::strcmp(name, "vkCreateDescriptorUpdateTemplate") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(TemplateProbe::create);
  if (std::strcmp(name, "vkDestroyDescriptorUpdateTemplate") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(TemplateProbe::destroy);
  if (std::strcmp(name, "vkUpdateDescriptorSetWithTemplate") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(TemplateProbe::update);
  return nullptr;
}

TEST_CASE("Vulkan uses the enabled synchronization2 alias below core 1.3 even if both pointers exist") {
  using namespace venture;
  auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x7900});
  // Device teardown reads the loader dispatch key from the first pointer.
  void* dispatch = physical;
  auto device = reinterpret_cast<VkDevice>(&dispatch);
  const char* extension = VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME;
  float priority = 1.0f;
  VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  queue.queueCount = 1;
  queue.pQueuePriorities = &priority;
  VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  info.queueCreateInfoCount = 1;
  info.pQueueCreateInfos = &queue;
  info.enabledExtensionCount = 1;
  info.ppEnabledExtensionNames = &extension;
  for (auto version : {VK_API_VERSION_1_2, VK_API_VERSION_1_3}) {
    api_version = version;
    vulkan::adopt_device(physical, device, info);
    api_version = VK_API_VERSION_1_3;
    submitted_khr = version >= VK_API_VERSION_1_3;
    CHECK(test::vk_call("vkQueueSubmit2KHR", test_queue(), 0u, nullptr, VK_NULL_HANDLE) == VK_SUCCESS);
    CHECK(submitted_khr == (version < VK_API_VERSION_1_3));
    test::vk_call("vkDestroyDevice", device, nullptr);
  }
}

TEST_CASE("OS quit idles a guest-owned Vulkan device without destroying its live children") {
  using namespace venture;
  auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x7100});
  auto device = reinterpret_cast<VkDevice>(std::uintptr_t{0x7200});
  auto queue = reinterpret_cast<VkQueue>(std::uintptr_t{0x7300});
  VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  vulkan::adopt_device(physical, device, info);
  gfx::register_queue(device, queue);
  VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  image_info.imageType = VK_IMAGE_TYPE_2D;
  image_info.format = VK_FORMAT_R8G8B8A8_SRGB;
  image_info.extent = {4, 4, 1};
  image_info.mipLevels = image_info.arrayLayers = 1;
  image_info.samples = VK_SAMPLE_COUNT_1_BIT;
  image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  VkImage image{};
  REQUIRE(test::vk_call("vkCreateImage", device, &image_info, nullptr, &image) == VK_SUCCESS);
  REQUIRE(image);
  quit_idle_calls = quit_destroy_calls = 0;
  SUBCASE("success with a live image") {
    quit_idle_result = VK_SUCCESS;
    CHECK(vulkan::wait_devices_for_os_quit(std::chrono::seconds(20)));
    CHECK(quit_idle_calls > 0);
  }
  SUBCASE("device loss remains a recorded terminal device state") {
    quit_idle_result = VK_ERROR_DEVICE_LOST;
    CHECK(vulkan::wait_devices_for_os_quit(std::chrono::seconds(20)));
    CHECK(quit_idle_calls > 0);
  }
  SUBCASE("queue-lock acquisition is included in the bound") {
    quit_idle_result = VK_SUCCESS;
    auto mutex = gfx::queue_mutex(queue);
    std::unique_lock held(*mutex);
    CHECK_FALSE(vulkan::wait_devices_for_os_quit(std::chrono::milliseconds(30)));
    const auto calls = quit_idle_calls.load();
    held.unlock();
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (quit_idle_calls.load() == calls && std::chrono::steady_clock::now() < end)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(quit_idle_calls.load() > calls);
    // Join the queue's critical section before this fixture returns. The
    // production timeout path instead ends its worker with a nonzero status.
    std::lock_guard finished(*mutex);
  }
  CHECK(quit_destroy_calls == 0);
}
struct ExtensionProbe {
  bool active = false, native = false;
  VkResult result = VK_SUCCESS;
  unsigned counts = 0;
  const char* name = VK_EXT_FRAGMENT_DENSITY_MAP_EXTENSION_NAME;
};
thread_local ExtensionProbe extensions;
VkResult VKAPI_CALL device_extensions(VkPhysicalDevice, const char*, std::uint32_t* count, VkExtensionProperties* out) {
  if (!out) ++extensions.counts;
  if (extensions.result != VK_SUCCESS) return extensions.result;
  *count = extensions.native ? 1 : 0;
  if (extensions.native && out) std::strcpy(out->extensionName, extensions.name);
  return VK_SUCCESS;
}
PFN_vkVoidFunction VKAPI_CALL proc(VkInstance, const char* name) {
  if (extensions.active && std::strcmp(name, "vkEnumerateDeviceExtensionProperties") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(device_extensions);
  if (std::strcmp(name, "vkGetDeviceProcAddr") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(device_proc);
  if (std::strcmp(name, "vkGetPhysicalDeviceImageFormatProperties") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(image_formats);
  if (std::strcmp(name, "vkGetPhysicalDeviceProperties") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(properties);
  if (std::strcmp(name, "vkGetPhysicalDeviceProperties2") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(properties2);
  if (std::strcmp(name, "vkGetPhysicalDeviceFeatures") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(features);
  if (std::strcmp(name, "vkGetPhysicalDeviceFormatProperties") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(formats);
  if (std::strcmp(name, "vkGetPhysicalDeviceFormatProperties2") == 0)
    return formats_seen.missing_core ? nullptr : reinterpret_cast<PFN_vkVoidFunction>(formats2);
  if (std::strcmp(name, "vkGetPhysicalDeviceFormatProperties2KHR") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(formats2_khr);
  if (std::strcmp(name, "vkDestroyInstance") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(destroy_instance);
  return nullptr;
}
}

TEST_CASE("Vulkan checks the resolve driver once per device lifetime when two attachments can differ") {
  using namespace venture;
  auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x7500});
  void* dispatch = physical;
  auto device = reinterpret_cast<VkDevice>(&dispatch);
  VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  const auto create = reinterpret_cast<PFN_vkCreateFramebuffer>(vulkan::render_area_proc("vkCreateFramebuffer"));
  const VkImageView views[]{reinterpret_cast<VkImageView>(std::uintptr_t{0x7600}),
                            reinterpret_cast<VkImageView>(std::uintptr_t{0x7700})};
  VkFramebufferCreateInfo ci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
  ci.renderPass = reinterpret_cast<VkRenderPass>(std::uintptr_t{0x7800});
  ci.width = ci.height = ci.layers = 1;
  ci.pAttachments = views;
  for (int lifetime = 0; lifetime < 2; ++lifetime) {
    vulkan::adopt_device(physical, device, info);
    const auto start = driver_queries.load();
    VkFramebuffer unused{};
    ci.attachmentCount = 1;
    CHECK(create(device, &ci, nullptr, &unused) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    CHECK(driver_queries.load() == start);
    ci.attachmentCount = 2;
    for (int i = 0; i < 2; ++i)
      CHECK(create(device, &ci, nullptr, &unused) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    CHECK(driver_queries.load() == start + 1);
    test::vk_call("vkDestroyDevice", device, nullptr);
  }
}

// This executable replaces only the static-library host device accessor, so
// the device type and API version are deterministic on any machine.
namespace venture::gfx {
GpuDevice& gpu_device() {
  static GpuDevice gpu;
  gpu.get_instance_proc_addr = proc;
  gpu.api_version = api_version;
  return gpu;
}
}

TEST_CASE("Vulkan physical command lookups follow instance aliases, reassignment and teardown") {
  using namespace venture;
  auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x7200});
  auto modern = reinterpret_cast<VkInstance>(std::uintptr_t{0x7300});
  auto legacy = reinterpret_cast<VkInstance>(std::uintptr_t{0x7400});
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  info.pApplicationInfo = &app;
  app.apiVersion = VK_API_VERSION_1_3;
  vulkan::adopt_instance(modern, info);
  app.apiVersion = VK_API_VERSION_1_0;
  vulkan::adopt_instance(legacy, info);
  vulkan::adopt_physical_device(modern, physical);
  char name[64] = "vkGetPhysicalDeviceFormatProperties2";
  auto lookup = [&] { return vulkan::raw_physical_proc(physical, name); };
  const auto core = reinterpret_cast<PFN_vkVoidFunction>(formats2);
  const auto khr = reinterpret_cast<PFN_vkVoidFunction>(formats2_khr);
  formats_seen.missing_core = true;
  CHECK_FALSE(lookup());
  formats_seen.missing_core = false;
  CHECK(lookup() == core);
  std::strcpy(name, "vkGetPhysicalDeviceFormatProperties");
  CHECK(lookup() == reinterpret_cast<PFN_vkVoidFunction>(formats));
  std::strcpy(name, "vkGetPhysicalDeviceFormatProperties2");
  CHECK(lookup() == core);
  std::thread([&] { vulkan::adopt_physical_device(legacy, physical); }).join();
  CHECK_FALSE(lookup());  // 1.0 without the extension
  test::vk_call("vkDestroyInstance", legacy, nullptr);
  const char* extension = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
  info.enabledExtensionCount = 1;
  info.ppEnabledExtensionNames = &extension;
  vulkan::adopt_instance(legacy, info);  // same handle, different enabled extensions
  vulkan::adopt_physical_device(legacy, physical);
  CHECK(lookup() == khr);
  test::vk_call("vkDestroyInstance", legacy, nullptr);
  CHECK(lookup() == core);  // the simulated shared GPU uses 1.3
  test::vk_call("vkDestroyInstance", modern, nullptr);
}

TEST_CASE("Vulkan clears the base image properties when refusing a decoded image shape") {
  using namespace venture;
  auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x8300});
  auto legacy = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
      vulkan::texture_proc("vkGetPhysicalDeviceImageFormatProperties"));
  auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
      vulkan::texture_proc("vkGetPhysicalDeviceImageFormatProperties2"));
  REQUIRE(legacy);
  REQUIRE(query);
  ForceDecode force;
  VkImageFormatProperties stale{{128, 128, 1}, 8, 256, VK_SAMPLE_COUNT_1_BIT, 65536};
  auto cleared = [](const VkImageFormatProperties& p) {
    return !p.maxExtent.width && !p.maxExtent.height && !p.maxExtent.depth && !p.maxMipLevels &&
           !p.maxArrayLayers && !p.sampleCounts && !p.maxResourceSize;
  };
  auto out = stale;
  CHECK(legacy(physical, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_IMAGE_TYPE_1D, VK_IMAGE_TILING_OPTIMAL,
               VK_IMAGE_USAGE_SAMPLED_BIT, 0, &out) == VK_ERROR_FORMAT_NOT_SUPPORTED);
  CHECK(cleared(out));
  VkPhysicalDeviceImageFormatInfo2 in{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, nullptr,
      VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_SAMPLED_BIT};
  VkImageFormatProperties2 extended{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, nullptr, stale};
  CHECK(query(physical, &in, &extended) == VK_ERROR_FORMAT_NOT_SUPPORTED);
  CHECK(cleared(extended.imageFormatProperties));
  VkSamplerYcbcrConversionImageFormatProperties chain{
      VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_IMAGE_FORMAT_PROPERTIES, nullptr, 123};
  in.tiling = VK_IMAGE_TILING_OPTIMAL;
  extended = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &chain, stale};
  CHECK(query(physical, &in, &extended) == VK_ERROR_FORMAT_NOT_SUPPORTED);
  CHECK(cleared(extended.imageFormatProperties));
  CHECK(extended.sType == VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2);
  CHECK(extended.pNext == &chain);
  CHECK(chain.combinedImageSamplerDescriptorCount == 123);
}

TEST_CASE("Vulkan decoded image limits see fresh driver results and the current physical device") {
  using namespace venture;
  const auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x8400});
  const auto instance = reinterpret_cast<VkInstance>(std::uintptr_t{0x8500});
  const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
      vulkan::texture_proc("vkGetPhysicalDeviceImageFormatProperties"));
  REQUIRE(query);
  ForceDecode force;
  const auto saved = host_properties.limits.maxStorageBufferRange;
  for (auto limit : {1u << 27, 1u << 28}) {
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    vulkan::adopt_instance(instance, info);
    vulkan::adopt_physical_device(instance, physical);
    host_properties.limits.maxStorageBufferRange = limit;
    formats_seen = {};
    for (auto status : {VK_SUCCESS, VK_ERROR_FORMAT_NOT_SUPPORTED, VK_ERROR_OUT_OF_HOST_MEMORY, VK_SUCCESS}) {
      formats_seen.image_result = status;
      VkImageFormatProperties out{};
      out.maxResourceSize = 123;
      CHECK(query(physical, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                  VK_IMAGE_USAGE_SAMPLED_BIT, 0, &out) == status);
      CHECK(formats_seen.image_format == VK_FORMAT_R8G8B8A8_UNORM);
      if (status == VK_SUCCESS) CHECK(out.maxResourceSize == limit);
      if (status == VK_ERROR_FORMAT_NOT_SUPPORTED) CHECK(out.maxResourceSize == 0);
    }
    CHECK(formats_seen.images == 4);
    test::vk_call("vkDestroyInstance", instance, nullptr);
  }
  host_properties.limits.maxStorageBufferRange = saved;
}

TEST_CASE("Vulkan decoded image queries choose storage for the permitted views") {
  using namespace venture;
  const auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x8600});
  const auto instance = reinterpret_cast<VkInstance>(std::uintptr_t{0x8700});
  const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties2>(
      vulkan::texture_proc("vkGetPhysicalDeviceImageFormatProperties2"));
  REQUIRE(query);
  ForceDecode force;
  VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  vulkan::adopt_instance(instance, info);
  vulkan::adopt_physical_device(instance, physical);
  formats_seen = {};
  VkPhysicalDeviceImageFormatInfo2 in{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, nullptr,
      VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT};
  VkImageFormatProperties2 out{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
  CHECK(query(physical, &in, &out) == VK_SUCCESS);
  CHECK(formats_seen.image_format == VK_FORMAT_R8G8B8A8_SRGB);
  CHECK(formats_seen.image_flags == 0);
  in.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  CHECK(query(physical, &in, &out) == VK_SUCCESS);
  CHECK(formats_seen.image_format == VK_FORMAT_R8G8B8A8_UNORM);
  CHECK(formats_seen.image_flags == VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
  VkImageFormatListCreateInfo list{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, nullptr, 1, &in.format};
  in.pNext = &list;
  CHECK(query(physical, &in, &out) == VK_SUCCESS);
  CHECK(formats_seen.image_format == VK_FORMAT_R8G8B8A8_SRGB);
  CHECK(formats_seen.image_flags == 0);
  CHECK(formats_seen.images == 3);
  test::vk_call("vkDestroyInstance", instance, nullptr);
}

TEST_CASE("Vulkan cached native features honor fresh output chains, emulation overrides and reused handles") {
  using namespace venture;
  auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x7500});
  auto instance = reinterpret_cast<VkInstance>(std::uintptr_t{0x7600});
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  info.pApplicationInfo = &app;
  auto adopt = [&] {
    vulkan::adopt_instance(instance, info);
    vulkan::adopt_physical_device(instance, physical);
  };
  auto legacy = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
      vulkan::texture_proc("vkGetPhysicalDeviceFormatProperties"));
  auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties2>(
      vulkan::texture_proc("vkGetPhysicalDeviceFormatProperties2"));
  REQUIRE(legacy);
  REQUIRE(query);
  const auto saved_version = host_properties.apiVersion;
  host_properties.apiVersion = app.apiVersion;
  formats_seen = {};
  adopt();
  auto get = [&] {
    VkFormatProperties3 wide{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
    VkFormatProperties2 out{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &wide};
    query(physical, VK_FORMAT_EAC_R11_UNORM_BLOCK, &out);
    CHECK(out.pNext == &wide);
    return wide.optimalTilingFeatures;
  };
  const auto native = get();
  CHECK((native & VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT) != 0);
  {
    ForceDecode force;
    CHECK(get() == VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT);
  }
  CHECK(get() == native);
  auto feature_query = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(
      vulkan::texture_proc("vkGetPhysicalDeviceFeatures"));
  REQUIRE(feature_query);
  for (int i = 0; i < 2; ++i) {
    VkPhysicalDeviceFeatures seen{};
    feature_query(physical, &seen);
    CHECK(seen.robustBufferAccess);
    CHECK(seen.textureCompressionETC2);
  }
  if (vulkan::physical_query_version(physical)) {
    CHECK(formats_seen.extended == 1);
    CHECK(formats_seen.features == 1);
  }
  VkDrmFormatModifierPropertiesListEXT list{VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT};
  VkFormatProperties3 wide{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3, &list};
  VkFormatProperties2 out{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &wide};
  const auto previous = formats_seen.extended;
  query(physical, VK_FORMAT_EAC_R11_UNORM_BLOCK, &out);
  query(physical, VK_FORMAT_EAC_R11_UNORM_BLOCK, &out);
  CHECK(formats_seen.extended == previous + 2);

  VkFormatProperties props{};
  legacy(physical, VK_FORMAT_R32_SFLOAT, &props);
  CHECK(props.optimalTilingFeatures == VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
  test::vk_call("vkDestroyInstance", instance, nullptr);
  formats_seen.missing_r32 = true;
  adopt();
  legacy(physical, VK_FORMAT_R32_SFLOAT, &props);
  CHECK(props.optimalTilingFeatures == 0);
  test::vk_call("vkDestroyInstance", instance, nullptr);
  formats_seen = {};
  host_properties.apiVersion = saved_version;
}

TEST_CASE("Vulkan format queries reuse host properties and preserve native 64-bit features") {
  auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x1000});
  const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties2>(
      venture::vulkan::texture_proc("vkGetPhysicalDeviceFormatProperties2"));
  REQUIRE(query);
  VkFormatProperties3 wide{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
  VkFormatProperties2 properties{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &wide};
  formats_seen = {};
  query(physical, VK_FORMAT_R8G8B8A8_UNORM, &properties);
  CHECK(formats_seen.extended == 1);
  CHECK(formats_seen.legacy == 0);
  CHECK((wide.optimalTilingFeatures & VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT) != 0);

  ForceDecode force;
  query(physical, VK_FORMAT_ASTC_8x8_UNORM_BLOCK, &properties);
  CHECK(formats_seen.extended == 2);
  CHECK(formats_seen.legacy == 1);  // one query for the backing format
  CHECK(wide.optimalTilingFeatures == VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT);
  CHECK(properties.formatProperties.optimalTilingFeatures == VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT);
}

TEST_CASE("ASTC HDR format queries require the host extension or core Vulkan 1.3") {
  using namespace venture;
  auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x7500});
  auto instance = reinterpret_cast<VkInstance>(std::uintptr_t{0x7600});
  const auto saved = host_properties.apiVersion;
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  info.pApplicationInfo = &app;
  auto check = [&](unsigned api, unsigned device, bool extension, bool native) {
    app.apiVersion = api;
    host_properties.apiVersion = device;
    formats_seen = {};
    extensions = {true, extension, VK_SUCCESS, 0, VK_EXT_TEXTURE_COMPRESSION_ASTC_HDR_EXTENSION_NAME};
    vulkan::adopt_instance(instance, info);
    vulkan::adopt_physical_device(instance, physical);
    const auto format = VK_FORMAT_ASTC_6x6_SFLOAT_BLOCK;
    VkFormatProperties legacy{};
    VkFormatProperties2 newer{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
    if (extension) {
      // A failed enumeration must neither submit an invalid query nor
      // permanently hide native support for this physical device.
      extensions.result = VK_ERROR_OUT_OF_HOST_MEMORY;
      test::vk_call("vkGetPhysicalDeviceFormatProperties", physical, format, &legacy);
      CHECK((legacy.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0);
      CHECK(formats_seen.hdr_queries == 0);
      extensions.result = VK_SUCCESS;
    }
    test::vk_call("vkGetPhysicalDeviceFormatProperties", physical, format, &legacy);
    test::vk_call("vkGetPhysicalDeviceFormatProperties2", physical, format, &newer);
    CHECK((legacy.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0);
    CHECK(newer.formatProperties.optimalTilingFeatures == legacy.optimalTilingFeatures);
    CHECK(formats_seen.hdr_queries == (native ? 1 : 0));
    CHECK(formats_seen.extended == (native ? 1 : 0));
    if (api >= VK_API_VERSION_1_3 && device >= VK_API_VERSION_1_3)
      CHECK(extensions.counts == 0);
    else
      CHECK(extensions.counts == (vulkan::physical_query_version(physical) ? 1u : 2u) + extension);
    test::vk_call("vkDestroyInstance", instance, nullptr);
  };
  check(VK_API_VERSION_1_2, VK_API_VERSION_1_3, false, false);
  check(VK_API_VERSION_1_2, VK_API_VERSION_1_2, true, true);
  check(VK_API_VERSION_1_3, VK_API_VERSION_1_3, false, true);
  check(VK_API_VERSION_1_3, VK_API_VERSION_1_2, false, false);
  extensions = {};
  formats_seen = {};
  host_properties.apiVersion = saved;
}

TEST_CASE("Vulkan compressed features require a sampleable backing or native support for every format") {
  auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x1000});
  VkPhysicalDeviceFeatures features{};
  formats_seen = {};
  venture::vulkan::guest_texture_features(physical, features);
  CHECK(features.textureCompressionASTC_LDR);
  CHECK(features.textureCompressionETC2);
  CHECK(venture::vulkan::guest_astc_hdr(physical));
  CHECK(formats_seen.legacy <= 5);  // RGBA8, SRGB, R32, RG32 and FP16
  formats_seen.missing_r32 = true;
  venture::vulkan::guest_texture_features(physical, features);
  CHECK(features.textureCompressionETC2);  // native EAC is still available
  formats_seen.missing_eac = true;
  venture::vulkan::guest_texture_features(physical, features);
  CHECK_FALSE(features.textureCompressionETC2);
  formats_seen = {};
}

TEST_CASE("Guest Vulkan sees a CPU host device as an integrated GPU and Quest's uniform buffer limits") {
  // SwiftShader's identity; the emulated Quest's Adreno is an integrated GPU.
  host_properties = {};
  host_properties.apiVersion = VK_API_VERSION_1_3;
  host_properties.vendorID = 0x1ae0;
  host_properties.deviceID = 0xc0de;
  std::strcpy(host_properties.deviceName, "SwiftShader Device (Subzero)");
  host_properties.limits.framebufferColorSampleCounts = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;
  // RADV's uniform limits; guests see Adreno's 64 KiB at 64-byte offsets.
  host_properties.limits.maxUniformBufferRange = 0xffffffffu;
  host_properties.limits.minUniformBufferOffsetAlignment = 4;
  host_properties.limits.maxStorageBufferRange = 0xffffffffu;
  auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x1000});
  struct Case {
    VkPhysicalDeviceType host, guest;
  };
  for (auto [host, guest] : {Case{VK_PHYSICAL_DEVICE_TYPE_CPU, VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU},
                             Case{VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU},
                             Case{VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU}}) {
    CAPTURE(host);
    host_properties.deviceType = host;
    auto expected = host_properties;
    expected.deviceType = guest;
    expected.limits.maxUniformBufferRange = 65536;
    expected.limits.minUniformBufferOffsetAlignment = 64;
    VkPhysicalDeviceProperties seen{};
    venture::test::vk_call("vkGetPhysicalDeviceProperties", physical, &seen);
    CHECK(seen.deviceType == guest);
    CHECK(std::memcmp(&seen, &expected, sizeof seen) == 0);
    for (const char* name : {"vkGetPhysicalDeviceProperties2", "vkGetPhysicalDeviceProperties2KHR"}) {
      CAPTURE(name);
      VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
      VkPhysicalDeviceProperties2 seen2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &driver};
      venture::test::vk_call(name, physical, &seen2);
      CHECK(seen2.properties.deviceType == guest);
      CHECK(std::memcmp(&seen2.properties, &expected, sizeof expected) == 0);
      CHECK(driver.driverID == VK_DRIVER_ID_GOOGLE_SWIFTSHADER);
    }
  }
  // The Android feature query reads the host type and is unaffected.
  host_properties.deviceType = VK_PHYSICAL_DEVICE_TYPE_CPU;
  CHECK(venture::vulkan::android_hardware_version() == VK_MAKE_API_VERSION(0, 1, 0, 3));
}

TEST_CASE("Vulkan template destruction preserves a replacement using the same handle") {
  using namespace venture;
  const auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x9200});
  // Device teardown reads the loader dispatch key from the first pointer.
  void* dispatch = physical;
  const auto device = reinterpret_cast<VkDevice>(&dispatch);
  const auto set = reinterpret_cast<VkDescriptorSet>(std::uintptr_t{0x9400});
  VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  vulkan::adopt_device(physical, device, info);
  struct SampledInputs {
    bool saved = vulkan::sampled_input_reads();
    SampledInputs() { vulkan::set_sampled_input_reads(true); }
    ~SampledInputs() { vulkan::set_sampled_input_reads(saved); }
  } sampled;
  VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  image_info.usage = VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  image_info.extent = {4, 4, 1};
  image_info.samples = VK_SAMPLE_COUNT_1_BIT;
  image_info.arrayLayers = 1;
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = reinterpret_cast<VkImage>(std::uintptr_t{0x9700});
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = VK_FORMAT_R8G8B8A8_UNORM;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vulkan::note_image(vi.image, image_info);
  VkImageView view{};
  REQUIRE(test::vk_call("vkCreateImageView", device, &vi, nullptr, &view) == VK_SUCCESS);
  const auto twin = vulkan::sampled_input_view(view);
  REQUIRE(twin != view);
  VkDescriptorUpdateTemplateEntry entry{0, 0, 1, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 0, sizeof(VkDescriptorImageInfo)};
  VkDescriptorUpdateTemplateCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
  ci.descriptorUpdateEntryCount = 1;
  ci.pDescriptorUpdateEntries = &entry;
  VkDescriptorUpdateTemplate handle{};
  REQUIRE(test::vk_call("vkCreateDescriptorUpdateTemplate", device, &ci, nullptr, &handle) == VK_SUCCESS);
  TemplateProbe::updated = {};
  TemplateProbe::replacement = {};
  TemplateProbe::recreate = &ci;
  test::vk_call("vkDestroyDescriptorUpdateTemplate", device, handle, nullptr);
  REQUIRE(TemplateProbe::replacement == handle);
  VkDescriptorImageInfo image{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  test::vk_call("vkUpdateDescriptorSetWithTemplate", device, set, TemplateProbe::replacement, &image);
  CHECK(TemplateProbe::updated == twin);
  CHECK(image.imageView == view);
  test::vk_call("vkDestroyDescriptorUpdateTemplate", device, TemplateProbe::replacement, nullptr);
  test::vk_call("vkDestroyImageView", device, view, nullptr);
  vulkan::forget_image(vi.image);
  test::vk_call("vkDestroyDevice", device, nullptr);
}

TEST_CASE("Guest images with a sample count the host lacks fail validation before reaching the host") {
  // RE4 (UE4) creates 2x MSAA targets; SwiftShader rasterizes 1x and 4x only
  // and divides by a zero sample count at draw time if given such an image.
  auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x1000});
  auto device = reinterpret_cast<VkDevice>(std::uintptr_t{0x3000});
  VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  venture::vulkan::adopt_device(physical, device, device_info);
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = VK_FORMAT_R8G8B8A8_SRGB;
  info.extent = {1024, 1024, 1};
  info.mipLevels = info.arrayLayers = 1;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
  VkImage image{};
  created_images = 0;
  info.samples = VK_SAMPLE_COUNT_2_BIT;
  CHECK(static_cast<VkResult>(venture::test::vk_call("vkCreateImage", device, &info, nullptr, &image)) ==
        VK_ERROR_VALIDATION_FAILED);
  CHECK(created_images == 0);
  for (auto samples : {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT}) {
    CAPTURE(samples);
    info.samples = samples;
    CHECK(static_cast<VkResult>(venture::test::vk_call("vkCreateImage", device, &info, nullptr, &image)) == VK_SUCCESS);
  }
  CHECK(created_images == 2);
}

TEST_CASE("Vulkan density map capabilities recover from enumeration errors and reused physical handles") {
  using namespace venture;
  auto instance = reinterpret_cast<VkInstance>(std::uintptr_t{0x9100});
  auto physical = reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x9200});
  const auto* setting = environment::getenv("VENTURE_VULKAN_QUEST_DENSITY_MAPS");
  const bool requested = !setting || std::string_view(setting) != "0";
  for (bool native : {false, true, false}) {
    extensions = {true, native, VK_ERROR_OUT_OF_HOST_MEMORY};
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    vulkan::adopt_instance(instance, info);
    vulkan::adopt_physical_device(instance, physical);
    CHECK_FALSE(vulkan::emulated_density_maps(physical));
    extensions.result = VK_SUCCESS;
    CHECK(vulkan::emulated_density_maps(physical) == (requested && !native));
    CHECK(vulkan::emulated_density_maps(physical) == (requested && !native));
    CHECK(extensions.counts == (requested ? 2u : 0u));
    test::vk_call("vkDestroyInstance", instance, nullptr);
  }
  extensions = {};
}
