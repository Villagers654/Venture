#include "common/download/manager.h"
#include <algorithm>
#include <array>
#include <doctest/doctest.h>

using namespace venture::download;

TEST_CASE("The launcher waits for queued, checking and transferring installs") {
  std::array<Job, 3> jobs;
  jobs[0].state = State::complete;
  jobs[1].state = State::failed;
  CHECK_FALSE(std::ranges::any_of(jobs, &Job::active));
  for (bool importing : {false, true}) {
    jobs[2].importing = importing;
    for (auto state : {State::queued, State::checking, State::downloading}) {
      jobs[2].state = state;
      CHECK(std::ranges::count_if(jobs, &Job::active) == 1);
    }
    jobs[2].state = State::paused;
    CHECK_FALSE(std::ranges::any_of(jobs, &Job::active));
  }
}
