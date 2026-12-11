#include "hle/libc/cpu_topology.h"
#include "hle/libc/vfs.h"
#include "common/log.h"
#include <algorithm>
#include <format>
#include <map>
#include <string>
namespace venture::hle::libc::cpu_topology {
Topology build(std::span<const platform::HostCpu> hosts, unsigned count) {
  Topology out;
  count = std::max(1u, count);
  const bool known = !hosts.empty() &&
      std::all_of(hosts.begin(), hosts.end(), [](const auto& cpu) { return cpu.efficiency_known; });
  // Classes, slowest first; one class when the OS does not report them.
  std::map<std::uint8_t, std::vector<std::uint32_t>> by_class;
  for (const auto& cpu : hosts) by_class[known ? cpu.efficiency_class : 0].push_back(cpu.index);
  std::vector<std::vector<std::uint32_t>> classes;
  for (auto& [_, list] : by_class) classes.push_back(std::move(list));
  // More classes than guest CPUs: the slowest share the first guest CPU.
  while (classes.size() > count) {
    classes[1].insert(classes[1].begin(), classes[0].begin(), classes[0].end());
    classes.erase(classes.begin());
  }
  // Enough fast cores for every guest CPU (most hybrid desktops): the guest sees
  // one class, as before, and its masks change nothing. Only a host with fewer
  // fast cores than guest CPUs (a big.LITTLE headset) shows the guest its classes.
  if (classes.size() > 1 && classes.back().size() >= count) {
    std::vector<std::uint32_t> all;
    for (const auto& list : classes) all.insert(all.end(), list.begin(), list.end());
    classes = {std::move(all)};
  }
  if (classes.empty()) classes.push_back({0});
  out.ranks = static_cast<std::uint8_t>(classes.size());
  out.rank_hosts = classes;
  std::size_t total = 0;
  for (const auto& c : classes) total += c.size();
  // Guest CPUs per class: one each, the rest by size (largest remainder),
  // never more than a class's host CPUs unless the host has fewer than count.
  std::vector<unsigned> share(classes.size(), 1);
  for (unsigned left = count - static_cast<unsigned>(classes.size()); left; --left) {
    std::size_t best = classes.size();
    double best_need = -1;
    for (std::size_t i = 0; i < classes.size(); ++i) {
      if (total >= count && share[i] >= classes[i].size()) continue;
      const double need = static_cast<double>(classes[i].size()) * count / static_cast<double>(total) - share[i];
      if (need > best_need) { best_need = need; best = i; }
    }
    if (best == classes.size()) best = classes.size() - 1;
    ++share[best];
  }
  for (std::size_t c = 0; c < classes.size(); ++c) {
    const auto& list = classes[c];
    for (unsigned k = 0; k < share[c]; ++k) {
      Cpu cpu;
      cpu.rank = static_cast<std::uint8_t>(c);
      if (list.size() >= share[c]) {
        // Contiguous, near-equal slices.
        const auto begin = list.size() * k / share[c], end = list.size() * (k + 1) / share[c];
        cpu.hosts.assign(list.begin() + static_cast<std::ptrdiff_t>(begin), list.begin() + static_cast<std::ptrdiff_t>(end));
      } else {
        cpu.hosts = {list[k % list.size()]};
      }
      out.cpus.push_back(std::move(cpu));
    }
  }
  return out;
}
const Topology& get() {
  static const Topology topology = [] {
    std::vector<platform::HostCpu> hosts;
    try { hosts = platform::host_cpus(); } catch (...) {}
    auto t = build(hosts, cpu_count());
    std::string text;
    for (unsigned i = 0; i < t.cpus.size(); ++i) {
      text += std::format("{}cpu{} {} MHz on host", i ? "; " : "", i, max_freq_khz(t, i) / 1000);
      for (const auto h : t.cpus[i].hosts) text += std::format(" {}", h);
    }
    log::info("cpu", "Guest CPUs: {} performance class{}; {}", t.ranks, t.ranks == 1 ? "" : "es", text);
    return t;
  }();
  return topology;
}
namespace {
// The fastest class reads as the earlier uniform 2.4 GHz; slower classes step
// down to 40% of it, clearly below the half-capacity line engines use for
// "little" cores, as real efficiency cores are.
double scale(const Topology& t, unsigned cpu) {
  if (t.ranks <= 1 || cpu >= t.cpus.size()) return 1.0;
  return 1.0 - 0.6 * static_cast<double>(t.ranks - 1 - t.cpus[cpu].rank) / static_cast<double>(t.ranks - 1);
}
}  // namespace
std::uint32_t max_freq_khz(const Topology& t, unsigned cpu) {
  return static_cast<std::uint32_t>(2400000 * scale(t, cpu) / 100000 + 0.5) * 100000;
}
std::uint32_t capacity(const Topology& t, unsigned cpu) {
  return static_cast<std::uint32_t>(1024 * scale(t, cpu) + 0.5);
}
std::vector<std::uint32_t> host_set(const Topology& t, std::uint64_t mask) {
  if (t.ranks <= 1) return {};
  std::vector<bool> ranks(t.ranks, false);
  bool any = false;
  for (unsigned i = 0; i < t.cpus.size() && i < 64; ++i)
    if (mask & (std::uint64_t{1} << i)) ranks[t.cpus[i].rank] = any = true;
  if (!any) return {};
  std::vector<std::uint32_t> out;
  for (unsigned r = 0; r < t.ranks; ++r)
    if (ranks[r]) out.insert(out.end(), t.rank_hosts[r].begin(), t.rank_hosts[r].end());
  std::sort(out.begin(), out.end());
  return out;
}
int guest_cpu(const Topology& t, int host) {
  for (unsigned i = 0; i < t.cpus.size(); ++i)
    if (std::find(t.cpus[i].hosts.begin(), t.cpus[i].hosts.end(), static_cast<std::uint32_t>(host)) != t.cpus[i].hosts.end())
      return static_cast<int>(i);
  return t.cpus.empty() ? 0 : host % static_cast<int>(t.cpus.size());
}
}  // namespace venture::hle::libc::cpu_topology
