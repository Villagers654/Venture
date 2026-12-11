#include "core/hot_spots.h"
#include <doctest/doctest.h>

TEST_CASE("hot spots: a thread's line lists its busiest places first") {
  const auto line = venture::hot_spots::format(
      "UnityMain", 100, 200,
      {{"libunity.so!Update", 30}, {"libil2cpp.so+1a2b", 50}, {"hle:libc.so!memcpy", 15}, {"JIT compile", 5}});
  CHECK(line == "UnityMain 100 samples (50% of 200 looks running): 50 libil2cpp.so+1a2b, 30 libunity.so!Update, "
                "15 hle:libc.so!memcpy, 5 JIT compile");
  CHECK(venture::hot_spots::format("Job.Worker 1", 2, 4, {{"x", 2}}, 0.75) ==
        "Job.Worker 1 2 samples (50% of 4 looks running, 75% on efficiency cores): 2 x");
}

TEST_CASE("hot spots: libc syscall() samples are named by the call") {
  using venture::hot_spots::syscall_name;
  CHECK(syscall_name(124 + 1) == "sched_yield");
  CHECK(syscall_name((98 + 1) | (0 + 1) << 16) == "futex wait");
  CHECK(syscall_name((98 + 1) | (1 + 1) << 16) == "futex wake");
  CHECK(syscall_name((98 + 1) | (9 + 1) << 16) == "futex wait_bitset");
  CHECK(syscall_name(98 + 1) == "futex");
  CHECK(syscall_name(400 + 1) == "#400");
}
