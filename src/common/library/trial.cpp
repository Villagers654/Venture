#include "common/library/trial.h"
#include "common/meta/accounts.h"
#include <algorithm>
#include <stdexcept>
#include <system_error>

namespace venture::library {
fs::path trial_file(const fs::path &data, std::string_view account_key, std::string_view app_id) {
  if (!meta::valid_account_key(account_key) || !digits(app_id, 5))
    throw std::runtime_error("Invalid trial record path.");
  return data / "trials" / paths::from_utf8(account_key) / (paths::from_utf8(app_id) += ".json");
}
TrialRecord read_trial(const fs::path &file) {
  std::error_code ec;
  if (!fs::is_regular_file(file, ec)) return {};
  try {
    const auto j = paths::read_json(file);
    return {number(j, "started"), number(j, "playedMs")};
  } catch (const std::exception &) {
    return {};
  }
}
void write_trial(const fs::path &file, const TrialRecord &record) {
  fs::create_directories(file.parent_path());
  paths::atomic_write(file, Json{{"started", record.started}, {"playedMs", record.played_ms}}.dump());
}
TrialStatus trial_status(const meta::Game &game, const TrialRecord &record, std::uint64_t now) {
  TrialStatus s;
  if (!game.owned || !game.trial_seconds) return s;
  s.trial = true;
  const std::uint64_t allowed_ms = std::uint64_t(game.trial_seconds) * 1000;
  if (record.played_ms >= allowed_ms || (game.trial_expires && now >= game.trial_expires) ||
      (record.started && now >= record.started + kTrialWindowSeconds)) {
    s.ended = true;
    return s;
  }
  s.seconds_left = (allowed_ms - record.played_ms + 999) / 1000;
  return s;
}
}  // namespace venture::library
