#include "common/environment.h"
#include "xr/native.h"
#include <cstdlib>
#include <dlfcn.h>
#include <time.h>
namespace venture::xr {
PFN_vkGetInstanceProcAddr native_vulkan_loader() {
  static auto loader = [] {
#ifdef __ANDROID__
    auto dll = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
#else
    auto dll = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
#endif
    return dll ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(dll, "vkGetInstanceProcAddr"))
               : nullptr;
  }();
  return loader;
}
std::int64_t native_counter_to_ns(std::int64_t counter) { return counter; }
std::int64_t native_now_ns() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  // Android ARM32 has 32-bit time_t. Widen before multiplying so the
  // simulated compositor clock does not wrap every 4.29 seconds.
  return ts.tv_sec * 1'000'000'000LL + ts.tv_nsec;
}
bool set_runtime_manifest_for_process(const std::string &path) {
  const bool success = setenv("XR_RUNTIME_JSON", path.c_str(), 1) == 0;
  if (success) environment::refresh();
  return success;
}
} // namespace venture::xr
