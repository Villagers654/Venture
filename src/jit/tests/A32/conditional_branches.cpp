// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <initializer_list>
#include <memory>

#include <catch2/catch_test_macros.hpp>

#include "tests/A32/testenv.h"
#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/frontend/A32/translate/a32_translate.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/interface/code_stats.h"

using namespace Dynarmic;

namespace {

template<typename Env>
struct LoopEnv final : Env {
    A32::Jit* jit = nullptr;
    void CallSVC(u32) override {
        jit->HaltExecution(HaltReason::UserDefined1);
    }
};

s64 ThreadNs() {
#ifdef CLOCK_THREAD_CPUTIME_ID
    timespec now{};
    if (!clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now))
        return s64(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
#endif
    return -1;
}

template<typename Env>
void Measure(const char* name, std::initializer_list<typename Env::InstructionType> words, u32 out0, u32 out1) {
    constexpr bool thumb = sizeof(typename Env::InstructionType) == 2;
    LoopEnv<Env> env;
    env.code_mem = words;
    env.PadCodeMem();
    A32::UserConfig config;
    config.callbacks = &env;
    config.enable_cycle_counting = false;
    config.cold_code_region = true;
    config.compact_block_links = true;
    config.block_alignment = 1;
    A32::Jit jit{config};
    env.jit = &jit;
    constexpr u32 iterations = 1'000'000;
    for (int sample = -1; sample < 7; ++sample) {
        jit.Regs() = {};
        jit.Regs()[0] = iterations;
        jit.SetCpsr(thumb ? 0x1f0 : 0x1d0);
        const auto cpu = ThreadNs();
        const auto start = std::chrono::steady_clock::now();
        const auto reason = jit.Run();
        const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
        const auto end = ThreadNs();
        REQUIRE(reason == HaltReason::UserDefined1);
        REQUIRE(jit.Regs()[0] == out0);
        REQUIRE(jit.Regs()[1] == out1);
        if (sample >= 0)
            std::printf("A32BR %s %d %u %.3f %.3f\n", name, sample, iterations, elapsed.count() / iterations,
                        cpu >= 0 && end >= cpu ? double(end - cpu) / iterations : -1.0);
    }
}
} // namespace

#if defined(__x86_64__) || defined(_M_X64)
// Keep every CPU alive through the measurement. Sequential destruction and
// recreation would let libc recycle the exact same set of resident pages.
static long long AnonymousKiB() {
#ifdef __linux__
    if (auto* file = std::fopen("/proc/self/smaps_rollup", "r")) {
        char line[256];
        long long kib = -1;
        while (std::fgets(line, sizeof(line), file))
            if (std::sscanf(line, "Anonymous: %lld kB", &kib) == 1) break;
        std::fclose(file);
        return kib;
    }
#endif
    return -1;
}

// Forward conditional chains in both instruction sets. A poisoned path
// catches a bad branch or an adjacent link that survives invalidation.
template<typename Env>
static void MeasureForwardLinks() {
    constexpr bool thumb = sizeof(typename Env::InstructionType) == 2;
    for (u32 steps : {8u, 64u, 256u}) {
        LoopEnv<Env> env;
        auto& words = env.code_mem;
        for (u32 i = 0; i < steps; ++i) {
            // cmp r1,#0 / bne next / mov r2,#1
            if constexpr (thumb)
                words.insert(words.end(), {0x2900, 0xd100, 0x2201});
            else
                words.insert(words.end(), {0xe3510000, 0x1a000000, 0xe3a02001});
        }
        // subs r0,#1. Loop until zero, then svc #1.
        if constexpr (thumb) {
            words.insert(words.end(), {0x3801, 0xd000, u16(0xe000u | ((0u - steps * 3 - 4) & 0x7ff)), 0xdf01});
        } else {
            words.insert(words.end(), {0xe2500001, 0x1a000000u | ((0u - steps * 3 - 3) & 0xffffff), 0xef000001});
        }
        env.PadCodeMem();
        A32::UserConfig config;
        config.callbacks = &env;
        config.enable_cycle_counting = false;
        config.cold_code_region = config.compact_block_links = true;
        config.block_alignment = 1;
        config.code_cache_size = 16 * 1024 * 1024;
        A32::Jit cpu{config};
        env.jit = &cpu;
        const auto run = [&](u32 count, u32 test) {
            cpu.SetCpsr(thumb ? 0x30 : 0x10);
            cpu.Regs() = {};
            cpu.Regs()[0] = count;
            cpu.Regs()[1] = test;
            return cpu.Run();
        };
        // Time translation separately. Repeated cache clears keep the
        // instruction addresses fixed and force all links to be relaid.
        if (steps == 256) {
            for (unsigned sample = 0; sample < 7; ++sample) {
                cpu.ClearCache();
                const s64 c0 = ThreadNs();
                const auto start = std::chrono::steady_clock::now();
                const auto reason = run(1, 1);
                const std::chrono::duration<double, std::nano> wall = std::chrono::steady_clock::now() - start;
                const s64 c1 = ThreadNs();
                REQUIRE(reason == HaltReason::UserDefined1);
                REQUIRE(cpu.Regs()[2] == 0);
                std::printf("A32BUILD %s%u %u %u %.3f %.3f\n", thumb ? "thumb" : "arm", steps, sample, steps,
                            wall.count() / steps, c0 >= 0 && c1 >= c0 ? double(c1 - c0) / steps : -1.0);
            }
        }
        REQUIRE(run(3, 1) == HaltReason::UserDefined1);
        REQUIRE(cpu.Regs()[2] == 0);
        constexpr u32 hops = 1u << 20;
        for (unsigned sample = 0; sample < 7; ++sample) {
            const s64 c0 = ThreadNs();
            const auto start = std::chrono::steady_clock::now();
            const auto reason = run(hops / steps, 1);
            const std::chrono::duration<double, std::nano> wall = std::chrono::steady_clock::now() - start;
            const s64 c1 = ThreadNs();
            REQUIRE(reason == HaltReason::UserDefined1);
            REQUIRE(cpu.Regs()[0] == 0);
            REQUIRE(cpu.Regs()[2] == 0);
            std::printf("A32LINK %s%u %u %u %.3f %.3f\n", thumb ? "thumb" : "arm", steps, sample, hops,
                        wall.count() / hops, c0 >= 0 && c1 >= c0 ? double(c1 - c0) / hops : -1.0);
        }
        REQUIRE(run(1, 0) == HaltReason::UserDefined1);
        REQUIRE(cpu.Regs()[2] == 1);
        const u32 middle = steps / 2 * 3;
        // Reverse one condition. The old fast path would leave r2 clear.
        words[middle + 1] = thumb ? 0xd000u : 0x0a000000u;
        cpu.InvalidateCacheRange((middle + 1) * sizeof(words[0]), sizeof(words[0]));
        REQUIRE(run(2, 1) == HaltReason::UserDefined1);
        REQUIRE(cpu.Regs()[2] == 1);
        words[middle + 1] = thumb ? 0xd100u : 0x1a000000u;
        cpu.ClearCache();
        REQUIRE(run(2, 1) == HaltReason::UserDefined1);
        REQUIRE(cpu.Regs()[2] == 0);
    }
}

