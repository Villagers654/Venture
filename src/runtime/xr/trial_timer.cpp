#include "xr/trial_timer.h"
#include "common/environment.h"
#include "common/log.h"
#include "common/process.h"
#include "platform/runtime_stop.h"
#include "xr/session.h"
#include "xr/stats_overlay.h"
#include <chrono>
#include <cstdlib>
#include <format>
#include <mutex>
#include <string>
#include <thread>

namespace venture::xr::trial {
namespace {
constexpr std::uint64_t kLastMinute = 60;
constexpr auto kTick = std::chrono::seconds(1);
constexpr auto kNoticeTime = std::chrono::seconds(10);
constexpr auto kEndedTime = std::chrono::seconds(6);
constexpr std::uint64_t kSaveEveryMs = 5000;
constexpr const char *kBuy = "Buy it on the Meta Horizon Store to keep playing. Progress is kept.";

std::uint64_t unix_now() {
  return std::uint64_t(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
}
bool game_shown() {
  static bool last = false;
  auto &s = session();
  std::unique_lock lock(s.mutex, std::try_to_lock);
  // Busy: the state of the last tick.
  if (lock.owns_lock())
    last = s.handle && !s.host_ended.load(std::memory_order_relaxed) &&
           (s.state == XR_SESSION_STATE_VISIBLE || s.state == XR_SESSION_STATE_FOCUSED);
  return last;
}
void save(const fs::path &file, const library::TrialRecord &record) {
  try {
    library::write_trial(file, record);
  } catch (const std::exception &e) {
    log::warn("trial", "Cannot save the trial's play time: {}", e.what());
  }
}
void run(fs::path file, std::uint64_t seconds, std::uint32_t supervisor) {
  Clock clock;
  clock.allowed_ms = seconds * 1000;
  clock.record = library::read_trial(file);
  log::info("trial", "Free trial: {} s of {} s left", clock.seconds_left(), seconds);
  std::uint64_t unsaved = 0;
  auto notice_until = std::chrono::steady_clock::time_point{};
  auto last = std::chrono::steady_clock::now();
  for (;;) {
    std::this_thread::sleep_for(kTick);
    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = std::uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(now - last).count());
    last = now;
    const bool shown = game_shown();
    const auto played = clock.record.played_ms;
    const auto event = clock.tick(elapsed, shown, unix_now());
    unsaved += clock.record.played_ms - played;
    if (unsaved >= kSaveEveryMs || (unsaved && !shown) || event != Clock::Event::none) {
      save(file, clock.record);
      unsaved = 0;
    }
    if (notice_until != std::chrono::steady_clock::time_point{} && now >= notice_until) {
      stats_overlay::clear_notice();
      notice_until = {};
    }
    if (event == Clock::Event::warning) {
      const auto minutes = (clock.seconds_left() + 59) / 60;
      stats_overlay::show_notice(minutes == 1 ? std::string("Free trial - 1 minute left")
                                              : std::format("Free trial - {} minutes left", minutes),
                                 kBuy);
      notice_until = now + kNoticeTime;
    } else if (event == Clock::Event::ended) {
      log::info("trial", "The free trial's play time is used up; ending the game");
      stats_overlay::show_notice("Free trial ended", kBuy);
      std::this_thread::sleep_for(kEndedTime);
      // The game quits as when the player stops it from the launcher.
      if (!supervisor || !platform::request_runtime_stop(supervisor))
        if (!platform::request_runtime_stop(current_process_id()))
          log::warn("trial", "Cannot ask the game to quit at the end of its trial");
      return;
    }
  }
}
}  // namespace

std::uint64_t Clock::seconds_left() const {
  return record.played_ms >= allowed_ms ? 0 : (allowed_ms - record.played_ms + 999) / 1000;
}
Clock::Event Clock::tick(std::uint64_t elapsed_ms, bool shown, std::uint64_t now) {
  if (shown) {
    if (!record.started) record.started = now;
    record.played_ms += elapsed_ms;
  }
  const auto left = seconds_left();
  if (!left) return Event::ended;
  if (!shown) return Event::none;
  // One warning per threshold crossed; a launch with less left warns once.
  const auto due = left <= kLastMinute ? kLastMinute : left <= library::kTrialWarningSeconds ? library::kTrialWarningSeconds : 0;
  if (!due || (warned_at && warned_at <= due)) return Event::none;
  warned_at = due;
  return Event::warning;
}

void start(std::uint32_t supervisor_pid) {
  const char *file = environment::getenv("VENTURE_TRIAL_FILE");
  const char *seconds = environment::getenv("VENTURE_TRIAL_SECONDS");
  if (!file || !*file || !seconds) return;
  const auto allowed = std::strtoull(seconds, nullptr, 10);
  if (!allowed) return;
  // Process lifetime: it holds no Vulkan or OpenXR object.
  std::thread(run, paths::from_utf8(file), allowed, supervisor_pid).detach();
}
}  // namespace venture::xr::trial
