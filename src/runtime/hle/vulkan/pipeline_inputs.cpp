// Observe the host-facing inputs below shader rewriting and texture
// emulation. All calls still traverse descriptor filling, multiview resolve
// and foveation. This layer never takes ownership of a guest object.
#include "gfx/pipeline_history.h"
#include "internal.h"

namespace venture::vulkan {
namespace {
template<class F, ProcedureName Name>
F next(VkDevice device) {
  if (auto f = cached_layer_proc<Layer::pipeline_inputs, Name>()) return reinterpret_cast<F>(f);
  return reinterpret_cast<F>(raw_device_proc(device, Name.value));
}

template<ProcedureName Name, class Info, class Handle>
VkResult VKAPI_CALL create(VkDevice device, const Info* info, const VkAllocationCallbacks* allocator, Handle* out) {
  using Fn = VkResult (VKAPI_PTR*)(VkDevice, const Info*, const VkAllocationCallbacks*, Handle*);
  const auto result = next<Fn, Name>(device)(device, info, allocator, out);
  if (result == VK_SUCCESS && info && out && *out && !allocator) {
    try {
      if (auto history = gfx::pipeline_history(device)) history->remember(*out, *info);
    } catch (...) {}  // History never changes the driver's result.
  }
  return result;
}
template<ProcedureName Name, class Handle>
void VKAPI_CALL destroy(VkDevice device, Handle object, const VkAllocationCallbacks* allocator) {
  using Fn = void (VKAPI_PTR*)(VkDevice, Handle, const VkAllocationCallbacks*);
  // Retire before forwarding: a concurrent prediction either pinned this
  // object under the async queue lock or can no longer select it.
  if (auto history = gfx::pipeline_history(device)) history->forget(object);
  next<Fn, Name>(device)(device, object, allocator);
}
}  // namespace
PFN_vkVoidFunction pipeline_input_proc(std::string_view name) {
#define INPUT(Type)                                                                                             \
  if (name == "vkCreate" #Type) return reinterpret_cast<PFN_vkVoidFunction>(                                     \
      create<"vkCreate" #Type, Vk##Type##CreateInfo, Vk##Type>);                                                \
  if (name == "vkDestroy" #Type) return reinterpret_cast<PFN_vkVoidFunction>(destroy<"vkDestroy" #Type, Vk##Type>)
  INPUT(ShaderModule);
  INPUT(DescriptorSetLayout);
  INPUT(PipelineLayout);
  INPUT(RenderPass);
#undef INPUT
  return nullptr;
}
}  // namespace venture::vulkan