TEST_CASE("A32: forward conditional chains and relinking", "[.][jit-a32-links]") {
    MeasureForwardLinks<ArmTestEnv>();
    MeasureForwardLinks<ThumbTestEnv>();
}

template<typename Env>
static void TestForwardHalt() {
    constexpr bool thumb = sizeof(typename Env::InstructionType) == 2;
    constexpr u32 width = sizeof(typename Env::InstructionType);
    struct ReadEnv final : Env {
        A32::Jit* cpu = nullptr;
        bool interrupt = false;
        u64 MemoryRead(u32, size_t) override {
            if (interrupt)
                cpu->HaltExecution(HaltReason::UserDefined2);
            return 1;
        }
        void CallSVC(u32) override { cpu->HaltExecution(HaltReason::UserDefined1); }
    };
    for (const bool taken : {true, false}) {
        for (const u32 alignment : {1u, 16u}) {
            CAPTURE(thumb, taken, alignment);
            ReadEnv env;
            // ldr r0,[r1] / cmp r0,#0 / bne target / mov r2,#7 /
            // target: mov r3,#42 / svc #1
            if constexpr (thumb)
                env.code_mem = {0x6808, 0x2800, u16(taken ? 0xd100 : 0xd000), 0x2207, 0x232a, 0xdf01};
            else
                env.code_mem = {0xe5910000, 0xe3500000, taken ? 0x1a000000u : 0x0a000000u,
                                0xe3a02007, 0xe3a0302a, 0xef000001};
            env.PadCodeMem();
            A32::UserConfig config;
            config.callbacks = &env;
            config.enable_cycle_counting = false;
            config.compact_block_links = config.cold_code_region = true;
            config.check_halt_on_memory_access = true;
            config.block_alignment = alignment;
            config.code_cache_size = 16 * 1024 * 1024;
            A32::Jit cpu{config};
            env.cpu = &cpu;
            const auto run = [&] {
                cpu.Regs() = {};
                cpu.SetCpsr(thumb ? 0x30 : 0x10);
                cpu.Regs()[1] = 0x10000;
                return cpu.Run();
            };
            REQUIRE(run() == HaltReason::UserDefined1);
            REQUIRE(cpu.Regs()[2] == (taken ? 0u : 7u));
            REQUIRE(cpu.Regs()[3] == 42);
            env.interrupt = true;
            REQUIRE(run() == HaltReason::UserDefined2);
            REQUIRE(cpu.Regs()[15] == width * (taken ? 4 : 3));
            REQUIRE(cpu.Regs()[2] == 0);
            REQUIRE(cpu.Regs()[3] == 0);
            REQUIRE(bool(cpu.Cpsr() & 32) == thumb);
            env.code_mem[4] = thumb ? 0x232bu : 0xe3a0302bu;
            cpu.InvalidateCacheRange(4 * width, width);
            REQUIRE(cpu.Run() == HaltReason::UserDefined1);
            REQUIRE(cpu.Regs()[2] == (taken ? 0u : 7u));
            REQUIRE(cpu.Regs()[3] == 43);
            env.interrupt = false;
            REQUIRE(run() == HaltReason::UserDefined1);
            REQUIRE(cpu.Regs()[3] == 43);
        }
    }
}

TEST_CASE("A32: forward links keep their halt exit across target invalidation", "[arm][A32][jit-a32-links]") {
    TestForwardHalt<ArmTestEnv>();
    TestForwardHalt<ThumbTestEnv>();
}

TEST_CASE("A32: links respect cycle budgets and profile prefixes", "[arm][A32][jit-a32-links]") {
    for (bool compact : {false, true}) {
        for (bool counted : {false, true}) {
            CAPTURE(compact, counted);
            LoopEnv<ArmTestEnv> env;
            // Two jumps. The first stays in the same profile region, the
            // second crosses into one with a different cookie.
            env.code_mem = {0xea000000, 0xe3a00001, 0xea000000, 0xe3a00002, 0xe3a0302a, 0xef000001};
            env.PadCodeMem();
            A32::UserConfig config;
            config.callbacks = &env;
            config.enable_cycle_counting = counted;
            config.compact_block_links = config.cold_code_region = compact;
            config.block_alignment = 1;
            config.profile_function_links = true;
            config.profile_cookie = [](u32 pc) { return pc < 16 ? 17u : 41u; };
            config.code_cache_size = 16 * 1024 * 1024;
            A32::Jit cpu{config};
            env.jit = &cpu;
            for (u32 pass = 0; pass < 3; ++pass) {
                if (pass == 2)
                    cpu.InvalidateCacheRange(8, 4);
                cpu.Regs() = {};
                cpu.SetCpsr(0x10);
                if (counted) {
                    env.ticks_left = 1;
                    REQUIRE(cpu.Run() == HaltReason{});
                    REQUIRE(cpu.Regs()[15] == 8);
                    REQUIRE(cpu.GetProfileCookie() == 17);
                    REQUIRE(cpu.Regs()[3] == 0);
                }
                env.ticks_left = 16;
                REQUIRE(cpu.Run() == HaltReason::UserDefined1);
                REQUIRE(cpu.GetProfileCookie() == 41);
                REQUIRE(cpu.Regs()[0] == 0);
                REQUIRE(cpu.Regs()[3] == 42);
            }
        }
    }
}

