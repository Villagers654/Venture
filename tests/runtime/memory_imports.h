#pragma once

#include "core/hle_runtime.h"
#include "core/thread.h"
#include "platform/thread_priority.h"
#include <doctest/doctest.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace venture::test::memory_imports {
// ARM (arguments, function, count). Reload r0-r2 before each call.
inline constexpr std::array<std::uint32_t, 9> loop32{
    0xe92d4070,                         // push {r4-r6, lr}
    0xe1a04000, 0xe1a05001, 0xe1a06002, // save r0-r2 in r4-r6
    0xe8940007, 0xe12fff35,             // ldm r4, {r0-r2} / blx r5
    0xe2566001, 0x1afffffb,             // subs r6, r6, #1 / bne ldm
    0xe8bd8070};                        // pop {r4-r6, pc}

// AArch64 (arguments, function, count). Reload x0-x2 before every call.
inline constexpr std::array<std::uint32_t, 13> loop64{
    0xa9be53f3, 0xa9017bf5,             // stp x19, x20, [sp, #-32]! / stp x21, lr, [sp, #16]
    0xaa0003f3, 0xaa0103f4, 0xaa0203f5, // save x0-x2 in x19-x21
    0xa9400660, 0xf9400a62, 0xd63f0280, // ldp x0, x1, [x19] / ldr x2, [x19, #16] / blr x20
    0xf10006b5, 0x54ffff81,             // subs x21, x21, #1 / b.ne ldp
    0xa9417bf5, 0xa8c253f3, 0xd65f03c0}; // restore x21, lr, x19, x20 / ret

// Measure the registered imports through the same guest loops as the
// memory transfers. Use separate, misaligned strings with different page ends.
template<class Word, class Lookup>
void benchmark_strings(GuestThread& thread, GuestAddr base, Lookup lookup) {
  constexpr bool arm = sizeof(Word) == 4;
  const auto code = arm ? hle::code_stub(loop32, "ARM string benchmark")
                        : hle::code_stub(loop64, "A64 string benchmark");
  auto* args = g2h<Word>(base);
  const auto a = base + 513, b = base + 8205;
  auto* x = g2h<char>(a);
  auto* y = g2h<char>(b);
  for (unsigned n : {0u, 7u, 16u, 63u, 255u, 4095u}) {
    CAPTURE(n);
    std::memset(x, 'a', n);
    std::memset(y, 'a', n);
    x[n] = y[n] = 0;
    const unsigned count = n < 256 ? 40000 : 2500;
    auto sample = [&](const char* op, GuestAddr second, GuestAddr third, GuestAddr expected, bool early = false) {
      CAPTURE(op);
      const auto fn = lookup(op);
      REQUIRE(fn);
      args[0] = static_cast<Word>(a);
      args[1] = static_cast<Word>(second);
      args[2] = static_cast<Word>(third);
      REQUIRE(thread.call(code, {base, fn, 100}) == expected);
      const auto cpu = platform::thread_cpu_time_ns();
      const auto start = std::chrono::steady_clock::now();
      const auto result = thread.call(code, {base, fn, count});
      const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
      const auto end = platform::thread_cpu_time_ns();
      std::printf("A%u string %s length=%u early=%d iterations=%u ns_per_call=%.3f cpu_ns_per_call=%.3f\n",
                  arm ? 32u : 64u, op, n, early, count, ns / count, cpu >= 0 && end >= cpu ? double(end - cpu) / count : -1.);
      CHECK(result == expected);
    };
    sample("strnlen", n + 4096, 0, n);
    sample("strchr", 'b', 0, 0);
    sample("strchrnul", 'b', 0, a + n);
    sample("strrchr", 'a', 0, n ? a + n - 1 : 0);
    sample("strncmp", b, n + 1, 0);
    std::memset(y, 'A', n);
    sample("strcasecmp", b, 0, 0);
    sample("strncasecmp", b, n + 1, 0);
    if (n) {
      y[0] = '0';
      sample("strcasecmp", b, 0, 'a' - '0', true);
      sample("strncmp", b, n + 1, 1, true);
      sample("strchr", 'a', 0, a, true);
    }
  }
}
} // namespace venture::test::memory_imports
