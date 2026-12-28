#include <doctest/doctest.h>
#include "fake_cpu32.h"
#include "../async_wait.h"
#include "common/environment.h"
#include "core/hle_runtime.h"
#include "core/guest_heap.h"
#include "core/thread.h"
#include "core/wait.h"
#include "core/error.h"
#include "pthread_imports.h"
#include "hle/libc/libc_parts.h"
#include "core/linker.h"
#include "core/process.h"
#include "core/syscall.h"
#include "core/signals.h"
#include "syscall_imports.h"
#include "memory_imports.h"
#include "core/a32_unwind.h"
#include "cpu/state.h"
#include "hle/libc/vfs.h"
#include "platform/low_memory.h"
#include "platform/memory.h"
#include "platform/thread_priority.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include <bit>
#include <limits>

using namespace venture;
namespace {
std::uint32_t call(const char*, std::initializer_list<std::uint32_t>);
std::uint32_t call(HleLibrary&, const char*, std::initializer_list<std::uint32_t>);
thread_local std::uint32_t last_r1 = 0;  // r1 after this thread's last call (64-bit results)
HleLibrary& library() {
  static HleLibrary lib("libc.so");
  static const bool initialized = [] {
    hle::libc::register_misc(lib);
    hle::libc::register_memory(lib);
    hle::libc::register_threads(lib); hle::libc::register_signals(lib);
    hle::libc::register_files(lib); hle::libc::register_clock(lib);
    hle::libc::register_process(lib); hle::libc::register_time_format(lib);
    hle::libc::register_ctype_locale(lib); hle::libc::register_memory_map(lib);
    hle::libc::register_net(lib); hle::libc::register_stdlib(lib); hle::libc::register_strings(lib);
    hle::libc::register_syscall(lib); return true;
  }();
  (void)initialized;
  return lib;
}
HleLibrary& libstdcpp() {
  static HleLibrary lib("libstdc++.so");
  static const bool initialized = [] { hle::libc::register_libstdcpp(lib); return true; }();
  (void)initialized;
  return lib;
}
const hle::FunctionInfo& function(const char* name, HleLibrary& lib = library()) {
  auto thunk = lib.find_symbol(name);
  for (const auto& f : hle::registered_functions())
    if (f.thunk == thunk) {
      // Snapshots are values; fetch the stable registry entry via its ARM thunk id.
      auto* code = g2h<std::uint32_t>(thunk);
      if (code[0] == 0xe92d4010u) ++code; // condition waits open a real frame (push {r4, lr})
      auto id = (code[0] & 0xfff) | ((code[0] >> 4) & 0xf000) |
                ((code[1] & 0xfff) << 16) | ((code[1] & 0xf0000) << 12);
      return hle::function(id);
    }
  throw std::runtime_error(name);
}
TEST_CASE("A32 libc records preserve adjacent bytes and low FILE legacy fields") {
  test::LowMemory32 memory;
  auto p = h2g32(memory.at<void>());
  auto* words = memory.at<std::uint32_t>();
  std::memset(words, 0xa5, 4096);
  CHECK(call("sigemptyset", {p}) == 0); CHECK(words[0] == 0); CHECK(words[1] == 0xa5a5a5a5);
  CHECK(call("sigaddset", {p, 32}) == 0); CHECK(words[0] == 0x80000000);
  CHECK(call("sigaddset", {p, 33}) == UINT32_MAX); CHECK(words[1] == 0xa5a5a5a5);
  CHECK(call("sigemptyset64", {p}) == 0); CHECK(words[0] == 0); CHECK(words[1] == 0); CHECK(words[2] == 0xa5a5a5a5);
  words[0] = 1; words[1] = 0x1234; words[2] = 0x10000000; words[3] = 0;
  CHECK(call("sigaction", {10, p, 0}) == 0);
  CHECK(call("sigaction", {10, 0, p + 32}) == 0);
  CHECK(words[8] == 1); CHECK(words[9] == 0x1234); CHECK(words[10] == 0x10000000); CHECK(words[12] == 0xa5a5a5a5);
  CHECK(call("clock_gettime", {1, p + 128}) == 0);
  CHECK(words[34] == 0xa5a5a5a5); CHECK(words[33] < 1000000000);
  words[40] = 0; // epoch
  CHECK(call("gmtime_r", {p + 160, p + 192}) == p + 192);
  CHECK(words[48 + 5] == 70); CHECK(words[48 + 11] == 0xa5a5a5a5);
  CHECK(std::strcmp(g2h<char>(words[48 + 10]), "UTC") == 0);
  CHECK(call("getrlimit", {7, p + 256}) == 0);
  CHECK(words[64] == 32768); CHECK(words[66] == 0xa5a5a5a5);
  CHECK(call("sysinfo", {p + 320}) == 0);
  auto usable = std::uint64_t(words[84]) * words[93];
  CHECK(usable == guest_usable_memory());
  CHECK(usable > 0);
  CHECK(usable < (1ull << 32)); // ARMv7 size_t consumers must see usable memory
  CHECK(call("sysconf", {0x62}) * 4096ull == usable);
  CHECK(words[96] == 0xa5a5a5a5);
  CHECK(call("fstat", {1, p + 512}) == 0);
  CHECK(words[128 + 26] == 0xa5a5a5a5); CHECK((words[128 + 4] & 0170000) == 0020000);
  auto globals = library().find_symbol("__sF");
  for (int i = 0; i < 3; ++i) {
    CHECK(*g2h<std::int16_t>(globals + 84 * i + 14) == i);
    CHECK(call("fileno", {std::uint32_t(globals + 84 * i)}) == std::uint32_t(i));
  }
  CHECK(*g2h<std::uint32_t>(library().find_symbol("stdout")) == globals + 84);
  std::memcpy(memory.at<char>(768), "abc", 4); std::memcpy(memory.at<char>(784), "r", 2);
  auto file = call("fmemopen", {p + 768, 3, p + 784}); REQUIRE(file != 0);
  CHECK(call("fread", {p + 800, 1, 4, file}) == 3);
  CHECK(std::memcmp(memory.at<char>(800), "abc", 3) == 0);
  CHECK((*g2h<std::int16_t>(file + 12) & 0x20) != 0);
  words[210] = 0; words[211] = 0xfeedbeef;
  CHECK(call("fgetpos", {file, p + 840}) == 0);
  CHECK(words[210] == 3); CHECK(words[211] == 0xfeedbeef);
  CHECK(call("clearerr", {file}) == file); // void return preserves r0
  CHECK((*g2h<std::int16_t>(file + 12) & 0x60) == 0);
  CHECK(call("fclose", {file}) == 0);
  words[240] = 0; words[241] = 0xfeedbeef;
  std::memcpy(memory.at<char>(980), "\xe2\x82\xac", 3);
  CHECK(call("mbrtowc", {p + 1000, p + 980, 1, p + 960}) == 0xfffffffe);
  CHECK(words[241] == 0xfeedbeef);
  CHECK(call("mbrtowc", {p + 1000, p + 981, 2, p + 960}) == 2);
  CHECK(words[250] == 0x20ac); CHECK(words[240] == 0); CHECK(words[241] == 0xfeedbeef);
  for (auto [path, expected] : {std::pair{"/data/app/game/", "game"}, {"///", "/"}, {"", "."}}) {
    std::strcpy(memory.at<char>(1100), path);
    auto name = call("basename", {p + 1100});
    CHECK(std::strcmp(g2h<char>(name), expected) == 0);
    CHECK(std::strcmp(memory.at<char>(1100), path) == 0);
  }
  CHECK(std::strcmp(g2h<char>(call("basename", {0})), ".") == 0);
}

TEST_CASE("A32 sbrk retains headroom across growth shrink and unrelated allocations") {
  auto& space = AddressSpace::get();
  const auto initial = call("sbrk", {0});
  REQUIRE(initial != UINT32_MAX);
  const auto unrelated = space.allocate(kGuestPageSize, kProtRead | kProtWrite, "[sbrk-unrelated]");
  REQUIRE(unrelated != 0);
  constexpr std::uint32_t growth = 16 * kGuestPageSize;
  REQUIRE(call("sbrk", {growth}) == initial);
  CHECK(call("sbrk", {0}) == initial + growth);
  auto* memory = g2h<unsigned char>(initial);
  CHECK(memory[growth - 1] == 0);
  memory[0] = 42;
  memory[growth - 1] = 99;
  REQUIRE(call("sbrk", {0u - growth}) == initial + growth);
  CHECK(call("sbrk", {0}) == initial);
  MemoryRegion region;
  REQUIRE(space.find(initial + growth - 1, &region));
  CHECK(region.prot == kProtNone);
  CHECK(region.name == "[heap]");
  const auto while_shrunk = space.allocate(kGuestPageSize, kProtRead | kProtWrite, "[sbrk-unrelated]");
  REQUIRE(while_shrunk != 0);
  REQUIRE(call("sbrk", {growth}) == initial);
  CHECK(memory[0] == 42);
  CHECK(memory[growth - 1] == 0);
  CHECK(call("brk", {initial}) == 0);
  space.free(while_shrunk);
  space.free(unrelated);
}
TEST_CASE("A32 brk rolls back a growth whose commit fails partway") {
  auto& space = AddressSpace::get();
  auto& thread = GuestThread::adopt_current();
  const auto initial = call("sbrk", {0});
  REQUIRE(initial != UINT32_MAX);
  MemoryRegion region;
  REQUIRE((!space.find(initial - 1, &region) || region.name != "[heap]"));  // break at its base
  auto end = static_cast<GuestAddr>(initial);
  while (space.find(end, &region) && region.name == "[heap]") end = region.start + region.size;
  // Rebuild the reservation from separate host allocations, so the second can fail alone.
  constexpr std::uint32_t page = kGuestPageSize;
  const auto mapped = initial + page, second = mapped + 4 * page;
  REQUIRE(space.unmap(initial, end - initial) == 0);
  constexpr auto fixed = kMapPrivate | kMapAnonymous | kMapFixed;
  REQUIRE(space.map(initial, page, kProtRead | kProtWrite, fixed, nullptr, 0, "[heap]") == initial);
  REQUIRE(space.map(mapped, second - mapped, kProtNone, fixed, nullptr, 0, "[heap]") == mapped);
  REQUIRE(space.map(second, end - second, kProtNone, fixed, nullptr, 0, "[heap]") == second);
#ifdef _WIN32
  REQUIRE(platform::restore_placeholder(second, end - second, false));  // placeholders never commit
#else
  platform::release(second, end - second);  // mprotect fails on unmapped pages
#endif
  thread.set_errno(0);
  CHECK(call("brk", {second + page}) == UINT32_MAX);
  CHECK(*thread.errno_location() == err::kENOMEM);
  CHECK(call("sbrk", {0}) == initial);
  REQUIRE(space.find(mapped, &region));
  CHECK(region.prot == kProtNone);
#ifdef _WIN32
  REQUIRE(platform::replace_placeholder(second, end - second));
#else
  REQUIRE(platform::restore_placeholder(second, end - second, false));
#endif
  CHECK(call("brk", {second + page}) == 0);
  CHECK(call("brk", {initial}) == 0);
}
TEST_CASE("A32 sorting callbacks receive low ARM pointers and preserve size_t widths") {
  test::LowMemory32 memory, code(false, true);
  const std::uint32_t compare[]{0xe5902000, 0xe5913000, 0xe0420003, 0xe12fff1e};
  std::memcpy(code.at<void>(), compare, sizeof(compare));
  auto* values = memory.at<std::int32_t>();
  const std::int32_t input[]{17, 3, 8, 0, 14, -2};
  std::memcpy(values, input, sizeof(input));
  values[6] = 0x12345678;
  const auto sort = library().find_symbol("qsort");
  REQUIRE(sort);
  GuestThread::adopt_current().call(sort, {memory.address, 6, 4, code.address});
  const std::int32_t sorted[]{-2, 0, 3, 8, 14, 17};
  CHECK(std::memcmp(values, sorted, sizeof(sorted)) == 0); CHECK(values[6] == 0x12345678);
  // Use the actual import so the fifth word goes through the guest stack.
  const auto search = library().find_symbol("bsearch");
  REQUIRE(search);
  const auto find = [&] {
    return GuestThread::adopt_current().call(search, {memory.address + 64, memory.address, 6, 4, code.address});
  };
  *memory.at<std::int32_t>(64) = 8;
  CHECK(find() == memory.address + 12);
  *memory.at<std::int32_t>(64) = 9;
  CHECK(find() == 0);
}
TEST_CASE("A32 bsearch follows the original comparator order and preserves high pointers") {
  auto& thread = GuestThread::adopt_current();
  const auto search = library().find_symbol("bsearch");
  REQUIRE(search);
  const auto handlers = hle::registered_functions();
  const auto host = std::find_if(handlers.rbegin(), handlers.rend(),
      [](const auto& h) { return h.library == "libc.so" && h.name == "bsearch"; });
  REQUIRE(host != handlers.rend());
  REQUIRE(host->a32);
  CHECK(search != host->thunk);
  test::LowMemory32 memory(true), code(false, true);
  constexpr std::uint32_t trace[]{
      0xe5902004, 0xe4821004, 0xe5802004, // *key->next++ = candidate
      0xe5902000, 0xe5913000, 0xe0420003, // compare signed 32-bit values
      0xe3a01000, 0xe3a0c000, 0xe12fff1e}; // clobber r1 and ip, bx lr
  constexpr std::uint16_t thumb[]{0x6802, 0x680b, 0x1ad0, 0x4770}; // ldr, ldr, subs, bx lr
  std::memcpy(code.at<void>(), trace, sizeof(trace));
  std::memcpy(code.at<void>(128), thumb, sizeof(thumb));
  const auto base = memory.address + 4096;
  const auto visits = memory.address + 128;
  auto& cursor = *memory.at<std::uint32_t>(4);
  for (unsigned step : {4u, 12u, 20u}) {
    for (unsigned n : {0u, 1u, 2u, 3u, 7u, 32u, 255u, 512u}) {
      CAPTURE(n);
      CAPTURE(step);
      // Groups of three equal keys make the choice of midpoint observable.
      for (unsigned i = 0; i < n; ++i)
        *memory.at<std::int32_t>(4096 + i * step) = int(i / 3) * 2 - 8;
      for (int key : {-10, -8, -7, -6, 0, 1, int(n / 6) * 2 - 8, int(n / 3) * 2 - 8, 2000}) {
        CAPTURE(key);
        *memory.at<std::int32_t>() = key;
        const auto invoke = [&](GuestAddr target, GuestAddr comparator) {
          cursor = static_cast<std::uint32_t>(visits);
          return thread.call(target, {memory.address, base, n, step, comparator});
        };
        const auto expected = invoke(host->thunk, code.address);
        const auto end = cursor;
        REQUIRE(end >= visits);
        REQUIRE(end <= visits + 32 * sizeof(std::uint32_t));
        const auto bytes = static_cast<std::size_t>(end - visits);
        std::array<std::uint32_t, 32> order{};
        std::memcpy(order.data(), memory.at<void>(128), bytes);
        std::memset(memory.at<void>(128), 0, bytes);
        REQUIRE(invoke(search, code.address) == expected);
        REQUIRE(cursor == end);
        REQUIRE(std::memcmp(order.data(), memory.at<void>(128), bytes) == 0);
        REQUIRE(invoke(search, code.address + 129) == expected);
      }
    }
  }
  // No callback or input access for an empty range.
  CHECK(thread.call(search, {0, 0, 0, 4, 0}) == 0);
}

TEST_CASE("A32 bsearch benchmark through guest imports" * doctest::skip()) {
  auto& thread = GuestThread::adopt_current();
  test::LowMemory32 memory(true), code(false, true);
  const auto search = library().find_symbol("bsearch");
  REQUIRE(search);
  constexpr std::uint32_t loop[]{
      0xe92d41f0, 0xe24dd008,             // save r4-r8,lr and reserve the stack argument
      0xe1a04000, 0xe1a05001, 0xe1a06002, 0xe1a07003, // inputs, symbol, iterations, expected
      0xe5948010, 0xe58d8000,             // copy the comparator to [sp]
      0xe894000f, 0xe12fff35,             // ldm r4,{r0-r3} / blx r5
      0xe1500007, 0x1a000001,             // wrong result: return the remaining iterations
      0xe2566001, 0x1afffff9,             // subs r6,r6,#1 / bne loop
      0xe1a00006, 0xe28dd008, 0xe8bd81f0};
  constexpr std::uint32_t arm[]{0xe5902000, 0xe5913000, 0xe0420003, 0xe12fff1e};
  constexpr std::uint16_t thumb[]{0x6802, 0x680b, 0x1ad0, 0x4770};
  std::memcpy(code.at<void>(), loop, sizeof(loop));
  std::memcpy(code.at<void>(128), arm, sizeof(arm));
  std::memcpy(code.at<void>(192), thumb, sizeof(thumb));
  auto* args = memory.at<std::uint32_t>(64);
  args[0] = static_cast<std::uint32_t>(memory.address);
  args[1] = args[0] + 4096;
  for (const bool compact : {false, true}) {
    args[4] = static_cast<std::uint32_t>(code.address + (compact ? 193 : 128));
    for (unsigned n : {1u, 32u, 4095u}) {
      args[2] = n;
      args[3] = n == 32 ? 12 : 4;
      for (unsigned i = 0; i < n; ++i) *memory.at<std::uint32_t>(4096 + args[3] * i) = i * 2;
      const auto measure = [&](const char* label, unsigned key, unsigned expected) {
        *memory.at<std::uint32_t>() = key;
        const auto run = [&](unsigned count) {
          return thread.call(code.address, {memory.address + 64, search, count, expected});
        };
        REQUIRE(run(64) == 0);
        constexpr unsigned iterations = 8192;
        const auto start = std::chrono::steady_clock::now();
        const auto cpu = platform::thread_cpu_time_ns();
        const auto remaining = run(iterations);
        const auto end = platform::thread_cpu_time_ns();
        const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
        REQUIRE(remaining == 0);
        std::printf("BSEARCH32 %s %s %u %u %.3f %.3f\n", compact ? "thumb" : "arm", label, n, iterations,
                    elapsed.count() / iterations, cpu >= 0 && end >= cpu ? double(end - cpu) / iterations : -1.0);
      };
      measure("center", (n / 2) * 2, args[1] + (n / 2) * args[3]);
      measure("first", 0, args[1]);
      measure("last", 2 * (n - 1), args[1] + (n - 1) * args[3]);
      measure("missing", 2 * n - 1, 0);
    }
  }
}

TEST_CASE("A32 iconv handles are guest addresses and its cursors stay 32-bit") {
  test::LowMemory32 memory;
  auto p = std::uint32_t(memory.address);
  auto* words = memory.at<std::uint32_t>();
  auto* errno_cell = GuestThread::adopt_current().errno_location();
  std::strcpy(memory.at<char>(0), "UTF-16BE"); std::strcpy(memory.at<char>(32), "u.t.f-008");
  std::strcpy(memory.at<char>(48), "UTF-16");
  std::memcpy(memory.at<char>(64), "A\xe2\x82\xac", 4);
  *errno_cell = 0;
  CHECK(call("iconv_open", {p, p + 48}) == UINT32_MAX);
  CHECK(*errno_cell == err::kEINVAL);
  auto cd = call("iconv_open", {p, p + 32});
  REQUIRE(cd != UINT32_MAX); REQUIRE(cd != 0);
  words[32] = p + 64; words[33] = 4; words[34] = 0xfeedbeef; // in, in_left, guard
  words[35] = p + 256; words[36] = 3; words[37] = 0xfeedbeef; // out, out_left, guard
  *errno_cell = 0;
  CHECK(call("iconv", {cd, p + 128, p + 132, p + 140, p + 144}) == UINT32_MAX);
  CHECK(*errno_cell == err::kE2BIG);
  CHECK(words[32] == p + 65); CHECK(words[33] == 3); CHECK(words[34] == 0xfeedbeef);
  CHECK(words[35] == p + 258); CHECK(words[36] == 1); CHECK(words[37] == 0xfeedbeef);
  words[36] = 8;
  CHECK(call("iconv", {cd, p + 128, p + 132, p + 140, p + 144}) == 0);
  CHECK(words[33] == 0); CHECK(words[36] == 6);
  CHECK(std::memcmp(memory.at<char>(256), "\x00\x41\x20\xac", 4) == 0);
  CHECK(call("iconv", {cd, 0, 0, 0, 0}) == 0);
  CHECK(call("iconv_close", {cd}) == 0);
  *errno_cell = 0;
  CHECK(call("iconv_close", {UINT32_MAX}) == UINT32_MAX);
  CHECK(*errno_cell == err::kEBADF);
}
TEST_CASE("A32 socket records, poll and socklen outputs retain wire boundaries") {
  test::LowMemory32 memory;
  auto p = std::uint32_t(memory.address);
  auto server = call("socket", {2, 2 | 0x800, 0}), client = call("socket", {2, 2 | 0x800, 0});
  REQUIRE(std::int32_t(server) >= 0); REQUIRE(std::int32_t(client) >= 0);
  struct Close {
    std::uint32_t a, b;
    ~Close() { call("close", {a}); call("close", {b}); }
  } close{server, client};
  const unsigned char loopback[16]{2, 0, 0, 0, 127, 0, 0, 1};
  std::memcpy(memory.at<void>(), loopback, sizeof(loopback));
  REQUIRE(call("bind", {server, p, 16}) == 0);
  *memory.at<std::uint64_t>(32) = 0xfeedface00000010ull;
  REQUIRE(call("getsockname", {server, p, p + 32}) == 0);
  CHECK(*memory.at<std::uint32_t>(32) == 16); CHECK(*memory.at<std::uint32_t>(36) == 0xfeedface);
  REQUIRE(call("connect", {client, p, 16}) == 0);
  *memory.at<std::uint64_t>(48) = 0xabcdef0100000010ull;
  REQUIRE(call("getpeername", {client, p + 64, p + 48}) == 0);
  CHECK(*memory.at<std::uint32_t>(52) == 0xabcdef01);
  CHECK(std::memcmp(memory.at<void>(), memory.at<void>(64), 16) == 0);
  std::memcpy(memory.at<void>(128), "venture", 2);
  REQUIRE(call("sendto", {client, p + 128, 2, 0, p, 16}) == 2);
  *memory.at<std::int32_t>(256) = server;
  *memory.at<std::uint16_t>(260) = 1;
  *memory.at<std::uint32_t>(264) = 0x87654321;
  REQUIRE(call("poll", {p + 256, 1, 1000}) == 1);
  CHECK(*memory.at<std::uint16_t>(262) == 1); CHECK(*memory.at<std::uint32_t>(264) == 0x87654321);
  *memory.at<std::uint64_t>(48) = 0xabcdef0100000010ull;
  REQUIRE(call("recvfrom", {server, p + 160, 2, 0, p + 64, p + 48}) == 2);
  CHECK(std::memcmp(memory.at<void>(160), "venture", 2) == 0); CHECK(*memory.at<std::uint32_t>(52) == 0xabcdef01);
  REQUIRE(call("getnameinfo", {p, 16, p + 320, 32, p + 352, 16, 3}) == 0);
  CHECK(std::strcmp(memory.at<char>(320), "127.0.0.1") == 0);
}
TEST_CASE("A32 setjmp restores ARM core and VFP registers without overwriting sigjmp padding") {
  auto& t = GuestThread::adopt_current(); test::LowMemory32 memory;
  test::FakeCpu32 cpu; auto p = h2g32(memory.at<void>());
  auto* words = memory.at<std::uint32_t>(); words[64] = 0xfeedbeef;
  for (int i = 4; i <= 11; ++i) cpu.set_x(i, 0x123400 + i);
  for (int i = 8; i <= 15; ++i) cpu.set_v(i, {0x1234567800000000ull + i, 0});
  cpu.set_sp(p + 8192); cpu.set_lr(0x12345679); cpu.set_fpcr(0x800010);
  cpu.set_x(0,p); cpu.set_x(1,1);
  t.blocked_signals = 1ull << 40;
  auto& save = function("sigsetjmp"); hle::CallContext save_ctx(t,cpu,save); save.handler(save_ctx);
  CHECK(words[64] == 0xfeedbeef); CHECK(words[29] == 0x12345679); CHECK(words[30] == p + 8192);
  for (int i = 4; i <= 11; ++i) cpu.set_x(i,0);
  cpu.set_v(8, {}); cpu.set_fpcr(0); cpu.set_sp(p + 4096); t.blocked_signals = 0;
  cpu.set_x(0,p); cpu.set_x(1,0);
  auto& restore = function("siglongjmp"); hle::CallContext restore_ctx(t,cpu,restore); restore.handler(restore_ctx);
  CHECK(cpu.x(0) == 1); CHECK(cpu.pc() == 0x12345679); CHECK(cpu.sp() == p + 8192);
  CHECK(cpu.x(11) == 0x12340b); CHECK(cpu.v(8).lo == 0x1234567800000008ull); CHECK(cpu.fpcr() == 0x800010);
  CHECK(t.blocked_signals == (1ull << 40)); t.blocked_signals = 0; t.signal_mask_snapshot.store(0);
}
std::uint32_t call(const char* name, std::initializer_list<std::uint32_t> args) { return call(library(), name, args); }
std::uint32_t call(HleLibrary& lib, const char* name, std::initializer_list<std::uint32_t> args) {
  auto& t = GuestThread::adopt_current();
  test::FakeCpu32 cpu;
  test::LowMemory32 memory;
  cpu.set_sp(memory.address);
  unsigned i = 0;
  for (auto a : args) { if (i < 4) cpu.set_x(i, a); else memory.at<std::uint32_t>()[i - 4] = a; ++i; }
  const auto& info = function(name, lib);
  REQUIRE(info.handler != hle::a32::diagnostic);
  hle::CallContext context(t, cpu, info);
  if (!info.try_handler || !info.try_handler(context)) info.handler(context);
  last_r1 = static_cast<std::uint32_t>(cpu.x(1));
  return static_cast<std::uint32_t>(cpu.x(0));
}
}
TEST_CASE("A32 RTABI memory helpers keep argument order, overlap and fault direction") {
  test::LowMemory32 memory(true);
  auto p = h2g32(memory.at<void>());
  auto* bytes = memory.at<unsigned char>();
  auto invoke = [&](const char* op, const char* suffix, std::initializer_list<std::uint32_t> args) {
    char name[32];
    std::snprintf(name, sizeof(name), "__aeabi_mem%s%s", op, suffix);
    CAPTURE(name);
    // RTABI helpers return void. The HLE leaves r0 intact.
    CHECK(call(name, args) == *args.begin());
  };
  for (const auto* suffix : {"", "4", "8"}) {
    const unsigned offset = *suffix ? 0 : 1;
    auto* d = bytes + 64 + offset;
    auto* s = bytes + 512 + offset;
    const auto dest = h2g32(d), src = h2g32(s);
    for (unsigned i = 0; i < 256; ++i) s[i] = static_cast<unsigned char>(i);
    std::memset(d - 1, 0xca, 258);
    invoke("cpy", suffix, {dest, src, 37});
    CHECK(std::memcmp(d, s, 37) == 0);
    CHECK(d[-1] == 0xca);
    CHECK(d[37] == 0xca);
    invoke("move", suffix, {dest + 8, dest, 29});
    CHECK(std::memcmp(d + 8, s, 29) == 0);
    invoke("move", suffix, {dest, dest + 8, 29});
    CHECK(std::memcmp(d, s, 29) == 0);
    invoke("set", suffix, {dest, 37, 0x1234});
    CHECK(std::all_of(d, d + 37, [](auto x) { return x == 0x34; }));
    invoke("clr", suffix, {dest, 36});
    CHECK(std::all_of(d, d + 36, [](auto x) { return x == 0; }));
    CHECK(d[-1] == 0xca);
    CHECK(d[36] == 0x34);
    CHECK(d[37] == 0xca);
    invoke("cpy", suffix, {0, 0, 0});
    invoke("move", suffix, {0, 0, 0});
    invoke("set", suffix, {0, 0, 1});
    invoke("clr", suffix, {0, 0});
  }
  auto fault = [&](const char* name, std::initializer_list<std::uint32_t> args, std::uint32_t address, bool write) {
    CAPTURE(name);
    try {
      call(name, args);
      FAIL("expected a checked guest access fault");
    } catch (const hle::MemoryFault& f) {
      CHECK(f.address == address);
      CHECK(f.write == write);
      CHECK_FALSE(f.bus);
    }
  };
  fault("__aeabi_memcpy4", {p, 0xfffffffcu, 8}, 0, false);
  fault("__aeabi_memset4", {0xfffffffcu, 8, 1}, 0, true);
  auto guard = p + 4096;
  REQUIRE(AddressSpace::get().protect(guard, 4096, kProtNone) == 0);
  fault("__aeabi_memmove8", {p, guard, 8}, guard, false);
  fault("__aeabi_memclr8", {guard, 8}, guard, true);
  fault("memmove", {p, guard, 8}, guard, false);
  fault("memset", {guard, 1, 8}, guard, true);
  REQUIRE(AddressSpace::get().protect(guard, 4096, kProtRead | kProtWrite) == 0);
}

