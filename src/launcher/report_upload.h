// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>

namespace venture::launcher::report_upload {
struct Form {
  std::string body, content_type;
};

// Use the paste API's multipart form. Percent encoding can triple the size of
// a log, and the package in the original filename can exceed the title limit.
inline Form encode(std::string text) {
  // Device logs can contain binary padding. Text forms reject embedded NULs.
  std::ranges::replace(text, '\0', ' ');
  std::string boundary = "VentureReport";
  for (unsigned i = 1; text.contains(boundary); ++i) boundary = std::format("VentureReport{}", i);
  return {std::format("--{0}\r\nContent-Disposition: form-data; name=\"expiry_days\"\r\n\r\n90\r\n"
                      "--{0}\r\nContent-Disposition: form-data; name=\"content\"\r\n"
                      "Content-Type: text/plain; charset=utf-8\r\n\r\n{1}\r\n--{0}--\r\n", boundary, text),
          "multipart/form-data; boundary=" + boundary};
}

inline std::string result(long status, std::string_view body) {
  const auto url = body.substr(0, body.find_first_of("\r\n"));
  if (status == 201 && url.starts_with("https://dpaste.com/")) return std::string(url);
  // A validation error can echo private input. Only report known field names.
  if (status == 400) {
    if (body.contains("expiry_days")) throw std::runtime_error("The upload service rejected the expiry (400).");
    if (body.contains("content")) throw std::runtime_error("The upload service rejected the report text (400).");
  }
  throw std::runtime_error(std::format("The upload service answered {}.", status));
}
} // namespace venture::launcher::report_upload