namespace {
struct HaltEnv final : ArmTestEnv {
    A32::Jit* jit = nullptr;
    u32 reads = 0;
    bool thumb = false;
    bool interrupt = false, invalidate = false;

    u64 MemoryRead(u32, size_t) override {
        if (++reads == 1 && interrupt) {
            if (invalidate)
                jit->InvalidateCacheRange(0x100, 8);
            else
                jit->HaltExecution(HaltReason::UserDefined2);
        }
        // Bound the test even if the first four indirect links miss a halt.
        return (reads < 5 ? 0x100u : 0x200u) | u32(thumb);
    }
    void CallSVC(u32) override {
        jit->HaltExecution(HaltReason::UserDefined1);
    }
};
}

TEST_CASE("A32: indirect exits observe a pending halt", "[.][jit-a32-halt]") {
    for (bool thumb : {false, true}) for (bool pop : {false, true}) for (bool chain : {false, true}) {
        CAPTURE(thumb, pop, chain);
        HaltEnv env;
        env.thumb = thumb;
        env.code_mem.resize(0x208 / 4);
        if (thumb) {
            env.code_mem[0x100 / 4] = pop ? 0x46866808u : 0x47006808u; // ldr r0,[r1] / mov lr,r0 or bx r0
            env.code_mem[0x104 / 4] = 0x4770u; // bx lr
            env.code_mem[0x200 / 4] = 0xdf01u; // svc #1
        } else {
            env.code_mem[0x100 / 4] = pop ? 0xe591e000u : 0xe5910000u; // ldr lr or r0,[r1]
            env.code_mem[0x104 / 4] = pop ? 0xe12fff1eu : 0xe12fff10u; // bx lr or r0
            env.code_mem[0x200 / 4] = 0xef000001u;
        }
        A32::UserConfig config;
        config.callbacks = &env;
        config.enable_cycle_counting = false;
        config.enable_block_frame_chain = chain;
        config.check_halt_on_memory_access = true;
        config.cold_code_region = config.compact_block_links = true;
        config.block_alignment = 1;
        A32::Jit cpu{config};
        env.jit = &cpu;
        const auto run = [&] {
            cpu.SetCpsr(thumb ? 0x30 : 0x10);
            cpu.Regs() = {};
            cpu.Regs()[1] = 0x10000;
            cpu.Regs()[15] = 0x100;
            return cpu.Run();
        };
        REQUIRE(run() == HaltReason::UserDefined1);
        REQUIRE(env.reads == 5);
        for (bool invalidate : {false, true}) {
            CAPTURE(invalidate);
            env.reads = 0;
            env.interrupt = true;
            env.invalidate = invalidate;
            const auto reason = run();
            REQUIRE(reason == (invalidate ? HaltReason::CacheInvalidation : HaltReason::UserDefined2));
            REQUIRE(env.reads == 1);
            REQUIRE(cpu.Regs()[15] == 0x100);
            REQUIRE(bool(cpu.Cpsr() & 32) == thumb);
            if (invalidate) {
                // The pending target must get the new code before its first fetch.
                env.code_mem[0x100 / 4] = thumb ? 0xdf01232au : 0xe3a0302au; // mov r3,#42
                env.code_mem[0x104 / 4] = 0xef000001u;
            }
            REQUIRE(cpu.Run() == HaltReason::UserDefined1);
            REQUIRE(env.reads == (invalidate ? 1u : 5u));
            REQUIRE(cpu.Regs()[3] == (invalidate ? 42u : 0u));
        }
    }
}

// A real BLX puts the continuation in the return stack. Exercise a
// direct hit as well as the miss path above, with and without the table.
TEST_CASE("A32: a predicted return cannot consume a pending halt", "[.][jit-a32-halt]") {
    for (bool thumb : {false, true}) for (bool table : {false, true}) {
        CAPTURE(thumb, table);
        HaltEnv env;
        env.thumb = thumb;
        env.code_mem.resize(0x108 / 4);
        env.code_mem[0] = 0xe12fff34u; // blx r4
        env.code_mem[1] = 0xef000001u; // svc #1
        env.code_mem[0x100 / 4] = thumb ? 0x4770680au : 0xe5912000u; // ldr r2,[r1] / Thumb bx lr
        env.code_mem[0x104 / 4] = 0xe12fff1eu; // ARM bx lr
        A32::UserConfig config;
        config.callbacks = &env;
        config.enable_cycle_counting = false;
        config.check_halt_on_memory_access = true;
        config.cold_code_region = config.compact_block_links = true;
        config.block_alignment = 1;
        if (!table) config.optimizations &= ~OptimizationFlag::FastDispatch;
        A32::Jit cpu{config};
        env.jit = &cpu;
        for (bool stop : {false, true}) {
            env.reads = 0;
            env.interrupt = stop;
            cpu.SetCpsr(0x10);
            cpu.Regs() = {};
            cpu.Regs()[1] = 0x10000;
            cpu.Regs()[4] = 0x100 | u32(thumb);
            const auto reason = cpu.Run();
            REQUIRE(env.reads == 1);
            REQUIRE(cpu.Regs()[2] == (0x100 | u32(thumb)));
            REQUIRE(cpu.Regs()[14] == 4);
            REQUIRE_FALSE(cpu.Cpsr() & 32);
            if (stop) {
                REQUIRE(reason == HaltReason::UserDefined2);
                REQUIRE(cpu.Regs()[15] == 4);
                REQUIRE(cpu.Run() == HaltReason::UserDefined1);
            } else {
                REQUIRE(reason == HaltReason::UserDefined1);
            }
        }
    }
}

