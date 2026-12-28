// SPDX-License-Identifier: GPL-3.0-or-later
#include <doctest/doctest.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

#include "common/environment.h"
#include "core/address_space.h"
#include "core/guest_storage.h"
#include "core/hle_runtime.h"
#include "core/linker.h"
#include "core/process.h"
#include "core/thread.h"
#include "hle/libc/libc_parts.h"
#include "platform/thread_priority.h"

using namespace venture;

namespace {
// Arguments are the import, a ring of 256 input words, the call count and
// the second argument. Return a running sum so every call affects the result.
constexpr std::uint32_t loop32[]{
    0xe92d41f0, 0xe1a04000, 0xe1a05001, // push {r4-r8,lr} / r4 = import, r5 = ring
    0xe1a06002, 0xe3a07000, 0xe1a08003, // r6 = count, r7 = 0, r8 = second
    0xe206c0ff, 0xe795010c,             // and ip,r6,#255 / ldr r0,[r5,ip,lsl #2]
    0xe1a01008, 0xe12fff34,             // mov r1,r8 / blx r4
    0xe0877000, 0xe2566001, 0x1afffff8, // add r7,r7,r0 / subs r6,r6,#1 / bne loop
    0xe1a00007, 0xe8bd81f0};            // mov r0,r7 / pop {r4-r8,pc}
constexpr std::uint32_t loop64[]{
    0xa9bd53f3, 0xa9015bf5, 0xa9027bf7, // save x19-x23 and LR
    0xaa0003f3, 0xaa0103f4, 0x2a0203f5, // x19 = import, x20 = ring, w21 = count
    0x2a1f03f6, 0xaa0303f7,             // w22 = 0, x23 = second
    0x12001ea9, 0xb8695a80,             // and w9,w21,#255 / ldr w0,[x20,w9,uxtw #2]
    0xaa1703e1, 0xd63f0260,             // mov x1,x23 / blr x19
    0x0b0002d6, 0x710006b5, 0x54ffff41, // add w22,w22,w0 / subs w21,w21,#1 / b.ne loop
    0x2a1603e0, 0xa9427bf7, 0xa9415bf5, 0xa8c353f3, 0xd65f03c0}; // return sum

constexpr std::uint32_t edges[]{
    0xffffffff, 0xfffffffe, 0x80000000, 0x7fffffff, 0x80000041, 0xffffff41, 0x100, 0x345,
    0x3a3, 0x3c2, 0x661, 0x2003, 0x2028, 0x2160, 0xd800, 0xff26, 0x10400, 0x10ffff, 0x110000};
} // namespace

TEST_CASE("libc ctype imports match their registered handlers" * doctest::skip()) {
  const bool arm = process_config().isa() == GuestIsa::a32;
  AddressSpace::get().initialize(process_config().isa());
  auto& thread = GuestThread::adopt_current();
  HleLibrary libc("libc.so");
  hle::libc::register_ctype_locale(libc);
  const auto handlers = hle::registered_functions();
  const bool trace = hle::census_enabled || (arm && environment::getenv("VENTURE_TRACE_A32_HLE"));
  const auto setlocale_fn = libc.callable_symbol("setlocale");
  REQUIRE(setlocale_fn);
  const auto original = thread.call(setlocale_fn, {0, 0});
  REQUIRE(original);
  const auto check = [&](const std::string& name, GuestAddr locale, std::uint64_t kind = 0) {
    CAPTURE(name);
    CAPTURE(kind);
    const auto host = std::find_if(handlers.rbegin(), handlers.rend(),
        [&](const auto& h) { return h.library == "libc.so" && h.name == name; });
    REQUIRE(host != handlers.rend());
    if (arm && name.ends_with("_l")) {
      // Preserve the registered A32 diagnostic for the extra locale argument.
      CHECK(libc.hle_symbol(name) == host->thunk);
      CHECK(host->execution == hle::Execution::RunLoop);
      return;
    }
    const auto fn = libc.callable_symbol(name);
    REQUIRE(fn);
    // Enforce the dispatch policy independently of benchmark timing.
    CHECK((fn == host->thunk) == trace);
    if (name.starts_with("isw") || name.starts_with("tow"))
      CHECK(host->execution == (trace ? hle::Execution::RunLoop : hle::Execution::InJit));
    const bool dynamic = name.starts_with("iswctype");
    const auto second = dynamic ? kind : locale;
    const auto compare = [&](std::uint32_t value) {
      CAPTURE(value);
      // AAPCS64 says the upper word is unspecified for an int argument.
      const auto input = arm ? std::uint64_t(value) : (0x5a5a5a5a00000000ull | value);
      *thread.errno_location() = 77;
      const auto expected = thread.call(host->thunk, {input, second, locale});
      REQUIRE(thread.call(fn, {input, second, locale}) == expected);
      REQUIRE(*thread.errno_location() == 77);
    };
    // Cover signed char promotion, EOF/WEOF and every unsigned byte.
    for (int value = -128; value < 256; ++value) compare(static_cast<std::uint32_t>(value));
    for (auto value : edges) compare(value);
  };
  for (const char* text : {"C", "C.UTF-8"}) {
    CAPTURE(text);
    const auto name = h2g(guest_string(text));
    REQUIRE(thread.call(setlocale_fn, {0, name}));
    const auto locale = arm ? 0 : thread.call(libc.callable_symbol("newlocale"), {1, name, 0});
    if (!arm) REQUIRE(locale);
    const auto both = [&](const std::string& symbol, std::uint64_t kind = 0) {
      check(symbol, locale, kind);
      check(symbol + "_l", locale, kind);
    };
    for (const auto* op : {"alnum", "alpha", "blank", "cntrl", "digit", "graph",
                           "lower", "print", "punct", "space", "upper", "xdigit"}) {
      both(std::string("is") + op);
      both(std::string("isw") + op);
    }
    for (const auto* op : {"tolower", "toupper", "towlower", "towupper"}) both(op);
    for (const auto* op : {"isascii", "toascii", "_tolower", "_toupper"}) check(op, locale);
    for (unsigned kind = 0; kind <= 13; ++kind) both("iswctype", kind);
    both("iswctype", UINT32_MAX);
    if (!arm) {
      both("iswctype", UINT64_MAX);
      both("iswctype", (1ull << 32) + 1);
      thread.call(libc.callable_symbol("freelocale"), {locale});
    }
  }
  REQUIRE(thread.call(setlocale_fn, {0, original}));
}

