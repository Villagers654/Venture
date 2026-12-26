// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/download/network_retry.h"
#include "http_loopback.h"
#include <doctest/doctest.h>
#include <string>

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
  SUBCASE("calls that share their waits share the limit") {
    unsigned waited = 0;
    auto read = [&] {
      if (++attempts != 6) throw NetworkInterrupted("offline");
    };
    with_network_retry(cancel.get_token(), read, wait, waited);
    CHECK(waits == std::vector<int>{2, 4, 8, 16, 30});
    CHECK_THROWS_AS(with_network_retry(cancel.get_token(), read, wait, waited), NetworkInterrupted);
    CHECK(waits.size() == 12);
    CHECK_THROWS_AS(with_network_retry(cancel.get_token(), read, wait, waited), NetworkInterrupted);
    CHECK(waits.size() == 12);
  }
  SUBCASE("no retry on TLS, disk or ownership errors") {
    auto read = [&] { ++attempts; throw std::runtime_error("denied"); };
    CHECK_THROWS_AS(with_network_retry(cancel.get_token(), read, wait), std::runtime_error);
    CHECK(attempts == 1);
    CHECK(waits.empty());
  }
}

TEST_CASE("a lost connection is told apart from a server that ends its answer early") {
  std::uint16_t port = 0;
  const auto failure = [&]() -> std::string {
    try {
      venture::http::get_loopback(port, "/file", {});
    } catch (const NetworkInterrupted &) {
      return "network";
    } catch (const std::runtime_error &) {
      return "other";
    }
    return "none";
  };
  {
    venture::test::Server server;
    port = server.port;
    server.push_cut("part", 10, true);
    CHECK(failure() == "network");
    server.push_cut("part", 10, false);
    CHECK(failure() == "other");
  }
  // Nothing listens on the port anymore.
  CHECK(failure() == "network");
}
