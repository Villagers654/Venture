#include "core/hot_spots.h"
#include "core/thread.h"
#include <doctest/doctest.h>
#include <atomic>
#include <chrono>
#include <limits>
#include <thread>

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

TEST_CASE("hot spots: a guest thread detaches while the sampler and during read its record") {
  using namespace std::chrono_literals;
  if (!venture::hot_spots::enabled()) return;
  static std::atomic<std::int32_t> next_tid{700000};
  const auto tid = next_tid.fetch_add(1);
  std::atomic<bool> attached{false}, stop{false};
  std::thread reader([&] {
    while (!attached.load(std::memory_order_acquire)) std::this_thread::yield();
    while (!stop.load(std::memory_order_relaxed)) {
      (void)venture::hot_spots::during(tid, 0, std::numeric_limits<std::int64_t>::max());
      std::this_thread::yield();
    }
  });
  std::thread owner([&] {
    venture::GuestThread guest(tid);
    guest.attach_to_current_host_thread();
    attached.store(true, std::memory_order_release);
    // Long enough for the sampler to select this thread before it detaches.
    std::this_thread::sleep_for(1500ms);
  });
  owner.join();
  // Let the sampler's once-a-second target selection read and drop the
  // detached record while during() is also reading it.
  std::this_thread::sleep_for(1200ms);
  stop.store(true, std::memory_order_relaxed);
  reader.join();
  CHECK(venture::hot_spots::during(tid, 0, std::numeric_limits<std::int64_t>::max()).empty());
}
