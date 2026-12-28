#include "launcher/options.h"
#include "launcher/shortcut_update.h"
#include <doctest/doctest.h>

using venture::launcher::ShortcutUpdate;
using State = ShortcutUpdate::State;

TEST_CASE("shortcut updates never block play on skipped, failed or late checks") {
  ShortcutUpdate gate;
  CHECK(gate.poll(10) == State::play);
  gate.check(10);
  CHECK(gate.poll(11) == State::checking);
  SUBCASE("no offer") {
    gate.checked(12, false);
    CHECK(gate.poll(12) == State::play);
  }
  SUBCASE("timeout before completion") {
    CHECK(gate.poll(2010) == State::play);
    gate.checked(2011, true);
    CHECK(gate.poll(2011) == State::play);
  }
  SUBCASE("late completion before next poll") {
    gate.checked(2010, true);
    CHECK(gate.poll(2011) == State::play);
  }
}

TEST_CASE("shortcut countdown starts when the game is ready and respects player choices") {
  ShortcutUpdate gate;
  gate.check(0);
  gate.checked(500, true);
  CHECK(gate.poll(3000) == State::prompt);
  CHECK(gate.seconds_left(3000) == 20);
  SUBCASE("automatic play") {
    CHECK(gate.poll(22999) == State::prompt);
    CHECK(gate.seconds_left(22999) == 1);
    CHECK(gate.poll(23000) == State::play);
  }
  SUBCASE("play now") {
    gate.play();
    CHECK(gate.poll(3001) == State::play);
  }
  SUBCASE("updating stops automatic play, and a failed update still allows manual play") {
    gate.update();
    CHECK(gate.poll(24000) == State::updating);
    gate.play();
    CHECK(gate.poll(24001) == State::play);
  }
}

TEST_CASE("an update restart resumes only the requested game, including a pinned build") {
  using venture::launcher::parse_options;
  const auto restart = parse_options({"venture", "--after-update", "123"});
  CHECK(restart.after_update);
  CHECK_FALSE(restart.launch_requested);
  for (const std::string target : {"org.example.game", "org.example.game@42-7"}) {
    const auto resumed = parse_options({"venture", "--after-update", "0", "--launch", target});
    CHECK(resumed.after_update);
    CHECK(resumed.launch_requested);
    CHECK_FALSE(resumed.invalid_launch);
    CHECK(resumed.launch_package == target);
    CHECK_FALSE(parse_options({"venture", "--launch", target}).after_update);
  }
  CHECK(parse_options({"venture", "--after-update", "0", "--launch", "../invalid"}).invalid_launch);
}
