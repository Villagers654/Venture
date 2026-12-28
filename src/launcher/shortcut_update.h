#pragma once

#include <cstdint>

namespace venture::launcher {
// UI thread only. All deadlines use SDL's monotonic millisecond clock.
// A slow release lookup must never hold up a game or interrupt it later.
class ShortcutUpdate {
 public:
  static constexpr int countdown_seconds = 20;
  enum class State { checking, play, prompt, updating };

  void check(uint64_t now) {
    state_ = State::checking;
    deadline_ = now + 2000;
  }

  void checked(uint64_t now, bool offer) {
    if (state_ != State::checking) return;
    state_ = offer && now < deadline_ ? State::prompt : State::play;
    deadline_ = 0;
  }

  State poll(uint64_t now) {
    if (state_ == State::prompt && !deadline_) deadline_ = now + countdown_seconds * 1000;
    if ((state_ == State::checking || state_ == State::prompt) && now >= deadline_) play();
    return state_;
  }

  bool counting_down() const { return state_ == State::prompt; }
  int seconds_left(uint64_t now) const {
    return deadline_ > now ? int((deadline_ - now + 999) / 1000) : 0;
  }

  void play() { state_ = State::play; }
  // No automatic launch during installation or while explaining a failure.
  void update() { state_ = State::updating; }

 private:
  State state_ = State::play;
  uint64_t deadline_ = 0;
};
}  // namespace venture::launcher
