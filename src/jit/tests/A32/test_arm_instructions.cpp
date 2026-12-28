// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <array>

#include <catch2/catch_test_macros.hpp>

#include "tests/A32/testenv.h"
#include "tests/native/testenv.h"
#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/interface/A32/a32.h"

using namespace Dynarmic;

static A32::UserConfig GetUserConfig(ArmTestEnv* testenv) {
    A32::UserConfig user_config;
    user_config.optimizations &= ~OptimizationFlag::FastDispatch;
    user_config.callbacks = testenv;
    return user_config;
}

TEST_CASE("arm: Opt Failure: Const folding in MostSignificantWord", "[arm][A32]") {
    // This was a randomized test-case that was failing.
    // This was due to constant folding for MostSignificantWord
    // failing to take into account an associated GetCarryFromOp
    // pseudoinstruction.

    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xe30ad071,  // movw, sp, #41073
        0xe75efd3d,  // smmulr lr, sp, sp
        0xa637af1e,  // shadd16ge r10, r7, lr
        0xf57ff01f,  // clrex
        0x86b98879,  // sxtahhi r8, r9, r9, ror #16
        0xeafffffe,  // b +#0
    };

    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 6;
    CheckedRun([&]() { jit.Run(); });

    // If we don't trigger the GetCarryFromOp ASSERT, we're fine.
}

TEST_CASE("arm: Unintended modification in SetCFlag", "[arm][A32]") {
    // This was a randomized test-case that was failing.
    //
    // IR produced for location {12, !T, !E} was:
    // %0     = GetRegister r1
    // %1     = SubWithCarry %0, #0x3e80000, #1
    // %2     = GetCarryFromOp %1
    // %3     = GetOverflowFromOp %1
    // %4     = MostSignificantBit %1
    //          SetNFlag %4
    // %6     = IsZero %1
    //          SetZFlag %6
    //          SetCFlag %2
    //          SetVFlag %3
    // %10    = GetRegister r5
    // %11    = AddWithCarry %10, #0x8a00, %2
    //          SetRegister r4, %11
    //
    // The reference to %2 in instruction %11 was the issue, because instruction %8
    // told the register allocator it was a Use but then modified the value.
    // Changing the EmitSet*Flag instruction to declare their arguments as UseScratch
    // solved this bug.

    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xe35f0cd9,  // cmp pc, #55552
        0xe11c0474,  // tst r12, r4, ror r4
        0xe1a006a7,  // mov r0, r7, lsr #13
        0xe35107fa,  // cmp r1, #0x3E80000
        0xe2a54c8a,  // adc r4, r5, #35328
        0xeafffffe,  // b +#0
    };

    jit.Regs() = {
        0x6973b6bb, 0x267ea626, 0x69debf49, 0x8f976895, 0x4ecd2d0d, 0xcf89b8c7, 0xb6713f85, 0x15e2aa5,
        0xcd14336a, 0xafca0f3e, 0xace2efd9, 0x68fb82cd, 0x775447c0, 0xc9e1f8cd, 0xebe0e626, 0x0};
    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 6;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.Regs()[0] == 0x00000af1);
    REQUIRE(jit.Regs()[1] == 0x267ea626);
    REQUIRE(jit.Regs()[2] == 0x69debf49);
    REQUIRE(jit.Regs()[3] == 0x8f976895);
    REQUIRE(jit.Regs()[4] == 0xcf8a42c8);
    REQUIRE(jit.Regs()[5] == 0xcf89b8c7);
    REQUIRE(jit.Regs()[6] == 0xb6713f85);
    REQUIRE(jit.Regs()[7] == 0x015e2aa5);
    REQUIRE(jit.Regs()[8] == 0xcd14336a);
    REQUIRE(jit.Regs()[9] == 0xafca0f3e);
    REQUIRE(jit.Regs()[10] == 0xace2efd9);
    REQUIRE(jit.Regs()[11] == 0x68fb82cd);
    REQUIRE(jit.Regs()[12] == 0x775447c0);
    REQUIRE(jit.Regs()[13] == 0xc9e1f8cd);
    REQUIRE(jit.Regs()[14] == 0xebe0e626);
    REQUIRE(jit.Regs()[15] == 0x00000014);
    REQUIRE(jit.Cpsr() == 0x200001d0);
}

TEST_CASE("arm: shsax (Edge-case)", "[arm][A32]") {
    // This was a randomized test-case that was failing.
    //
    // The issue here was one of the words to be subtracted was 0x8000.
    // When the 2s complement was calculated by (~a + 1), it was 0x8000.

    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xe63dbf59,  // shsax r11, sp, r9
        0xeafffffe,  // b +#0
    };

    jit.Regs() = {
        0x3a3b8b18, 0x96156555, 0xffef039f, 0xafb946f2, 0x2030a69a, 0xafe09b2a, 0x896823c8, 0xabde0ded,
        0x9825d6a6, 0x17498000, 0x999d2c95, 0x8b812a59, 0x209bdb58, 0x2f7fb1d4, 0x0f378107, 0x00000000};
    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 2;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.Regs()[0] == 0x3a3b8b18);
    REQUIRE(jit.Regs()[1] == 0x96156555);
    REQUIRE(jit.Regs()[2] == 0xffef039f);
    REQUIRE(jit.Regs()[3] == 0xafb946f2);
    REQUIRE(jit.Regs()[4] == 0x2030a69a);
    REQUIRE(jit.Regs()[5] == 0xafe09b2a);
    REQUIRE(jit.Regs()[6] == 0x896823c8);
    REQUIRE(jit.Regs()[7] == 0xabde0ded);
    REQUIRE(jit.Regs()[8] == 0x9825d6a6);
    REQUIRE(jit.Regs()[9] == 0x17498000);
    REQUIRE(jit.Regs()[10] == 0x999d2c95);
    REQUIRE(jit.Regs()[11] == 0x57bfe48e);
    REQUIRE(jit.Regs()[12] == 0x209bdb58);
    REQUIRE(jit.Regs()[13] == 0x2f7fb1d4);
    REQUIRE(jit.Regs()[14] == 0x0f378107);
    REQUIRE(jit.Regs()[15] == 0x00000004);
    REQUIRE(jit.Cpsr() == 0x000001d0);
}

