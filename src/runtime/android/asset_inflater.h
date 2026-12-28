#pragma once
#include <cstdint>
#include <memory>
#include <new>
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
  // Copy the DEFLATE history, bit position and checksum. The caller
  // supplies the unread bytes again starting at its compressed cursor.
  virtual std::unique_ptr<AssetInflater> snapshot() = 0;
};
// Never keep the previous decode's input or output pointers in a saved
// stream. In particular, the input may be a reusable file buffer.
template<class Decoder, class Copy>
std::unique_ptr<AssetInflater> copy_inflater(Decoder& source, Copy copy) {
  std::unique_ptr<Decoder> saved(new (std::nothrow) Decoder);
  if (!saved) return {};
  if (copy(&saved->stream, &source.stream) != 0) {
    // zlib-ng copies the source state pointer before it allocates a window.
    // The destination owns nothing on failure.
    saved->stream.state = nullptr;
    return {};
  }
  saved->stream.next_in = nullptr;
  saved->stream.next_out = nullptr;
  saved->stream.avail_in = saved->stream.avail_out = 0;
  saved->crc = source.crc;
  return saved;
}
std::unique_ptr<AssetInflater> bulk_asset_inflater();
}  // namespace venture::android::detail
