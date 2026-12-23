#include "core/frame_path.h"
#include "core/thread.h"
#include <doctest/doctest.h>
#include <chrono>
#include <thread>

namespace fp = venture::frame_path;

TEST_CASE("frame path: a slow frame is traced through the threads that woke each wait") {
  constexpr std::int64_t ms = 1'000'000;
  const fp::Names names{{10, "UnityMain"}, {11, "UnityGfxDeviceW"}, {12, "Job.Worker 1"}};
  // A 30 ms frame on UnityMain: 22 ms waiting for the render thread, which
  // waited 18 ms in a host fence wait (recorded by OS thread), and a worker
  // that ran.
  std::vector<fp::Interval> waits{
      {10, 500, fp::Kind::futex, {}, 0x1000, 5 * ms, 27 * ms, 11},
      {0, 501, fp::Kind::host, "vkWaitForFences", 0xF, 6 * ms, 24 * ms, 0},
      {11, 501, fp::Kind::futex, {}, 0x2000, 1 * ms, 3 * ms, 12},
      {12, 502, fp::Kind::sleep, {}, 0, 0, 2 * ms, 0},
  };
  auto steps = fp::path(waits, 10, 500, 0, 30 * ms, names);
  REQUIRE(steps.size() == 2);
  CHECK(steps[0].thread == "UnityMain");
  CHECK(steps[0].what == "futex");
  CHECK(steps[0].ns == 22 * ms);
  CHECK(steps[0].woken_by == "UnityGfxDeviceW");
  // The render thread's host call is found by the OS thread its own waits name.
  CHECK(steps[1].thread == "UnityGfxDeviceW");
  CHECK(steps[1].what == "vkWaitForFences");
  CHECK(steps[1].ns == 18 * ms);
  CHECK(steps[1].woken_by.empty());
  CHECK(fp::signature(steps) == "UnityMain in futex (woken by UnityGfxDeviceW) > UnityGfxDeviceW in vkWaitForFences");

  // The frame-ending thread's host calls are found by its OS thread.
  waits.push_back({0, 500, fp::Kind::host, "xrWaitFrame", 0, 1 * ms, 4 * ms, 0});
  steps = fp::path(waits, 10, 500, 0, 30 * ms, names);
  CHECK(steps[0].what == "futex");

  // Mostly running: one step.
  steps = fp::path(waits, 12, 502, 0, 30 * ms, names);
  REQUIRE(steps.size() == 1);
  CHECK(steps[0].what == "ran");
  CHECK(steps[0].ns == 28 * ms);
  CHECK(fp::describe(steps) == "Job.Worker 1 ran 28.0 ms");
  // The running step keeps its thread and span, for the samples taken in it.
  CHECK(steps[0].tid == 12);
  CHECK(steps[0].begin_ns == 0);
  CHECK(steps[0].end_ns == 30 * ms);
  steps[0].detail = "40 samples: 60% libil2cpp.so+1a2b";
  CHECK(fp::describe(steps) == "Job.Worker 1 ran 28.0 ms [40 samples: 60% libil2cpp.so+1a2b]");

  // Threads waking each other in a cycle stop at the first repeat.
  const std::vector<fp::Interval> cycle{
      {10, 0, fp::Kind::futex, {}, 1, 0, 20 * ms, 11},
      {11, 0, fp::Kind::futex, {}, 2, 0, 20 * ms, 10},
  };
  steps = fp::path(cycle, 10, 0, 0, 20 * ms, names);
  CHECK(steps.size() == 2);
  CHECK(steps[1].woken_by.empty());

  // Many short waits ended by one thread add up: the walk follows that thread.
  std::vector<fp::Interval> short_waits;
  for (int i = 0; i < 10; ++i) short_waits.push_back({10, 500, fp::Kind::futex, {}, 1, i * 3 * ms, i * 3 * ms + 2 * ms, 12});
  steps = fp::path(short_waits, 10, 500, 0, 30 * ms, names);
  REQUIRE(steps.size() == 2);
  CHECK(steps[0].waits == 10);
  CHECK(steps[0].ns == 20 * ms);
  CHECK(steps[0].woken_by == "Job.Worker 1");
  CHECK(fp::describe(steps) == "UnityMain in futex 20.0 ms (10 waits) > Job.Worker 1 ran 29.0 ms");
}

// Its own process so the CTest timeout covers static destruction.
TEST_CASE("frame path and sampling workers exit with the process" * doctest::skip()) {
  REQUIRE(fp::enabled());
  // Adopting a guest thread also starts the sampler on supported hosts.
  const auto tid = venture::GuestThread::adopt_current().tid();
  fp::frame_ended(tid, 1'000'000'000, 11'111'111);
  // Let the analyser enter the idle wait without queuing a slow frame.
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
}
