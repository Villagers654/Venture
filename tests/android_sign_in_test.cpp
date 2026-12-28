// SPDX-License-Identifier: GPL-3.0-or-later
#include "launcher/platform/android/sign_in.h"
#include "common/meta/auth.h"
#include <doctest/doctest.h>
#include <atomic>
#include <thread>

using venture::launcher::android_sign_in::Pending;

TEST_CASE("Android checks the challenge before closing and preserves a large valid return") {
  using namespace venture::meta;
  Pending pending;
  pending.reset([](std::string_view address) {
    try {
      validate_callback(address, "fixture challenge");
      return true;
    } catch (const std::exception &) {
      return false;
    }
  });
  // The former file handoff discarded returns over 16 KiB.
  const auto valid = "oculus-client://success?token=" + sha256("fixture challenge").substr(0, 16)
                     + "&blob=" + std::string(18000, 'x') + "%2B";
  CHECK_FALSE(pending.offer("oculus://success?token=stale&blob=x"));
  CHECK_FALSE(pending.offer(valid + "&blob=duplicate"));
  CHECK(pending.offer(valid));
  CHECK(pending.take() == valid);
}

TEST_CASE("Android sign-in stays open for an unrelated return and accepts the matching one once") {
  Pending pending;
  CHECK_FALSE(pending.offer("current"));
  pending.reset([](std::string_view url) { return url == "current"; });
  CHECK_FALSE(pending.offer("earlier"));
  CHECK(pending.take().empty());
  CHECK(pending.offer("current"));
  CHECK_FALSE(pending.offer("current"));
  CHECK(pending.take() == "current");
  CHECK(pending.take().empty());
  CHECK_FALSE(pending.offer("current"));
}

TEST_CASE("Android sign-in drops a queued return on cancellation or a new request") {
  Pending pending;
  auto accept = [](std::string_view) { return true; };
  pending.reset(accept);
  REQUIRE(pending.offer("old"));
  pending.reset();
  CHECK(pending.take().empty());
  CHECK_FALSE(pending.offer("late"));
  pending.reset(accept);
  REQUIRE(pending.offer("old"));
  pending.reset(accept);
  CHECK(pending.take().empty());
  REQUIRE(pending.offer("new"));
  CHECK(pending.take() == "new");
}

TEST_CASE("Android sign-in delivers one return if the browser and the WebView both answer") {
  Pending pending;
  pending.reset([](std::string_view) { return true; });
  std::atomic<int> accepted{0};
  std::thread browser([&] { if (pending.offer("browser")) ++accepted; });
  if (pending.offer("WebView")) ++accepted;
  browser.join();
  CHECK(accepted.load() == 1);
  const auto result = pending.take();
  CHECK((result == "browser" || result == "WebView"));
  CHECK(pending.take().empty());
}