TEST_CASE("A32 HLE literal branches preserve conditions and interworking") {
  auto& thread = GuestThread::adopt_current();
  constexpr std::array arm{0xe3a00017u, 0xe12fff1eu};  // mov r0,#23 / bx lr
  constexpr std::array thumb{0x4770202au};            // movs r0,#42 / bx lr
  const auto target = static_cast<std::uint32_t>(hle::code_stub(arm, "ARM target"));
  const auto interwork = static_cast<std::uint32_t>(hle::code_stub(thumb, "Thumb target")) | 1u;
  const std::array tail{0xe51ff004u, target};
  const auto entry = hle::arm_branch_stub(tail, "ARM tail", 0);
  const auto check = [&](GuestAddr pc, std::uint32_t expected, std::uint32_t original) {
    const auto word = *g2h<const std::uint32_t>(pc);
    const auto displacement = std::int64_t{target} - static_cast<std::int64_t>(pc) - 8;
    if (displacement >= -33554432 && displacement < 33554432) {
      CHECK((word >> 24) == expected);
      CHECK((static_cast<std::uint32_t>(displacement / 4) & 0xffffff) == (word & 0xffffff));
    } else {
      CHECK(word == original);
    }
  };
  check(entry, 0xea, tail[0]);
  CHECK(thread.call(entry, {0}) == 23);
  const std::array conditional{0xe3500007u, 0x859ff004u, 0xe3a00009u, 0xe12fff1eu, target};
  const auto branch = hle::arm_branch_stub(conditional, "ARM conditional", 1);
  check(branch + 4, 0x8a, conditional[1]);
  CHECK(thread.call(branch, {7}) == 9);
  CHECK(thread.call(branch, {8}) == 23);
  CHECK(thread.call(branch, {0xffffffffu}) == 23);

  const std::array indirect{0xe51ff004u, interwork};
  const auto other = hle::arm_branch_stub(indirect, "Thumb interwork", 0);
  CHECK(*g2h<const std::uint32_t>(other) == indirect[0]);
  CHECK(thread.call(other, {0}) == 42);
  const std::array internal{0xe51ff004u, target, interwork};
  const auto unlinked = hle::arm_branch_stub(internal, "Non-final literal", 0);
  CHECK(*g2h<const std::uint32_t>(unlinked) == internal[0]);
  CHECK(thread.call(unlinked, {0}) == 23);
  // Reject a final literal outside the page payload before allocating a stub.
  std::array<std::uint32_t, (4096 - 256) / 4 + 1> oversized{};
  CHECK_THROWS_AS(hle::arm_branch_stub(oversized, "oversized", 0), std::runtime_error);
}