TEST_CASE("arm: uasx (Edge-case)", "[arm][A32]") {
    // UASX's Rm<31:16> == 0x0000.
    // An implementation that depends on addition overflow to detect
    // if diff >= 0 will fail this testcase.

    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xe6549f35,  // uasx r9, r4, r5
        0xeafffffe,  // b +#0
    };

    jit.Regs()[4] = 0x8ed38f4c;
    jit.Regs()[5] = 0x0000261d;
    jit.Regs()[15] = 0x00000000;
    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 2;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.Regs()[4] == 0x8ed38f4c);
    REQUIRE(jit.Regs()[5] == 0x0000261d);
    REQUIRE(jit.Regs()[9] == 0xb4f08f4c);
    REQUIRE(jit.Regs()[15] == 0x00000004);
    REQUIRE(jit.Cpsr() == 0x000301d0);
}

TEST_CASE("arm: smuad (Edge-case)", "[arm][A32]") {
    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xE700F211,  // smuad r0, r1, r2
        0xeafffffe,  // b +#0
    };

    jit.Regs() = {
        0,           // Rd
        0x80008000,  // Rn
        0x80008000,  // Rm
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
    };
    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 2;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.Regs()[0] == 0x80000000);
    REQUIRE(jit.Regs()[1] == 0x80008000);
    REQUIRE(jit.Regs()[2] == 0x80008000);
    REQUIRE(jit.Cpsr() == 0x080001d0);
}

TEST_CASE("arm: Test InvalidateCacheRange", "[arm][A32]") {
    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xe3a00005,  // mov r0, #5
        0xe3a0100D,  // mov r1, #13
        0xe0812000,  // add r2, r1, r0
        0xeafffffe,  // b +#0 (infinite loop)
    };

    jit.Regs() = {};
    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 4;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.Regs()[0] == 5);
    REQUIRE(jit.Regs()[1] == 13);
    REQUIRE(jit.Regs()[2] == 18);
    REQUIRE(jit.Regs()[15] == 0x0000000c);
    REQUIRE(jit.Cpsr() == 0x000001d0);

    // Change the code
    test_env.code_mem[1] = 0xe3a01007;  // mov r1, #7
    jit.InvalidateCacheRange(/*start_memory_location = */ 4, /* length_in_bytes = */ 4);

    // Reset position of PC
    jit.Regs()[15] = 0;

    test_env.ticks_left = 4;
    CheckedRun([&]() { jit.Run(); });
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.Regs()[0] == 5);
    REQUIRE(jit.Regs()[1] == 7);
    REQUIRE(jit.Regs()[2] == 12);
    REQUIRE(jit.Regs()[15] == 0x0000000c);
    REQUIRE(jit.Cpsr() == 0x000001d0);
}

TEST_CASE("arm: fast dispatch follows an invalidated indirect target", "[arm][A32]") {
    ArmTestEnv test_env;
    A32::UserConfig config = GetUserConfig(&test_env);
    config.optimizations |= OptimizationFlag::FastDispatch;
    A32::Jit jit{config};
    test_env.code_mem = {
        0xe3a00000,  // 0x00: mov r0, #0
        0xe3a04020,  // 0x04: mov r4, #0x20
        0xe12fff34,  // 0x08: blx r4
        0xe2555001,  // 0x0c: subs r5, r5, #1
        0x1afffffc,  // 0x10: bne 0x08
        0xeafffffe,  // 0x14: b +#0
        0xe320f000,  // 0x18: nop
        0xe320f000,  // 0x1c: nop
        0xe2800001,  // 0x20: add r0, r0, #1
        0xe1a0f00e,  // 0x24: mov pc, lr (no RSB pop: returns through the dispatcher too)
    };

    jit.Regs() = {};
    jit.Regs()[5] = 100;
    jit.SetCpsr(0x000001d0);  // User-mode
    test_env.ticks_left = 1000;
    CheckedRun([&]() { jit.Run(); });
    REQUIRE(jit.Regs()[0] == 100);
    REQUIRE(jit.Regs()[15] == 0x14);

    test_env.code_mem[8] = 0xe2800002;  // add r0, r0, #2
    jit.InvalidateCacheRange(0x20, 4);
    jit.Regs()[5] = 100;
    jit.Regs()[15] = 0;
    test_env.ticks_left = 1000;
    CheckedRun([&]() { jit.Run(); });
    REQUIRE(jit.Regs()[0] == 200);
    REQUIRE(jit.Regs()[15] == 0x14);

    jit.ClearCache();
    jit.Regs()[5] = 100;
    jit.Regs()[15] = 0;
    test_env.ticks_left = 1000;
    CheckedRun([&]() { jit.Run(); });
    REQUIRE(jit.Regs()[0] == 200);
}

