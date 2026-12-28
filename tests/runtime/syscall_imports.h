#pragma once

#include "../async_wait.h"
#include "core/error.h"
#include "core/hle_runtime.h"
#include "core/linker.h"
#include "core/process.h"
#include "core/thread.h"
#include "core/wait.h"
#include "platform/thread_priority.h"
#include <doctest/doctest.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <thread>
#include <type_traits>

namespace venture::test::syscall_imports {
inline void check_queries(GuestThread& thread, HleLibrary& lib, GuestAddr address, bool arm) {
  const auto seconds = lib.find_symbol("time");
  const auto wall = lib.find_symbol("gettimeofday");
  const auto error = lib.find_symbol("__errno");
  const auto config = lib.find_symbol("sysconf");
  REQUIRE(seconds);
  REQUIRE(wall);
  REQUIRE(error);
  REQUIRE(config);
  const auto bytes = arm ? 4u : 8u;
  const auto failure = arm ? UINT32_MAX : UINT64_MAX;
  const auto output = address + 8;
  const auto zone = address + 32;
  auto* data = g2h<unsigned char>(address);
  std::memset(data, 0xa5, 64);
  thread.set_errno(42);
  CHECK(thread.call(error, {}) == h2g(thread.errno_location()));
  CHECK(thread.call(config, {0x27}) == 4096);
  CHECK(thread.call(config, {0x60}) >= 1);
  const auto now = thread.call(seconds, {output});
  GuestAddr saved = 0;
  std::memcpy(&saved, data + 8, bytes);
  CHECK(now == saved);
  CHECK(data[8 + bytes] == 0xa5);
  CHECK(thread.call(seconds, {0}) != failure);
  CHECK(thread.call(wall, {output, zone}) == 0);
  GuestAddr micros = 0;
  std::memcpy(&micros, data + 8 + bytes, bytes);
  CHECK(micros < 1'000'000);
  CHECK(data[8 + 2 * bytes] == 0xa5);
  CHECK(data[31] == 0xa5);
  CHECK(std::all_of(data + 32, data + 40, [](unsigned char c) { return c == 0; }));
  CHECK(data[40] == 0xa5);
  CHECK(thread.call(wall, {0, 0}) == 0);
  CHECK(*thread.errno_location() == 42);

  // Neither an inaccessible page nor the end of guest address space can
  // turn a failing time query into an unchecked host write.
  for (GuestAddr bad : {GuestAddr{0x1000}, failure - 1}) {
    thread.set_errno(0);
    CHECK(thread.call(seconds, {bad}) == failure);
    CHECK(*thread.errno_location() == err::kEFAULT);
    thread.set_errno(0);
    CHECK(static_cast<int>(thread.call(wall, {bad, 0})) == -1);
    CHECK(*thread.errno_location() == err::kEFAULT);
    thread.set_errno(0);
    CHECK(static_cast<int>(thread.call(wall, {0, bad})) == -1);
    CHECK(*thread.errno_location() == err::kEFAULT);
  }
  CHECK(static_cast<int>(thread.call(config, {UINT32_MAX})) == -1);
  CHECK(*thread.errno_location() == err::kEINVAL);
  CHECK(thread.call(error, {}) == h2g(thread.errno_location()));
}

inline void check(GuestThread& thread, HleLibrary& lib, GuestAddr address, bool arm) {
  check_queries(thread, lib, address, arm);
  const auto syscall = lib.find_symbol("syscall");
  REQUIRE(syscall);
  thread.set_errno(42);
  CHECK(thread.call(syscall, {arm ? 224u : 178u}) == static_cast<unsigned>(thread.tid()));
  CHECK(thread.call(syscall, {arm ? 20u : 172u}) == kGuestPid);
  CHECK(thread.call(syscall, {arm ? 64u : 173u}) == 1);
  for (unsigned i = 0; i < 4; ++i) {
    CHECK(thread.call(syscall, {(arm ? 199u : 174u) + i}) == 10125);
  }
  CHECK(*thread.errno_location() == 42);

  const auto failure = arm ? UINT32_MAX : UINT64_MAX;
  const auto timeout = address + 32;
  std::memset(g2h<void>(address), 0, 64);
  const auto output = address + 8;
  auto* words = g2h<std::uint32_t>(output);
  for (auto number : {arm ? 263u : 113u, arm ? 264u : 114u}) {
    std::memset(words, 0xa5, 20);
    CHECK(thread.call(syscall, {number, 1, output}) == 0);
    CHECK(words[arm ? 1 : 2] < 1'000'000'000u);
    CHECK(words[arm ? 2 : 4] == 0xa5a5a5a5);
    CHECK(thread.call(syscall, {number, UINT32_MAX, output}) == failure);
    CHECK(*thread.errno_location() == err::kEINVAL);
  }
  CHECK(thread.call(syscall, {arm ? 263u : 113u, 1, 0}) == failure);
  CHECK(*thread.errno_location() == err::kEFAULT);
  CHECK(thread.call(syscall, {arm ? 264u : 114u, 1, 0}) == 0);
  CHECK(thread.call(syscall, {arm ? 264u : 114u, 1, 0x1000}) == failure);
  CHECK(*thread.errno_location() == err::kEFAULT);
  std::memset(words, 0xa5, 20);
  CHECK(thread.call(syscall, {arm ? 78u : 169u, output, 0}) == 0);
  CHECK(words[arm ? 1 : 2] < 1'000'000u);
  CHECK(words[arm ? 2 : 4] == 0xa5a5a5a5);
  if (!arm) {
    CHECK(thread.call(syscall, {(1ull << 32) | 178u}) == failure);
    CHECK(*thread.errno_location() == err::kENOSYS);
  }
  // Guest eventfds exercise the real descriptor table without host I/O.
  const auto eventfd = lib.find_symbol("eventfd");
  REQUIRE(eventfd);
  const auto read = arm ? 3u : 63u, write = arm ? 4u : 64u, close = arm ? 6u : 57u;
  const auto event = thread.call(eventfd, {0, 0x800});
  REQUIRE(event != failure);
  if (arm) {
    // Variadic adapters must retain the full synthetic call frame.
    for (auto n : {55u, 221u}) {
      CHECK(thread.call(syscall, {n, event, 2, 1}) == 0);
      CHECK(thread.call(syscall, {n, event, 1, 0}) == 1);
    }
  }
  auto& data = *g2h<std::uint64_t>(output);
  data = 5;
  thread.set_errno(42);
  CHECK(thread.call(syscall, {write, event, output, 8}) == 8);
  data = 0;
  CHECK(thread.call(syscall, {read, event, output, 8}) == 8);
  CHECK(data == 5);
  CHECK(*thread.errno_location() == 42);
  CHECK(thread.call(syscall, {read, event, output, 8}) == failure);
  CHECK(*thread.errno_location() == err::kEAGAIN);
  CHECK(thread.call(syscall, {write, event, 0, 8}) == failure);
  CHECK(*thread.errno_location() == err::kEFAULT);
  CHECK(thread.call(syscall, {close, event}) == 0);
  CHECK(thread.call(syscall, {close, event}) == failure);
  CHECK(*thread.errno_location() == err::kEBADF);

  const auto blocked = thread.call(eventfd, {0, 0});
  REQUIRE(blocked != failure);
  bool pending = false;
  std::jthread release([&] {
    pending = wait_until([&] {
      const auto waiters = futex_wait_snapshot();
      return std::any_of(waiters.begin(), waiters.end(), [&](const auto& w) { return w.tid == thread.tid(); });
    });
    thread.interrupt();
  });
  const auto interrupted_read = thread.call(syscall, {read, blocked, output, 8});
  release.join();
  CHECK(pending);
  CHECK(interrupted_read == failure);
  CHECK(*thread.errno_location() == err::kEINTR);
  CHECK(thread.call(syscall, {close, blocked}) == 0);

  for (const auto n : arm ? std::array{240u, 422u} : std::array{98u, 0u}) {
    if (!n) break;
    INFO("syscall number=", n);
    // Wait with no timeout. The mismatched word must not override validation
    // of the address, mask or a non-null timeout on the slower path.
    for (auto op : {0u, 9u, 128u, 137u}) {
      CHECK(thread.call(syscall, {n, address, op, 1, 0, 0, 2}) == failure);
      CHECK(*thread.errno_location() == err::kEAGAIN);
    }
    CHECK(thread.call(syscall, {n, address + 1, 0, 1, 0, 0, 0}) == failure);
    CHECK(*thread.errno_location() == err::kEINVAL);
    CHECK(thread.call(syscall, {n, 0, 0, 1, 0, 0, 0}) == failure);
    CHECK(*thread.errno_location() == err::kEINVAL);
    CHECK(thread.call(syscall, {n, 0x1000, 0, 1, 0, 0, 0}) == failure);
    CHECK(*thread.errno_location() == err::kEFAULT);
    CHECK(thread.call(syscall, {n, address, 9, 1, 0, 0, 0}) == failure);
    CHECK(*thread.errno_location() == err::kEINVAL);
    CHECK(thread.call(syscall, {n, address, 10, 1, 0, 0, 0}) == failure);
    CHECK(*thread.errno_location() == err::kEINVAL);
    CHECK(thread.call(syscall, {n, address, 1, UINT32_MAX, 0, 0, 0}) == failure);
    CHECK(*thread.errno_location() == err::kEINVAL);
    std::memset(g2h<void>(timeout), 0xff, 16);
    CHECK(thread.call(syscall, {n, address, 0, 1, timeout, 0, 0}) == failure);
    CHECK(*thread.errno_location() == err::kEINVAL);
    std::memset(g2h<void>(timeout), 0, 16);
    CHECK(thread.call(syscall, {n, address, 9, 0, timeout, 0, 2}) == failure);
    CHECK(*thread.errno_location() == err::kETIMEDOUT);

    auto registered = [&](const GuestThread& guest) {
      const auto waiters = futex_wait_snapshot();
      return std::any_of(waiters.begin(), waiters.end(), [&](const auto& w) {
        return w.tid == guest.tid() && w.address == address && w.bitset == 2;
      });
    };
    GuestThread waiter(1941);
    int result{};
    std::jthread waiting([&] {
      result = futex_wait(waiter, address, 0, monotonic_ns() + 2 * hang_timeout_ns, 2);
    });
    CHECK(wait_until([&] { return registered(waiter); }));
    thread.set_errno(42);
    CHECK(thread.call(syscall, {n, address, 138, 1, 0, 0, 1}) == 0);
    const auto woke = thread.call(syscall, {n, address, 138, 1, 0, 0, 2});
    if (woke != 1) waiter.interrupt();
    waiting.join();
    CHECK(woke == 1);
    CHECK(result == 0);
    CHECK(*thread.errno_location() == 42);

    bool observed = false;
    std::jthread interrupter([&] {
      observed = wait_until([&] { return registered(thread); });
      thread.interrupt();
    });
    const auto interrupted = thread.call(syscall, {n, address, 137, 0, 0, 0, 2});
    interrupter.join();
    CHECK(observed);
    CHECK(interrupted == failure);
    CHECK(*thread.errno_location() == err::kEINTR);
  }
}

inline void benchmark(GuestThread& thread, HleLibrary& lib, GuestAddr address, bool arm, bool queries = false) {
  // Each guest loop receives a syscall thunk, an array of native-width
  // argument words and a count. AAPCS32 puts the last three words on the stack.
  constexpr std::array<std::uint32_t, 14> loop32{
      0xe92d41f0, 0xe1a04000, 0xe1a05001, 0xe1a06002, // push {r4-r8,lr} / save r0-r2
      0xe24dd010, 0xe2857010, 0xe8970007, 0xe88d0007, // sub sp,#16 / add r7,r5,#16 / ldm / stm
      0xe895000f, 0xe12fff34, 0xe2566001, 0x1afffffb, // ldm r5,{r0-r3} / blx r4 / subs r6,#1 / bne
      0xe28dd010, 0xe8bd81f0};                        // add sp,#16 / pop {r4-r8,pc}
  constexpr std::array<std::uint32_t, 17> loop64{
      0xa9bd53f3, 0xa9015bf5, 0xf90013fe,             // push x19-x22, lr
      0xaa0003f3, 0xaa0103f4, 0xaa0203f5,             // save x0-x2 in x19-x21
      0xa9400680, 0xa9410e82, 0xa9421684, 0xf9401a86, // load x0-x6 from [x20]
      0xd63f0260, 0xf10006b5, 0x54ffff41,             // blr x19 / subs x21,#1 / b.ne
      0xf94013fe, 0xa9415bf5, 0xa8c353f3, 0xd65f03c0}; // pop lr, x19-x22 / ret
  const auto code = arm ? hle::code_stub(loop32, "syscall benchmark") : hle::code_stub(loop64, "syscall benchmark");
  const auto fn = lib.find_symbol("syscall");
  REQUIRE(fn);
  const auto args = address + 64;
  const auto failure = arm ? UINT32_MAX : UINT64_MAX;
  const auto futex = arm ? 240u : 98u;
  std::memset(g2h<void>(address), 0, 128);
  auto sample = [&](const char* name, unsigned count, std::array<std::uint64_t, 7> words,
                    auto expected, GuestAddr target = 0) {
    CAPTURE(name);
    auto matches = [&](GuestAddr value) {
      if constexpr (std::is_invocable_r_v<bool, decltype(expected), GuestAddr>) return expected(value);
      else return value == static_cast<GuestAddr>(expected);
    };
    const auto entry = target ? target : fn;
    if (arm) std::copy(words.begin(), words.end(), g2h<std::uint32_t>(args));
    else std::copy(words.begin(), words.end(), g2h<std::uint64_t>(args));
    const auto warmup = count >= 10'000 ? 512u : 8u;
    REQUIRE(matches(thread.call(code, {entry, args, warmup})));
    const auto cpu = platform::thread_cpu_cycles();
    const auto begin = monotonic_ns();
    const auto result = thread.call(code, {entry, args, count});
    const auto elapsed = monotonic_ns() - begin;
    const auto end_cpu = platform::thread_cpu_cycles();
    const auto scale = platform::thread_cycles_per_ns();
    std::printf("%s syscall %s iterations=%u ns_per_call=%.3f cpu_ns_per_call=%.3f\n",
        arm ? "A32" : "A64", name, count, double(elapsed) / count,
        cpu >= 0 && end_cpu >= cpu && scale > 0 ? (end_cpu - cpu) / scale / count : -1.);
    CHECK(matches(result));
  };
  if (queries) {
    auto query = [&](const char* name, GuestAddr a, GuestAddr b, auto expected) {
      const auto target = lib.find_symbol(name);
      REQUIRE(target);
      sample(name, 30'000, {a, b}, expected, target);
    };
    // All results pass through the actual guest ABI. Keep an already
    // in-JIT call and a guest-only constant as controls.
    query("getpid", 0, 0, kGuestPid);
    query("clock_gettime", 1, address, 0);
    query("gettimeofday", address, 0, 0);
    query("time", address, 0, [&](GuestAddr result) {
      GuestAddr saved = 0;
      std::memcpy(&saved, g2h(address), arm ? 4 : 8);
      return saved == result && result != failure;
    });
    query("clock", 0, 0, [&](GuestAddr result) { return result != failure; });
    query("sysconf", 0x27, 0, 4096);
    query("sched_getcpu", 0, 0, [](GuestAddr result) { return result < 8; });
    query("__errno", 0, 0, h2g(thread.errno_location()));
    query("android_get_device_api_level", 0, 0, process_config().sdk_level);
    return;
  }
  sample("gettid", 50'000, {arm ? 224u : 178u}, thread.tid());
  sample("getpid", 50'000, {arm ? 20u : 172u}, kGuestPid);
  sample("clock", 20'000, {arm ? 263u : 113u, 1, address + 8}, 0);
  const auto gettime = lib.find_symbol("clock_gettime");
  const auto getres = lib.find_symbol("clock_getres");
  REQUIRE(gettime);
  REQUIRE(getres);
  sample("direct time", 100'000, {1, address + 8}, 0, gettime);
  sample("direct resolution", 100'000, {1, address + 8}, 0, getres);
  const auto eventfd = lib.find_symbol("eventfd");
  REQUIRE(eventfd);
  const auto event = thread.call(eventfd, {100'000, 0x801}); // nonblocking semaphore
  REQUIRE(event != failure);
  sample("read event", 20'000, {arm ? 3u : 63u, event, address + 8, 8}, 8);
  REQUIRE(*g2h<std::uint64_t>(address + 8) == 1);
  sample("write event", 20'000, {arm ? 4u : 64u, event, address + 8, 8}, 8);
  REQUIRE(thread.call(fn, {arm ? 6u : 57u, event}) == 0);
  sample("bad fd", 20'000, {arm ? 6u : 57u, UINT32_MAX}, failure);
  sample("wake", 200'000, {futex, address, 129, 1}, 0);
  sample("wake mask", 100'000, {futex, address, 138, 1, 0, 0, 2}, 0);
  sample("changed", 100'000, {futex, address, 128, 1}, failure);
  sample("changed mask", 100'000, {futex, address, 137, 1, 0, 0, 2}, failure);
  sample("null", 100'000, {futex, 0, 128, 1}, failure);
  sample("timeout", 500, {futex, address, 137, 0, address + 32, 0, 2}, failure);
  std::jthread waker([&](std::stop_token stop) {
    while (!stop.stop_requested()) {
      futex_wake(address, 1);
      std::this_thread::yield();
    }
  });
  sample("blocked", 500, {futex, address, 128, 0}, 0);
}
}
