// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <openxr/openxr.h>

namespace venture::xr {
constexpr bool valid_performance_hint(XrPerfSettingsDomainEXT domain, XrPerfSettingsLevelEXT level) {
  return (domain == XR_PERF_SETTINGS_DOMAIN_CPU_EXT || domain == XR_PERF_SETTINGS_DOMAIN_GPU_EXT) &&
         (level == XR_PERF_SETTINGS_LEVEL_POWER_SAVINGS_EXT || level == XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT ||
          level == XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT || level == XR_PERF_SETTINGS_LEVEL_BOOST_EXT);
}

// The same paths are available through the desktop bridge and the native
// API layer. The runtime owns the corresponding XrPath handles.
inline constexpr const char* kPerformanceCounters[] = {
    "/perfmetrics_meta/app/cpu_frametime",           "/perfmetrics_meta/app/gpu_frametime",
    "/perfmetrics_meta/app/motion_to_photon_latency", "/perfmetrics_meta/compositor/cpu_frametime",
    "/perfmetrics_meta/compositor/gpu_frametime",    "/perfmetrics_meta/compositor/dropped_frame_count",
    "/perfmetrics_meta/compositor/spacewarp_mode",   "/perfmetrics_meta/device/cpu_utilization_average",
    "/perfmetrics_meta/device/cpu_utilization_worst", "/perfmetrics_meta/device/gpu_utilization",
};

// No host sample is available. With neither valid-value bit set, a client
// can distinguish that from a measured zero. Preserve the output chain.
inline void unavailable_counter(XrPerformanceMetricsCounterMETA& counter) {
  counter.counterFlags = 0;
  counter.counterUnit = XR_PERFORMANCE_METRICS_COUNTER_UNIT_GENERIC_META;
  counter.uintValue = 0;
  counter.floatValue = 0;
}
}  // namespace venture::xr
