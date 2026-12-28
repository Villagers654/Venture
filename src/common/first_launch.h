#pragma once
// Preparation of a game's first launch (venture-runtime --prepare): the one-time
// work a first launch does before it can run, done right after the install while
// the player is still in the launcher. The runtime records it in the game's cache
// directory (game_cache::directory, prepared.json); the launcher reads
// that to know which installs still need it.
#include "common/json.h"
#include "common/paths.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <system_error>

namespace venture::first_launch {
inline constexpr const char *kStampName = "prepared.json";

// The runtime build that prepared it: its translated code is only valid for that
// build (the block cache's own key starts with the same size and time).
inline std::string runtime_identity(const fs::path &runtime) {
  std::error_code error;
  const auto size = fs::file_size(runtime, error);
  if (error) return {};
  const auto time = fs::last_write_time(runtime, error).time_since_epoch().count();
  if (error) return {};
  return std::to_string(size) + "-" + std::to_string(static_cast<long long>(time));
}

enum class State { none, started, refreshing, complete };

// What the stamp in `cache` says about preparation by `runtime`.
inline State stamp_state(const fs::path &cache, const fs::path &runtime) {
  try {
    std::error_code error;
    const auto file = cache / kStampName;
    if (!fs::is_regular_file(file, error)) return State::none;
    const auto stamp = paths::read_json(file);
    const auto id = runtime_identity(runtime);
    if (id.empty() || str(stamp, "runtime") != id) return State::none;
    if (field(stamp, "complete") == true) return State::complete;
    return field(stamp, "refresh") == true ? State::refreshing : State::started;
  } catch (...) {
    return State::none;
  }
}

// A new install always goes first. After a runtime update, revisit only recently
// played games with a block history for this installed version. A stopped refresh
// must never turn into a full first-launch scan on the next tick.
inline constexpr auto kInstall = std::numeric_limits<std::uint64_t>::max();
inline std::uint64_t pending_priority(const fs::path &cache, const fs::path &plan,
                                      std::uint64_t recent, std::uint64_t now) {
  std::error_code error;
  if (fs::exists(cache, error)) {
    if (!recent || recent > now || now - recent >= 14 * 86400) return 0;
    return fs::is_directory(cache / "jit-block-lists", error) ? recent : 0;
  }
  if (error) return 0;
  const auto installed = fs::last_write_time(plan, error);
  return !error && fs::file_time_type::clock::now() - installed < std::chrono::days(14) ? kInstall : 0;
}
} // namespace venture::first_launch