TEST_CASE("A32: interrupted loads to PC publish the new mode and stack", "[.][jit-a32-halt]") {
    for (bool thumb : {false, true}) {
        CAPTURE(thumb);
        HaltEnv env;
        env.thumb = !thumb;
        env.code_mem.resize(0x108 / 4);
        env.code_mem[0] = thumb ? 0xbd00u : 0xe591f000u; // pop {pc} or ldr pc,[r1]
        env.code_mem[0x100 / 4] = thumb ? 0xef000001u : 0xdf01u;
        A32::UserConfig config;
        config.callbacks = &env;
        config.enable_cycle_counting = false;
        config.check_halt_on_memory_access = true;
        A32::Jit cpu{config};
        env.jit = &cpu;
        for (bool stop : {false, true}) {
            env.reads = 0;
            env.interrupt = stop;
            cpu.SetCpsr(thumb ? 0x30 : 0x10);
            cpu.Regs() = {};
            cpu.Regs()[1] = cpu.Regs()[13] = 0x10000;
            const auto reason = cpu.Run();
            REQUIRE(env.reads == 1);
            REQUIRE(bool(cpu.Cpsr() & 32) == !thumb);
            REQUIRE(cpu.Regs()[13] == (thumb ? 0x10004u : 0x10000u));
            if (stop) {
                REQUIRE(reason == HaltReason::UserDefined2);
                REQUIRE(cpu.Regs()[15] == 0x100);
                REQUIRE(cpu.Run() == HaltReason::UserDefined1);
            } else {
                REQUIRE(reason == HaltReason::UserDefined1);
            }
        }
    }
}

// A first visit takes the C++ lookup edge and can request a halt during
// translation itself. Do not enter the new block until the next Run.
TEST_CASE("A32: a stop during an indirect lookup takes effect before entry", "[.][jit-a32-halt]") {
    struct FetchEnv final : ArmTestEnv {
        A32::Jit* jit = nullptr;
        bool stop = true;
        std::optional<u32> MemoryReadCode(u32 pc) override {
            if (stop && pc == 0x100) {
                stop = false;
                jit->HaltExecution(HaltReason::UserDefined2);
            }
            return ArmTestEnv::MemoryReadCode(pc);
        }
        void CallSVC(u32) override {
            jit->HaltExecution(HaltReason::UserDefined1);
        }
    } env;
    env.code_mem.resize(0x108 / 4);
    env.code_mem[0] = 0xe12fff14u; // bx r4
    env.code_mem[0x100 / 4] = 0xe3a0302au; // mov r3,#42
    env.code_mem[0x104 / 4] = 0xef000001u;
    A32::UserConfig config;
    config.callbacks = &env;
    config.enable_cycle_counting = false;
    A32::Jit cpu{config};
    env.jit = &cpu;
    cpu.SetCpsr(0x10);
    cpu.Regs()[4] = 0x100;
    REQUIRE(cpu.Run() == HaltReason::UserDefined2);
    REQUIRE_FALSE(env.stop);
    REQUIRE(cpu.Regs()[3] == 0);
    REQUIRE(cpu.Regs()[15] == 0x100);
    REQUIRE(cpu.Run() == HaltReason::UserDefined1);
    REQUIRE(cpu.Regs()[3] == 42);
}

TEST_CASE("A32: CPU construction and dispatch table reset", "[.][jit-a32-branches]") {
    constexpr unsigned count = 12;
    std::array<LoopEnv<ArmTestEnv>, count> env;
    std::array<std::unique_ptr<A32::Jit>, count> cpus;
    for (auto& e : env) {
        e.code_mem = {0xe2800001, 0xe12fff1e, 0xe12fff36, 0xef000001}; // add / bx lr / blx r6 / svc
        e.PadCodeMem();
    }
    A32::UserConfig config;
    config.enable_cycle_counting = false;
    config.cold_code_region = config.compact_block_links = true;
    config.block_alignment = 1;
    config.code_cache_size = 16 * 1024 * 1024;
    auto measure = [&](const char* name, auto work) {
        const auto kb = AnonymousKiB();
        const auto cpu = ThreadNs();
        const auto start = std::chrono::steady_clock::now();
        work();
        const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
        const auto end = ThreadNs();
        const auto after = AnonymousKiB();
        std::printf("A32TABLE %s count=%u wall_ns=%.1f cpu_ns=%.1f delta_kib=%lld\n", name, count,
                    elapsed.count() / count, cpu >= 0 && end >= cpu ? double(end - cpu) / count : -1.0,
                    kb >= 0 && after >= 0 ? after - kb : -1LL);
    };
    measure("create", [&] {
        for (unsigned i = 0; i < count; ++i) {
            config.callbacks = &env[i];
            cpus[i] = std::make_unique<A32::Jit>(config);
            env[i].jit = cpus[i].get();
        }
    });
    auto run = [&](bool clear) {
        for (auto& cpu : cpus) {
            if (clear) cpu->ClearCache();
            cpu->SetCpsr(0x10);
            cpu->Regs() = {};
            cpu->Regs()[15] = 8;
            REQUIRE(cpu->Run() == HaltReason::UserDefined1);
            REQUIRE(cpu->Regs()[0] == 1);
        }
    };
    measure("first", [&] { run(false); });
    measure("clear", [&] { run(true); });
    run(false);
}