// Hidden: indirect call loop cost with and without FastDispatch (run with "[bench]").
TEST_CASE("arm: fast dispatch indirect call loop timing", "[.][bench]") {
    const auto run = [](bool fast_dispatch) {
        ArmTestEnv test_env;
        A32::UserConfig config = GetUserConfig(&test_env);
        if (fast_dispatch) {
            config.optimizations |= OptimizationFlag::FastDispatch;
        }
        A32::Jit jit{config};
        test_env.code_mem = {
            0xe3a00000,  // 0x00: mov r0, #0
            0xe3a04020,  // 0x04: mov r4, #0x20
            0xe12fff34,  // 0x08: blx r4
            0xe2555001,  // 0x0c: subs r5, r5, #1
            0x1afffffc,  // 0x10: bne 0x08
            0xeafffffe,  // 0x14: b +#0
            0xe320f000,  // 0x18: nop
            0xe320f000,  // 0x1c: nop
            0xe2800001,  // 0x20: add r0, r0, #1
            0xe1a0f00e,  // 0x24: mov pc, lr
        };
        jit.Regs() = {};
        jit.Regs()[5] = 2'000'000;
        jit.SetCpsr(0x000001d0);
        test_env.ticks_left = 2 + 5 * 2'000'000;  // the loop's instructions
        const auto start = std::chrono::steady_clock::now();
        CheckedRun([&]() { jit.Run(); });
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
        REQUIRE(jit.Regs()[0] >= 1'999'990);
        return ns;
    };
    const auto off = run(false);
    const auto on = run(true);
    std::printf("indirect call loop, 2M iterations: dispatcher %lld ns, fast dispatch %lld ns (%.2fx)\n",
                static_cast<long long>(off), static_cast<long long>(on), double(off) / double(on));
}

TEST_CASE("arm: Step blx", "[arm]") {
    ArmTestEnv test_env;
    A32::UserConfig config = GetUserConfig(&test_env);
    config.optimizations |= OptimizationFlag::FastDispatch;
    Dynarmic::A32::Jit jit{config};
    test_env.code_mem = {
        0xe12fff30,  // blx r0
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xeafffffe,  // b +#0 (infinite loop)
    };

    jit.Regs()[0] = 8;
    jit.Regs()[15] = 0;       // PC = 0
    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 10;
    jit.Step();

    REQUIRE(jit.Regs()[0] == 8);
    REQUIRE(jit.Regs()[14] == 4);
    REQUIRE(jit.Regs()[15] == 8);
    REQUIRE(jit.Cpsr() == 0x000001d0);
}

TEST_CASE("arm: Step bx", "[arm]") {
    ArmTestEnv test_env;
    A32::UserConfig config = GetUserConfig(&test_env);
    config.optimizations |= OptimizationFlag::FastDispatch;
    Dynarmic::A32::Jit jit{config};
    test_env.code_mem = {
        0xe12fff10,  // bx r0
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xeafffffe,  // b +#0 (infinite loop)
    };

    jit.Regs()[0] = 8;
    jit.Regs()[15] = 0;       // PC = 0
    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 10;
    jit.Step();

    REQUIRE(jit.Regs()[0] == 8);
    REQUIRE(jit.Regs()[15] == 8);
    REQUIRE(jit.Cpsr() == 0x000001d0);
}

TEST_CASE("arm: Test stepping", "[arm]") {
    ArmTestEnv test_env;
    Dynarmic::A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop

        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop

        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop

        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop

        0xeafffffe,  // b +#0 (infinite loop)
    };

    jit.Regs()[0] = 8;
    jit.Regs()[15] = 0;       // PC = 0
    jit.SetCpsr(0x000001d0);  // User-mode

    for (size_t i = 0; i < 5; ++i) {
        test_env.ticks_left = 10;
        jit.Step();

        REQUIRE(jit.Regs()[15] == (i + 1) * 4);
        REQUIRE(jit.Cpsr() == 0x000001d0);
    }

    test_env.ticks_left = 20;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.Regs()[15] == 80);
    REQUIRE(jit.Cpsr() == 0x000001d0);
}

TEST_CASE("arm: Test stepping 2", "[arm]") {
    ArmTestEnv test_env;
    Dynarmic::A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xe12fff10,  // bx r0
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop

        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop

        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop

        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop

        0xeafffffe,  // b +#0 (infinite loop)
    };

    jit.Regs()[0] = 4;
    jit.Regs()[15] = 0;       // PC = 0
    jit.SetCpsr(0x000001d0);  // User-mode

    for (size_t i = 0; i < 5; ++i) {
        test_env.ticks_left = 10;
        jit.Step();

        REQUIRE(jit.Regs()[15] == (i + 1) * 4);
        REQUIRE(jit.Cpsr() == 0x000001d0);
    }

    test_env.ticks_left = 20;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.Regs()[15] == 80);
    REQUIRE(jit.Cpsr() == 0x000001d0);
}

TEST_CASE("arm: Test stepping 3", "[arm]") {
    ArmTestEnv test_env;
    Dynarmic::A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xe12fff10,  // bx r0
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop
        0xe320f000,  // nop

        0xeafffffe,  // b +#0 (infinite loop)
    };

    jit.Regs()[0] = 4;
    jit.Regs()[15] = 0;       // PC = 0
    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 10;
    jit.Step();

    REQUIRE(jit.Regs()[15] == 4);
    REQUIRE(jit.Cpsr() == 0x000001d0);

    test_env.ticks_left = 20;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.Regs()[15] == 20);
    REQUIRE(jit.Cpsr() == 0x000001d0);
}