TEST_CASE("A32 ISO memory imports retain r0 and compare both sides of the eight-byte cutoff") {
  auto& thread = GuestThread::adopt_current();
  test::LowMemory32 memory(true);
  auto* a = memory.at<unsigned char>(67);
  auto* b = memory.at<unsigned char>(525);
  const auto d = h2g32(a), s = h2g32(b);
  const auto copy = library().find_symbol("memcpy"), move = library().find_symbol("memmove");
  const auto fill = library().find_symbol("memset"), compare = library().find_symbol("memcmp");
  REQUIRE(copy);
  REQUIRE(move);
  REQUIRE(fill);
  REQUIRE(compare);
  for (auto n : {0u, 1u, 4u, 7u, 8u, 9u, 16u, 127u, 256u}) {
    CAPTURE(n);
    for (unsigned i = 0; i < n; ++i) b[i] = static_cast<unsigned char>(i);
    std::memset(a - 1, 0xcc, n + 4);
    REQUIRE(thread.call(copy, {d, s, n}) == d);
    CHECK(std::memcmp(a, b, n) == 0);
    CHECK(thread.call(compare, {d, s, n}) == 0);
    CHECK(a[-1] == 0xcc);
    CHECK(a[n] == 0xcc);
    if (n) {
      a[n - 1] ^= 0x80;
      const auto diff = static_cast<std::int32_t>(thread.call(compare, {d, s, n}));
      CHECK((a[n - 1] > b[n - 1] ? diff > 0 : diff < 0));
      a[n - 1] ^= 0x80;
    }
    CHECK(thread.call(move, {d + 2, d, n}) == d + 2);
    CHECK(std::memcmp(a + 2, b, n) == 0);
    CHECK(thread.call(move, {d, d + 2, n}) == d);
    CHECK(std::memcmp(a, b, n) == 0);
    CHECK(thread.call(fill, {d, 0x134, n}) == d);
    CHECK(std::all_of(a, a + n, [](auto x) { return x == 0x34; }));
    CHECK(a[-1] == 0xcc);
    CHECK(a[n + 2] == 0xcc);
  }
}

TEST_CASE("A32 string benchmark through guest imports" * doctest::skip()) {
  test::LowMemory32 memory(true);
  auto& lib = library();
  test::memory_imports::benchmark_strings<std::uint32_t>(GuestThread::adopt_current(), memory.address,
      [&](const char* name) { return lib.find_symbol(name); });
}