// Time construction through the first 256 different indirect targets,
// including first touches of the lookup table, then repeat on warm code.
static void MeasureIndirectCalls(bool thumb, unsigned targets = 256, bool varied = false) {
    struct Calls final : ArmTestEnv {
        A32::Jit* cpu = nullptr;
        u32 prefix = 0;
        bool thumb = false;
        bool varied = false;

        // Keep each function in its own 16-byte slot, changing both
        // the immediate and the number of register operations.
        static u32 shape(u32 pc) {
            return ((pc >> 4) ^ (pc >> 9) ^ (pc >> 17) ^ (pc >> 21)) * 391u + 1;
        }
        std::optional<u32> MemoryReadCode(u32 pc) override {
            if (pc >= 0x1000 && pc < 0x1100) {
                if (pc == 0x1000 + prefix * 8)
                    return 0xef000001;
                return (pc & 4) ? 0xe0233002u : 0xe0822003u;
            }
            switch (pc) {
            case 0: return 0xe12fff36;  // blx r6
            case 4: return 0xe0866007;  // add r6,r6,r7
            case 8: return 0xe0877008;  // add r7,r7,r8
            case 12: return 0xe2555001; // subs r5,r5,#1
            case 16: return 0x1afffffa; // bne 0
            case 20: return 0xef000001; // svc #1
            default:
                if (!varied) {
                    if (thumb) return 0x47703001u; // adds r0,#1 / bx lr
                    return (pc & 4) ? 0xe12fff1eu : 0xe2800001u; // bx lr / add r0,r0,#1
                }
                // Add a destination-specific immediate to R0. Some
                // functions also add R0 to R2 and XOR R2 into R3.
                const u32 seed = shape(pc & ~15u);
                const unsigned count = 1 + (seed >> 8) % 3;
                const unsigned off = pc & 15;
                if (thumb) {
                    const auto half = [&](unsigned i) {
                        if (i >= count) return 0x4770u;
                        if (i == 0) return 0x3000u | (seed & 255);
                        return i == 1 ? 0x1812u : 0x4053u;
                    };
                    return half(off / 2) | (half(off / 2 + 1) << 16);
                }
                if (off / 4 >= count) return 0xe12fff1eu;
                if (!off) return 0xe2800000u | (seed & 255);
                return off == 4 ? 0xe0822000u : 0xe0233002u;
            }
        }
        void CallSVC(u32) override { cpu->HaltExecution(HaltReason::UserDefined1); }
    } env;
    env.thumb = thumb;
    env.varied = varied;
    A32::UserConfig config;
    config.callbacks = &env;
    config.enable_cycle_counting = false;
    config.cold_code_region = config.compact_block_links = true;
    config.block_alignment = 1;
    config.code_cache_size = 16 * 1024 * 1024;
    // A zero label varies spacing from 16 to 6,136 bytes.
    for (u32 stride : {16u, 256u, 4096u, 65536u, 0u}) {
        if (varied && !stride) continue; // Variable spacing can start halfway through a slot.
        CAPTURE(stride, targets, varied, thumb);
        u32 expected = targets;
        if (varied) {
            expected = 0;
            for (u32 j = 0; j < targets; ++j)
                expected += Calls::shape(0x40000 + j * stride) & 255;
        }
        const auto before = ThreadNs();
        const auto start = std::chrono::steady_clock::now();
        A32::Jit cpu{config};
        env.cpu = &cpu;
        const auto run = [&] {
            cpu.SetCpsr(0x10);
            cpu.Regs() = {};
            cpu.Regs()[5] = targets;
            cpu.Regs()[6] = 0x40000 | u32(thumb);
            cpu.Regs()[7] = stride ? stride : 16;
            cpu.Regs()[8] = stride ? 0 : 24;
            return cpu.Run() == HaltReason::UserDefined1 && cpu.Regs()[0] == expected;
        };
        REQUIRE(run());
        const auto cold = std::chrono::steady_clock::now();
        const auto warm = ThreadNs();
        const unsigned repeats = varied ? 32 : 2048;
        bool ok = true;
        for (unsigned i = 0; i < repeats; ++i)
            ok &= run();
        const auto after = ThreadNs();
        const std::chrono::duration<double, std::nano> first = cold - start;
        const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - cold;
        REQUIRE(ok);
        if (!varied) std::printf("%c32CALL stride=%u cold_ns=%.1f hot_ns=%.3f cold_cpu=%.1f hot_cpu=%.3f\n", thumb ? 'T' : 'A', stride,
                    first.count(), elapsed.count() / (repeats * targets),
                    before >= 0 && warm >= before ? double(warm - before) : -1.0,
                    warm >= 0 && after >= warm ? double(after - warm) / (repeats * targets) : -1.0);
        // A single indirect site with a much larger target set. Vary the
        // generated addresses while keeping the sequence of guests fixed.
        const unsigned batch = 65536 / targets;
        for (u32 layout = 0; layout < (varied ? 8u : 16u); ++layout) {
            if (layout) {
                cpu.ClearCache();
                env.prefix = layout;
                cpu.SetCpsr(0x10);
                cpu.Regs() = {};
                cpu.Regs()[15] = 0x1000;
                REQUIRE(cpu.Run() == HaltReason::UserDefined1);
                REQUIRE(run());
            }
            const auto t0 = ThreadNs();
            const auto w0 = std::chrono::steady_clock::now();
            for (unsigned i = 0; i < batch; ++i)
                ok &= run();
            const std::chrono::duration<double, std::nano> wall = std::chrono::steady_clock::now() - w0;
            const auto t1 = ThreadNs();
            REQUIRE(ok);
            if (varied) {
                std::printf("A32XFER mixed_%c%u_%u ", thumb ? 'T' : 'A', targets, stride);
            } else {
                std::printf("A32XFER %s%u ", thumb ? "wide_thumb" : "wide", stride);
            }
            std::printf("%u %u %.3f %.3f\n", layout, batch * targets,
                        wall.count() / (batch * targets), t0 >= 0 && t1 >= t0 ? double(t1 - t0) / (batch * targets) : -1.0);
        }
    }
}

TEST_CASE("A32: indirect calls to nearby and scattered functions", "[.][jit-a32-branches]") {
    MeasureIndirectCalls(false);
    MeasureIndirectCalls(true);
}

TEST_CASE("A32: indirect dispatch with varying callee bodies and working sets", "[.][jit-a32-branches]") {
    for (unsigned targets : {16u, 64u, 256u, 1024u}) {
        MeasureIndirectCalls(false, targets, true);
        MeasureIndirectCalls(true, targets, true);
    }
}