TEST_CASE("arm: PackedAbsDiffSumS8", "[arm][A32]") {
    // This was a randomized test-case that was failing.
    // In circumstances there were cases when the upper 32 bits of an argument to psadbw were not zero.

    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0x87414354,  // smlsldhi r4, r1, r4, r3
        0xe7886412,  // usad8a r8, r2, r4, r6
        0xeafffffe,  // b +#0
    };

    jit.Regs() = {
        0xea85297c,
        0x417ad918,
        0x64f8b70b,
        0xcca0373e,
        0xbc722361,
        0xc528c69e,
        0xca926de8,
        0xd665d210,
        0xb5650555,
        0x4a24b25b,
        0xaed44144,
        0xe87230b2,
        0x98e391de,
        0x126efc0c,
        0xe591fd11,
        0x00000000,
    };
    jit.SetCpsr(0xb0000010);

    test_env.ticks_left = 3;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.Regs()[0] == 0xea85297c);
    REQUIRE(jit.Regs()[1] == 0x417ad918);
    REQUIRE(jit.Regs()[2] == 0x64f8b70b);
    REQUIRE(jit.Regs()[3] == 0xcca0373e);
    REQUIRE(jit.Regs()[4] == 0xb685ec9f);
    REQUIRE(jit.Regs()[5] == 0xc528c69e);
    REQUIRE(jit.Regs()[6] == 0xca926de8);
    REQUIRE(jit.Regs()[7] == 0xd665d210);
    REQUIRE(jit.Regs()[8] == 0xca926f76);
    REQUIRE(jit.Regs()[9] == 0x4a24b25b);
    REQUIRE(jit.Regs()[10] == 0xaed44144);
    REQUIRE(jit.Regs()[11] == 0xe87230b2);
    REQUIRE(jit.Regs()[12] == 0x98e391de);
    REQUIRE(jit.Regs()[13] == 0x126efc0c);
    REQUIRE(jit.Regs()[14] == 0xe591fd11);
    REQUIRE(jit.Regs()[15] == 0x00000008);
    REQUIRE(jit.Cpsr() == 0xb0000010);
}

TEST_CASE("arm: vpaddl and vcge with signed extremes and equal lanes", "[arm][A32]") {
    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xf3b02240,  // vpaddl.s8 q1, q0
        0xf3b44240,  // vpaddl.s16 q2, q0
        0xf3b062c0,  // vpaddl.u8 q3, q0
        0xf2008352,  // vcge.s8 q4, q0, q1
        0xf210a352,  // vcge.s16 q5, q0, q1
        0xf220c352,  // vcge.s32 q6, q0, q1
        0xeafffffe,  // b +#0
    };
    constexpr std::array<u32, 28> expected{
        0x80808080, 0x7fff7fff, 0x80fffe7f, 0,           // Q0 input
        0xff00ff00, 0x007e007e, 0xff7f007d, 0,           // Q1 signed pairs
        0xffff0100, 0x0000fffe, 0xffff7f7e, 0,           // Q2
        0x01000100, 0x017e017e, 0x017f017d, 0,           // Q3 unsigned pairs
        0x00000000, 0xff00ff00, 0x000000ff, 0xffffffff,  // Q4 signed masks
        0x00000000, 0xffffffff, 0x00000000, 0xffffffff,  // Q5
        0x00000000, 0xffffffff, 0x00000000, 0xffffffff,  // Q6
    };
    std::copy_n(expected.begin(), 4, jit.ExtRegs().begin());
    jit.SetCpsr(0x000001d0);
    test_env.ticks_left = 7;
    CheckedRun([&]() { jit.Run(); });
    for (size_t i = 0; i < expected.size(); ++i) {
        REQUIRE(jit.ExtRegs()[i] == expected[i]);
    }
}

TEST_CASE("arm: vclt.f32 with zero", "[arm][A32]") {
    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xf3b93628,  // vclt.f32 d3, d24, #0
        0xeafffffe,  // b +#0
    };

    jit.ExtRegs()[48] = 0x3a87d9f1;
    jit.ExtRegs()[49] = 0x80796dc0;

    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 2;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.ExtRegs()[6] == 0x00000000);
    REQUIRE(jit.ExtRegs()[7] == 0x00000000);
}

TEST_CASE("arm: VBSL, VBIT and VBIF preserve the other half of a D destination", "[arm][A32]") {
    ArmTestEnv env;
    A32::Jit jit{GetUserConfig(&env)};
    const std::array<u32, 12> input{
        0x573591bf, 0x0000ffff, 0x9ce0aa1d, 0x8000f001,
        0x55555555, 0x00ff00ff, 0x5555ffff, 0xc78f3854,
        0x33333333, 0xff00ff00, 0x000ff111, 0xee10f03c,
    };
    for (u32 op : {0u, 1u, 2u}) {
        for (u32 q : {0u, 1u}) {
            jit.Regs()[15] = u32(env.code_mem.size() * 4);
            env.code_mem.push_back((0xf3120114u + (op << 20)) | (q << 6));  // D0,D2,D4 or Q0,Q1,Q2
            env.code_mem.push_back(0xeafffffe);
            std::copy(input.begin(), input.end(), jit.ExtRegs().begin());
            jit.SetCpsr(0x000001d0);
            env.ticks_left = 2;
            CheckedRun([&] { jit.Run(); });
            auto expected = input;
            for (u32 i = 0; i < (q ? 4u : 2u); ++i) {
                const u32 d = input[i], n = input[i + 4], m = input[i + 8];
                expected[i] = op == 0 ? (d & n) | (~d & m) :
                              op == 1 ? (m & n) | (~m & d) : (m & d) | (~m & n);
            }
            CHECK(std::equal(expected.begin(), expected.end(), jit.ExtRegs().begin()));
        }
    }
}

