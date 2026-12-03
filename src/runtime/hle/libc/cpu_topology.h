#pragma once
#include "platform/cpu_affinity.h"
#include <cstdint>
#include <span>
#include <vector>
// The guest's CPUs (at most eight, vfs.h cpu_count) as an Android device lists
// them: slowest class first, each class with one frequency and scheduler
// capacity. Engines read cpufreq/cpu_capacity to find their big cores and pin
// their main, render and job threads there (Unity: "ARM big.LITTLE
// configuration"). Each guest CPU stands for host CPUs of one performance class,
// so those pins keep game threads off a hybrid host's efficiency cores. A host
// with at least as many fast cores as guest CPUs shows one class, as before.
namespace venture::hle::libc::cpu_topology {
struct Cpu {
  std::vector<std::uint32_t> hosts;  // host logical CPU indices
  std::uint8_t rank = 0;             // 0 = slowest class
};
struct Topology {
  std::vector<Cpu> cpus;
  std::uint8_t ranks = 1;  // performance classes; 1 when the host has one or does not say
  std::vector<std::vector<std::uint32_t>> rank_hosts;  // every host CPU of each class
};
Topology build(std::span<const platform::HostCpu> hosts, unsigned count);
const Topology& get();
std::uint32_t max_freq_khz(const Topology&, unsigned cpu);
std::uint32_t capacity(const Topology&, unsigned cpu);
// Host CPUs for a guest affinity mask: every host CPU of each class the mask
// names, so the scheduler keeps its freedom within a class. Empty when the
// host has one class (nothing to steer) or the mask names no guest CPU.
std::vector<std::uint32_t> host_set(const Topology&, std::uint64_t mask);
int guest_cpu(const Topology&, int host);
}  // namespace venture::hle::libc::cpu_topology