TEST_CASE("A32: a Thumb return can select a different target or mode", "[arm][A32][jit-a32-transfers]") {
    LoopEnv<ArmTestEnv> env;
    auto& code = env.code_mem;
    code.resize(140);
    code[0] = 0xe12fff36; // blx r6
    code[1] = 0xef000001; // svc #1 at the predicted return address
    code[64] = 0x31023001; // adds r0,#1 / adds r1,#2
    code[65] = 0x33043203; // adds r2,#3 / adds r3,#4
    code[66] = 0x35063405; // adds r4,#5 / adds r5,#6
    code[67] = 0x477046be; // mov lr,r7 / bx lr
    code[129] = 0xef000001;

    for (bool table : {true, false}) {
        CAPTURE(table);
        A32::UserConfig config;
        config.callbacks = &env;
        config.enable_cycle_counting = false;
        config.optimizations |= OptimizationFlag::ReturnStackBuffer;
        if (!table) config.optimizations &= ~OptimizationFlag::FastDispatch;
        A32::Jit cpu{config};
        env.jit = &cpu;
        for (u32 pass = 0; pass < 3; ++pass) {
            code[128] = 0xe3a00020 | pass; // mov r0,#32+pass
            code[136] = 0xdf012010 | pass; // movs r0,#16+pass / svc #1
            if (pass == 1) cpu.InvalidateCacheRange(0x200, 0x24);
            if (pass == 2) cpu.ClearCache();
            for (u32 target : {4u, 0x202u, 0x221u, 0x202u, 0x221u, 4u}) {
                CAPTURE(pass, target);
                cpu.Regs() = {};
                cpu.Regs()[6] = 0x101;
                cpu.Regs()[7] = target;
                cpu.SetCpsr(0x10);
                cpu.SetFpscr(pass == 2 ? 0x01000000 : 0);
                REQUIRE(cpu.Run() == HaltReason::UserDefined1);
                REQUIRE(cpu.Regs()[0] == (target == 4 ? 1u : (target & 1 ? 16u : 32u) + pass));
                REQUIRE(cpu.Regs()[5] == 6);
                REQUIRE(cpu.Regs()[14] == target);
                REQUIRE(bool(cpu.Cpsr() & 32) == bool(target & 1));
            }
        }
    }
}

// Keep guest work constant across a sweep of generated code placements.
// Exercise mixed targets at a single BLX and a single return shared by
// multiple BLX sites. The register checks make each callee observable.
TEST_CASE("A32: register branches, calls and returns across layouts", "[.][jit-a32-transfers]") {
    if (const char* stats = std::getenv("VENTURE_JIT_CODE_STATS"))
        REQUIRE(CodeStats::Enable(stats));

    enum class Read { None, Callback, Direct };
    struct Case {
        const char* name;
        u32 targets = 1;
        u32 sites = 1;
        bool thumb = false;
        bool branch = false;
        bool diverse = false;
        bool caller_thumb = false;
        Read read = Read::None;
    };
    constexpr Case cases[]{
        {"blx"}, {"blx_two", 2}, {"blx_eight", 8}, {"blx_shared", 1, 8},
        {"blx_diverse", 8, 1, false, false, true},
        {"thumb", 1, 1, true}, {"thumb_two", 2, 1, true}, {"thumb_eight", 8, 1, true},
        {"native_thumb", 1, 1, true, false, false, true},
        {"native_thumb_two", 2, 1, true, false, false, true},
        {"native_thumb_eight", 8, 1, true, false, false, true},
        {"from_thumb", 1, 1, false, false, false, true},
        {"from_thumb_eight", 8, 1, false, false, false, true},
        {"bx", 1, 1, false, true}, {"bx_eight", 8, 1, false, true},
        {"load_arm", 1, 1, false, false, false, false, Read::Callback},
        {"load_thumb", 1, 1, true, false, false, false, Read::Callback},
        {"direct_arm", 1, 1, false, false, false, false, Read::Direct},
        {"direct_thumb", 1, 1, true, false, false, false, Read::Direct},
    };
    constexpr u32 extra[]{1, 2, 3, 4, 8, 9, 10};
    constexpr u32 helper = 0x1000;
    constexpr u32 count = 131072;
    for (auto c : cases) {
        CAPTURE(c.name);
        const u32 stride = c.thumb ? 32 : 64;
        LoopEnv<ArmTestEnv> env;
        A32::UserConfig config;
        config.callbacks = &env;
        config.enable_cycle_counting = false;
        config.cold_code_region = config.compact_block_links = true;
        config.block_alignment = 1;
        config.code_cache_size = 16 * 1024 * 1024;
        // At guest address zero the callback reads BLX from the code image.
        // Distinct backing data proves that the direct case bypassed it.
        alignas(4096) static const u32 page[1024]{0x12345678};
        if (c.read != Read::None)
            config.check_halt_on_memory_access = true;
        if (c.read == Read::Direct)
            config.fastmem_pointer = reinterpret_cast<std::uintptr_t>(page);
        A32::Jit cpu{config};
        env.jit = &cpu;
        auto& code = env.code_mem;
        if (c.caller_thumb) {
            code = {0x3d0147b0, 0xdf01d1fc}; // blx r6 / subs r5,#1 / bne 0 / svc #1
        } else {
            code.assign(c.sites, c.branch ? 0xe12fff16 : 0xe12fff36); // bx r6 or blx r6
            code.push_back(0xe2555001); // subs r5,r5,#1
            code.push_back(0x1a000000 | ((0u - c.sites - 3) & 0xffffff)); // bne 0
            code.push_back(0xef000001); // svc #1
        }
        code.resize((helper + c.targets * stride) / 4);
        for (u32 i = 0; i < c.targets; ++i) {
            auto at = (helper + i * stride) / 4;
            const bool wrap = i + 1 == c.targets;
            const u32 step = wrap ? i * stride : stride;
            if (c.read != Read::None) {
                // ldr r3,[r1] / add r0,#1 / bx lr
                code[at++] = c.thumb ? 0x3001680bu : 0xe5913000u;
                if (!c.thumb)
                    code[at++] = 0xe2800001u;
                code[at] = c.thumb ? 0x4770u : 0xe12fff1eu;
            } else if (c.thumb) {
                // adds r0,#i+1 / advance r6 to the next target / bx lr
                const u32 next = c.targets == 1 ? 0x4770 : ((wrap ? 0x3e00 : 0x3600) | step);
                code[at++] = (next << 16) | 0x3000 | (i + 1);
                code[at] = 0x4770;
            } else {
                code[at++] = 0xe2800000 | (i + 1); // add r0,r0,#i+1
                if (c.targets > 1)
                    code[at++] = (wrap ? 0xe2466f00 : 0xe2866f00) | (step / 4);
                if (c.diverse) {
                    for (u32 j = 0; j < i; ++j)
                        code[at++] = 0xe2800001 | (extra[j] << 16) | (extra[j] << 12);
                }
                code[at] = c.branch ? 0xea000000 | ((1u - at - 2) & 0xffffff) : 0xe12fff1e;
            }
        }
        for (u32 layout = 0; layout < 32; ++layout) {
            CAPTURE(layout);
            cpu.ClearCache();
            if (layout) {
                u32 at = 128;
                for (u32 i = 0; i < layout; ++i) {
                    code[at++] = 0xe0822003; // add r2,r2,r3
                    code[at++] = 0xe0233002; // eor r3,r3,r2
                }
                code[at] = 0xef000001;
                cpu.SetCpsr(0x10);
                cpu.Regs()[15] = 128 * 4;
                REQUIRE(cpu.Run() == HaltReason::UserDefined1);
            }
            for (u32 calls : {256u, count}) {
                cpu.SetCpsr(c.caller_thumb ? 0x30 : 0x10);
                cpu.Regs() = {};
                cpu.Regs()[5] = calls / c.sites;
                cpu.Regs()[6] = helper | u32(c.thumb);
                const auto before = ThreadNs();
                const auto start = std::chrono::steady_clock::now();
                const auto reason = cpu.Run();
                const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
                const auto after = ThreadNs();
                REQUIRE(reason == HaltReason::UserDefined1);
                REQUIRE(cpu.Regs()[0] == calls * (c.targets + 1) / 2);
                REQUIRE(cpu.Regs()[5] == 0);
                if (c.read != Read::None)
                    REQUIRE(cpu.Regs()[3] == (c.read == Read::Direct ? page[0] : code[0]));
                REQUIRE(cpu.Regs()[6] == (helper | u32(c.thumb)));
                REQUIRE(cpu.Regs()[14] == (c.branch ? 0 : c.caller_thumb ? 3 : 4 * c.sites));
                REQUIRE(bool(cpu.Cpsr() & 32) == c.caller_thumb);
                if (c.diverse) {
                    for (u32 j = 0; j < std::size(extra); ++j)
                        REQUIRE(cpu.Regs()[extra[j]] == (calls / c.targets) * (c.targets - j - 1));
                }
                if (calls == count)
                    std::printf("A32XFER %s %u %u %.3f %.3f\n", c.name, layout, calls, elapsed.count() / calls,
                                before >= 0 && after >= before ? double(after - before) / calls : -1.0);
            }
        }
    }
}
#endif