TEST_CASE("arm: vaddhn, vraddhn, vsubhn, vrsubhn", "[arm][A32]") {
    // Unity 2018's armeabi-v7a libunity (SUPERHOT VR) blends pixels with vaddhn.i16.
    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xf28404a2,  // vaddhn.i16  d0, q10, q9
        0xf38614a0,  // vraddhn.i16 d1, q11, q8
        0xf29426a2,  // vsubhn.i32  d2, q10, q9
        0xf3a636a0,  // vrsubhn.i64 d3, q11, q8
        0xf39444a6,  // vraddhn.i32 d4, q10, q11
        0xeafffffe,  // b +#0
    };

    const std::array<u32, 16> q8_to_q11{
        0x9abcdef0, 0x12345678, 0xffff0001, 0x80007fff,
        0xffffffff, 0x80000000, 0xff80007f, 0x00800080,
        0x00010080, 0x7fff8001, 0x0000ffff, 0xffffffff,
        0x00000001, 0xfffffffe, 0x80007f80, 0x00000080,
    };
    std::copy(q8_to_q11.begin(), q8_to_q11.end(), jit.ExtRegs().begin() + 32);

    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 6;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.ExtRegs()[0] == 0xff800000);
    REQUIRE(jit.ExtRegs()[1] == 0x0000ff00);
    REQUIRE(jit.ExtRegs()[2] == 0x12569bdf);
    REQUIRE(jit.ExtRegs()[3] == 0x80808080);
    REQUIRE(jit.ExtRegs()[4] == 0xffff0001);
    REQUIRE(jit.ExtRegs()[5] == 0xff7f0080);
    REQUIRE(jit.ExtRegs()[6] == 0xedcba985);
    REQUIRE(jit.ExtRegs()[7] == 0x7fff8081);
    REQUIRE(jit.ExtRegs()[8] == 0x7fff0001);
    REQUIRE(jit.ExtRegs()[9] == 0x00008001);
}

TEST_CASE("arm: VMAXNM and VMINNM use the ASIMD default NaN and flush modes", "[arm][A32]") {
    ArmTestEnv env;
    A32::Jit jit{GetUserConfig(&env)};
    env.code_mem = {
        0xf3004f52,  // vmaxnm.f32 q2, q0, q1
        0xf3206f52,  // vminnm.f32 q3, q0, q1
        0xeafffffe,  // b +#0
    };
    constexpr std::array<u32, 16> expected{
        0x00000000, 0x7f800012, 0x7fc00034, 0x80000001,  // Q0
        0x80000000, 0x3f800000, 0xc0000000, 0x00000000,  // Q1
        0x00000000, 0x7fc00000, 0xc0000000, 0x00000000,  // Q2
        0x80000000, 0x7fc00000, 0xc0000000, 0x80000000,  // Q3
    };
    std::copy_n(expected.begin(), 8, jit.ExtRegs().begin());
    jit.SetCpsr(0x000001d0);
    jit.SetFpscr(0);
    env.ticks_left = 3;
    CheckedRun([&]() { jit.Run(); });
    CHECK(std::equal(expected.begin(), expected.end(), jit.ExtRegs().begin()));
    CHECK((jit.Fpscr() & 0x9f) == 0x81);  // IDC and IOC
}

TEST_CASE("arm: vcvt.s16.f64", "[arm][A32]") {
    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xeebe8b45,  // vcvt.s16.f64 d8, d8, #6
        0xeafffffe,  // b +#0
    };

    jit.ExtRegs()[16] = 0x9a7110b0;
    jit.ExtRegs()[17] = 0xcd78f4e7;

    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 2;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.ExtRegs()[16] == 0xffff8000);
    REQUIRE(jit.ExtRegs()[17] == 0xffffffff);
}

TEST_CASE("arm: Memory access (fastmem)", "[arm][A32]") {
    constexpr size_t address_width = 12;
    constexpr size_t memory_size = 1ull << address_width;  // 4K
    constexpr size_t page_size = 4 * 1024;
    constexpr size_t buffer_size = 2 * page_size;
    char buffer[buffer_size];

    void* buffer_ptr = reinterpret_cast<void*>(buffer);
    size_t buffer_size_nconst = buffer_size;
    char* backing_memory = reinterpret_cast<char*>(std::align(page_size, memory_size, buffer_ptr, buffer_size_nconst));

    A32FastmemTestEnv env{backing_memory};
    Dynarmic::A32::UserConfig config{};
    config.callbacks = &env;
    config.fastmem_pointer = reinterpret_cast<uintptr_t>(backing_memory);
    config.recompile_on_fastmem_failure = false;
    config.processor_id = 0;

    Dynarmic::A32::Jit jit{config};
    memset(backing_memory, 0, memory_size);
    memcpy(backing_memory + 0x100, "Lorem ipsum dolor sit amet, consectetur adipiscing elit.", 57);

    env.MemoryWrite(0, 0xE5904000, sizeof(u32));  // LDR R4, [R0]
    env.MemoryWrite(4, 0xE5814000, sizeof(u32));  // STR R4, [R1]
    env.MemoryWrite(8, 0xEAFFFFFE, sizeof(u32));  // B .
    jit.Regs()[0] = 0x100;
    jit.Regs()[1] = 0x1F0;
    jit.Regs()[15] = 0;       // PC = 0
    jit.SetCpsr(0x000001d0);  // User-mode
    env.ticks_left = 3;

    CheckedRun([&]() { jit.Run(); });
    REQUIRE(strncmp(backing_memory + 0x100, backing_memory + 0x1F0, 4) == 0);
}

