// SPDX-License-Identifier: GPL-3.0-or-later

#include <chrono>
#include <cstdio>
#include <ctime>
#include <initializer_list>
#include <optional>
#include <type_traits>

#include <catch2/catch_test_macros.hpp>

#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/A64/config.h"
#include "tests/A32/testenv.h"
#include "tests/A64/testenv.h"

using namespace Dynarmic;

namespace {

s64 ThreadNs() {
#ifdef CLOCK_THREAD_CPUTIME_ID
    timespec now{};
    if (!clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now))
        return s64(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
#endif
    return -1;
}

template<bool a32>
struct EntryEnv final : std::conditional_t<a32, ArmTestEnv, A64TestEnv> {
    using Base = std::conditional_t<a32, ArmTestEnv, A64TestEnv>;
    using Address = std::conditional_t<a32, u32, u64>;
    using Config = std::conditional_t<a32, A32::UserConfig, A64::UserConfig>;
    using Cpu = std::conditional_t<a32, A32::Jit, A64::Jit>;

    Config ConfigForRun() {
        Config config;
        config.callbacks = this;
        config.enable_cycle_counting = false;
        config.code_cache_size = 16 * 1024 * 1024;
        if constexpr (!a32) {
            config.fast_dispatch_table_bits = 16;
            config.fast_dispatch_table_pages = true;
        }
        return config;
    }

    u32 reads = 0;
    u32 svc = 0;
    Cpu jit{ConfigForRun()};

    std::optional<u32> MemoryReadCode(Address pc) override {
        ++reads;
        return Base::MemoryReadCode(pc);
    }

    void CallSVC(u32 value) override {
        svc = value;
        jit.HaltExecution(HaltReason::UserDefined1);
    }

    void Write(u32 slot, u32 imm) {
        // mov r0, #imm / svc #1 or movz x0, #imm / svc #1.
        this->code_mem[slot * 4] = a32 ? 0xe3a00000u | imm : 0xd2800000u | (imm << 5);
        this->code_mem[slot * 4 + 1] = a32 ? 0xef000001u : 0xd4000021u;
    }

    void SetPc(Address pc) {
        if constexpr (a32)
            jit.Regs()[15] = pc;
        else
            jit.SetPC(pc);
    }

    u64 Result() {
        if constexpr (a32)
            return jit.Regs()[0];
        else
            return jit.GetRegister(0);
    }

