#include <doctest/doctest.h>

#include <cstdlib>
#include <cstring>
#include <format>
#include <vector>

#include "hle/libc/cpu_topology.h"
#include "hle/libc/libc_a.h"
#include "hle/libc/vfs.h"
#include "libc_a_test_support.h"
using namespace venture;
namespace topo = venture::hle::libc::cpu_topology;
namespace {
std::vector<platform::HostCpu> cpus(std::initializer_list<std::uint8_t> classes, bool known = true) {
  std::vector<platform::HostCpu> out;
  std::uint32_t i = 0;
  for (auto c : classes) out.push_back({i++, c, known});
  return out;
}
}  // namespace
TEST_CASE("Guest CPU topology lists a hybrid host's slow cores first, by class") {
  // Snapdragon 8 Gen 3 (Steam Frame): two efficiency cores, six faster ones.
  const auto frame = topo::build(cpus({0, 0, 1, 1, 1, 1, 1, 1}), 8);
  REQUIRE(frame.cpus.size() == 8);
  CHECK(frame.ranks == 2);
  for (unsigned i = 0; i < 8; ++i) {
    CHECK(frame.cpus[i].hosts == std::vector<std::uint32_t>{i});
    CHECK(frame.cpus[i].rank == (i < 2 ? 0 : 1));
  }
  // Engines call cores below half the top capacity "little".
  CHECK(topo::max_freq_khz(frame, 0) == 1000000);
  CHECK(topo::max_freq_khz(frame, 7) == 2400000);
  CHECK(topo::capacity(frame, 0) == 410);
  CHECK(topo::capacity(frame, 7) == 1024);
  // A mask is applied by class: the big cores' mask means every big host core.
  CHECK(topo::host_set(frame, 0xc0) == std::vector<std::uint32_t>{2, 3, 4, 5, 6, 7});
  CHECK(topo::host_set(frame, 0x01) == std::vector<std::uint32_t>{0, 1});
  CHECK(topo::host_set(frame, 0xff).size() == 8);
  CHECK(topo::host_set(frame, 0).empty());
  CHECK(topo::guest_cpu(frame, 5) == 5);

  // Small hybrid: 4 performance and 8 efficiency threads share eight guest CPUs.
  std::vector<platform::HostCpu> laptop;
  for (std::uint32_t i = 0; i < 12; ++i) laptop.push_back({i, static_cast<std::uint8_t>(i < 4 ? 1 : 0), true});
  const auto hybrid = topo::build(laptop, 8);
  REQUIRE(hybrid.cpus.size() == 8);
  CHECK(hybrid.ranks == 2);
  CHECK(hybrid.cpus[0].hosts.front() == 4);  // the efficiency threads come first
  CHECK(hybrid.cpus[4].rank == 0);
  CHECK(hybrid.cpus[5].rank == 1);
  CHECK(hybrid.cpus[5].hosts == std::vector<std::uint32_t>{0});
  CHECK(topo::guest_cpu(hybrid, 0) == 5);
  CHECK(topo::host_set(hybrid, 0x80) == std::vector<std::uint32_t>{0, 1, 2, 3});

  // Hybrid desktop with 16 performance threads: enough fast cores for every
  // guest CPU, so the guest sees one class and its masks change nothing.
  std::vector<platform::HostCpu> desktop;
  for (std::uint32_t i = 0; i < 32; ++i) desktop.push_back({i, static_cast<std::uint8_t>(i < 16 ? 1 : 0), true});
  const auto big = topo::build(desktop, 8);
  CHECK(big.ranks == 1);
  CHECK(big.cpus.size() == 8);
  CHECK(topo::host_set(big, 0x80).empty());
  CHECK(topo::max_freq_khz(big, 0) == 2400000);

  // Uneven classes: every class keeps a guest CPU.
  const auto uneven = topo::build(cpus({0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2}), 8);
  CHECK(uneven.cpus.size() == 8);
  CHECK(uneven.ranks == 3);
  CHECK(uneven.cpus[0].rank == 0);
  CHECK(uneven.cpus[1].rank == 1);
  CHECK(uneven.cpus[7].rank == 2);
  CHECK(uneven.cpus[7].hosts == std::vector<std::uint32_t>{12});
}
TEST_CASE("Guest CPU topology leaves a uniform or unreported host as before") {
  for (const auto& hosts : {cpus({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}), cpus({0, 1, 1, 1}, false)}) {
    const auto t = topo::build(hosts, static_cast<unsigned>(std::min<std::size_t>(hosts.size(), 8)));
    CHECK(t.ranks == 1);
    for (unsigned i = 0; i < t.cpus.size(); ++i) {
      CHECK(topo::max_freq_khz(t, i) == 2400000);
      CHECK(topo::capacity(t, i) == 1024);
    }
    CHECK(topo::host_set(t, 0x3).empty());  // nothing to steer: no host affinity change
  }
  // Fewer allowed host CPUs than guest CPUs: guest CPUs reuse them.
  const auto small = topo::build(cpus({0, 0}), 4);
  CHECK(small.cpus.size() == 4);
  CHECK(small.cpus[3].hosts == std::vector<std::uint32_t>{1});
}
TEST_CASE("libc A sched affinity masks read back as the guest set them") {
  test::LibcFixture f;
  const auto count = hle::libc::cpu_count();
  std::uint64_t mask = 0;
  CHECK(f.invoke("sched_getaffinity", {0, sizeof(mask), h2g(&mask)}) == 0);
  CHECK(mask == (count >= 64 ? ~0ull : (1ull << count) - 1));
  std::uint64_t last = 1ull << (count - 1);
  CHECK(f.invoke("sched_setaffinity", {0, sizeof(last), h2g(&last)}) == 0);
  mask = 0;
  CHECK(f.invoke("sched_getaffinity", {0, sizeof(mask), h2g(&mask)}) == 0);
  CHECK(mask == last);
  std::uint64_t none = 1ull << 63;  // no online guest CPU
  if (count < 64) CHECK(static_cast<std::int64_t>(f.invoke("sched_setaffinity", {0, sizeof(none), h2g(&none)})) == -1);
  std::uint64_t all = (1ull << count) - 1;
  CHECK(f.invoke("sched_setaffinity", {0, sizeof(all), h2g(&all)}) == 0);
  bool exists = false;
  const auto capacity = hle::libc::proc_file("/sys/devices/system/cpu/cpu0/cpu_capacity", &exists);
  CHECK(exists);
  CHECK(std::atoi(capacity.c_str()) == static_cast<int>(topo::capacity(topo::get(), 0)));
  const auto freq = hle::libc::proc_file(std::format("/sys/devices/system/cpu/cpu{}/cpufreq/cpuinfo_max_freq", count - 1), &exists);
  CHECK(std::atoi(freq.c_str()) == 2400000);  // the fastest class reads as before
  std::vector<hle::libc::Dirent> entries;
  CHECK(hle::libc::proc_directory("/sys/devices/system/cpu/cpu0/cpufreq", &entries));
  CHECK_FALSE(hle::libc::proc_directory("/sys/devices/system/cpu/cpu9", nullptr));
}
TEST_CASE("The guest's CPU count is the CPUs the process may use") {
  // A Steam Frame running a game under SteamVR allows CPUs 0-4: two efficiency
  // cores and three fast ones. Five guest CPUs map one to one, by class.
  const auto allowed = topo::build(cpus({0, 0, 1, 1, 1}), 5);
  REQUIRE(allowed.cpus.size() == 5);
  CHECK(allowed.ranks == 2);
  for (unsigned i = 0; i < 5; ++i) {
    CHECK(allowed.cpus[i].hosts == std::vector<std::uint32_t>{i});
    CHECK(allowed.cpus[i].rank == (i < 2 ? 0 : 1));
  }
  const auto usable = platform::usable_cpu_count();
  CHECK(usable >= 1);
  CHECK(hle::libc::cpu_count() == std::min(usable, 8u));
}