TEST_CASE("arm: FPSCR flags survive inline and fallback memory accesses", "[arm][A32]") {
    // Page 1 is mapped (inline access), page 2 is not (callback fallback).
    using PageTable = std::array<std::uint8_t*, A32::UserConfig::NUM_PAGE_TABLE_ENTRIES>;
    auto page_table = std::make_unique<PageTable>();
    alignas(4096) static std::uint8_t page[4096] = {};
    (*page_table)[1] = page;

    const auto run = [&](std::vector<u32> code, bool expect_inexact) {
        ArmTestEnv test_env;
        A32::UserConfig config = GetUserConfig(&test_env);
        config.page_table = page_table.get();
        A32::Jit jit{config};
        test_env.code_mem = std::move(code);
        jit.Regs() = {};
        jit.Regs()[0] = 0x2000;  // unmapped: fallback
        jit.Regs()[1] = 0x1000;  // mapped: inline
        jit.ExtRegs() = {};
        jit.ExtRegs()[1] = 0x3f800000;  // s1 = 1.0f
        jit.ExtRegs()[2] = 0x2edbe6ff;  // s2 = 1e-10f: 1.0f + s2 is inexact
        jit.ExtRegs()[4] = 0x3f800000;  // s4 = 1.0f: s4 + s4 is exact
        jit.SetFpscr(0);
        jit.SetCpsr(0x000001d0);  // User-mode
        test_env.ticks_left = test_env.code_mem.size();
        CheckedRun([&]() { jit.Run(); });
        constexpr u32 ixc = 1 << 4;
        REQUIRE(((jit.Regs()[5] & ixc) != 0) == expect_inexact);
        REQUIRE(((jit.Fpscr() & ixc) != 0) == expect_inexact);
    };

    // Inexact before the fallback, exact after.
    run({
            0xee300a81,  // vadd.f32 s0, s1, s2
            0xe5904000,  // ldr r4, [r0]
            0xee721a02,  // vadd.f32 s3, s4, s4
            0xe5916000,  // ldr r6, [r1]
            0xeef15a10,  // vmrs r5, fpscr
            0xeafffffe,  // b +#0
        },
        true);
    // Inexact between an inline access and the fallback.
    run({
            0xee721a02,  // vadd.f32 s3, s4, s4
            0xe5916000,  // ldr r6, [r1]
            0xee300a81,  // vadd.f32 s0, s1, s2
            0xe5904000,  // ldr r4, [r0]
            0xeef15a10,  // vmrs r5, fpscr
            0xeafffffe,  // b +#0
        },
        true);
    // Inexact after the fallback.
    run({
            0xee721a02,  // vadd.f32 s3, s4, s4
            0xe5904000,  // ldr r4, [r0]
            0xee300a81,  // vadd.f32 s0, s1, s2
            0xe5806000,  // str r6, [r0]
            0xeef15a10,  // vmrs r5, fpscr
            0xeafffffe,  // b +#0
        },
        true);
    // Exact throughout.
    run({
            0xee721a02,  // vadd.f32 s3, s4, s4
            0xe5904000,  // ldr r4, [r0]
            0xe5916000,  // ldr r6, [r1]
            0xeef15a10,  // vmrs r5, fpscr
            0xeafffffe,  // b +#0
        },
        false);
}

TEST_CASE("arm: vmsr, vcmp, vmrs", "[arm][A32]") {
    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xeee10a10,  // vmsr fpscr, r0
        0xeeb48a4a,  // vcmp.f32 s16, s20
        0xeef1fa10,  // vmrs apsr_nzcv, fpscr
        0xe12fff1e,  // bx lr
    };

    jit.ExtRegs()[16] = 0xFF7FFFFF;
    jit.ExtRegs()[20] = 0xFF7FFFFF;

    jit.Regs()[0] = 0x60000000;

    jit.SetFpscr(0x3ee22ac0);
    jit.SetCpsr(0x60000000);  // User-mode

    test_env.ticks_left = 4;
    CheckedRun([&]() { jit.Run(); });
}

TEST_CASE("arm: overlapping VFP and NEON registers preserve every lane", "[arm][A32][a32-aliases]") {
    static constexpr u32 operations[] = {
        0xee002a10,  // vmov s0,r2
        0xee003a90,  // vmov s1,r3
        0xee014a90,  // vmov s3,r4
        0xec432b10,  // vmov d0,r2,r3
        0xec476b11,  // vmov d1,r6,r7
        0xec554b11,  // vmov r4,r5,d1
        0xee116a10,  // vmov r6,s2
        0xee103a90,  // vmov r3,s1
        0xee0e4a90,  // vmov s29,r4
        0xee0f6a90,  // vmov s31,r6
        0xeeb01b40,  // vmov.f64 d1,d0
        0xeeb00b41,  // vmov.f64 d0,d1
        0xf3010110,  // veor d0,d1,d0
        0xf2221112,  // vorr d1,d2,d2
        0xf2000842,  // vadd.i8 q0,q0,q1
        0xf3002154,  // veor q1,q0,q2
        0xf210182f,  // vadd.i16 d1,d0,d31
        0xf2b20840,  // vext.8 q0,q1,q0,#8
        0xf200e84e,  // vadd.i8 q7,q0,q7
        0xf30e0152,  // veor q0,q7,q1
        0xeef0fb4f,  // vmov.f64 d31,d15
        0xeeb0eb6e,  // vmov.f64 d14,d30
        0xf25ee8ce,  // vadd.i16 q15,q15,q7
        0xf34ee1bf,  // veor d30,d30,d31
        0xec587b3f,  // vmov r7,r8,d31
        0xec484b3f,  // vmov d31,r4,r8
        0xed891b01,  // vstr d1, [r9,#4]
        0xed991a02,  // vldr s2, [r9,#8]
        0xedc90a02,  // vstr s1, [r9,#8]
        0xed990b01,  // vldr d0, [r9,#4]
    };

    ArmTestEnv env, reference_env;
    auto config = GetUserConfig(&env);
    config.optimizations |= OptimizationFlag::GetSetElimination;
    config.check_halt_on_memory_access = true;
    A32::Jit jit{config};
    config.callbacks = &reference_env;
    config.optimizations &= ~OptimizationFlag::GetSetElimination;
    A32::Jit reference{config};

    u32 state = 0x26371d24;
    auto next = [&] {
        state = state * 1664525u + 1013904223u;
        return state;
    };

    for (size_t sample = 0; sample < 96; ++sample) {
        CAPTURE(sample);
        const auto start = env.code_mem.size();
        for (size_t i = 0; i < 32; ++i) {
            env.code_mem.push_back(operations[sample ? (next() >> 8) % std::size(operations) : i % std::size(operations)]);
        }
        env.code_mem.push_back(0xeafffffe);  // b .
        reference_env.code_mem = env.code_mem;
        env.modified_memory.clear();
        reference_env.modified_memory.clear();
        for (u32& value : jit.Regs()) value = next();
        for (u32& value : jit.ExtRegs()) value = next();
        jit.Regs()[9] = 0x10000;
        jit.Regs()[15] = u32(start * sizeof(u32));
        reference.Regs() = jit.Regs();
        reference.ExtRegs() = jit.ExtRegs();
        jit.SetCpsr(0x10);
        reference.SetCpsr(0x10);
        jit.SetFpscr(0);
        reference.SetFpscr(0);
        env.ticks_left = reference_env.ticks_left = env.code_mem.size() - start;
        CheckedRun([&]() { reference.Run(); });
        CheckedRun([&]() { jit.Run(); });
        REQUIRE(jit.Regs() == reference.Regs());
        REQUIRE(jit.ExtRegs() == reference.ExtRegs());
        REQUIRE(jit.Cpsr() == reference.Cpsr());
        REQUIRE(jit.Fpscr() == reference.Fpscr());
        REQUIRE(env.modified_memory == reference_env.modified_memory);
    }
}

