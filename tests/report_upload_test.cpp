// SPDX-License-Identifier: GPL-3.0-or-later
#include "launcher/report_upload.h"
#include <doctest/doctest.h>

using namespace venture::launcher::report_upload;

TEST_CASE("report upload: the multipart form preserves headset logs and cannot be split by log text") {
  std::string log = "PICO 4 Ultra\n--VentureReport\r\n&+%= 測試";
  log += '\0';
  log += "end";
  const auto form = encode(log);
  const std::string prefix = "multipart/form-data; boundary=";
  REQUIRE(form.content_type.starts_with(prefix));
  const auto boundary = form.content_type.substr(prefix.size());
  CHECK_FALSE(log.contains(boundary));
  CHECK_FALSE(form.body.contains('\0'));
  CHECK(form.body.starts_with("--" + boundary + "\r\nContent-Disposition: form-data; name=\"expiry_days\"\r\n\r\n90\r\n"));
  CHECK(form.body.contains("--" + boundary + "\r\nContent-Disposition: form-data; name=\"content\"\r\n"));
  CHECK(form.body.ends_with("\r\n\r\nPICO 4 Ultra\n--VentureReport\r\n&+%= 測試 end\r\n--" + boundary + "--\r\n"));
  CHECK(encode(std::string(1'000'000, '%')).body.size() < 1'001'000);
}

TEST_CASE("report upload: return the paste URL and keep server error text private") {
  CHECK(result(201, "https://dpaste.com/EXAMPLE\r\n") == "https://dpaste.com/EXAMPLE");
  CHECK_THROWS_AS(result(201, "https://example.org/"), std::runtime_error);
  CHECK_THROWS_WITH(result(400, "content: private log"), "The upload service rejected the report text (400).");
  CHECK_THROWS_WITH(result(400, "expiry_days: invalid"), "The upload service rejected the expiry (400).");
  CHECK_THROWS_WITH(result(503, "private log"), "The upload service answered 503.");
}
