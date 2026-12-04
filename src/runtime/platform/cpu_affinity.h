#pragma once
#include <cstdint>
#include <vector>
namespace venture::platform {
struct HostCpu {
  std::uint32_t index;
  std::uint8_t efficiency_class; // higher is higher performance (Windows EfficiencyClass)
  // False when the OS does not say which CPUs differ in performance: the class
  // is then 0 for every CPU but means "unknown", not "homogeneous".
  bool efficiency_known = true;
};
std::vector<HostCpu> host_cpus();
// Logical CPUs this process may run on: its affinity, which a headset's OS can
// narrow (Steam Frame keeps three of eight CPUs for its compositor), at least 1.
unsigned usable_cpu_count();
bool pin_current_thread(std::uint32_t index);
int current_cpu(); // host logical CPU index, or negative Linux errno
} // namespace venture::platform