TEST_CASE("arm: VCMP and VCMPE preserve all four floating point outcomes", "[arm][A32]") {
    struct Pair {
        u64 a, b;
        u32 flags;
        bool nan = false, snan = false;
    };
    for (bool wide : {false, true}) {
        const u64 one = wide ? 0x3ff0000000000000ull : 0x3f800000;
        const u64 sign = wide ? 1ull << 63 : 1ull << 31;
        const u64 inf = wide ? 0x7ff0000000000000ull : 0x7f800000;
        const u64 quiet = inf | (wide ? 1ull << 51 : 1ull << 22);
        for (bool signal : {false, true}) {
            ArmTestEnv test_env;
            A32::Jit jit{GetUserConfig(&test_env)};
            test_env.code_mem = {
                (wide ? 0xeeb40b41u : 0xeeb40a60u) | (signal ? 0x80u : 0u),  // vcmp(e) d0,d1 or s0,s1
                0xeef13a10,  // vmrs r3, fpscr
                0xeef1fa10,  // vmrs apsr_nzcv, fpscr
                0xeafffffe,  // b +#0
            };
            for (Pair p : {Pair{0, sign, 6}, Pair{one, 0, 2}, Pair{0, one, 8},
                           Pair{quiet, one, 3, true}, Pair{one, inf | 1, 3, true, true}}) {
                jit.Regs() = {};
                jit.ExtRegs()[0] = u32(p.a);
                jit.ExtRegs()[1] = wide ? u32(p.a >> 32) : u32(p.b);
                jit.ExtRegs()[2] = u32(p.b);
                jit.ExtRegs()[3] = u32(p.b >> 32);
                jit.SetFpscr(0x10);  // Preserve a previous inexact exception.
                jit.SetCpsr(0x000001d0);
                test_env.ticks_left = test_env.code_mem.size();
                CheckedRun([&]() { jit.Run(); });
                const u32 fpscr = p.flags << 28 | 0x10u | u32(p.snan || (signal && p.nan));
                REQUIRE(jit.Regs()[3] == fpscr);
                REQUIRE(jit.Fpscr() == fpscr);
                REQUIRE((jit.Cpsr() >> 28) == p.flags);
            }
        }
    }
}

TEST_CASE("arm: sdiv maximally", "[arm][A32]") {
    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};
    test_env.code_mem = {
        0xe712f011,  // sdiv r2, r1, r0
        0xeafffffe,  // b +#0
    };

    jit.Regs()[1] = 0x80000000;
    jit.Regs()[0] = 0xffffffff;

    jit.SetCpsr(0x000001d0);  // User-mode

    test_env.ticks_left = 2;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.Regs()[2] == 0x80000000);
}

TEST_CASE("arm: VFMS and VFMA preserve cancellation, smallest normals and signed zeros", "[arm][A32]") {
    ArmTestEnv env;
    A32::Jit jit{GetUserConfig(&env)};
    env.code_mem = {
        0xf2220c54,  // vfms.f32 q0, q1, q2
        0xf2026c54,  // vfma.f32 q3, q1, q2
        0xeafffffe,  // b +#0
    };
    constexpr std::array<u32, 16> input{
        0x3f800000, 0x01000000, 0x80000000, 0x40400000,
        0x3f800001, 0x00800000, 0x00000000, 0x7fc00012,
        0x3f7ffffe, 0x3f800000, 0x3f800000, 0x3f800000,
        0xbf800000, 0x81000000, 0x00000000, 0x40400000,
    };
    std::copy(input.begin(), input.end(), jit.ExtRegs().begin());
    jit.SetCpsr(0x000001d0);
    jit.SetFpscr(0);
    env.ticks_left = 3;
    CheckedRun([&]() { jit.Run(); });
    constexpr std::array<u32, 4> sub{0x28800000, 0x00800000, 0x80000000, 0x7fc00000};
    constexpr std::array<u32, 4> add{0xa8800000, 0x80800000, 0x00000000, 0x7fc00000};
    CHECK(std::equal(sub.begin(), sub.end(), jit.ExtRegs().begin()));
    CHECK(std::equal(add.begin(), add.end(), jit.ExtRegs().begin() + 12));
    CHECK(std::equal(input.begin() + 4, input.begin() + 12, jit.ExtRegs().begin() + 4));
    CHECK((jit.Fpscr() & 0x9f) == 0);
}

