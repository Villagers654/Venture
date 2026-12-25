#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
#include <smmintrin.h>
#endif

namespace venture::gfx {
#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
namespace detail {
// A write-combined mapping can serve a whole cache line in one transaction.
// Read each line in order before storing it into ordinary, possibly unaligned RAM.
__attribute__((target("sse4.1"))) inline void stream_readback(void* dst, const void* src, std::size_t size) {
  auto* out = static_cast<unsigned char*>(dst);
  auto* in = static_cast<const unsigned char*>(src);
  _mm_mfence();  // Order streaming loads after the caller's synchronization.
  while (size >= 64) {
    // GCC's load intrinsic takes a non-const pointer even though it only reads.
    auto* line = reinterpret_cast<__m128i*>(const_cast<unsigned char*>(in));
    const auto a = _mm_stream_load_si128(line);
    const auto b = _mm_stream_load_si128(line + 1);
    const auto c = _mm_stream_load_si128(line + 2);
    const auto d = _mm_stream_load_si128(line + 3);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out), a);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 16), b);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 32), c);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 48), d);
    in += 64;
    out += 64;
    size -= 64;
  }
  if (size) std::memcpy(out, in, size);
}
}  // namespace detail
#endif

// Copy a completed Vulkan readback into disjoint CPU storage. Callers still
// wait for GPU completion and invalidate non-coherent memory before copying.
inline void copy_mapped_readback(void* dst, const void* src, std::size_t size, bool host_cached) {
  if (!size) return;
#if defined(__x86_64__) && (defined(__clang__) || defined(__GNUC__))
  // Cached mappings are faster with the normal library copy. The three
  // readback paths map at offset zero, so whole-line alignment is typical.
  if (!host_cached && size >= 256 && reinterpret_cast<std::uintptr_t>(src) % 64 == 0 &&
      __builtin_cpu_supports("sse4.1")) {
    detail::stream_readback(dst, src, size);
    return;
  }
#else
  (void)host_cached;
#endif
  std::memcpy(dst, src, size);
}
}  // namespace venture::gfx
