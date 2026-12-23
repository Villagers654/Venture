// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/download/network_retry.h"
#include <doctest/doctest.h>

using venture::download::with_network_retry;
using venture::http::NetworkInterrupted;

TEST_CASE("Downloads resume after DNS loss and back off without retrying permanent failures") {
  std::stop_source cancel;
  unsigned attempts = 0;
  std::vector<int> waits;
  auto wait = [&](std::chrono::seconds delay, std::stop_token) { waits.push_back(int(delay.count())); };
  SUBCASE("reconnect") {
    auto read = [&] {
      if (++attempts < 4) throw NetworkInterrupted("offline");
      return 42;
    };
    CHECK(with_network_retry(cancel.get_token(), read, wait) == 42);
    CHECK(waits == std::vector<int>{2, 4, 8});
  }
  SUBCASE("cancel during delay") {
    auto read = [&] { ++attempts; throw NetworkInterrupted("offline"); };
    CHECK_THROWS_AS(with_network_retry(cancel.get_token(), read, [&](auto, auto) { cancel.request_stop(); }),
                    NetworkInterrupted);
    CHECK(attempts == 1);
  }
  SUBCASE("offline for the entire retry window") {
    auto read = [&] { ++attempts; throw NetworkInterrupted("offline"); };
    CHECK_THROWS_AS(with_network_retry(cancel.get_token(), read, wait), NetworkInterrupted);
    CHECK(attempts == 13);
    CHECK(waits.back() == 30);
  }
  SUBCASE("no retry on TLS, disk or ownership errors") {
    auto read = [&] { ++attempts; throw std::runtime_error("denied"); };
    CHECK_THROWS_AS(with_network_retry(cancel.get_token(), read, wait), std::runtime_error);
    CHECK(attempts == 1);
    CHECK(waits.empty());
  }
}