TEST_CASE("arm: tbl", "[arm][A32]") {
    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};

    test_env.code_mem.emplace_back(0xf3f408a0);  // vtbl.8  d16, {d20               }, d16
    test_env.code_mem.emplace_back(0xf3f419a1);  // vtbl.8  d17, {d20, d21          }, d17
    test_env.code_mem.emplace_back(0xf3f42aa2);  // vtbl.8  d18, {d20, d21, d22     }, d18
    test_env.code_mem.emplace_back(0xf3f43ba3);  // vtbl.8  d19, {d20, d21, d22, d23}, d19
    test_env.code_mem.emplace_back(0xeafffffe);  // b +#0

    // Indices
    jit.ExtRegs()[16 * 2 + 0] = 0x05'02'01'00;
    jit.ExtRegs()[16 * 2 + 1] = 0x20'1F'10'0F;

    jit.ExtRegs()[17 * 2 + 0] = 0x05'02'01'00;
    jit.ExtRegs()[17 * 2 + 1] = 0x20'1F'10'0F;

    jit.ExtRegs()[18 * 2 + 0] = 0x05'02'01'00;
    jit.ExtRegs()[18 * 2 + 1] = 0x20'1F'10'0F;

    jit.ExtRegs()[19 * 2 + 0] = 0x05'02'01'00;
    jit.ExtRegs()[19 * 2 + 1] = 0x20'1F'10'0F;

    // Table
    jit.ExtRegs()[20 * 2 + 0] = 0x03'02'01'00;
    jit.ExtRegs()[20 * 2 + 1] = 0x07'06'05'04;
    jit.ExtRegs()[21 * 2 + 0] = 0x0B'0A'09'08;
    jit.ExtRegs()[21 * 2 + 1] = 0x0F'0E'0D'0C;
    jit.ExtRegs()[22 * 2 + 0] = 0x13'12'11'10;
    jit.ExtRegs()[22 * 2 + 1] = 0x17'16'15'14;
    jit.ExtRegs()[23 * 2 + 0] = 0x1B'1A'19'18;
    jit.ExtRegs()[23 * 2 + 1] = 0x1F'1E'1D'1C;

    test_env.ticks_left = 5;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.ExtRegs()[16 * 2 + 0] == 0x05'02'01'00);
    REQUIRE(jit.ExtRegs()[16 * 2 + 1] == 0x00'00'00'00);

    REQUIRE(jit.ExtRegs()[17 * 2 + 0] == 0x05'02'01'00);
    REQUIRE(jit.ExtRegs()[17 * 2 + 1] == 0x00'00'00'0F);

    REQUIRE(jit.ExtRegs()[18 * 2 + 0] == 0x05'02'01'00);
    REQUIRE(jit.ExtRegs()[18 * 2 + 1] == 0x00'00'10'0F);

    REQUIRE(jit.ExtRegs()[19 * 2 + 0] == 0x05'02'01'00);
    REQUIRE(jit.ExtRegs()[19 * 2 + 1] == 0x00'1F'10'0F);
}

TEST_CASE("arm: tbx", "[arm][A32]") {
    ArmTestEnv test_env;
    A32::Jit jit{GetUserConfig(&test_env)};

    test_env.code_mem.emplace_back(0xf3f408e0);  // vtbx.8  d16, {d20               }, d16
    test_env.code_mem.emplace_back(0xf3f419e1);  // vtbx.8  d17, {d20, d21          }, d17
    test_env.code_mem.emplace_back(0xf3f42ae2);  // vtbx.8  d18, {d20, d21, d22     }, d18
    test_env.code_mem.emplace_back(0xf3f43be3);  // vtbx.8  d19, {d20, d21, d22, d23}, d19
    test_env.code_mem.emplace_back(0xeafffffe);  // b +#0

    // Indices
    jit.ExtRegs()[16 * 2 + 0] = 0x05'02'01'00;
    jit.ExtRegs()[16 * 2 + 1] = 0x20'1F'10'0F;

    jit.ExtRegs()[17 * 2 + 0] = 0x05'02'01'00;
    jit.ExtRegs()[17 * 2 + 1] = 0x20'1F'10'0F;

    jit.ExtRegs()[18 * 2 + 0] = 0x05'02'01'00;
    jit.ExtRegs()[18 * 2 + 1] = 0x20'1F'10'0F;

    jit.ExtRegs()[19 * 2 + 0] = 0x05'02'01'00;
    jit.ExtRegs()[19 * 2 + 1] = 0x20'1F'10'0F;

    // Table
    jit.ExtRegs()[20 * 2 + 0] = 0x03'02'01'00;
    jit.ExtRegs()[20 * 2 + 1] = 0x07'06'05'04;

    jit.ExtRegs()[21 * 2 + 0] = 0x0B'0A'09'08;
    jit.ExtRegs()[21 * 2 + 1] = 0x0F'0E'0D'0C;

    jit.ExtRegs()[22 * 2 + 0] = 0x13'12'11'10;
    jit.ExtRegs()[22 * 2 + 1] = 0x17'16'15'14;

    jit.ExtRegs()[23 * 2 + 0] = 0x1B'1A'19'18;
    jit.ExtRegs()[23 * 2 + 1] = 0x1F'1E'1D'1C;

    test_env.ticks_left = 5;
    CheckedRun([&]() { jit.Run(); });

    REQUIRE(jit.ExtRegs()[16 * 2 + 0] == 0x05'02'01'00);
    REQUIRE(jit.ExtRegs()[16 * 2 + 1] == 0x20'1F'10'0F);

    REQUIRE(jit.ExtRegs()[17 * 2 + 0] == 0x05'02'01'00);
    REQUIRE(jit.ExtRegs()[17 * 2 + 1] == 0x20'1F'10'0F);

    REQUIRE(jit.ExtRegs()[18 * 2 + 0] == 0x05'02'01'00);
    REQUIRE(jit.ExtRegs()[18 * 2 + 1] == 0x20'1F'10'0F);

    REQUIRE(jit.ExtRegs()[19 * 2 + 0] == 0x05'02'01'00);
    REQUIRE(jit.ExtRegs()[19 * 2 + 1] == 0x20'1F'10'0F);
}
