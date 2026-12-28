#pragma once

#include "../async_wait.h"
#include "core/hle_runtime.h"
#include "core/linker.h"
#include "core/thread.h"
#include "core/thread_runtime.h"
#include "core/wait.h"
#include "cpu/cpu.h"
#include "hle/libc/vfs_errno.h"
#include "platform/thread_priority.h"
#include <doctest/doctest.h>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <thread>

namespace venture::test::pthread_imports {
inline void check(GuestThread& parent, HleLibrary& lib, GuestAddr storage, bool arm) {
  const auto self = lib.find_symbol("pthread_self");
  const auto equal = lib.find_symbol("pthread_equal");
  const auto once = lib.find_symbol("pthread_once");
  const auto create = lib.find_symbol("pthread_key_create");
  const auto erase = lib.find_symbol("pthread_key_delete");
  const auto set = lib.find_symbol("pthread_setspecific");
  const auto get = lib.find_symbol("pthread_getspecific");
  REQUIRE(self);
  REQUIRE(equal);
  REQUIRE(once);
  REQUIRE(create);
  REQUIRE(erase);
  REQUIRE(set);
  REQUIRE(get);
  CHECK(parent.call(self, {}) == parent.pthread_self);
  if (arm) {
    const auto original = parent.cpu().tpidrro();
    parent.cpu().set_tpidrro(storage); // __ARM_NR_set_tls need not install a bionic TCB.
    CHECK(parent.call(self, {}) == parent.pthread_self);
    parent.cpu().set_tpidrro(original);
  }
  const GuestAddr high = arm ? (1ull << 31) : (1ull << 48);
  CHECK(parent.call(equal, {high + 4, high + 4}) == 1);
  CHECK(parent.call(equal, {high + 4, 4}) == 0);
  CHECK(parent.call(equal, {0, 0}) == 1);

  // Race the first initialization, then pass a null initializer through the
  // completed path. A second thread must observe the payload after return.
  auto* words = g2h<std::uint32_t>(storage);
  words[0] = 0;
  words[1] = 0xcafef00d;
  words[3] = 0;
  // The no-argument guest initializer increments the fourth word.
  const auto counter = storage + 12;
  const std::array<std::uint32_t, 4> init32{
      0x68014802, 0x60013101, 0xbf004770, // Thumb: ldr r0,[pc,#8] / ldr r1,[r0] / adds r1,#1 / str r1,[r0] / bx lr / nop
      static_cast<std::uint32_t>(counter)};
  const std::array<std::uint32_t, 8> init64{
      0x580000c0, 0xb9400001, 0x11000421, // ldr x0,#24 / ldr w1,[x0] / add w1,w1,#1
      0xb9000001, 0xd65f03c0, 0xd503201f, // str w1,[x0] / ret / nop
      static_cast<std::uint32_t>(counter), static_cast<std::uint32_t>(counter >> 32)};
  const auto initialize = arm ? (hle::code_stub(init32, "once test") | 1u) : hle::code_stub(init64, "once test");
  // An exiting initializer resets the word, permitting the next caller to try.
  const auto exit = lib.find_symbol("pthread_exit");
  REQUIRE(exit);
  std::jthread exiting([&] {
    GuestThread child(40930);
    child.attach_to_current_host_thread();
    CHECK_THROWS_AS(child.call(once, {storage, exit}), ThreadExit);
  });
  exiting.join();
  REQUIRE(words[0] == 0);

  std::barrier go(2);
  std::jthread worker([&] {
    GuestThread child(40931);
    child.attach_to_current_host_thread();
    CHECK(child.call(self, {}) == child.pthread_self);
    CHECK(child.call(equal, {child.pthread_self, parent.pthread_self}) == 0);
    go.arrive_and_wait();
    CHECK(child.call(once, {storage, initialize}) == 0);
    CHECK(words[3] == 1);
    CHECK(child.call(once, {storage, 0}) == 0);
  });
  go.arrive_and_wait();
  CHECK(parent.call(once, {storage, initialize}) == 0);
  CHECK(words[3] == 1);
  worker.join();
  CHECK(parent.call(once, {storage, 0}) == 0);
  CHECK(words[3] == 1);
  CHECK(words[0] == 2);
  CHECK(words[1] == 0xcafef00d);

  // Force a parked waiter. Release the state only after observing registration.
  words[0] = 1;
  std::jthread waiting([&] {
    GuestThread child(40932);
    child.attach_to_current_host_thread();
    CHECK(child.call(once, {storage, initialize}) == 0);
    CHECK(words[3] == 123);
  });
  const bool parked = wait_until([&] {
    for (const auto& w : futex_wait_snapshot())
      if (w.tid == 40932 && w.address == storage && w.expected == 1 && !w.woken) return true;
    return false;
  });
  words[3] = 123;
  std::atomic_ref(words[0]).store(2, std::memory_order_release);
  const auto woke = futex_wake(storage, 1);
  waiting.join();
  CHECK(parked);
  CHECK(woke == 1);

  REQUIRE(parent.call(create, {storage + 8, 0}) == 0);
  const auto key = words[2];
  REQUIRE(key < GuestThread::kPthreadKeyCount);
  CHECK(parent.call(set, {key, high + 123}) == 0);
  CHECK(parent.call(get, {key}) == high + 123);
  auto& data = parent.pthread_values[key];
  REQUIRE(parent.call(erase, {key}) == 0);
  ++data.sequence; // Even the same sequence cannot make a deleted key live.
  CHECK(parent.call(get, {key}) == 0);
  CHECK(data.value == 0);
  CHECK(parent.call(set, {key, 1}) == hle::libc::err::einval);
  for (auto bad : {256u, UINT32_MAX}) {
    CHECK(parent.call(get, {bad}) == 0);
    CHECK(parent.call(set, {bad, 1}) == hle::libc::err::einval);
  }
}

inline void benchmark(GuestThread& thread, HleLibrary& lib, GuestAddr storage, bool arm) {
  // Call (function, arg0, arg1, iterations) without leaving guest code between calls.
  constexpr std::array<std::uint32_t, 11> loop32{
      0xe92d41f0,                                     // push {r4-r8, lr}
      0xe1a04000, 0xe1a05001, 0xe1a06002, 0xe1a07003, // save r0-r3 in r4-r7
      0xe1a00005, 0xe1a01006, 0xe12fff34,             // mov r0,r5 / mov r1,r6 / blx r4
      0xe2577001, 0x1afffffa, 0xe8bd81f0};            // subs r7,#1 / bne mov / pop {r4-r8, pc}
  constexpr std::array<std::uint32_t, 16> loop64{
      0xa9bd53f3, 0xa9015bf5, 0xf90013fe,             // push x19-x22, lr
      0xaa0003f3, 0xaa0103f4, 0xaa0203f5, 0xaa0303f6, // save x0-x3 in x19-x22
      0xaa1403e0, 0xaa1503e1, 0xd63f0260,             // mov x0,x20 / mov x1,x21 / blr x19
      0xf10006d6, 0x54ffff81,                         // subs x22,x22,#1 / b.ne mov
      0xf94013fe, 0xa9415bf5, 0xa8c353f3, 0xd65f03c0}; // pop lr, x19-x22 / ret
  const auto code = arm ? hle::code_stub(loop32, "pthread benchmark") : hle::code_stub(loop64, "pthread benchmark");
  constexpr unsigned iterations = 500000;
  auto sample = [&](const char* name, GuestAddr a, GuestAddr b, GuestAddr expected) {
    const auto fn = lib.find_symbol(name);
    REQUIRE(fn);
    REQUIRE(thread.call(code, {fn, a, b, 128}) == expected);
    const auto start = std::chrono::steady_clock::now();
    const auto cpu = platform::thread_cpu_time_ns();
    const auto result = thread.call(code, {fn, a, b, iterations});
    const auto end_cpu = platform::thread_cpu_time_ns();
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    const auto per_call = cpu >= 0 && end_cpu >= cpu ? double(end_cpu - cpu) / iterations : -1.0;
    std::printf("%s %s iterations=%u ns_per_call=%.3f cpu_ns_per_call=%.3f\n",
                arm ? "A32" : "A64", name, iterations, ns / iterations, per_call);
    CHECK(result == expected);
  };
  auto* words = g2h<std::uint32_t>(storage);
  words[0] = 2;
  REQUIRE(thread.call(lib.find_symbol("pthread_key_create"), {storage + 8, 0}) == 0);
  const auto key = words[2];
  sample("pthread_self", 0, 0, thread.pthread_self);
  sample("pthread_equal", thread.pthread_self, thread.pthread_self, 1);
  sample("pthread_once", storage, 0, 0);
  sample("pthread_setspecific", key, 0x1234, 0);
  sample("pthread_getspecific", key, 0, 0x1234);
  CHECK(thread.call(lib.find_symbol("pthread_key_delete"), {key}) == 0);
}
} // namespace venture::test::pthread_imports