TEST_CASE("A32 heap imports preserve cold and diagnostic fallback and the guest allocation contract") {
  auto& thread = GuestThread::adopt_current();
  const auto* check = environment::getenv("VENTURE_HEAP_CHECK");
  const bool fast = !check || !*check || *check == '0';
  const auto& allocate = function("malloc");
  const auto& release = function("free");
  REQUIRE(allocate.try_handler);
  REQUIRE(release.try_handler);
  CHECK(function("posix_memalign").execution == hle::Execution::RunLoop);

  // Use a separate host thread so the parent's allocator and recent-free
  // ring survive the test. A real fallback must complete the call just once.
  std::jthread worker([&] {
    GuestThread child(41278);
    child.attach_to_current_host_thread();
    guest_heap::release_thread();
    std::uint32_t regs[16]{93, 0x12345678};
    hle::CallContext ctx(child, child.cpu(), allocate, hle::Registers(regs));
    CHECK_FALSE(allocate.try_handler(ctx));
    CHECK(regs[0] == 93);
    CHECK(regs[1] == 0x12345678);
    auto p = child.call(allocate.thunk, {93});
    CHECK(p != 0);
    CHECK(guest_heap::thread_ready() == fast);
    child.call(release.thunk, {p});
    guest_heap::release_thread();
    CHECK_FALSE(allocate.try_handler(ctx));
  });
  worker.join();

  auto attempt = [&](const char* name, std::uint32_t a, std::uint32_t b = 0) {
    CAPTURE(name);
    const auto& info = function(name);
    REQUIRE(info.execution == hle::Execution::InJit);
    REQUIRE(info.try_handler);
    std::uint32_t regs[16]{a, b, 0xabcd};
    hle::CallContext ctx(thread, thread.cpu(), info, hle::Registers(regs));
    const auto done = info.try_handler(ctx);
    CHECK(done == fast);
    CHECK(regs[1] == b);
    CHECK(regs[2] == 0xabcd);
    if (!done) {
      CHECK(regs[0] == a);
      info.handler(ctx);
    }
    return regs[0];
  };
  thread.set_errno(42);
  auto p = attempt("calloc", 5, 17);
  REQUIRE(p);
  CHECK(p % 16 == 0);
  CHECK(attempt("malloc_usable_size", p) >= 85);
  CHECK(std::all_of(g2h<char>(p), g2h<char>(p) + 85, [](char c) { return c == 0; }));
  *g2h<int>(p) = 937;
  auto grown = attempt("realloc", p, 4096);
  REQUIRE(grown);
  CHECK(*g2h<int>(grown) == 937);
  CHECK(*thread.errno_location() == 42);
  CHECK(attempt("realloc", grown, UINT32_MAX) == 0);
  CHECK(*thread.errno_location() == err::kENOMEM);
  CHECK(*g2h<int>(grown) == 937);
  attempt("free", grown);
  CHECK(attempt("memalign", 24, 64) == 0);
  CHECK(*thread.errno_location() == err::kEINVAL);
  auto aligned = attempt("memalign", 128, 100);
  REQUIRE(aligned);
  CHECK(aligned % 128 == 0);
  attempt("free", aligned);
  CHECK(attempt("calloc", 65536, 65536) == 0);
  CHECK(*thread.errno_location() == err::kENOMEM);
  p = attempt("malloc", 48);
  REQUIRE(p);
  CHECK(attempt("realloc", p, 0) == 0);
  attempt("free", 0);

  test::LowMemory32 foreign;
  for (const auto* name : {"free", "realloc", "malloc_usable_size"}) {
    const auto& info = function(name);
    std::uint32_t regs[16]{std::uint32_t(foreign.address), 17};
    hle::CallContext ctx(thread, thread.cpu(), info, hle::Registers(regs));
    CHECK_FALSE(info.try_handler(ctx));
    CHECK(regs[0] == foreign.address);
    CHECK(regs[1] == 17);
  }
}

TEST_CASE("A32 qsort matches host comparator order, equal records and guard bytes") {
  auto& thread = GuestThread::adopt_current();
  const auto sort = library().find_symbol("qsort");
  REQUIRE(sort);
  const auto handlers = hle::registered_functions();
  const auto host = std::find_if(handlers.rbegin(), handlers.rend(),
      [](const auto& h) { return h.library == "libc.so" && h.name == "qsort"; });
  REQUIRE(host != handlers.rend());
  REQUIRE(host->a32);
  CHECK(sort != host->thunk);
  test::LowMemory32 memory(true), code(false, true);
  const std::uint32_t trace[]{
      0xe59fc020, 0xe59c3000,             // ip = &cursor, r3 = *ip
      0xe4830004, 0xe4831004, 0xe58c3000, // append both addresses and save cursor
      0xe5902000, 0xe5913000, 0xe0420003, // compare signed keys
      0xe3a01000, 0xe12fff1e,             // clobber r1, bx lr
      static_cast<std::uint32_t>(memory.address)};
  constexpr std::uint16_t thumb[]{0x6802, 0x680b, 0x1ad0, 0x4770};
  constexpr std::uint32_t bytes[]{0xe5d02000, 0xe5d13000, 0xe0420003, 0xe12fff1e};
  std::memcpy(code.at<void>(), trace, sizeof(trace));
  std::memcpy(code.at<void>(128), thumb, sizeof(thumb));
  std::memcpy(code.at<void>(256), bytes, sizeof(bytes));
  auto& cursor = *memory.at<std::uint32_t>();
  const auto log = memory.address + 32768;
  for (unsigned step : {3u, 4u, 8u, 12u, 16u, 20u, 32u, 64u, 128u, 256u, 260u}) {
    for (unsigned n : {0u, 1u, 2u, 3u, 6u, 17u, 64u, 65u}) {
      CAPTURE(step);
      CAPTURE(n);
      std::array<unsigned char, 17200> input{};
      const bool packed = step == 3;
      const unsigned offset = packed ? 9 : 8;
      for (unsigned i = 0; i < input.size(); ++i) input[i] = static_cast<unsigned char>(i * 37);
      for (unsigned i = 0; i < n; ++i) {
        const auto key = std::int32_t((i * 19 + i / 7) % 11) - 5;
        std::memcpy(input.data() + offset + i * step, &key, packed ? 1 : sizeof(key));
      }
      auto* data = memory.at<unsigned char>(64);
      const auto invoke = [&](GuestAddr target, GuestAddr comparator) {
        cursor = static_cast<std::uint32_t>(log);
        std::memcpy(data, input.data(), input.size());
        thread.call(target, {memory.address + 64 + offset, n, step, comparator});
      };
      const auto cmp = code.address + (packed ? 256 : 0);
      invoke(host->thunk, cmp);
      auto expected = input;
      std::memcpy(expected.data(), data, expected.size());
      const auto end = cursor;
      REQUIRE(end >= log);
      REQUIRE(end <= log + 16384);
      if (!packed && n > 1) REQUIRE(end > log);
      const auto length = static_cast<std::size_t>(end - log);
      REQUIRE(length % 8 == 0);
      std::vector<unsigned char> order(length);
      if (length) {
        std::memcpy(order.data(), memory.at<void>(32768), length);
        std::memset(memory.at<void>(32768), 0, length);
      }
      invoke(sort, cmp);
      REQUIRE(cursor == end);
      if (length) REQUIRE(std::memcmp(order.data(), memory.at<void>(32768), length) == 0);
      REQUIRE(std::memcmp(expected.data(), data, expected.size()) == 0);
      if (!packed) {
        invoke(sort, code.address + 129);
        REQUIRE(std::memcmp(expected.data(), data, expected.size()) == 0);
      }
    }
  }
  // No comparator or input access for an empty range or zero-size records.
  thread.call(sort, {0, 0, 4, 0});
  thread.call(sort, {0, 1, 4, 0});
  thread.call(sort, {0, UINT32_MAX, 0, 0});
}

TEST_CASE("A32 qsort benchmark through guest imports" * doctest::skip()) {
  auto& thread = GuestThread::adopt_current();
  const auto sort = library().find_symbol("qsort");
  REQUIRE(sort);
  const auto handlers = hle::registered_functions();
  const auto host = std::find_if(handlers.rbegin(), handlers.rend(),
      [](const auto& h) { return h.library == "libc.so" && h.name == "qsort"; });
  REQUIRE(host != handlers.rend());
  test::LowMemory32 memory(true), code(false, true);
  constexpr std::uint32_t arm[]{0xe5902000, 0xe5913000, 0xe0420003, 0xe12fff1e};
  constexpr std::uint16_t thumb[]{0x6802, 0x680b, 0x1ad0, 0x4770};
  std::memcpy(code.at<void>(), arm, sizeof(arm));
  std::memcpy(code.at<void>(128), thumb, sizeof(thumb));
  for (bool compact : {false, true}) {
    const auto cmp = code.address + (compact ? 129 : 0);
    for (unsigned step : {4u, 16u, 20u, 32u, 64u, 128u, 256u, 260u}) {
      for (unsigned n : {8u, 64u, 512u}) {
        const unsigned batches = std::min(2048u, 65536u / step) / n;
        if (!batches) continue;
        const unsigned count = batches * n;
        const unsigned words = step / 4;
        std::vector<std::uint32_t> input(count * words);
        for (unsigned i = 0; i < count; ++i) {
          input[i * words] = ((i * 2654435761u) >> 16) % n;
          for (unsigned j = 1; j < words; ++j) input[i * words + j] = i * words + j;
        }
        auto* data = memory.at<std::uint32_t>();
        const auto run = [&](GuestAddr target, const char* label) {
          std::copy(input.begin(), input.end(), data);
          thread.call(target, {memory.address, n, step, cmp});
          std::copy(input.begin(), input.end(), data);
          const auto start = std::chrono::steady_clock::now();
          const auto cpu = platform::thread_cpu_time_ns();
          for (unsigned i = 0; i < count; i += n)
            thread.call(target, {memory.address + i * step, n, step, cmp});
          const auto end = platform::thread_cpu_time_ns();
          const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
          bool ordered = true;
          for (unsigned i = 1; i < count; ++i)
            if (i % n && data[(i - 1) * words] > data[i * words]) ordered = false;
          REQUIRE(ordered);
          std::printf("QSORT32 %s %s %u %u %u %.3f %.3f\n", compact ? "thumb" : "arm", label,
                      step, n, batches, elapsed.count() / batches,
                      cpu >= 0 && end >= cpu ? double(end - cpu) / batches : -1.0);
        };
        run(host->thunk, "host");
        const std::vector<std::uint32_t> expected(data, data + input.size());
        run(sort, "import");
        REQUIRE(std::equal(expected.begin(), expected.end(), data));
      }
    }
  }
}