    void Expect(Address pc, u32 value) {
        SetPc(pc);
        REQUIRE(jit.Run() == HaltReason::UserDefined1);
        REQUIRE(Result() == value);
    }
};

template<bool a32>
void CheckEntries() {
    EntryEnv<a32> env;
    auto& jit = env.jit;
    constexpr u32 count = 4097;  // More locations than slots.
    env.code_mem.resize(4 * count);
    for (u32 slot = 0; slot < count; ++slot)
        env.Write(slot, (10 + slot) & 255);
    if constexpr (a32)
        jit.SetCpsr(0x1d0);

    env.Expect(0, 10);
    auto reads = env.reads;
    REQUIRE(reads != 0);
    env.Expect(0, 10);
    REQUIRE(env.reads == reads);
    // A step at a warm entry must still stop before the SVC.
    if constexpr (a32)
        jit.Regs()[0] = 0;
    else
        jit.SetRegister(0, 0);
    env.SetPc(0);
    REQUIRE(jit.Step() == HaltReason::Step);
    REQUIRE(env.Result() == 10);
    env.Expect(0, 10);

    // Same PC, another FP mode. Translate once and reuse the old mode too.
    auto set_mode = [&](u32 mode) {
        if constexpr (a32)
            jit.SetFpscr(mode);
        else
            jit.SetFpcr(mode);
    };
    reads = env.reads;
    set_mode(1u << 22);
    env.Expect(0, 10);
    REQUIRE(env.reads > reads);
    reads = env.reads;
    set_mode(0);
    env.Expect(0, 10);
    REQUIRE(env.reads == reads);

    // Force collisions, then check range and full clears at hot entries.
    for (u32 pass = 0; pass < 2; ++pass)
        for (u32 i = 0; i < count; ++i)
            env.Expect(i * 16, (i + 10) & 255);
    env.Expect(31 * 16, 41);
    env.Write(31, 79);
    jit.InvalidateCacheRange(31 * 16, 4);
    env.Expect(31 * 16, 79);

    // The slot updated most recently must survive an unrelated range.
    reads = env.reads;
    jit.InvalidateCacheRange(16, 4);
    env.Expect(31 * 16, 79);
    REQUIRE(env.reads == reads);
    // Invalidate several warm entries, including FP aliases of PC zero.
    env.Write(0, 55);
    jit.InvalidateCacheRange(0, 32);
    set_mode(1u << 22);
    env.Expect(0, 55);
    set_mode(0);
    env.Expect(0, 55);
    env.Write(0, 10);
    jit.InvalidateCacheRange(0, 4);
    env.Expect(0, 10);

    env.Write(31, 80);
    jit.InvalidateCacheRange(31 * 16, 4);
    jit.Reset();
    if constexpr (a32)
        jit.SetCpsr(0x1d0);
    env.Expect(31 * 16, 80);

    env.Write(31, 81);
    jit.ClearCache();
    // Place different code at the start of the recycled buffer.
    env.Expect(0, 10);
    env.Expect(31 * 16, 81);
    if constexpr (a32) {
        // This word is SVC #0xdf01 in ARM and SVC #1 in Thumb.
        env.code_mem[0] = 0xef00df01u;
        jit.InvalidateCacheRange(0, 4);
        for (u32 mode : {0x1d0u, 0x1f0u, 0x1d0u, 0x1f0u}) {
            jit.SetCpsr(mode);
            env.SetPc(0);
            REQUIRE(jit.Run() == HaltReason::UserDefined1);
            REQUIRE(env.svc == (mode == 0x1d0 ? 0xdf01u : 1u));
        }
    } else {
        env.code_mem_start_address = 1ULL << 32;
        env.Write(0, 112);
        env.Expect(1ULL << 32, 112);
        env.code_mem_start_address = 0;
        env.Write(0, 10);
        env.Expect(0, 10);
    }
}

template<bool a32>
void MeasureEntries() {
    EntryEnv<a32> env;
    if constexpr (a32)
        env.jit.SetCpsr(0x1d0);
    constexpr u32 iterations = 131072;
    env.code_mem.resize(4 * 4096);
    for (u32 i = 0; i < 4096; ++i)
        env.Write(i, i & 255);
    // Keep the underlying map populated even for a single hot resume site.
    for (u32 i = 0; i < 4096; ++i)
        env.Expect(i * 16, i & 255);
    const auto reads = env.reads;
    for (u32 sites : {1u, 4u, 16u, 64u, 512u, 1024u, 2048u, 4096u}) {
        const u64 expected = u64(iterations) * ((sites - 1) & 255) / 2;
        for (int sample = -1; sample < 7; ++sample) {
            u64 sum = 0;
            u32 errors = 0;
            const auto cpu = ThreadNs();
            const auto start = std::chrono::steady_clock::now();
            for (u32 i = 0; i < iterations; ++i) {
                env.SetPc(16 * (i & (sites - 1)));
                errors += env.jit.Run() != HaltReason::UserDefined1;
                sum += env.Result();
            }
            const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
            const auto end = ThreadNs();
            REQUIRE(errors == 0);
            REQUIRE(sum == expected);
            REQUIRE(env.reads == reads);
            if (sample >= 0)
                std::printf("RUNENTRY %s %u %d %u %.3f %.3f\n", a32 ? "A32" : "A64", sites,
                            sample, iterations, elapsed.count() / iterations,
                            cpu >= 0 && end >= cpu ? double(end - cpu) / iterations : -1.0);
        }
    }

    // Clearing is deferred until the next entry. Include the actual eviction,
    // recompilation and execution of the first block in each measurement.
    constexpr u32 clears = 128;
    for (int sample = -1; sample < 7; ++sample) {
        u32 errors = 0;
        const auto cpu = ThreadNs();
        const auto start = std::chrono::steady_clock::now();
        for (u32 i = 0; i < clears; ++i) {
            env.jit.ClearCache();
            env.SetPc(0);
            errors += env.jit.Run() != HaltReason::UserDefined1 || env.Result() != 0;
        }
        const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
        const auto end = ThreadNs();
        REQUIRE(errors == 0);
        if (sample >= 0)
            std::printf("RUNCLEAR %s %d %u %.3f %.3f\n", a32 ? "A32" : "A64", sample,
                        clears, elapsed.count() / clears,
                        cpu >= 0 && end >= cpu ? double(end - cpu) / clears : -1.0);
    }
}

} // namespace

TEST_CASE("Run entries respect the complete location and invalidations", "[.][jit-run-entries]") {
    CheckEntries<true>();
    CheckEntries<false>();
}

TEST_CASE("JIT host resume benchmark", "[.][jit-run-entries]") {
    MeasureEntries<true>();
    MeasureEntries<false>();
}