TEST_CASE("libc ctype benchmark through guest imports" * doctest::skip()) {
  const bool arm = process_config().isa() == GuestIsa::a32;
  auto& space = AddressSpace::get();
  space.initialize(process_config().isa());
  auto& thread = GuestThread::adopt_current();
  HleLibrary libc("libc.so");
  hle::libc::register_ctype_locale(libc);
  using Code = std::span<const std::uint32_t>;
  const auto pc = hle::code_stub(arm ? Code{loop32} : Code{loop64}, "ctype benchmark");
  const auto ring = space.allocate(4096, kProtRead | kProtWrite, "[ctype inputs]");
  REQUIRE(ring);
  constexpr std::string_view text = " \tDraw_2 = { Mesh: 'a/HUD-04.tga', width: 1920, height: 1080 }\r\n";
  constexpr std::uint32_t unicode[]{0xe9, 0x345, 0x3a3, 0x3c2, 0x661, 0x2003, 0x2028, 0xff26, 0x10400};
  const auto run = [&](const char* name, unsigned stride) {
    CAPTURE(name);
    CAPTURE(stride);
    const auto fn = libc.callable_symbol(name);
    REQUIRE(fn);
    std::uint32_t sum = 0;
    for (unsigned i = 0; i < 256; ++i) {
      const std::uint32_t c = stride && i % stride == 0 ? unicode[i % std::size(unicode)] : text[i % text.size()];
      g2h<std::uint32_t>(ring)[i] = c;
      sum += static_cast<std::uint32_t>(thread.call(fn, {c, 2}));
    }
    const auto call = [&](unsigned count) { return thread.call(pc, {fn, ring, count, 2}); };
    REQUIRE(call(256) == sum);
    constexpr unsigned count = 131072;
    const auto start = std::chrono::steady_clock::now();
    const auto cpu = platform::thread_cpu_time_ns();
    const auto result = call(count);
    const auto end = platform::thread_cpu_time_ns();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    REQUIRE(result == sum * (count / 256));
    std::printf("CTYPE case=%s_%s_%s ns=%.3f cpu_ns=%.3f sum=%u\n", arm ? "a32" : "a64", name,
                stride == 0 ? "ascii" : stride == 1 ? "unicode" : "mixed",
                std::chrono::duration<double, std::nano>(elapsed).count() / count,
                cpu >= 0 && end >= cpu ? double(end - cpu) / count : -1.0, sum);
  };
  for (const auto* op : {"isspace", "isdigit", "toupper", "isalnum", "isxdigit", "ispunct"}) run(op, 0);
  for (const auto* op : {"iswalpha", "towupper", "iswctype"}) {
    run(op, 0);
    run(op, 8);
    run(op, 1);
  }
  space.free(ring);
}