TEST_CASE("A32 heap benchmark through guest imports" * doctest::skip()) {
  auto& thread = GuestThread::adopt_current();
  test::LowMemory32 code(false, true);
  // Keep the loop and both imports in guest code. Return the number of
  // iterations left on failure, so a refused allocation cannot look fast.
  constexpr std::uint32_t loop[] = {
      0xe92d41f0, 0xe1a04000, 0xe1a05001,  // push {r4-r8,lr}; save allocate and free
      0xe1a06002, 0xe1a07003,              // save iteration count and byte size
      0xe1a00007, 0xe3a01001, 0xe12fff34,  // loop: r0 = bytes; r1 = 1; blx r4
      0xe3500000, 0x0a000003,              // cmp r0,#0; beq done
      0xe5c06000, 0xe12fff35,              // strb r6,[r0]; blx r5
      0xe2566001, 0x1afffff6,              // subs r6,r6,#1; bne loop
      0xe1a00006, 0xe8bd81f0};             // done: mov r0,r6; pop {r4-r8,pc}
  std::memcpy(code.at<void>(), loop, sizeof(loop));
  const auto release = library().find_symbol("free");
  REQUIRE(release);
  for (const char* name : {"malloc", "calloc"}) {
    const auto allocate = library().find_symbol(name);
    REQUIRE(allocate);
    for (auto bytes : {64u, 2048u}) {
      constexpr unsigned iterations = 100000;
      REQUIRE(thread.call(code.address, {allocate, release, 256, bytes}) == 0);
      const auto start = std::chrono::steady_clock::now();
      const auto cpu = platform::thread_cpu_time_ns();
      const auto remaining = thread.call(code.address, {allocate, release, iterations, bytes});
      const auto end_cpu = platform::thread_cpu_time_ns();
      const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
      REQUIRE(remaining == 0);
      const double per_pair = cpu >= 0 && end_cpu >= cpu ? double(end_cpu - cpu) / iterations : -1.0;
      std::printf("A32 heap %s bytes=%u iterations=%u ns_per_pair=%.3f cpu_ns_per_pair=%.3f\n",
                  name, bytes, iterations, ns / iterations, per_pair);
    }
  }
}

TEST_CASE("A32 memory benchmark through guest imports" * doctest::skip()) {
  auto& thread = GuestThread::adopt_current();
  test::LowMemory32 memory(true), code(false, true);
  const auto& loop = test::memory_imports::loop32;
  std::memcpy(code.at<void>(), loop.data(), sizeof(loop));
  auto* args = memory.at<std::uint32_t>();
  auto* src = memory.at<unsigned char>(4096);
  auto* dest = memory.at<unsigned char>(16384);
  std::memset(src, 0x34, 4096);
  constexpr unsigned iterations = 100000;
  auto sample = [&](const char* name, unsigned size, unsigned second, unsigned third, unsigned char expected) {
    const auto fn = library().find_symbol(name);
    REQUIRE(fn);
    std::memset(dest - 1, 0xca, size + 2);
    args[0] = h2g32(dest); args[1] = second; args[2] = third;
    const bool comparing = std::strcmp(name, "memcmp") == 0;
    if (comparing) std::memcpy(dest, src, size);
    const auto returned = comparing ? 0u : args[0];
    REQUIRE(thread.call(code.address, {memory.address, fn, 128}) == returned);
    const auto start = std::chrono::steady_clock::now();
    const auto cpu = platform::thread_cpu_time_ns();
    const auto result = thread.call(code.address, {memory.address, fn, iterations});
    const auto end_cpu = platform::thread_cpu_time_ns();
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    const auto per_call = cpu >= 0 && end_cpu >= cpu ? double(end_cpu - cpu) / iterations : -1.0;
    std::printf("A32 %s %u iterations=%u ns_per_call=%.3f cpu_ns_per_call=%.3f\n", name, size, iterations, ns / iterations, per_call);
    CHECK(result == returned);
    CHECK(std::all_of(dest, dest + size, [=](auto x) { return x == expected; }));
    CHECK(dest[-1] == 0xca);
    CHECK(dest[size] == 0xca);
  };
  for (unsigned n : {8u, 9u, 16u, 32u, 96u, 256u, 1024u, 4096u}) {
    sample("memcpy", n, h2g32(src), n, 0x34);
    sample("memcmp", n, h2g32(src), n, 0x34);
  }
  for (unsigned n : {16u, 96u, 4096u}) {
    sample("memmove", n, h2g32(src), n, 0x34);
    sample("memset", n, 0x12, n, 0x12);
    sample("__aeabi_memcpy", n, h2g32(src), n, 0x34);
    sample("__aeabi_memmove4", n, h2g32(src), n, 0x34);
    sample("__aeabi_memset", n, n, 0x12, 0x12);
    sample("__aeabi_memclr8", n, n, 0, 0);
  }
}

TEST_CASE("A32 string searches stop at a match and fault at the next required byte") {
  test::LowMemory32 memory(true);
  const auto guard = static_cast<std::uint32_t>(memory.address + kGuestPageSize);
  const auto a = guard - 65;
  const auto b = static_cast<std::uint32_t>(guard + 2 * kGuestPageSize - 31);
  REQUIRE(AddressSpace::get().protect(guard, kGuestPageSize, kProtNone) == 0);
  std::memset(g2h(a), 'A', 65);
  std::memset(g2h(b), 'a', 66);
  CHECK(call("strnlen", {guard, 0}) == 0);
  CHECK(call("strnlen", {a, 65}) == 65);
  CHECK(call("strncasecmp", {a, b, 65}) == 0);
  CHECK(call("strncmp", {guard, guard, 0}) == 0);
  const auto fault = [&](const char* op, std::initializer_list<std::uint32_t> args) {
    CAPTURE(op);
    try {
      call(op, args);
      FAIL("expected a guest string fault");
    } catch (const hle::MemoryFault& f) {
      CHECK(f.address == guard);
      CHECK_FALSE(f.write);
      CHECK_FALSE(f.bus);
    }
  };
  fault("strnlen", {a, 66});
  fault("strchr", {a, 'Z'});
  fault("strchrnul", {a, 'Z'});
  fault("strcasecmp", {a, b});
  *g2h<unsigned char>(guard - 1) = 0xfe;
  CHECK(call("strchr", {a, 0x1fe}) == guard - 1);
  CHECK(call("strncasecmp", {a, b, 66}) == 0xfe - 'a');
  *g2h<unsigned char>(guard - 1) = 0;
  CHECK(call("strnlen", {a, UINT32_MAX}) == 64);
  CHECK(call("strchr", {a, 'Z'}) == 0);
  CHECK(call("strchr", {a, 0}) == guard - 1);
  CHECK(call("strchrnul", {a, 'Z'}) == guard - 1);
  REQUIRE(AddressSpace::get().protect(guard, kGuestPageSize, kProtRead | kProtWrite) == 0);
}

TEST_CASE("A32 bounded string operations preserve byte offsets, counts and padding") {
  test::LowMemory32 memory;
  auto* text = memory.at<char>(4096 - 15);
  auto* folded = memory.at<char>(8192 - 19);
  auto* key = memory.at<char>(12288 - 2);
  const auto a = h2g32(text), b = h2g32(folded), k = h2g32(key);
  std::memset(text, 'A', 1100);
  std::memset(folded, 'a', 1100);
  text[0] = 'Q';
  folded[0] = 'q';
  text[1100] = folded[1100] = 0;
  text[16] = 'B';
  folded[16] = 'c';
  std::strcpy(key, "aBa");
  CHECK(call("strncasecmp", {a, b, 16}) == 0);
  CHECK(call("strncasecmp", {a, b, 17}) == UINT32_MAX);
  CHECK(call("strcasestr", {a, k}) == a + 15);
  CHECK(call("strrchr", {a, 'Q'}) == a);
  CHECK(call("strchrnul", {a, 'Z'}) == a + 1100);
  CHECK(call("strnlen", {a, 17}) == 17);
  CHECK(call("strcspn", {a, k}) == 16);
  folded[16] = 'b';
  CHECK(call("strcasecmp", {a, b}) == 0);
  auto* out = memory.at<char>(14000);
  std::memset(out, '!', 8);
  CHECK(call("stpncpy", {h2g32(out), k, 7}) == h2g32(out + 3));
  CHECK(std::memcmp(out, "aBa\0\0\0\0!", 8) == 0);
  // The first match is in the second page of the set. Later matches
  // use the prefix on its first page, then B stops the scan.
  std::strcpy(key, "AaQ");
  CHECK(call("strspn", {a, k}) == 16);
  CHECK(call("strcspn", {a, k}) == 0);
  CHECK(call("strpbrk", {a, k}) == a);
}
TEST_CASE("A32 pthread imports preserve handles, initialization and key generations") {
  test::LowMemory32 memory(true);
  auto& thread = GuestThread::adopt_current();
  test::pthread_imports::check(thread, library(), memory.address, true);
  // Direct dispatch through FakeCpu32 has no borrowed JIT register array.
  CHECK(call("pthread_self", {}) == thread.pthread_self);
  CHECK(call("pthread_getspecific", {UINT32_MAX}) == 0);
}
TEST_CASE("A32 pthread lookup benchmark" * doctest::skip()) {
  test::LowMemory32 memory(true);
  test::pthread_imports::benchmark(GuestThread::adopt_current(), library(), memory.address, true);
}

