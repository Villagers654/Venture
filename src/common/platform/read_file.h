#pragma once

#include <cstddef>
#include <stdexcept>
#include <string>

namespace venture::paths::detail {
// Fill the string once. The callback returns bytes read, or zero on error
// or EOF. A short file must never expose an uninitialized tail.
template<class Read>
std::string read_sized(std::size_t size, Read read) {
  std::string text;
  text.resize_and_overwrite(size, [&](char* out, std::size_t n) noexcept {
    for (std::size_t offset = 0; offset < n;) {
      const auto count = read(out + offset, n - offset);
      if (!count) return std::size_t{0};
      offset += count;
    }
    return n;
  });
  if (text.size() != size) throw std::runtime_error("Could not read local file.");
  return text;
}
} // namespace venture::paths::detail
