#pragma once

#include "core/guest.h"
#include <cstddef>
#include <cstdint>

namespace venture::platform {
// Inspect at most the current guest page. offset is the position of the
// first needle or NUL, or count if neither was seen. A zero needle matches
// the terminator. No later page is accessed, even for an unbounded search.
struct StringScan {
  std::uint32_t offset{};
  bool matched{};
  bool valid{};
};
StringScan guarded_string(GuestAddr address, std::size_t count, unsigned char needle);
} // namespace venture::platform