TEST_CASE("A32 pthread wire sizes, static types and live owner indices") {
  test::LowMemory32 memory;
  auto p = h2g32(memory.at<void>());
  auto* words = memory.at<std::uint32_t>();
  words[1] = 0xdeadbeef;
  CHECK(call("pthread_mutex_init", {p, 0}) == 0);
  CHECK(words[1] == 0xdeadbeef);
  for (auto type : {0u, 0x4000u, 0x8000u}) {
    words[0] = type;
    REQUIRE(call("pthread_mutex_lock", {p}) == 0);
    CHECK((words[0] >> 16) == GuestThread::current()->mutex_owner_index());
    CHECK(call("pthread_mutex_trylock", {p}) == (type == 0x4000 ? 0 : err::kEBUSY));
    if (type == 0x4000) {
      CHECK((words[0] & 0x1ffc) == 4);
      CHECK(call("pthread_mutex_unlock", {p}) == 0);
    }
    CHECK(call("pthread_mutex_unlock", {p}) == 0);
    CHECK(words[0] == type);
    CHECK(words[1] == 0xdeadbeef);
  }
  CHECK(call("pthread_cond_init", {p, 0}) == 0);
  CHECK(call("pthread_cond_signal", {p}) == 0);
  CHECK(words[0] == 4); CHECK(words[1] == 0xdeadbeef);
  CHECK(call("sem_init", {p, 0, 1}) == 0);
  CHECK(call("sem_wait", {p}) == 0);
  CHECK(call("sem_trywait", {p}) == UINT32_MAX);
  CHECK(*GuestThread::current()->errno_location() == err::kEAGAIN);
  CHECK(call("sem_post", {p}) == 0); CHECK(words[1] == 0xdeadbeef);
  words[6] = 0xdeadbeef;
  CHECK(call("pthread_attr_init", {p}) == 0);
  CHECK(words[2] == 1024 * 1024); CHECK(words[3] == 4096); CHECK(words[6] == 0xdeadbeef);
  words[9] = 0xdeadbeef;
  CHECK(call("pthread_attr_getstacksize", {p, p + 32}) == 0);
  CHECK(words[8] == 1024 * 1024); CHECK(words[9] == 0xdeadbeef);
  words[10] = 0xdeadbeef;
  CHECK(call("pthread_rwlock_init", {p, 0}) == 0);
  CHECK(call("pthread_rwlock_rdlock", {p}) == 0);
  CHECK(call("pthread_rwlock_rdlock", {p}) == 0);
  CHECK(call("pthread_rwlock_unlock", {p}) == 0);
  CHECK(call("pthread_rwlock_unlock", {p}) == 0);
  CHECK(words[10] == 0xdeadbeef);
}
TEST_CASE("A32 pthread fast handlers complete nonblocking operations and decline waits without side effects") {
  auto& thread = GuestThread::adopt_current();
  test::LowMemory32 memory(true);
  auto* words = memory.at<std::uint32_t>();
  const auto p = h2g32(words);
  std::fill_n(words, 11, 0u);
  auto attempt = [&](const char* name, bool completed, std::uint32_t expected = 0) {
    CAPTURE(name);
    const auto& info = function(name);
    REQUIRE(info.execution == hle::Execution::InJit);
    REQUIRE(info.try_handler);
    std::uint32_t registers[16]{p, 0x12345678};
    hle::CallContext ctx(thread, thread.cpu(), info, hle::Registers(registers));
    const bool done = info.try_handler(ctx);
    CHECK(done == completed);
    CHECK(registers[0] == (completed ? expected : p));
    CHECK(registers[1] == 0x12345678);
  };
  if (environment::getenv("VENTURE_TRACE_A32_HLE")) {
    attempt("pthread_cond_signal", false);
    CHECK(words[0] == 0);
    return;
  }
  words[1] = 0xdeadbeef;
  words[0] = UINT32_MAX - 1;  // sequence wraps, preserving the monotonic clock bit
  attempt("pthread_cond_signal", true);
  CHECK(words[0] == 2);
  attempt("pthread_cond_broadcast", true);
  CHECK(words[0] == 6);
  words[0] = 0;
  thread.set_errno(123);
  attempt("sem_wait", false);
  CHECK(words[0] == 0);
  CHECK(*thread.errno_location() == 123);
  attempt("sem_trywait", true, UINT32_MAX);
  CHECK(*thread.errno_location() == err::kEAGAIN);
  attempt("sem_post", true);
  CHECK(words[0] == 1);
  attempt("sem_wait", true);
  CHECK(words[0] == 0);
  words[0] = INT32_MAX;
  attempt("sem_post", true, UINT32_MAX);
  CHECK(*thread.errno_location() == err::kEOVERFLOW);
  CHECK(words[0] == INT32_MAX);
  CHECK(words[1] == 0xdeadbeef);
  words[0] = words[1] = 0;
  words[10] = 0xcafef00d;
  attempt("pthread_rwlock_rdlock", true);
  attempt("pthread_rwlock_wrlock", false);
  attempt("pthread_rwlock_trywrlock", true, err::kEBUSY);
  CHECK(words[0] == 1);
  attempt("pthread_rwlock_unlock", true);
  attempt("pthread_rwlock_wrlock", true);
  const auto owner = std::uint32_t(thread.mutex_owner_index()) << 16;
  CHECK(words[2] == owner);
  attempt("pthread_rwlock_rdlock", false);
  attempt("pthread_rwlock_tryrdlock", true, err::kEBUSY);
  CHECK(words[0] == UINT32_MAX);
  words[2] = 0;
  attempt("pthread_rwlock_unlock", true, err::kEPERM);
  CHECK(words[0] == UINT32_MAX);
  words[2] = owner;
  attempt("pthread_rwlock_unlock", true);
  CHECK(words[0] == 0);
  CHECK(words[2] == 0);
  words[0] = UINT32_MAX - 1;
  attempt("pthread_rwlock_rdlock", false);
  attempt("pthread_rwlock_tryrdlock", true, err::kEAGAIN);
  CHECK(words[0] == UINT32_MAX - 1);
  CHECK(words[1] == 0);
  CHECK(words[3] == 0);
  CHECK(words[10] == 0xcafef00d);
}
TEST_CASE("A32 pthread signal wakes one condition waiter and broadcast wakes the rest") {
  auto& thread = GuestThread::adopt_current();
  test::LowMemory32 memory;
  auto* words = memory.at<std::uint32_t>();
  const auto cond = h2g32(words), mutex = cond + 4;
  words[0] = words[1] = 0;
  const auto lock = library().find_symbol("pthread_mutex_lock");
  const auto wait = library().find_symbol("pthread_cond_timeout_np");
  const auto unlock = library().find_symbol("pthread_mutex_unlock");
  const auto signal = library().find_symbol("pthread_cond_signal");
  const auto broadcast = library().find_symbol("pthread_cond_broadcast");
  std::atomic<unsigned> finished = 0;
  std::array<std::jthread, 3> workers;
  for (auto& worker : workers) worker = std::jthread([&] {
    auto& t = GuestThread::adopt_current();
    CHECK(t.call(lock, {mutex}) == 0);
    CHECK(t.call(wait, {cond, mutex, test::hang_timeout_ms}) == 0);
    CHECK(t.call(unlock, {mutex}) == 0);
    ++finished;
  });
  auto waiting = [&] {
    auto all = futex_wait_snapshot();
    return std::count_if(all.begin(), all.end(), [&](const auto& w) { return w.address == cond && !w.woken; });
  };
  CHECK(test::wait_until([&] { return waiting() == 3; }));
  CHECK(thread.call(signal, {cond}) == 0);
  CHECK(test::wait_until([&] { return finished.load() == 1; }));
  CHECK(waiting() == 2);
  CHECK(thread.call(broadcast, {cond}) == 0);
  for (auto& worker : workers) worker.join();
  CHECK(finished.load() == 3);
  CHECK(words[0] == 8);
  CHECK(words[1] == 0);
}
TEST_CASE("A32 pthread unlock and semaphore post resume blocked guest calls") {
  auto& thread = GuestThread::adopt_current();
  test::LowMemory32 memory;
  auto* words = memory.at<std::uint32_t>();
  const auto object = h2g32(words), deadline = object + 48;
  for (bool rw : {false, true}) {
    CAPTURE(rw);
    std::fill_n(words, 11, 0u);
    const auto wait = library().find_symbol(rw ? "pthread_rwlock_timedrdlock" : "sem_timedwait");
    const auto release = library().find_symbol(rw ? "pthread_rwlock_unlock" : "sem_post");
    const auto address = object + (rw ? 4 : 0);
    if (rw) REQUIRE(thread.call(library().find_symbol("pthread_rwlock_wrlock"), {object}) == 0);
    REQUIRE(call("clock_gettime", {0, deadline}) == 0);
    words[12] += test::hang_timeout.count();
    std::jthread worker([&] {
      auto& t = GuestThread::adopt_current();
      CHECK(t.call(wait, {object, deadline}) == 0);
      if (rw) CHECK(t.call(release, {object}) == 0);
    });
    CHECK(test::wait_until([&] {
      auto all = futex_wait_snapshot();
      return std::any_of(all.begin(), all.end(), [&](const auto& w) { return w.address == address && !w.woken; });
    }));
    CHECK(thread.call(release, {object}) == 0);
    worker.join();
    CHECK(words[0] == 0);
    CHECK(words[1] == unsigned(rw));
    CHECK(words[2] == 0);
    CHECK(words[3] == 0);
  }
}
TEST_CASE("A32 guest loops use the registered pthread and semaphore imports") {
  auto& thread = GuestThread::adopt_current();
  test::LowMemory32 memory(true), code(false, true);
  // ARM (object, first, second, count). OR the status from every call into r8.
  constexpr std::uint32_t loop[]{
      0xe92d41f0,                         // push {r4-r8, lr}
      0xe1a04000, 0xe1a05001, 0xe1a06002, 0xe1a07003, // save r0-r3 in r4-r7
      0xe3a08000,                         // mov r8, #0
      0xe1a00004, 0xe12fff35, 0xe1888000, // mov r0, r4 / blx r5 / orr r8, r8, r0
      0xe1a00004, 0xe12fff36, 0xe1888000, // mov r0, r4 / blx r6 / orr r8, r8, r0
      0xe2577001, 0x1afffff7,             // subs r7, r7, #1 / bne first
      0xe1a00008, 0xe8bd81f0};            // mov r0, r8 / pop {r4-r8, pc}
  std::memcpy(code.at<void>(), loop, sizeof(loop));
  auto* words = memory.at<std::uint32_t>();
  auto pair = [&](const char* first, const char* second, unsigned size, std::uint32_t initial, unsigned step = 0) {
    const auto a = library().find_symbol(first), b = library().find_symbol(second);
    REQUIRE(a);
    REQUIRE(b);
    std::fill_n(words, size, 0u);
    words[0] = initial;
    words[size] = 0xdeadbeef;
    const bool tracing = environment::getenv("VENTURE_TRACE_A32_HLE") != nullptr;
    const unsigned warmup = tracing ? 1 : 128, iterations = tracing ? 2 : 200000;
    REQUIRE(thread.call(code.address, {memory.address, a, b, warmup}) == 0);
    const auto start = std::chrono::steady_clock::now();
    const auto cpu = platform::thread_cpu_time_ns();
    const auto result = thread.call(code.address, {memory.address, a, b, iterations});
    const auto end_cpu = platform::thread_cpu_time_ns();
    const auto cpu_per_pair = cpu >= 0 && end_cpu >= cpu ? double(end_cpu - cpu) / iterations : -1.0;
    const auto ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    std::printf("A32 %s + %s iterations=%u ns_per_pair=%.3f cpu_ns_per_pair=%.3f\n",
                first, second, iterations, ns / iterations, cpu_per_pair);
    CHECK(result == 0);
    CHECK(words[0] == initial + (warmup + iterations) * step);
    CHECK(words[size] == 0xdeadbeef);
  };
  pair("pthread_cond_signal", "pthread_cond_broadcast", 1, 2, 8);
  pair("sem_post", "sem_wait", 1, 0);
  pair("sem_post", "sem_trywait", 1, 0);
  pair("pthread_rwlock_rdlock", "pthread_rwlock_unlock", 10, 0);
  pair("pthread_rwlock_wrlock", "pthread_rwlock_unlock", 10, 0);
  pair("pthread_mutex_lock", "pthread_mutex_unlock", 1, 0x4000);
}
TEST_CASE("A32 pthread_create with an explicit real-time policy starts the thread as 32-bit bionic does") {
  // FMOD (Unity 5 games such as CubeyTube) starts its mixer with SCHED_FIFO; 32-bit bionic only warns.
  test::LowMemory32 memory, code(false, true);
  // ARM: ldr r1,[r0]; add r1,r1,#1; str r1,[r0]; mov r0,#0; bx lr.
  const std::uint32_t body[]{0xe5901000, 0xe2811001, 0xe5801000, 0xe3a00000, 0xe12fff1e};
  std::memcpy(code.at<void>(), body, sizeof(body));
  auto p = h2g32(memory.at<void>());
  auto* words = memory.at<std::uint32_t>();
  const auto attr = p, handle = p + 64, param = p + 96, counter = p + 128;
  words[32] = 0;
  REQUIRE(call("pthread_attr_init", {attr}) == 0);
  REQUIRE(call("pthread_attr_setinheritsched", {attr, 0}) == 0);
  REQUIRE(call("pthread_attr_setschedpolicy", {attr, 1}) == 0);
  words[24] = 94;
  REQUIRE(call("pthread_attr_setschedparam", {attr, param}) == 0);
  REQUIRE(call("pthread_create", {handle, attr, std::uint32_t(code.address), counter}) == 0);
  CHECK(call("pthread_join", {words[16], 0}) == 0);
  CHECK(words[32] == 1);
  REQUIRE(call("pthread_attr_setschedpolicy", {attr, 0}) == 0);
  CHECK(call("pthread_create", {handle, attr, std::uint32_t(code.address), counter}) == err::kEINVAL);
}
TEST_CASE("A32 LP32-only relative condition waits time out and reacquire the mutex") {
  test::LowMemory32 memory;
  auto base = h2g32(memory.at<void>());
  auto* words = memory.at<std::uint32_t>();
  const auto mutex = base, cond = base + 4, timeout = base + 8;
  words[0] = 0; words[1] = 0; words[2] = 0; words[3] = 2000000; words[4] = 0xdeadbeef;
  REQUIRE(call("pthread_mutex_lock", {mutex}) == 0);
  auto start = std::chrono::steady_clock::now();
  CHECK(call("pthread_cond_timedwait_relative_np", {cond, mutex, timeout}) == err::kETIMEDOUT);
  CHECK(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(2));
  CHECK((words[0] >> 16) == GuestThread::current()->mutex_owner_index());
  words[3] = 1000000000;
  CHECK(call("pthread_cond_timedwait_relative_np", {cond, mutex, timeout}) == err::kEINVAL);
  start = std::chrono::steady_clock::now();
  CHECK(call("pthread_cond_timeout_np", {cond, mutex, 2}) == err::kETIMEDOUT);
  CHECK(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(2));
  CHECK((words[0] >> 16) == GuestThread::current()->mutex_owner_index());
  CHECK(call("pthread_mutex_unlock", {mutex}) == 0);
  CHECK(words[0] == 0); CHECK(words[4] == 0xdeadbeef);
}
TEST_CASE("A32 time preserves the writable prefix of a split output on failure") {
  test::LowMemory32 memory;
  auto& thread = GuestThread::adopt_current();
  const auto time = library().find_symbol("time");
  REQUIRE(time);
  const auto guard = memory.address + kGuestPageSize;
  auto* out = memory.at<unsigned char>(kGuestPageSize - 2);
  out[0] = 0xa5;
  out[1] = 0x5a;
  REQUIRE(AddressSpace::get().protect(guard, kGuestPageSize, kProtNone) == 0);
  thread.set_errno(0);
  CHECK(thread.call(time, {guard - 2}) == UINT32_MAX);
  CHECK(*thread.errno_location() == err::kEFAULT);
  CHECK(out[0] == 0xa5);
  CHECK(out[1] == 0x5a);
  REQUIRE(AddressSpace::get().protect(guard, kGuestPageSize, kProtRead | kProtWrite) == 0);
  const auto now = thread.call(time, {guard - 2});
  std::uint32_t saved = 0;
  std::memcpy(&saved, out, sizeof(saved));
  CHECK(now == saved);
  CHECK(now != UINT32_MAX);
}
TEST_CASE("A32 syscall imports preserve errno and futex semantics") {
  test::LowMemory32 memory;
  auto& thread = GuestThread::adopt_current();
  test::syscall_imports::check(thread, library(), memory.address, true);
  // An inaccessible final stack word must decline without consuming the
  // call, even if the earlier arguments would already imply EAGAIN.
  const auto& info = function("syscall");
  REQUIRE(info.try_handler);
  std::array<std::uint32_t, 16> regs{240, static_cast<std::uint32_t>(memory.address), 0, 1};
  regs[13] = UINT32_MAX - 7;
  const auto saved = regs;
  hle::CallContext ctx(thread, thread.cpu(), info, hle::Registers(regs.data()));
  thread.set_errno(123);
  CHECK_FALSE(info.try_handler(ctx));
  CHECK(regs == saved);
  CHECK(*thread.errno_location() == 123);
}
TEST_CASE("A32 syscall read delivers a guest signal on the caller stack") {
  auto& owner = GuestThread::adopt_current();
  auto& lib = library();
  test::LowMemory32 memory;
  const auto syscall = lib.find_symbol("syscall");
  const auto fd = owner.call(lib.find_symbol("eventfd"), {0, 0});
  REQUIRE(fd != UINT32_MAX);
  const auto original_sp = owner.cpu().sp();
  const auto observed = memory.at<std::uint32_t>();
  observed[0] = observed[1] = 0;
  const std::array code{
      0xe59f3008u, 0xe5830000u, 0xe583d004u, 0xe12fff1eu, // ldr r3,[pc,#8] / save signal and SP / bx lr
      static_cast<std::uint32_t>(memory.address)};
  signals::Action action{hle::code_stub(code, "read signal"), 0, 4}, previous;
  REQUIRE(signals::set_action(10, &action, &previous) == 0);
  std::uint64_t old_mask{}, unblocked{};
  REQUIRE(signals::set_mask(owner, 2, &unblocked, &old_mask) == 0);
  bool parked = false;
  int sent = -1;
  std::jthread sender([&] {
    parked = test::wait_until([&] {
      const auto waiters = futex_wait_snapshot();
      return std::any_of(waiters.begin(), waiters.end(), [&](const auto& w) { return w.tid == owner.tid(); });
    });
    sent = signals::send_to_thread(owner.tid(), {10, -6, 0, 1});
    if (sent) owner.interrupt();
  });
  const auto result = owner.call(syscall, {3, fd, memory.address + 16, 8});
  sender.join();
  CHECK(signals::set_mask(owner, 2, &old_mask, nullptr) == 0);
  CHECK(signals::set_action(10, &previous, nullptr) == 0);
  CHECK(parked);
  CHECK(sent == 0);
  CHECK(result == UINT32_MAX);
  CHECK(*owner.errno_location() == err::kEINTR);
  CHECK(observed[0] == 10);
  CHECK(observed[1] >= owner.stack_base);
  CHECK(observed[1] < owner.stack_base + owner.stack_size);
  CHECK(owner.cpu().sp() == original_sp);
  CHECK(owner.call(syscall, {6, fd}) == 0);
}
TEST_CASE("A32 libc query benchmark" * doctest::skip()) {
  test::LowMemory32 memory;
  test::syscall_imports::benchmark(GuestThread::adopt_current(), library(), memory.address, true, true);
}
TEST_CASE("A32 syscall import benchmark" * doctest::skip()) {
  test::LowMemory32 memory;
  test::syscall_imports::benchmark(GuestThread::adopt_current(), library(), memory.address, true);
}
TEST_CASE("A32 syscall and SVC use ARM numbers, wire pointers and Linux error conventions") {
  library();
  auto& thread = GuestThread::adopt_current();
  auto& cpu = thread.cpu();
  CpuState32 saved(cpu);
  struct Restore { CpuState32& saved; Cpu& cpu; ~Restore() { saved.restore(cpu); } } restore{saved, cpu};
  test::LowMemory32 memory;
  auto p = h2g32(memory.at<void>());
  auto* words = memory.at<std::uint32_t>();
  std::memset(words, 0xa5, 4096);
  CHECK(call("syscall", {20}) == 1000);
  CHECK(call("syscall", {263, 1, p}) == 0);
  CHECK(words[1] < 1000000000); CHECK(words[2] == 0xa5a5a5a5);
  CHECK(call("syscall", {197, 1, p + 128}) == 0);
  CHECK(words[32 + 26] == 0xa5a5a5a5);
  CHECK(call("syscall", {6, UINT32_MAX}) == UINT32_MAX);
  CHECK(*thread.errno_location() == err::kEBADF);
  CHECK(call("syscall", {0xdead}) == UINT32_MAX);
  CHECK(*thread.errno_location() == err::kENOSYS);
  cpu.set_x(7, 224);
  thread.set_errno(123);
  linux_syscall32(thread);
  CHECK(cpu.x(0) == static_cast<unsigned>(thread.tid()));
  CHECK(*thread.errno_location() == 123);
  cpu.set_x(7, 263); cpu.set_x(0, 1); cpu.set_x(1, p + 16);
  linux_syscall32(thread);
  CHECK(cpu.x(0) == 0); CHECK(words[6] == 0xa5a5a5a5);
  CHECK(*thread.errno_location() == 123);
  cpu.set_x(7, 264); cpu.set_x(0, UINT32_MAX); cpu.set_x(1, p + 16);
  linux_syscall32(thread);
  CHECK(std::int32_t(cpu.x(0)) == -err::kEINVAL);
  CHECK(*thread.errno_location() == 123);
  cpu.set_x(7, 6); cpu.set_x(0, UINT32_MAX);
  linux_syscall32(thread);
  CHECK(std::int32_t(cpu.x(0)) == -err::kEBADF); CHECK(*thread.errno_location() == 123);
  auto mapped = call("syscall", {192, 0, 4096, 3, 0x22, UINT32_MAX, 0});
  REQUIRE(mapped != UINT32_MAX);
  CHECK(AddressSpace::get().is_guest_accessible(mapped, 4096, true));
  CHECK(call("syscall", {91, mapped, 4096}) == 0);
  CHECK(!AddressSpace::get().is_guest_accessible(mapped, 4096, false));
  // EABI rt_sigaction takes an eight-byte kernel sigset, never sizeof(sigset_t).
  CHECK(call("syscall", {174, 10, 0, 0, 4}) == UINT32_MAX);
  CHECK(*thread.errno_location() == err::kEINVAL);
}
TEST_CASE("A32 libstdc++ exports bionic's ARM names with 32-bit guard words") {
  auto& lib = libstdcpp();
  for (auto lp64 : {"_Znwm", "_Znam", "_ZdlPvm", "_ZnwmRKSt9nothrow_t", "_ZnamSt11align_val_t"})
    CHECK(lib.hle_symbol(lp64) == 0);
  for (auto name : {"__cxa_pure_virtual", "__cxa_deleted_virtual", "_ZnajRKSt9nothrow_t", "_ZdaPv",
                    "_ZdaPvRKSt9nothrow_t", "_ZdlPvSt11align_val_tRKSt9nothrow_t", "_ZdaPvjSt11align_val_t"})
    CHECK(function(name, lib).handler != hle::a32::diagnostic);
  test::LowMemory32 memory;
  const auto p = h2g32(memory.at<void>());
  auto* words = memory.at<std::uint32_t>();
  std::memset(words, 0xa5, 64);
  words[0] = 0;
  // ARM C++ ABI: compiled code tests bit 0 of the guard word; underway keeps it clear.
  CHECK(call(lib, "__cxa_guard_acquire", {p}) == 1);
  CHECK(words[0] != 0); CHECK((words[0] & 1) == 0);
  call(lib, "__cxa_guard_abort", {p});
  CHECK(words[0] == 0); CHECK(words[1] == 0xa5a5a5a5);
  REQUIRE(call(lib, "__cxa_guard_acquire", {p}) == 1);
  std::atomic<int> object{0}, initializers{0}, seen{0};
  std::vector<std::thread> waiters;
  for (int i = 0; i < 4; ++i)
    waiters.emplace_back([&] {
      if (call(lib, "__cxa_guard_acquire", {p})) initializers.fetch_add(1);
      if (object.load() == 42) seen.fetch_add(1);
    });
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  object = 42;
  call(lib, "__cxa_guard_release", {p});
  for (auto& t : waiters) t.join();
  CHECK(initializers == 0); CHECK(seen == 4);
  CHECK(words[0] == 1); CHECK(words[1] == 0xa5a5a5a5);
  CHECK(call(lib, "__cxa_guard_acquire", {p}) == 0);
  // operator new/delete in ARM's unsigned int size_t mangling.
  const auto block = call(lib, "_Znwj", {24});
  REQUIRE(block != 0);
  std::memset(g2h<void>(block), 0x5a, 24);
  call(lib, "_ZdlPvj", {block, 24});
  const auto nothrow = static_cast<std::uint32_t>(lib.hle_symbol("_ZSt7nothrow"));
  REQUIRE(nothrow != 0);
  const auto array = call(lib, "_ZnajRKSt9nothrow_t", {16, nothrow});
  REQUIRE(array != 0);
  call(lib, "_ZdaPvRKSt9nothrow_t", {array, nothrow});
  const auto aligned = call(lib, "_ZnwjSt11align_val_t", {64, 256});
  REQUIRE(aligned != 0); CHECK(aligned % 256 == 0);
  call(lib, "_ZdlPvjSt11align_val_t", {aligned, 64, 256});
}
TEST_CASE("A32 libc process, numeric, inet, syslog and mremap adapters keep ARM layouts") {
  test::LowMemory32 memory;
  const auto p = h2g32(memory.at<void>());
  auto* words = memory.at<std::uint32_t>();
  std::memset(words, 0xa5, 4096);
  auto& thread = GuestThread::adopt_current();
  // struct rusage: two 32-bit timevals and 14 longs, 72 bytes.
  CHECK(call("getrusage", {0, p}) == 0);
  CHECK(words[1] < 1000000); CHECK(words[2] == 0); CHECK(words[17] == 0); CHECK(words[18] == 0xa5a5a5a5);
  CHECK(call("getdtablesize", {}) == 32768);  // RLIMIT_NOFILE's soft limit (CubeyTube)
  std::strcpy(memory.at<char>(256), "inet");
  const auto group = call("getgrnam", {p + 256});
  REQUIRE(group != 0);
  const auto* g = g2h<std::uint32_t>(group);
  CHECK(std::strcmp(g2h<char>(g[0]), "inet") == 0); CHECK(g[1] == 0); CHECK(g[2] == 3003);
  CHECK(*g2h<std::uint32_t>(g[3]) == 0);
  std::strcpy(memory.at<char>(256), "no-such-group");
  CHECK(call("getgrnam", {p + 256}) == 0);
  // div_t/ldiv_t (8 bytes) and lldiv_t/imaxdiv_t (16) return through memory at r0.
  call("div", {p + 512, std::uint32_t(-7), 2});
  CHECK(std::int32_t(words[128]) == -3); CHECK(std::int32_t(words[129]) == -1); CHECK(words[130] == 0xa5a5a5a5);
  call("ldiv", {p + 512, 0x80000000u, UINT32_MAX});
  CHECK(words[128] == 0x80000000u); CHECK(words[129] == 0);
  const std::int64_t dividend = -9000000000ll, divisor = 7;
  for (auto name : {"lldiv", "imaxdiv"}) {
    std::memset(memory.at<void>(512), 0xa5, 32);
    call(name, {p + 512, 0xdeadbeef, std::uint32_t(dividend), std::uint32_t(std::uint64_t(dividend) >> 32),
                std::uint32_t(divisor), 0});
    CHECK(*memory.at<std::int64_t>(512) == dividend / divisor);
    CHECK(*memory.at<std::int64_t>(520) == dividend % divisor);
    CHECK(words[132] == 0xa5a5a5a5);
  }
  // intmax_t is 64-bit on ARM: r0:r1 results, 32-bit end pointers.
  std::strcpy(memory.at<char>(640), "  -9000000000xyz");
  words[170] = 0; words[171] = 0xa5a5a5a5;
  auto low = call("strtoimax", {p + 640, p + 680, 10});
  CHECK(std::int64_t(low | std::uint64_t(last_r1) << 32) == -9000000000ll);
  CHECK(words[170] == p + 640 + 13); CHECK(words[171] == 0xa5a5a5a5);
  std::strcpy(memory.at<char>(640), "18446744073709551615");
  low = call("strtoumax", {p + 640, 0, 10});
  CHECK(low == UINT32_MAX); CHECK(last_r1 == UINT32_MAX);
  CHECK(call("imaxabs", {std::uint32_t(-5), UINT32_MAX}) == 5); CHECK(last_r1 == 0);
  std::strcpy(memory.at<char>(640), "-9000000000");
  low = call("strtoimax_l", {p + 640, 0, 10, 0});
  CHECK(std::int64_t(low | std::uint64_t(last_r1) << 32) == -9000000000ll);
  // ARM long is 32-bit: strtol/strtoul saturate there with ERANGE, as bionic's ARM build does.
  std::strcpy(memory.at<char>(640), "9000000000");
  thread.set_errno(0);
  CHECK(call("strtol", {p + 640, p + 680, 10}) == 0x7fffffffu);
  CHECK(*thread.errno_location() == err::kERANGE); CHECK(words[170] == p + 640 + 10);
  std::strcpy(memory.at<char>(640), "-9000000000");
  CHECK(call("strtol", {p + 640, 0, 10}) == 0x80000000u);
  std::strcpy(memory.at<char>(640), "4294967296");
  thread.set_errno(0);
  CHECK(call("strtoul", {p + 640, 0, 10}) == UINT32_MAX);
  CHECK(*thread.errno_location() == err::kERANGE);
  std::strcpy(memory.at<char>(640), "-1");
  thread.set_errno(0);
  CHECK(call("strtoul", {p + 640, 0, 10}) == UINT32_MAX);
  CHECK(*thread.errno_location() == 0);
  std::strcpy(memory.at<char>(640), "  42");
  CHECK(call("atoi", {p + 640}) == 42);
  CHECK(call("strtol_l", {p + 640, 0, 16, 0}) == 0x42);
  // in_addr is one word, by value in r0; inet_ntoa's buffer is guest memory.
  std::strcpy(memory.at<char>(768), "1.2.3.4");
  CHECK(call("inet_aton", {p + 768, p + 800}) == 1);
  CHECK(words[200] == 0x04030201); CHECK(words[201] == 0xa5a5a5a5);
  const auto text = call("inet_ntoa", {0x04030201});
  REQUIRE(text != 0);
  CHECK(std::strcmp(g2h<char>(text), "1.2.3.4") == 0);
  // bionic has no /etc/protocols or /etc/networks: these fail, never the ABI trap.
  std::strcpy(memory.at<char>(768), "tcp");
  CHECK(call("getprotobyname", {p + 768}) == 0);
  CHECK(call("getprotobynumber", {6}) == 0);
  CHECK(call("getnetbyname", {p + 768}) == 0);
  CHECK(call("getnetbyaddr", {0x7f000000, 2}) == 0);
  CHECK(call("setlogmask", {0}) == 255);
  std::strcpy(memory.at<char>(832), "venture");
  std::strcpy(memory.at<char>(848), "a32 syslog %d %s");
  call("openlog", {p + 832, 1, 8});
  call("syslog", {6, p + 848, 42, p + 832});
  call("closelog", {});
  // Process images and popen stay unavailable: ENOSYS, never the ABI trap.
  std::strcpy(memory.at<char>(880), "sh");
  std::strcpy(memory.at<char>(888), "r");
  CHECK(call("popen", {p + 880, p + 888}) == 0);
  CHECK(*thread.errno_location() == err::kENOSYS);
  for (auto name : {"execl", "execlp", "execv", "execvp"}) {
    thread.set_errno(0);
    CHECK(call(name, {p + 880, 0}) == UINT32_MAX);
    CHECK(*thread.errno_location() == err::kENOSYS);
  }
  CHECK(call("execve", {p + 880, 0, 0}) == UINT32_MAX);
  // mremap(void*, size_t, size_t, int, ...): MAP_FAILED is the 32-bit -1.
  const auto mapped = call("mmap", {0, 4096, 3, 0x22, UINT32_MAX, 0});
  REQUIRE(mapped != UINT32_MAX);
  *g2h<std::uint32_t>(mapped) = 0x12345678;
  const auto grown = call("mremap", {mapped, 4096, 8192, 1});
  REQUIRE(grown != UINT32_MAX);
  CHECK(*g2h<std::uint32_t>(grown) == 0x12345678);
  CHECK(AddressSpace::get().is_guest_accessible(grown, 8192, true));
  CHECK(call("mremap", {grown, 8192, 4096, 4}) == UINT32_MAX);
  CHECK(*thread.errno_location() == err::kEINVAL);
  CHECK(call("munmap", {grown, 8192}) == 0);
}
TEST_CASE("A32 sendmsg and recvmsg carry 28-byte msghdr and 8-byte iovec records") {
  test::LowMemory32 memory;
  const auto p = h2g32(memory.at<void>());
  auto* words = memory.at<std::uint32_t>();
  std::memset(words, 0xa5, 4096);
  REQUIRE(call("socketpair", {1, 1, 0, p}) == 0);
  const auto a = words[0], b = words[1];
  struct Close {
    std::uint32_t a, b;
    ~Close() { call("close", {a}); call("close", {b}); }
  } close{a, b};
  std::memcpy(memory.at<char>(64), "ven", 3);
  std::memcpy(memory.at<char>(72), "ture", 4);
  const std::uint32_t send_iov[]{p + 64, 3, p + 72, 4}, send_msg[]{0, 0, p + 128, 2, 0, 0, 0};
  std::memcpy(memory.at<void>(128), send_iov, sizeof(send_iov));
  std::memcpy(memory.at<void>(256), send_msg, sizeof(send_msg));
  CHECK(call("sendmsg", {a, p + 256, 0}) == 7);
  const std::uint32_t recv_iov[]{p + 512, 16}, recv_msg[]{0, 0, p + 160, 1, 0, 0, 0x7777};
  std::memcpy(memory.at<void>(160), recv_iov, sizeof(recv_iov));
  std::memcpy(memory.at<void>(320), recv_msg, sizeof(recv_msg));
  CHECK(call("recvmsg", {b, p + 320, 0}) == 7);
  CHECK(std::memcmp(memory.at<char>(512), "venture", 7) == 0);
  CHECK(words[85] == 0); CHECK(words[86] == 0); CHECK(words[87] == 0xa5a5a5a5);
  // mmsghdr: the msghdr then the 32-bit sent length.
  std::memcpy(memory.at<void>(384), send_msg, sizeof(send_msg));
  CHECK(call("sendmmsg", {a, p + 384, 1, 0}) == 1);
  CHECK(words[(384 + 28) / 4] == 7); CHECK(words[(384 + 32) / 4] == 0xa5a5a5a5);
  CHECK(call("recvmsg", {b, p + 320, 0}) == 7);
}
TEST_CASE("A32 libm keeps bionic's legacy isnan/isinf exports callable") {
  // libOculusXRPlugin (Unity OpenXR Oculus plugin) imports isnan; it was a SIGSYS trap.
  static HleLibrary libm("libm.so");
  static const bool initialized = [] { hle::libc::register_libm(libm); return true; }();
  (void)initialized;
  auto& thread = GuestThread::adopt_current();
  auto words = [](double v) {
    const auto bits = std::bit_cast<std::uint64_t>(v);
    return std::pair{std::uint32_t(bits), std::uint32_t(bits >> 32)};  // softfp: r0:r1
  };
  for (auto name : {"isnan", "__isnan"}) {
    auto [lo, hi] = words(std::numeric_limits<double>::quiet_NaN());
    CHECK(thread.call(libm.find_symbol(name), {lo, hi}) != 0);
    std::tie(lo, hi) = words(1.5);
    CHECK(thread.call(libm.find_symbol(name), {lo, hi}) == 0);
  }
  auto [lo, hi] = words(-std::numeric_limits<double>::infinity());
  for (auto name : {"isinf", "__isinf"})
    CHECK(thread.call(libm.find_symbol(name), {lo, hi}) != 0);
  CHECK(thread.call(libm.find_symbol("__isinff"), {0x7f800000u}) != 0);
  CHECK(thread.call(libm.find_symbol("__isnanf"), {std::bit_cast<std::uint32_t>(std::numeric_limits<float>::quiet_NaN())}) != 0);
  CHECK(thread.call(libm.find_symbol("__isnanf"), {std::bit_cast<std::uint32_t>(2.0f)}) == 0);
}
