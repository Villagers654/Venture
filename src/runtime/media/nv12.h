// CPU output for ByteBuffer codecs. Keep storage, range conversion, subsampling
// and interleaving in a single pass. Threaded swscale can leave a chroma row
// unwritten at slice boundaries for this destination.
#pragma once
#include "media/ffmpeg_api.h"
#include <cstdint>
#include <cstring>

namespace venture::media::nv12 {
using Byte = std::uint8_t;

template<int bits>
inline unsigned load(const Byte* src, int x) {
  if constexpr (bits == 8) return src[x];
  // Cropped pictures need not start on a word boundary.
  std::uint16_t value;
  std::memcpy(&value, src + 2*x, sizeof(value));
  return value;
}

template<int bits, bool full, bool uv>
inline Byte reduce(unsigned sample) {
  if constexpr (!full) return Byte(sample >> (bits - 8));
  constexpr unsigned maximum = (1u << bits) - 1;
  return Byte(16 + (sample * (uv ? 224 : 219) + maximum/2) / maximum);
}

inline const Byte* row(const AVFrame& f, int plane, int y) {
  return f.data[plane] + std::ptrdiff_t(y) * f.linesize[plane];
}

template<int bits, bool full, bool uv>
void copy(const AVFrame& f, Byte* __restrict dst, int pitch, int width, int height) {
  const int plane = uv ? 1 : 0;
  if constexpr (bits == 8 && !full) {
    if (f.linesize[plane] == pitch && width == pitch) {
      std::memcpy(dst, f.data[plane], std::size_t(height)*pitch);
      return;
    }
  }
  for (int y = 0; y < height; ++y, dst += pitch) {
    auto* src = row(f, plane, y);
    if constexpr (bits == 8 && !full) std::memcpy(dst, src, width);
    else for (int x = 0; x < width; ++x) dst[x] = reduce<bits, full, uv>(load<bits>(src, x));
    if (width < pitch) dst[width] = 0;
  }
}

// Average the same chroma samples as the GPU packing shader. Keep the source
// precision through the filter, including low-aligned planar 10/12-bit data.
template<int bits, int nx, int ny>
inline unsigned chroma(const Byte* top, int stride, int x) {
  unsigned v = load<bits>(top, nx*x);
  if constexpr (nx == 2) v += load<bits>(top, 2*x+1);
  if constexpr (ny == 2) {
    v += load<bits>(top+stride, nx*x);
    if constexpr (nx == 2) v += load<bits>(top+stride, 2*x+1);
  }
  return (v + (nx*ny)/2) / (nx*ny);
}

template<int bits, int nx, int ny, bool full>
void interleave(const AVFrame& f, Byte* __restrict dst, int pitch, int rows) {
  for (int y = 0; y < rows; ++y, dst += pitch) {
    auto* u = row(f, 1, ny*y);
    auto* v = row(f, 2, ny*y);
    // At a partial 2x2 block, replicate the last sample. Keep the
    // boundary checks out of the vectorizable inner loop.
    const bool bottom = ny == 2 && 2*y + 1 >= f.height;
    const int du = bottom ? 0 : f.linesize[1], dv = bottom ? 0 : f.linesize[2];
    const int count = nx == 2 ? f.width/2 : pitch/2;
    for (int x = 0; x < count; ++x) {
      dst[2*x]   = reduce<bits, full, true>(chroma<bits, nx, ny>(u, du, x));
      dst[2*x+1] = reduce<bits, full, true>(chroma<bits, nx, ny>(v, dv, x));
    }
    if (nx == 2 && 2*count < pitch) {
      dst[pitch-2] = reduce<bits, full, true>(chroma<bits, 1, ny>(u, du, f.width-1));
      dst[pitch-1] = reduce<bits, full, true>(chroma<bits, 1, ny>(v, dv, f.width-1));
    }
  }
}

template<int bits, int nx, int ny, bool full>
bool pack(const AVFrame& f, std::vector<Byte>& output) {
  const int pitch = nv12_extent(f.width), rows = nv12_extent(f.height);
  if constexpr (ny == 2) {
    // Avoid averaging across fields.
    if (f.flags & AV_FRAME_FLAG_INTERLACED) return false;
  }
  output.resize(std::size_t(pitch)*rows*3/2);
  auto* y = output.data();
  copy<bits, full, false>(f, y, pitch, f.width, f.height);
  if (rows > f.height) std::memcpy(y + std::size_t(f.height)*pitch, y + std::size_t(f.height-1)*pitch, pitch);
  auto* uv = y + std::size_t(pitch)*rows;
  if constexpr (nx == 0) copy<bits, full, true>(f, uv, pitch, pitch, rows/2);
  else interleave<bits, nx, ny, full>(f, uv, pitch, rows/2);
  return true;
}

inline bool convert(const AVFrame& f, std::vector<Byte>& output) {
  // P010 stores the most significant byte in the high bits, like P016.
  if (f.color_range == AVCOL_RANGE_JPEG || f.format == AV_PIX_FMT_YUVJ420P ||
      f.format == AV_PIX_FMT_YUVJ422P || f.format == AV_PIX_FMT_YUVJ444P) {
    switch (f.format) {
      case AV_PIX_FMT_NV12: return pack<8,0,1,true>(f, output);
      case AV_PIX_FMT_P010: return pack<16,0,1,true>(f, output);
      case AV_PIX_FMT_YUVJ420P: case AV_PIX_FMT_YUV420P: return pack<8,1,1,true>(f, output);
      case AV_PIX_FMT_YUVJ422P: case AV_PIX_FMT_YUV422P: return pack<8,1,2,true>(f, output);
      case AV_PIX_FMT_YUVJ444P: case AV_PIX_FMT_YUV444P: return pack<8,2,2,true>(f, output);
      case AV_PIX_FMT_YUV420P10: return pack<10,1,1,true>(f, output);
      default: return false;
    }
  }
  switch (f.format) {
    case AV_PIX_FMT_NV12: return pack<8,0,1,false>(f, output);
    case AV_PIX_FMT_P010: case AV_PIX_FMT_P016: return pack<16,0,1,false>(f, output);
    case AV_PIX_FMT_YUV420P: return pack<8,1,1,false>(f, output);
    case AV_PIX_FMT_YUV420P10: return pack<10,1,1,false>(f, output);
    case AV_PIX_FMT_YUV420P12: return pack<12,1,1,false>(f, output);
    case AV_PIX_FMT_YUV422P: return pack<8,1,2,false>(f, output);
    case AV_PIX_FMT_YUV422P10: return pack<10,1,2,false>(f, output);
    case AV_PIX_FMT_YUV422P12: return pack<12,1,2,false>(f, output);
    case AV_PIX_FMT_YUV444P: return pack<8,2,2,false>(f, output);
    case AV_PIX_FMT_YUV444P10: return pack<10,2,2,false>(f, output);
    case AV_PIX_FMT_YUV444P12: return pack<12,2,2,false>(f, output);
    case AV_PIX_FMT_YUV444P16: return pack<16,2,2,false>(f, output);
    default: return false;
  }
}
}  // namespace venture::media::nv12
