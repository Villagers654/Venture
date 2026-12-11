#pragma once
#include "common/meta/store.h"
#include "common/paths.h"
#include <cstdint>
#include <string_view>

namespace venture::library {
// A timed free trial ("Try before you buy"), kept as a Quest keeps it: the
// game's allowed play time (Meta's TRIAL_OFFER grant, meta::Game::trial_seconds)
// counts while the game is shown in the headset, the trial ends when that time
// is used, 30 days after its first launch, or when Meta's grant expires, and
// the game's own saves stay for when it is bought.
struct TrialRecord {
  std::uint64_t started = 0;    // first launch, Unix seconds; 0: never launched
  std::uint64_t played_ms = 0;  // play time counted so far
};
// How long a trial stays open after its first launch.
inline constexpr std::uint64_t kTrialWindowSeconds = 30ull * 24 * 60 * 60;
// The warning before a trial ends.
inline constexpr std::uint64_t kTrialWarningSeconds = 5 * 60;

// The account's record of a trial: <data>/trials/<account key>/<app id>.json.
fs::path trial_file(const fs::path &data, std::string_view account_key, std::string_view app_id);
// A missing or unreadable record is a trial not launched yet.
TrialRecord read_trial(const fs::path &file);
void write_trial(const fs::path &file, const TrialRecord &record);

struct TrialStatus {
  bool trial = false;              // the account holds a trial, not the game
  bool ended = false;
  std::uint64_t seconds_left = 0;  // play time left, while not ended
};
// `game` is the account's library entry; `now` Unix seconds.
TrialStatus trial_status(const meta::Game &game, const TrialRecord &record, std::uint64_t now);
}  // namespace venture::library
