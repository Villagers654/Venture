// SPDX-License-Identifier: GPL-3.0-or-later
#include <doctest/doctest.h>
#include "cpu/pretranslate_progress.h"

using venture::pretranslate::detail::BlockProgress;
using Result = BlockProgress::Result;

TEST_CASE("the background queue preserves priority, saturation and FIFO order") {
  using venture::pretranslate::detail::BlockQueue;
  BlockQueue queue;
  REQUIRE(queue.empty());
  for (unsigned n = 64; n > 0; --n) queue.push({n, false}, n - 1);
  queue.push({65, true}, 64);
  queue.push({66, false}, ~0u);
  REQUIRE(queue.size() == 66);
  for (unsigned n = 1; n <= 66; ++n) {
    REQUIRE_FALSE(queue.empty());
    const auto [item, level] = queue.pop();
    CHECK(item.value == n);
    CHECK(item.root == (n == 65));
    CHECK(level == std::min(n - 1, 63u));
    CHECK(queue.size() == 66 - n);
    if (n == 64) {
      // A promotion arrives while the last level is still active.
      queue.push({99, false}, 0);
      const auto [promoted, priority] = queue.pop();
      CHECK(promoted.value == 99);
      CHECK(priority == 0);
    }
  }
  CHECK(queue.empty());
}

TEST_CASE("a reached successor keeps one priority entry and discards its stale entry") {
  BlockProgress block;
  REQUIRE(block.reach());
  CHECK_FALSE(block.reach());
  CHECK_FALSE(block.claim(false));
  REQUIRE(block.claim(true));
  CHECK_FALSE(block.claim(true));
  CHECK(block.finish(true) == Result::follow);
  CHECK(block.done());
  CHECK_FALSE(block.reach());
  CHECK_FALSE(block.claim(false));
}

TEST_CASE("reaching an in-flight successor promotes its links without a second worker") {
  BlockProgress block;
  REQUIRE(block.claim(false));
  CHECK_FALSE(block.reach());
  CHECK_FALSE(block.reach());
  CHECK_FALSE(block.claim(true));
  CHECK_FALSE(block.done());
  CHECK(block.finish(true) == Result::promote);
  CHECK(block.done());
}

TEST_CASE("an inspection failure retries only on a new report, including one received in flight") {
  BlockProgress block;
  REQUIRE(block.claim(false));
  CHECK(block.finish(false) == Result::failed);
  CHECK_FALSE(block.done());
  CHECK_FALSE(block.claim(false));
  CHECK_FALSE(block.claim(true));
  REQUIRE(block.reach());
  REQUIRE(block.claim(true));
  CHECK_FALSE(block.reach());
  CHECK_FALSE(block.reach());
  CHECK(block.finish(false) == Result::retry);
  CHECK_FALSE(block.reach());
  REQUIRE(block.claim(true));
  CHECK(block.finish(true) == Result::follow);
  CHECK(block.done());
}
