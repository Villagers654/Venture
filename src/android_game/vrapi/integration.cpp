// SPDX-License-Identifier: GPL-3.0-or-later
// Legacy Unity players import thread scheduling hints from a second DSO.
// Reuse Venture's VrIntegration state machine. Android owns actual priorities.
#include "hle/vrapi/integration.h"
#include "platform/cpu_affinity.h"
#include <sched.h>
#include <algorithm>
#include <cstdint>
#ifdef VENTURE_TEST_XR_FALLBACKS
#include <android/log.h>
#endif

namespace venture::platform {
unsigned usable_cpu_count() {
  cpu_set_t set{};
  return sched_getaffinity(0, sizeof(set), &set) == 0 ? std::max(1, int(CPU_COUNT(&set))) : 1;
}
}

namespace api = venture::hle::vrapi::integration;
// The Java fields are native pointers in both the armv7 and arm64 ABIs.
// Venture's common implementation stores them in 64-bit slots.
struct NativeInit {
  std::int32_t product, major, minor, patch;
  std::uintptr_t vm, env, activity;
};
#define EXPORT extern "C" __attribute__((visibility("default")))
EXPORT std::int32_t vrintegration_Initialize(const NativeInit* input) {
  if (!input) return api::initialize(nullptr);
  api::Init init{input->product, input->major, input->minor, input->patch,
                 {input->vm, input->env, input->activity}};
  const auto result = api::initialize(&init);
#ifdef VENTURE_TEST_XR_FALLBACKS
  __android_log_print(ANDROID_LOG_INFO, "VentureQuestLayer", "Test xr guest VrIntegration result=%d", result);
#endif
  return result;
}
EXPORT void vrintegration_Shutdown() { api::shutdown(); }
EXPORT bool vrintegration_HasInitialized() { return api::has_initialized(); }
EXPORT std::int32_t vrintegration_ClearState(std::uint32_t flags) { return api::clear_state(flags); }
EXPORT std::int32_t vrintegration_SetThreadPerformance(std::uint32_t tid, std::int32_t level) {
  return api::set_thread_performance(tid, level);
}
EXPORT std::int32_t vrintegration_AutoThreadScheduling(std::uint32_t count, const std::uint32_t* tids,
                                                      const std::int32_t* levels, std::int32_t mode) {
  return api::auto_thread_scheduling(count, tids, levels, mode);
}
EXPORT std::int32_t vrintegration_GetAppUsableCoreCount() { return api::usable_cores(); }
