// A free trial's play time, counted as a Quest counts it: only while the game
// is shown in the headset (its session VISIBLE or FOCUSED), into the account's
// trial record (library/trial.h) that the launcher checks before a launch.
// Five minutes and one minute before the end the panel of xr/stats_overlay.h
// says how long is left; at the end it says the trial has ended and the game
// quits as it does when the player stops it.
//
// The launcher sets VENTURE_TRIAL_FILE and VENTURE_TRIAL_SECONDS for a game
// the account holds only a trial of; without them nothing runs.
#pragma once
#include "common/library/trial.h"
#include <cstdint>

namespace venture::xr::trial {
// The counting, without threads or clocks.
struct Clock {
  enum class Event { none, warning, ended };
  std::uint64_t allowed_ms = 0;
  library::TrialRecord record;
  std::uint64_t warned_at = 0;  // the seconds left the last warning gave
  // `elapsed_ms` since the last tick, `shown` whether the game was shown in
  // that time, `now` Unix seconds. A warning is due at 5 minutes left and at
  // 1 minute left (at once when a launch starts with less).
  Event tick(std::uint64_t elapsed_ms, bool shown, std::uint64_t now);
  std::uint64_t seconds_left() const;
};
// Starts counting when the launcher asked for it. `supervisor_pid`: the
// process whose stop request ends the game (the worker's supervisor).
void start(std::uint32_t supervisor_pid);
}  // namespace venture::xr::trial
