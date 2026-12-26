// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/download/network_retry.h"
#include "http_loopback.h"
#include <cerrno>
#include <curl/curl.h>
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

TEST_CASE("a resume that breaks before any answer is the network's, also for an APK") {
  namespace fs = venture::fs;
  venture::test::Server server;
  const auto root = fs::temp_directory_path() /
                    ("venture-resume-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(root);
  const auto resume = [&](const std::string &name) -> std::string {
    venture::paths::atomic_write(root / (name + ".part"), "ba");
    try {
      venture::http::download_loopback(server.port, "/file", root / name, 4, {}, [](uint64_t, uint64_t) {});
    } catch (const NetworkInterrupted &) {
      return "network";
    } catch (const std::runtime_error &) {
      return "other";
    }
    return venture::paths::read(root / name);
  };
  const std::string rest = "HTTP/1.1 206 Test\r\nContent-Type: application/octet-stream\r\nContent-Length: 2\r\n"
                           "Content-Range: bytes 2-3/4\r\nConnection: close\r\n\r\n";
  for (const std::string name : {"game.apk", "main.obb"}) {
    INFO(name);
    server.push_raw({}, true);
    REQUIRE(resume(name) == "network");
    CHECK(server.requests().back().find("Range: bytes=2-") != std::string::npos);
    // The server answers and sends nothing: Meta may have lost the rest of an APK.
    server.push_raw(rest, true);
    CHECK(resume(name) == (name == "game.apk" ? "other" : "network"));
    server.push_raw(rest + "se");
    CHECK(resume(name) == "base");
    fs::remove(root / name);
  }
  fs::remove_all(root);
  // The connection was up each time, also when curl could not send the request.
  for (int code : {CURLE_SEND_ERROR, CURLE_RECV_ERROR}) {
    CHECK(venture::http::connection_lost(code, 0));
    CHECK_FALSE(venture::http::rest_withheld(code, 0, true));
  }
  // A TLS handshake that was reset, one that failed, and one that failed after another address of the host
  // could not be reached.
#ifdef _WIN32
  const long reset = WSAECONNRESET, unreachable = WSAENETUNREACH;
#else
  const long reset = ECONNRESET, unreachable = ENETUNREACH;
#endif
  CHECK(venture::http::connection_lost(CURLE_SSL_CONNECT_ERROR, reset));
  CHECK_FALSE(venture::http::connection_lost(CURLE_SSL_CONNECT_ERROR, 0));
  CHECK_FALSE(venture::http::connection_lost(CURLE_SSL_CONNECT_ERROR, unreachable));
  // Silence counts only once the connection is up.
  CHECK(venture::http::rest_withheld(CURLE_OPERATION_TIMEDOUT, 0, true));
  CHECK_FALSE(venture::http::rest_withheld(CURLE_OPERATION_TIMEDOUT, 0, false));
}
