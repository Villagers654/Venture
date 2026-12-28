#include "android/asset_inflater.h"

#include <new>
#include <zlib-ng.h>

namespace venture::android::detail {
namespace {
struct BulkInflater final : AssetInflater {
  zng_stream stream{};
  ~BulkInflater() override {
    if (stream.state) zng_inflateEnd(&stream);
  }
  std::unique_ptr<AssetInflater> snapshot() override { return copy_inflater(*this, zng_inflateCopy); }
  Step decode(std::span<std::uint8_t> output) override {
    stream.next_in = input.data();
    stream.avail_in = static_cast<std::uint32_t>(input.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<std::uint32_t>(output.size());
    const int status = zng_inflate(&stream, Z_NO_FLUSH);
    input = input.last(stream.avail_in);
    const auto count = static_cast<std::uint32_t>(output.size()) - stream.avail_out;
    if (count) crc = zng_crc32(crc, output.data(), count);
    return {status == Z_OK ? Status::progress : status == Z_STREAM_END ? Status::end : Status::error, count};
  }
};
}  // namespace
std::unique_ptr<AssetInflater> bulk_asset_inflater() {
  std::unique_ptr<BulkInflater> decoder(new (std::nothrow) BulkInflater);
  if (!decoder || zng_inflateInit2(&decoder->stream, -MAX_WBITS) != Z_OK) return {};
  return decoder;
}
}  // namespace venture::android::detail
