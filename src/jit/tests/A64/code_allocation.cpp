// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "dynarmic/backend/x64/a64_jitstate.h"
#include "dynarmic/backend/x64/block_of_code.h"
#include "dynarmic/interface/A64/a64.h"
#include "tests/A64/testenv.h"
#include "tests/native/testenv.h"

using namespace Dynarmic;

// Venture: a commit of code pages the OS refuses (the Windows commit limit)
// clears the translated code and compiles again instead of stopping the thread.
TEST_CASE("a refused code-cache commit clears the cache and the guest keeps running", "[a64]") {
    A64TestEnv env;
    A64::UserConfig conf{};
    conf.callbacks = &env;
    std::size_t reports = 0, requested = 0, cache_size = 0;
    conf.code_allocation_failed = [&](std::size_t size, std::size_t, std::size_t total) {
        ++reports;
        requested = size;
        cache_size = total;
    };
    A64::Jit jit{conf};

    env.code_mem.emplace_back(0xd2800540);  // MOV X0, 42
    env.code_mem.emplace_back(0x14000000);  // B .

    Backend::X64::BlockOfCode::FailCommitsForTesting(1);
    jit.SetPC(0);
    env.ticks_left = 2;
    CheckedRun([&]() { jit.Run(); });
    Backend::X64::BlockOfCode::FailCommitsForTesting(0);
    REQUIRE(jit.GetRegister(0) == 42);
    REQUIRE(reports == 1);
    REQUIRE(requested > 0);
    REQUIRE(cache_size == conf.code_cache_size);

    // The cleared cache keeps working for later code.
    env.code_mem[0] = 0xd28008a0;  // MOV X0, 69
    jit.ClearCache();
    jit.SetPC(0);
    env.ticks_left = 2;
    CheckedRun([&]() { jit.Run(); });
    REQUIRE(jit.GetRegister(0) == 69);
}

#ifdef VENTURE_DUAL_MAPPED_CODE
TEST_CASE("code emission refills the appropriate window before writing", "[a64]") {
    using namespace Dynarmic::Backend::X64;
    const ArgCallback unused{+[] {}, 0};
    const RunCodeCallbacks callbacks{unused, unused, unused, false};
    const A64JitState state{};
    BlockOfCode code{callbacks, JitStateInfo{state}, 16 * 1024 * 1024, [](BlockOfCode&) {}, size_t(-1), 0, true};
    code.ReserveThunkArena(64 * 1024);
    code.PreludeComplete();
    code.EnableWriting();
    const auto append = [&](u8 byte, size_t count) {
        const auto* start = code.getCurr();
        for (size_t i = 0; i < count; ++i)
            code.db(byte);
        CHECK(std::all_of(start, code.getCurr(), [byte](u8 b) { return b == byte; }));
    };
    append(0x90, 70000);
    const auto* hot = code.getCurr();
    code.SwitchToColdCode();
    append(0xcc, 70000);
    const auto* cold = code.getCurr();
    for (int i = 0; i < 16; ++i)
        code.EmitInThunkArena([&] { append(0x90, 1000); });
    CHECK(code.getCurr() == cold);
    code.SwitchToHotCode();
    CHECK(code.getCurr() == hot);
    std::vector<u8> bytes(75000, 0x90);
    code.AppendBytes(bytes);
    CHECK(std::equal(bytes.begin(), bytes.end(), hot));

    // A failed refill leaves the insertion point at the first unwritten byte.
    code.SwitchToColdCode();
    const u8* next = nullptr;
    bool refused = false;
    BlockOfCode::FailCommitsForTesting(1);
    try {
        for (size_t i = 0; i < 128 * 1024; ++i) {
            next = code.getCurr();
            code.db(0xcc);
        }
    } catch (const Xbyak::Error& e) {
        refused = int(e) == Xbyak::ERR_CANT_ALLOC;
    }
    BlockOfCode::FailCommitsForTesting(0);
    REQUIRE(refused);
    CHECK(code.getCurr() == next);
    code.ClearCache();
    CHECK(code.getCurr() == code.GetCodeBegin());
    append(0x90, 200000);
    code.DisableWriting();
}
#endif
