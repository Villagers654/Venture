#pragma once
#include <cstdint>
#include <memory>
#include <span>

namespace venture::android::detail {
// zlib and the native zlib-ng API must be included in different translation
// units. Keep the ZIP framing and validation common to both.
struct AssetInflater {
  virtual ~AssetInflater() = default;
  enum class Status { progress, end, error };
  struct Step {
    Status status;
    std::uint32_t produced;
  };
  // Both spans are limited to 1 GiB by the caller.
  std::span<const std::uint8_t> input;
  std::uint32_t crc = 0;
  virtual Step decode(std::span<std::uint8_t> output) = 0;
};
std::unique_ptr<AssetInflater> bulk_asset_inflater();
}  // namespace venture::android::detail
