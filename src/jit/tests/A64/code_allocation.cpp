// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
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

// Slots occupy successive 16-byte locations in a lazily committed dual mapping.
// Check one full page on either side of several boundaries, including deduplication.
TEST_CASE("x64 constants retain their addresses and both words across pages", "[a64][jit-constants]") {
    using namespace Backend::X64;
    const ArgCallback unused{+[] {}, 0};
    const RunCodeCallbacks callbacks{unused, unused, unused, false};
    BlockOfCode code{callbacks, JitStateInfo{A64JitState{}}, 16 * 1024 * 1024, [](BlockOfCode&) {}};
    const auto [base, start] = code.ConstantPoolRange();
    const auto word = [](u64 i) { return 0xe9284bccd0000000ULL + i; };
    constexpr size_t count = 2049;
    for (size_t i = 0; i < count; ++i) {
        const auto* slot = code.ConstPointer(word(i), ~word(i));
        REQUIRE(slot == start + i * 16);
    }
    code.PreludeComplete();
    code.ClearCache();
    code.EnableWriting();
    for (size_t i = count; i-- > 0;) {
        const auto* slot = code.ConstPointer(word(i), ~word(i));
        REQUIRE(slot == start + i * 16);
        u64 bits[2]{};
        std::memcpy(bits, slot, sizeof(bits));
        REQUIRE(bits[0] == word(i));
        REQUIRE(bits[1] == ~word(i));
    }
    const auto [begin, end] = code.ConstantPoolRange();
    REQUIRE(begin == base);
    REQUIRE(end == start + count * 16);
    REQUIRE(code.ConstPointer(word(0), word(0)) == end);
}

namespace {
struct LiteralEnv final : A64TestEnv {
    A64::Jit* jit{};
    void CallSVC(u32) override { jit->HaltExecution(HaltReason::UserDefined1); }
};

struct LiteralOp {
    const char* name;
    u32 instruction;
    bool wide, packed, fused;
};

constexpr LiteralOp literal_ops[]{
    {"fadd_s", 0x1e222820, false, false, false},
    {"fadd_d", 0x1e622820, true, false, false},
    {"fadd_4s", 0x4e22d420, false, true, false},
    {"fadd_2d", 0x4e62d420, true, true, false},
    {"fmadd_s", 0x1f020c20, false, false, true},
    {"fmadd_d", 0x1f420c20, true, false, true},
};

// FPCR.DN may cause x64 to read a default NaN through a masked memory operand.
// Measure finite work both before and after the first active NaN lane.
void LiteralLoop(const LiteralOp& op, u32 disabled, unsigned sample, bool timed) {
    LiteralEnv env;
    A64::UserConfig conf{};
    conf.callbacks = &env;
    conf.enable_cycle_counting = false;
    conf.disabled_host_features = disabled;
    A64::Jit jit{conf};
    env.jit = &jit;
    env.code_mem.resize(sample * 3, 0xd503201f);
    const u64 pc = env.code_mem.size() * 4;
    env.code_mem.insert(env.code_mem.end(), {op.instruction, 0xd1000400, 0xb5ffffc0, 0xd4000001});  // sub x0, x0, #1; cbnz x0, -8; svc
    jit.SetFpcr(1U << 25);
    auto lanes = [&](u64 wide, u32 narrow) {
        const u64 low = op.wide ? wide : op.packed ? u64(narrow) * 0x100000001ULL : u64(narrow);
        return A64::Vector{low, op.packed ? low : 0};
    };
    const auto one = lanes(0x3ff0000000000000ULL, 0x3f800000);
    const auto two = lanes(0x4000000000000000ULL, 0x40000000);
    const auto three = lanes(0x4008000000000000ULL, 0x40400000);
    const auto five = lanes(0x4014000000000000ULL, 0x40a00000);
    const auto qnan = lanes(0x7ff8000000000123ULL, 0x7fc00123);
    const auto dn = lanes(0x7ff8000000000000ULL, 0x7fc00000);
    jit.SetVector(2, two);
    jit.SetVector(3, three);
    using Clock = std::chrono::steady_clock;
    const auto run = [&](unsigned count, bool nan) {
        jit.SetPC(pc);
        jit.SetRegister(0, count);
        jit.SetVector(1, nan ? qnan : one);
        jit.SetVector(0, {});
        jit.SetFpsr(0);
        const auto start = Clock::now();
        const auto reason = jit.Run();
        const std::chrono::duration<double, std::nano> elapsed = Clock::now() - start;
        REQUIRE(reason == HaltReason::UserDefined1);
        REQUIRE(jit.GetRegister(0) == 0);
        REQUIRE(jit.GetVector(0) == (nan ? dn : op.fused ? five : three));
        REQUIRE(jit.GetFpsr() == 0);
        return elapsed.count() / count;
    };
    run(16, false);
    for (const bool primed : {false, true}) {
        if (primed) run(1, true);
        constexpr unsigned count = 16384;
        const auto ns = run(timed ? count : 4, false);
        if (timed)
            std::printf("LITERAL %s%s_%s %u %u %.3f\n", disabled ? "no512_" : "", op.name,
                        primed ? "primed" : "fresh", sample, count, ns);
    }
}
}  // namespace

TEST_CASE("finite and NaN lanes see the same x64 constants across repeated executions", "[a64][jit-constants]") {
    for (auto disabled : {0u, u32(Backend::X64::HostFeature::AVX512F)})
        for (const auto& op : literal_ops)
            LiteralLoop(op, disabled, 1, false);
}

TEST_CASE("x64 literal insertion, lookup and default NaN loops", "[.][jit-constant-pages]") {
    using namespace Backend::X64;
    const ArgCallback unused{+[] {}, 0};
    const RunCodeCallbacks callbacks{unused, unused, unused, false};
    for (unsigned sample = 0; sample < 16; ++sample) {
        BlockOfCode code{callbacks, JitStateInfo{A64JitState{}}, 16 * 1024 * 1024, [](BlockOfCode&) {}};
        constexpr unsigned count = 4096;
        const auto start = code.ConstantPoolRange().second;
        for (bool lookup : {false, true}) {
            const void* last{};
            const auto begin = std::chrono::steady_clock::now();
            for (u64 i = 0; i < count; ++i) {
                const u64 value = 0x2345678900000000ULL + i + sample * count;
                last = code.ConstPointer(value, ~value);
            }
            const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - begin;
            REQUIRE(last == start + (count - 1) * 16);
            REQUIRE(code.ConstantPoolRange().second == start + count * 16);
            std::printf("LITERAL %s %u %u %.3f\n", lookup ? "lookup" : "insert", sample, count, elapsed.count() / count);
        }
        for (auto disabled : {0u, u32(HostFeature::AVX512F)})
            for (const auto& op : literal_ops)
                LiteralLoop(op, disabled, sample, true);
    }
}