TEST_CASE("A32: conditional loop throughput", "[.][jit-a32-branches]") {
    // Stop with SVC. The timed region contains guest execution only.
    Measure<ArmTestEnv>("subs", {0xe2500001, 0x1afffffd, 0xef000000}, 0, 0);
    Measure<ArmTestEnv>("unsigned", {0xe2811001, 0xe1510000, 0x3afffffc, 0xef000000}, 1'000'000, 1'000'000);
    Measure<ArmTestEnv>("signed", {0xe2811001, 0xe1510000, 0xbafffffc, 0xef000000}, 1'000'000, 1'000'000);
    Measure<ArmTestEnv>("higher", {0xe2400001, 0xe3500000, 0x8afffffc, 0xef000000}, 0, 0);
    // tst r0,#1 / beq skip / add r1,r1,#1 / skip: subs r0,r0,#1 / bne loop
    Measure<ArmTestEnv>("parity", {0xe3100001, 0x0a000000, 0xe2811001, 0xe2500001, 0x1afffffa, 0xef000000}, 0, 500'000);
    // A predicated instruction before BNE shares the condition on entry.
    Measure<ArmTestEnv>("predicated", {0xe3500000, 0x12400001, 0x1afffffc, 0xef000000}, 0, 0);
    Measure<ThumbTestEnv>("thumb_subs", {0x3801, 0xd1fd, 0xdf00}, 0, 0);
    Measure<ThumbTestEnv>("thumb_cmp", {0x3101, 0x4281, 0xd3fc, 0xdf00}, 1'000'000, 1'000'000);
}

TEST_CASE("arm: conditional exits retain cycle-counted boundaries", "[arm][A32][a32-branch]") {
    ArmTestEnv env;
    env.code_mem = {0xe2500001, 0x1afffffd, 0xef000000};
    const A32::LocationDescriptor location{0, {}, {}};
    for (bool counted : {true, false}) {
        A32::TranslationOptions options{A32::ArchVersion::v8};
        options.enable_cycle_counting = counted;
        IR::Block block{location};
        A32::Translate(block, location, &env, options);
        REQUIRE(block.CycleCount() == (counted ? 1 : 2));
        REQUIRE(A32::LocationDescriptor{block.EndLocation()}.PC() == (counted ? 4 : 8));
        REQUIRE(std::holds_alternative<IR::Term::If>(block.terminal) == !counted);
    }
}

// Test all fourteen conditions against independently computed guest flags.
// A taken branch skips a MOV and both paths stop at the same SVC.
TEST_CASE("arm: conditional exits use the last guest NZCV", "[arm][A32][a32-branch]") {
    constexpr std::array values{0u, 1u, 2u, 0x7fffffffu, 0x80000000u, 0x80000001u, 0xfffffffeu, 0xffffffffu};
    for (bool compact : {false, true}) {
        LoopEnv<ArmTestEnv> env;
        struct Case {
            u32 op;
            bool subtract, use_carry, write;
        };
        constexpr Case cases[]{
            {0xe1500001, true, false, false}, // cmp r0,r1
            {0xe0502001, true, false, true},  // subs r2,r0,r1
            {0xe0902001, false, false, true}, // adds r2,r0,r1
            {0xe0b02001, false, true, true},  // adcs r2,r0,r1
            {0xe0d02001, true, true, true},   // sbcs r2,r0,r1
        };
        // No intervening instruction, a plain register store, and a host
        // flag clobber that must leave the guest flags intact.
        constexpr std::array between{0u, 0xe1a04001u, 0xe0244001u}; // mov r4,r1 / eor r4,r4,r1
        for (const auto& test : cases) {
            for (const auto extra : between) {
                for (u32 cc = 0; cc < 14; ++cc) {
                    env.code_mem.push_back(test.op);
                    if (extra)
                        env.code_mem.push_back(extra);
                    env.code_mem.insert(env.code_mem.end(), {(cc << 28) | 0x0a000000, 0xe3a03001, 0xef000000});
                }
            }
        }
        env.PadCodeMem();

        A32::UserConfig config;
        config.callbacks = &env;
        config.enable_cycle_counting = false;
        config.compact_block_links = compact;
        config.cold_code_region = compact;
        A32::Jit jit{config};
        env.jit = &jit;
        u32 pc = 0;
        for (const auto& test : cases) {
            for (const auto extra : between) {
                for (u32 cc = 0; cc < 14; ++cc, pc += extra ? 20 : 16) {
                    for (u32 a : values) {
                        for (u32 b : values) {
                            for (u32 c = 0; c <= u32(test.use_carry); ++c) {
                                const u32 rhs = test.subtract ? ~b : b;
                                const u64 sum = u64(a) + rhs + (test.use_carry ? c : u32(test.subtract));
                                const u32 result = u32(sum);
                                const bool n = (result >> 31) != 0;
                                const bool z = result == 0;
                                const bool carry = (sum >> 32) != 0;
                                const bool v = ((a ^ result) & (rhs ^ result)) >> 31;
                                const u32 nzcv = (n << 3) | (z << 2) | (carry << 1) | v;
                                const bool positive[]{z, carry, n, v, carry && !z, n == v, n == v && !z};
                                const bool taken = positive[cc / 2] != bool(cc & 1);

                                jit.Regs() = {};
                                jit.Regs()[0] = a;
                                jit.Regs()[1] = b;
                                jit.Regs()[4] = 0x12345678;
                                jit.Regs()[15] = pc;
                                jit.SetCpsr((c << 29) | 0x1d0);
                                const auto reason = jit.Run();
                                CAPTURE(compact, test.op, extra, cc, a, b, c);
                                REQUIRE(reason == HaltReason::UserDefined1);
                                REQUIRE((jit.Cpsr() >> 28) == nzcv);
                                REQUIRE(jit.Regs()[2] == (test.write ? result : 0));
                                REQUIRE(jit.Regs()[3] == u32(!taken));
                            }
                        }
                    }
                }
            }
        }
    }
}

TEST_CASE("arm: conditional backedges can be invalidated and stepped", "[arm][A32][a32-branch]") {
    LoopEnv<ArmTestEnv> env;
    env.code_mem = {0xe2500001, 0x1afffffd, 0xef000000}; // subs r0,#1 / bne loop / svc
    env.PadCodeMem();
    A32::UserConfig config;
    config.callbacks = &env;
    config.enable_cycle_counting = false;
    config.compact_block_links = true;
    config.cold_code_region = true;
    A32::Jit jit{config};
    env.jit = &jit;
    auto reset = [&] {
        jit.Regs() = {};
        jit.SetCpsr(0x1d0);
        jit.Regs()[0] = 5;
    };
    reset();
    REQUIRE(jit.Run() == HaltReason::UserDefined1);
    REQUIRE(jit.Regs()[0] == 0);

    // Invalidate only the branch at the end of the block. EQ exits at 4.
    env.code_mem[1] = 0x0afffffd;
    jit.InvalidateCacheRange(4, 4);
    reset();
    REQUIRE(jit.Run() == HaltReason::UserDefined1);
    REQUIRE(jit.Regs()[0] == 4);

    env.code_mem[1] = 0x1afffffd;
    jit.InvalidateCacheRange(4, 4);
    reset();
    REQUIRE(jit.Run() == HaltReason::UserDefined1);
    REQUIRE(jit.Regs()[0] == 0);
    reset();
    jit.Step();
    REQUIRE(jit.Regs()[0] == 4);
    REQUIRE(jit.Regs()[15] == 4);
    jit.Step();
    REQUIRE(jit.Regs()[15] == 0);
    jit.Regs()[0] = 1;
    jit.Step();
    jit.Step();
    REQUIRE(jit.Regs()[15] == 8);
}

TEST_CASE("arm: a conditional self link still observes halt requests", "[arm][A32][a32-branch]") {
    struct HaltEnv : ArmTestEnv {
        A32::Jit* jit = nullptr;
        unsigned reads = 0;
        u64 MemoryRead(u32, size_t) override {
            if (++reads == 3)
                jit->HaltExecution(HaltReason::UserDefined2);
            return 123;
        }
        void CallSVC(u32) override {
            jit->HaltExecution(HaltReason::UserDefined1);
        }
    } env;
    // ldr r2,[r1] / subs r0,#1 / bne loop / svc
    env.code_mem = {0xe5912000, 0xe2500001, 0x1afffffc, 0xef000000};
    env.PadCodeMem();
    A32::UserConfig config;
    config.callbacks = &env;
    config.enable_cycle_counting = false;
    config.compact_block_links = true;
    config.cold_code_region = true;
    A32::Jit jit{config};
    env.jit = &jit;
    jit.SetCpsr(0x1d0);
    jit.Regs()[0] = 8;
    jit.Regs()[1] = 0x1000;
    REQUIRE(jit.Run() == HaltReason::UserDefined2);
    REQUIRE(env.reads == 3);
    REQUIRE(jit.Regs()[15] == 0);
    REQUIRE(jit.Regs()[0] == 5);
    REQUIRE(jit.Run() == HaltReason::UserDefined1);
    REQUIRE(env.reads == 8);
    REQUIRE(jit.Regs()[0] == 0);
}
