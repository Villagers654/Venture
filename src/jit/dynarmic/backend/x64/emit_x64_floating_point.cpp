// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <optional>
#include <type_traits>
#include <utility>

#include "common/assert.h"
#include "common/common_types.h"
#include "dynarmic/mcl/integer_of_size.hpp"
#include "dynarmic/backend/x64/xbyak.h"

#include "dynarmic/backend/x64/abi.h"
#include "dynarmic/backend/x64/block_of_code.h"
#include "dynarmic/backend/x64/constants.h"
#include "dynarmic/backend/x64/emit_x64.h"
#include "dynarmic/backend/x64/nzcv_util.h"
#include "dynarmic/common/cast_util.h"
#include "dynarmic/common/fp/fpcr.h"
#include "dynarmic/common/fp/fpsr.h"
#include "dynarmic/common/fp/info.h"
#include "dynarmic/common/fp/op.h"
#include "dynarmic/common/fp/rounding_mode.h"
#include "dynarmic/interface/optimization_flags.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/microinstruction.h"

#define FCODE(NAME) [&](auto... args) { if (fsize == 32) code.NAME##s(args...); else code.NAME##d(args...); }
#define ICODE(NAME) [&](auto... args) { if (fsize == 32) code.NAME##d(args...); else code.NAME##q(args...); }

namespace Dynarmic::Backend::X64 {

using namespace Xbyak::util;

namespace {

const Xbyak::Reg64 INVALID_REG = Xbyak::Reg64(-1);

constexpr u64 f32_negative_zero = 0x80000000u;
constexpr u64 f32_nan = 0x7fc00000u;
constexpr u64 f32_non_sign_mask = 0x7fffffffu;
constexpr u64 f32_smallest_normal = 0x00800000u;

constexpr u64 f64_negative_zero = 0x8000000000000000u;
constexpr u64 f64_nan = 0x7ff8000000000000u;
constexpr u64 f64_non_sign_mask = 0x7fffffffffffffffu;
constexpr u64 f64_smallest_normal = 0x0010000000000000u;

constexpr u64 f64_min_s16 = 0xc0e0000000000000u;      // -32768 as a double
constexpr u64 f64_max_s16 = 0x40dfffc000000000u;      // 32767 as a double
constexpr u64 f64_min_u16 = 0x0000000000000000u;      // 0 as a double
constexpr u64 f64_max_u16 = 0x40efffe000000000u;      // 65535 as a double
constexpr u64 f64_max_s32 = 0x41dfffffffc00000u;      // 2147483647 as a double
constexpr u64 f64_max_u32 = 0x41efffffffe00000u;      // 4294967295 as a double
constexpr u64 f64_max_s64_lim = 0x43e0000000000000u;  // 2^63 as a double (actual maximum unrepresentable)

template<size_t fsize>
void ForceDenormalsToZero(BlockOfCode& code, std::initializer_list<Xbyak::Xmm> to_daz) {
    if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
        constexpr u32 denormal_to_zero = FixupLUT(
            FpFixup::Norm_Src,
            FpFixup::Norm_Src,
            FpFixup::Norm_Src,
            FpFixup::Norm_Src,
            FpFixup::Norm_Src,
            FpFixup::Norm_Src,
            FpFixup::Norm_Src,
            FpFixup::Norm_Src);
        const Xbyak::Xmm tmp = xmm0;
        FCODE(vmovap)(tmp, code.BConst<fsize>(xword, denormal_to_zero));
        for (const Xbyak::Xmm& xmm : to_daz)
            FCODE(vfixupimms)(xmm, xmm, tmp, u8(0));
        return;
    }

    for (const Xbyak::Xmm& xmm : to_daz) {
        code.movaps(xmm0, code.Const(xword, fsize == 32 ? f32_non_sign_mask : f64_non_sign_mask));
        code.andps(xmm0, xmm);
        if constexpr (fsize == 32) {
            code.pcmpgtd(xmm0, code.Const(xword, f32_smallest_normal - 1));
        } else if (code.HasHostFeature(HostFeature::SSE42)) {
            code.pcmpgtq(xmm0, code.Const(xword, f64_smallest_normal - 1));
        } else {
            code.pcmpgtd(xmm0, code.Const(xword, f64_smallest_normal - 1));
            code.pshufd(xmm0, xmm0, 0b11100101);
        }
        code.orps(xmm0, code.Const(xword, fsize == 32 ? f32_negative_zero : f64_negative_zero));
        code.andps(xmm, xmm0);
    }
}

template<size_t fsize>
void DenormalsAreZero(BlockOfCode& code, EmitContext& ctx, std::initializer_list<Xbyak::Xmm> to_daz) {
    if (ctx.FPCR().FZ()) {
        ForceDenormalsToZero<fsize>(code, to_daz);
    }
}

template<size_t fsize>
void ZeroIfNaN(BlockOfCode& code, Xbyak::Xmm xmm_value, Xbyak::Xmm xmm_scratch) {
    if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
        constexpr u32 nan_to_zero = FixupLUT(FpFixup::PosZero,
                                             FpFixup::PosZero);
        // imm8[4] raises #IE on an SNaN input, as CMPORDS does in the other paths
        // (FCVTZS of an SNaN must set FPSR.IOC; truncation has no ROUNDS to raise it).
        FCODE(vfixupimms)(xmm_value, xmm_value, code.Const(ptr, u64(nan_to_zero)), u8(0b0001'0000));
    } else if (code.HasHostFeature(HostFeature::AVX)) {
        FCODE(vcmpords)(xmm_scratch, xmm_value, xmm_value);
        FCODE(vandp)(xmm_value, xmm_value, xmm_scratch);
    } else {
        code.xorps(xmm_scratch, xmm_scratch);
        FCODE(cmpords)(xmm_scratch, xmm_value);  // true mask when ordered (i.e.: when not an NaN)
        code.pand(xmm_value, xmm_scratch);
    }
}

template<size_t fsize>
void ForceToDefaultNaN(BlockOfCode& code, Xbyak::Xmm result) {
    if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
        const Xbyak::Opmask nan_mask = k1;
        // An unordered compare, not VFPCLASS: like VCMPUNORDS and UCOMIS in the
        // other paths it raises #IE on an SNaN (an unconverted input such as the
        // source of FCVT to half must still set FPSR.IOC).
        FCODE(vcmps)(nan_mask, result, result, Cmp::Unordered_Q);
        FCODE(vblendmp)(result | nan_mask, result, code.Const(ptr_b, fsize == 32 ? f32_nan : f64_nan));
    } else if (code.HasHostFeature(HostFeature::AVX)) {
        FCODE(vcmpunords)(xmm0, result, result);
        FCODE(blendvp)(result, code.Const(xword, fsize == 32 ? f32_nan : f64_nan));
    } else {
        Xbyak::Label end;
        FCODE(ucomis)(result, result);
        code.jnp(end);
        code.movaps(result, code.Const(xword, fsize == 32 ? f32_nan : f64_nan));
        code.L(end);
    }
}

template<size_t fsize>
SharedLabel ProcessNaN(BlockOfCode& code, EmitContext& ctx, Xbyak::Xmm a) {
    SharedLabel nan = ctx.GenSharedLabel(), end = ctx.GenSharedLabel();

    FCODE(ucomis)(a, a);
    code.jp(*nan, code.T_NEAR);

    ctx.deferred_emits.emplace_back([=, &code] {
        code.L(*nan);
        code.orps(a, code.Const(xword, fsize == 32 ? 0x00400000 : 0x0008'0000'0000'0000));
        code.jmp(*end, code.T_NEAR);
    });

    return end;
}

template<size_t fsize>
void PostProcessNaN(BlockOfCode& code, Xbyak::Xmm result, Xbyak::Xmm tmp, bool low_lane_aliasing) {
    if (low_lane_aliasing) {
        // Scalar compare: the upper lanes of a low-lane-aliased result hold other
        // guest data, and a packed compare would raise Invalid for their SNaNs.
        code.xorps(tmp, tmp);
        FCODE(cmpunords)(tmp, result);
    } else {
        code.movaps(tmp, result);
        FCODE(cmpunordp)(tmp, tmp);
    }
    ICODE(psll)(tmp, int(fsize - 1));
    code.xorps(result, tmp);
}

// This is necessary because x86 and ARM differ in they way they return NaNs from floating point operations
//
// ARM behaviour:
// op1         op2          result
// SNaN        SNaN/QNaN    op1
// QNaN        SNaN         op2
// QNaN        QNaN         op1
// SNaN/QNaN   other        op1
// other       SNaN/QNaN    op2
//
// x86 behaviour:
// op1         op2          result
// SNaN/QNaN   SNaN/QNaN    op1
// SNaN/QNaN   other        op1
// other       SNaN/QNaN    op2
//
// With ARM: SNaNs take priority. With x86: it doesn't matter.
//
// From the above we can see what differs between the architectures is
// the case when op1 == QNaN and op2 == SNaN.
//
// We assume that registers op1 and op2 are read-only. This function also trashes xmm0.
// We allow for the case where op1 and result are the same register. We do not read from op1 once result is written to.
template<size_t fsize>
void EmitPostProcessNaNs(BlockOfCode& code, Xbyak::Xmm result, Xbyak::Xmm op1, Xbyak::Xmm op2, Xbyak::Reg64 tmp, Xbyak::Label end) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    constexpr FPT exponent_mask = FP::FPInfo<FPT>::exponent_mask;
    constexpr FPT mantissa_msb = FP::FPInfo<FPT>::mantissa_msb;
    constexpr u8 mantissa_msb_bit = static_cast<u8>(FP::FPInfo<FPT>::explicit_mantissa_width - 1);

    // At this point we know that at least one of op1 and op2 is a NaN.
    // Thus in op1 ^ op2 at least one of the two would have all 1 bits in the exponent.
    // Keeping in mind xor is commutative, there are only four cases:
    // SNaN      ^ SNaN/Inf  -> exponent == 0, mantissa_msb == 0
    // QNaN      ^ QNaN      -> exponent == 0, mantissa_msb == 0
    // QNaN      ^ SNaN/Inf  -> exponent == 0, mantissa_msb == 1
    // SNaN/QNaN ^ Otherwise -> exponent != 0, mantissa_msb == ?
    //
    // We're only really interested in op1 == QNaN and op2 == SNaN,
    // so we filter out everything else.
    //
    // We do it this way instead of checking that op1 is QNaN because
    // op1 == QNaN && op2 == QNaN is the most common case. With this method
    // that case would only require one branch.

    if (code.HasHostFeature(HostFeature::AVX)) {
        code.vxorps(xmm0, op1, op2);
    } else {
        code.movaps(xmm0, op1);
        code.xorps(xmm0, op2);
    }

    constexpr size_t shift = fsize == 32 ? 0 : 48;
    if constexpr (fsize == 32) {
        code.movd(tmp.cvt32(), xmm0);
    } else {
        // We do this to avoid requiring 64-bit immediates
        code.pextrw(tmp.cvt32(), xmm0, shift / 16);
    }
    code.and_(tmp.cvt32(), static_cast<u32>((exponent_mask | mantissa_msb) >> shift));
    code.cmp(tmp.cvt32(), static_cast<u32>(mantissa_msb >> shift));
    code.jne(end, code.T_NEAR);

    // If we're here there are four cases left:
    // op1 == SNaN && op2 == QNaN
    // op1 == Inf  && op2 == QNaN
    // op1 == QNaN && op2 == SNaN <<< The problematic case
    // op1 == QNaN && op2 == Inf

    if constexpr (fsize == 32) {
        code.movd(tmp.cvt32(), op2);
        code.shl(tmp.cvt32(), 32 - mantissa_msb_bit);
    } else {
        code.movq(tmp, op2);
        code.shl(tmp, 64 - mantissa_msb_bit);
    }
    // If op2 is a SNaN, CF = 0 and ZF = 0.
    code.jna(end, code.T_NEAR);

    // Silence the SNaN as required by spec.
    if (code.HasHostFeature(HostFeature::AVX)) {
        code.vorps(result, op2, code.Const(xword, mantissa_msb));
    } else {
        code.movaps(result, op2);
        code.orps(result, code.Const(xword, mantissa_msb));
    }
    code.jmp(end, code.T_NEAR);
}

template<size_t fsize, typename Function>
void FPTwoOp(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Function fn) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    SharedLabel end = ctx.GenSharedLabel();

    Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    if (!ctx.FPCR().DN() && !ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN)) {
        end = ProcessNaN<fsize>(code, ctx, result);
    }
    if constexpr (std::is_member_function_pointer_v<Function>) {
        (code.*fn)(result, result);
    } else {
        fn(result);
    }
    if (ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN)) {
        // Do nothing
    } else if (ctx.FPCR().DN()) {
        ForceToDefaultNaN<fsize>(code, result);
    } else {
        PostProcessNaN<fsize>(code, result, xmm0, ctx.HasOptimization(OptimizationFlag::LowLaneAliasing));
    }
    code.L(*end);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

using SseOp = void (Xbyak::CodeGenerator::*)(const Xbyak::Xmm&, const Xbyak::Operand&);
using VexOp = void (Xbyak::CodeGenerator::*)(const Xbyak::Xmm&, const Xbyak::Operand&, const Xbyak::Operand&);

/// The non-destructive AVX form of a scalar arithmetic instruction, if any.
template<typename Function>
VexOp ScalarVexForm(Function fn) {
    if constexpr (std::is_same_v<Function, SseOp>) {
        using G = Xbyak::CodeGenerator;
        struct Form { SseOp sse; VexOp vex; };
        constexpr Form forms[]{
            {&G::addss, &G::vaddss}, {&G::addsd, &G::vaddsd}, {&G::subss, &G::vsubss}, {&G::subsd, &G::vsubsd},
            {&G::mulss, &G::vmulss}, {&G::mulsd, &G::vmulsd}, {&G::divss, &G::vdivss}, {&G::divsd, &G::vdivsd}};
        for (const Form& form : forms)
            if (fn == form.sse) return form.vex;
    }
    return nullptr;
}

template<size_t fsize, typename Function>
void FPThreeOp(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Function fn) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    // Venture: b + a when only b is zero above the value (the result keeps the
    // first operand's upper lanes; see SwapsScalarFPOperands).
    const size_t first = SwapsScalarFPOperands(code, ctx, inst) ? 1 : 0;
    auto& op_a = args[first];
    auto& op_b = args[1 - first];

    if (ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN) && code.HasHostFeature(HostFeature::AVX) &&
        op_a.IsInXmm(ctx.reg_alloc) && !ctx.reg_alloc.IsLastUse(op_a)) {
        // The first operand stays live: write the result to a new register
        // instead of copying that operand first.
        if (const VexOp vex = ScalarVexForm(fn)) {
            const Xbyak::Xmm op1 = ctx.reg_alloc.UseXmm(code, op_a);
            const Xbyak::Xmm op2 = ctx.reg_alloc.UseXmm(code, op_b);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
            (code.*vex)(result, op1, op2);
            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }
    }

    if (ctx.FPCR().DN() || ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN)) {
        // The second operand is only read.
        const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, op_a);
        const Xbyak::Xmm operand = ctx.reg_alloc.UseXmm(code, op_b);

        if constexpr (std::is_member_function_pointer_v<Function>) {
            (code.*fn)(result, operand);
        } else {
            fn(result, operand);
        }

        if (!ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN)) {
            ForceToDefaultNaN<fsize>(code, result);
        }

        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }

    const Xbyak::Xmm op1 = ctx.reg_alloc.UseXmm(code, op_a);
    const Xbyak::Xmm op2 = ctx.reg_alloc.UseXmm(code, op_b);
    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    const Xbyak::Reg64 tmp = ctx.reg_alloc.ScratchGpr(code);

    SharedLabel end = ctx.GenSharedLabel(), nan = ctx.GenSharedLabel();

    code.movaps(result, op1);
    if constexpr (std::is_member_function_pointer_v<Function>) {
        (code.*fn)(result, op2);
    } else {
        fn(result, op2);
    }
    FCODE(ucomis)(result, result);
    code.jp(*nan, code.T_NEAR);
    code.L(*end);

    ctx.deferred_emits.emplace_back([=, &code] {
        Xbyak::Label op_are_nans;

        code.L(*nan);
        FCODE(ucomis)(op1, op2);
        code.jp(op_are_nans);
        // Here we must return a positive NaN, because the indefinite value on x86 is a negative NaN!
        code.movaps(result, code.Const(xword, FP::FPInfo<FPT>::DefaultNaN()));
        code.jmp(*end, code.T_NEAR);
        code.L(op_are_nans);
        EmitPostProcessNaNs<fsize>(code, result, op1, op2, tmp, *end);
    });

    ctx.reg_alloc.DefineValue(code, inst, result);
}

}  // anonymous namespace

template<size_t fsize>
void FPAbs(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    constexpr FPT non_sign_mask = FP::FPInfo<FPT>::sign_mask - FPT(1u);

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const Xbyak::Address mask = code.Const(xword, non_sign_mask);

    code.andps(result, mask);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

// VMRS and MRS often test just the saturation flag. Reading live MXCSR
// would serialize the FP pipeline. Prove that every use ignores the low
// five exception bits before taking the software-only path.
bool EmitX64::EmitMaskedFPSR(EmitContext& ctx, IR::Inst* inst, const NextUseTable& uses, u32 mode) {
    u32 mask = 0;
    const auto masked = [&](const IR::Inst& user) {
        const auto op = user.GetOpcode();
        if (op != IR::Opcode::And32 && op != IR::Opcode::And64)
            return false;
        const auto rhs = user.GetArg(1);
        if (!rhs.IsImmediate())
            return false;
        mask |= op == IR::Opcode::And32 ? rhs.GetU32() : static_cast<u32>(rhs.GetU64());
        return true;
    };
    const bool known = uses.AllUsersMatch(*inst, [&](const IR::Inst& user) {
        return user.GetOpcode() == IR::Opcode::ZeroExtendWordToLong ? uses.AllUsersMatch(user, masked) : masked(user);
    });
    if (!known || (mask & 0xF000001F))
        return false;  // Full read, dynamic mask, comparison or live exceptions.

    const auto info = code.GetJitStateInfo();
    const auto result = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.xor_(result, result);
    if (mask & (1u << 27)) {
        code.cmp(dword[code.ABI_JIT_PTR + info.offsetof_fpsr_qc], 0);
        code.setne(result.cvt8());
        code.shl(result, 27);
    }
    if (mask & 0x80)
        code.or_(result, dword[code.ABI_JIT_PTR + info.offsetof_fpsr_exc]);
    if (mode & mask)
        code.or_(result, mode & mask);
    ctx.reg_alloc.DefineValue(code, inst, result);
    return true;
}

void EmitX64::EmitFPAbs16(EmitContext& ctx, IR::Inst* inst) {
    FPAbs<16>(code, ctx, inst);
}

void EmitX64::EmitFPAbs32(EmitContext& ctx, IR::Inst* inst) {
    FPAbs<32>(code, ctx, inst);
}

void EmitX64::EmitFPAbs64(EmitContext& ctx, IR::Inst* inst) {
    FPAbs<64>(code, ctx, inst);
}

template<size_t fsize>
void FPNeg(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    constexpr FPT sign_mask = FP::FPInfo<FPT>::sign_mask;

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const Xbyak::Address mask = code.Const(xword, u64(sign_mask));

    code.xorps(result, mask);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPNeg16(EmitContext& ctx, IR::Inst* inst) {
    FPNeg<16>(code, ctx, inst);
}

void EmitX64::EmitFPNeg32(EmitContext& ctx, IR::Inst* inst) {
    FPNeg<32>(code, ctx, inst);
}

void EmitX64::EmitFPNeg64(EmitContext& ctx, IR::Inst* inst) {
    FPNeg<64>(code, ctx, inst);
}

void EmitX64::EmitFPAdd32(EmitContext& ctx, IR::Inst* inst) {
    FPThreeOp<32>(code, ctx, inst, &Xbyak::CodeGenerator::addss);
}

void EmitX64::EmitFPAdd64(EmitContext& ctx, IR::Inst* inst) {
    FPThreeOp<64>(code, ctx, inst, &Xbyak::CodeGenerator::addsd);
}

void EmitX64::EmitFPDiv32(EmitContext& ctx, IR::Inst* inst) {
    FPThreeOp<32>(code, ctx, inst, &Xbyak::CodeGenerator::divss);
}

void EmitX64::EmitFPDiv64(EmitContext& ctx, IR::Inst* inst) {
    FPThreeOp<64>(code, ctx, inst, &Xbyak::CodeGenerator::divsd);
}

template<size_t fsize>
static void EmitFPMinMax(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, bool is_max) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const Xbyak::Xmm operand = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    const Xbyak::Xmm tmp = ctx.reg_alloc.ScratchXmm(code);
    const Xbyak::Reg64 gpr_scratch = ctx.reg_alloc.ScratchGpr(code);

    DenormalsAreZero<fsize>(code, ctx, {result, operand});

    SharedLabel equal = ctx.GenSharedLabel(), end = ctx.GenSharedLabel();

    FCODE(ucomis)(result, operand);
    code.jz(*equal, code.T_NEAR);
    if (is_max) {
        FCODE(maxs)(result, operand);
    } else {
        FCODE(mins)(result, operand);
    }
    code.L(*end);

    ctx.deferred_emits.emplace_back([=, &code, &ctx] {
        Xbyak::Label nan;

        code.L(*equal);
        code.jp(nan);
        if (is_max) {
            code.andps(result, operand);
        } else {
            code.orps(result, operand);
        }
        code.jmp(*end);

        code.L(nan);
        if (ctx.FPCR().DN()) {
            code.movaps(result, code.Const(xword, fsize == 32 ? f32_nan : f64_nan));
            code.jmp(*end);
        } else {
            code.movaps(tmp, result);
            FCODE(adds)(result, operand);
            EmitPostProcessNaNs<fsize>(code, result, tmp, operand, gpr_scratch, *end);
        }
    });

    ctx.reg_alloc.DefineValue(code, inst, result);
}

template<size_t fsize>
static inline void EmitFPMinMaxNumeric(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, bool is_max) noexcept {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    constexpr FPT default_nan = FP::FPInfo<FPT>::DefaultNaN();

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Xmm op1 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const Xbyak::Xmm op2 = ctx.reg_alloc.UseScratchXmm(code, args[1]);  // Result stored here!

    DenormalsAreZero<fsize>(code, ctx, {op1, op2});

    if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
        // vrangep{s,d} will already correctly handle comparing
        // signed zeros and propagating NaNs similar to ARM
        FpRangeSelect const range_select = is_max ? FpRangeSelect::Max : FpRangeSelect::Min;
        FCODE(vranges)(op2, op1, op2, FpRangeLUT(range_select, FpRangeSign::Preserve));

        if (ctx.FPCR().DN()) {
            FCODE(vcmps)(k1, op2, op2, Cmp::Unordered_Q);
            FCODE(vmovs)(op2 | k1, code.Const(xword, default_nan));
        }
    } else {
        Xbyak::Reg tmp = ctx.reg_alloc.ScratchGpr(code);
        tmp.setBit(fsize);

        const auto move_to_tmp = [=, &code](const Xbyak::Xmm& xmm) {
            if constexpr (fsize == 32) {
                code.movd(tmp.cvt32(), xmm);
            } else {
                code.movq(tmp.cvt64(), xmm);
            }
        };

        SharedLabel end = ctx.GenSharedLabel(), z = ctx.GenSharedLabel();

        FCODE(ucomis)(op1, op2);
        code.jz(*z, code.T_NEAR);
        if (is_max) {
            FCODE(maxs)(op2, op1);
        } else {
            FCODE(mins)(op2, op1);
        }
        code.L(*end);

        ctx.deferred_emits.emplace_back([=, &code, &ctx] {
            Xbyak::Label nan, op2_is_nan, snan, maybe_both_nan;

            constexpr u8 mantissa_msb_bit = static_cast<u8>(FP::FPInfo<FPT>::explicit_mantissa_width - 1);

            code.L(*z);
            code.jp(nan);
            if (is_max) {
                code.andps(op2, op1);
            } else {
                code.orps(op2, op1);
            }
            code.jmp(*end);

            // NaN requirements:
            // op1     op2      result
            // SNaN    anything op1
            // !SNaN   SNaN     op2
            // QNaN    !NaN     op2
            // !NaN    QNaN     op1
            // QNaN    QNaN     op1

            code.L(nan);
            FCODE(ucomis)(op1, op1);
            code.jnp(op2_is_nan);

            // op1 is NaN
            move_to_tmp(op1);
            code.bt(tmp, mantissa_msb_bit);
            code.jc(maybe_both_nan);
            if (ctx.FPCR().DN()) {
                code.L(snan);
                code.movaps(op2, code.Const(xword, default_nan));
                code.jmp(*end);
            } else {
                code.movaps(op2, op1);
                code.L(snan);
                code.orps(op2, code.Const(xword, FP::FPInfo<FPT>::mantissa_msb));
                code.jmp(*end);
            }

            code.L(maybe_both_nan);
            FCODE(ucomis)(op2, op2);
            code.jnp(*end, code.T_NEAR);
            if (ctx.FPCR().DN()) {
                code.jmp(snan);
            } else {
                move_to_tmp(op2);
                code.bt(tmp.cvt64(), mantissa_msb_bit);
                code.jnc(snan);
                code.movaps(op2, op1);
                code.jmp(*end);
            }

            // op2 is NaN
            code.L(op2_is_nan);
            move_to_tmp(op2);
            code.bt(tmp, mantissa_msb_bit);
            code.jnc(snan);
            code.movaps(op2, op1);
            code.jmp(*end);
        });
    }

    ctx.reg_alloc.DefineValue(code, inst, op2);
}

void EmitX64::EmitFPMax32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMinMax<32>(code, ctx, inst, true);
}

void EmitX64::EmitFPMax64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMinMax<64>(code, ctx, inst, true);
}

void EmitX64::EmitFPMaxNumeric32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMinMaxNumeric<32>(code, ctx, inst, true);
}

void EmitX64::EmitFPMaxNumeric64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMinMaxNumeric<64>(code, ctx, inst, true);
}

void EmitX64::EmitFPMin32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMinMax<32>(code, ctx, inst, false);
}

void EmitX64::EmitFPMin64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMinMax<64>(code, ctx, inst, false);
}

void EmitX64::EmitFPMinNumeric32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMinMaxNumeric<32>(code, ctx, inst, false);
}

void EmitX64::EmitFPMinNumeric64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMinMaxNumeric<64>(code, ctx, inst, false);
}

void EmitX64::EmitFPMul32(EmitContext& ctx, IR::Inst* inst) {
    FPThreeOp<32>(code, ctx, inst, &Xbyak::CodeGenerator::mulss);
}

void EmitX64::EmitFPMul64(EmitContext& ctx, IR::Inst* inst) {
    FPThreeOp<64>(code, ctx, inst, &Xbyak::CodeGenerator::mulsd);
}

template<size_t fsize>
static void EmitFPMulAdd(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, bool negate_product) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    const auto fallback_fn = negate_product ? &FP::FPMulSub<FPT> : &FP::FPMulAdd<FPT>;

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if constexpr (fsize != 16) {
        const bool needs_rounding_correction = ctx.FPCR().FZ();
        // As in the vector FMA: InaccurateNaN takes the host's NaN result.
        const bool needs_nan_correction = !(ctx.FPCR().DN() || ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN));

        if (code.HasHostFeature(HostFeature::FMA) && !needs_rounding_correction && !needs_nan_correction) {
            const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            const Xbyak::Xmm operand2 = ctx.reg_alloc.UseXmm(code, args[1]);
            const Xbyak::Xmm operand3 = ctx.reg_alloc.UseXmm(code, args[2]);

            if (negate_product) {
                FCODE(vfnmadd231s)(result, operand2, operand3);
            } else {
                FCODE(vfmadd231s)(result, operand2, operand3);
            }
            if (ctx.FPCR().DN()) {
                ForceToDefaultNaN<fsize>(code, result);
            }

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }

        if (code.HasHostFeature(HostFeature::FMA | HostFeature::AVX)) {
            SharedLabel fallback = ctx.GenSharedLabel(), end = ctx.GenSharedLabel();

            const Xbyak::Xmm operand1 = ctx.reg_alloc.UseXmm(code, args[0]);
            const Xbyak::Xmm operand2 = ctx.reg_alloc.UseXmm(code, args[1]);
            const Xbyak::Xmm operand3 = ctx.reg_alloc.UseXmm(code, args[2]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);

            code.movaps(result, operand1);
            if (negate_product) {
                FCODE(vfnmadd231s)(result, operand2, operand3);
            } else {
                FCODE(vfmadd231s)(result, operand2, operand3);
            }

            if (needs_rounding_correction && needs_nan_correction) {
                code.vandps(xmm0, result, code.Const(xword, fsize == 32 ? f32_non_sign_mask : f64_non_sign_mask));
                FCODE(ucomis)(xmm0, code.Const(xword, fsize == 32 ? f32_smallest_normal : f64_smallest_normal));
                code.jz(*fallback, code.T_NEAR);
            } else if (needs_rounding_correction) {
                code.vandps(xmm0, result, code.Const(xword, fsize == 32 ? f32_non_sign_mask : f64_non_sign_mask));
                code.vxorps(xmm0, xmm0, code.Const(xword, fsize == 32 ? f32_smallest_normal : f64_smallest_normal));
                code.ptest(xmm0, xmm0);
                code.jz(*fallback, code.T_NEAR);
            } else if (needs_nan_correction) {
                FCODE(ucomis)(result, result);
                code.jp(*fallback, code.T_NEAR);
            } else {
                UNREACHABLE();
            }
            if (ctx.FPCR().DN()) {
                ForceToDefaultNaN<fsize>(code, result);
            }
            code.L(*end);

            ctx.deferred_emits.emplace_back([=, &code, &ctx] {
                code.L(*fallback);

                Xbyak::Label nan;

                if (needs_rounding_correction && needs_nan_correction) {
                    code.jp(nan, code.T_NEAR);
                }

                if (needs_rounding_correction) {
                    // x64 rounds before flushing to zero
                    // AArch64 rounds after flushing to zero
                    // This difference of behaviour is noticable if something would round to a smallest normalized number
                    code.lea(rsp, ptr[rsp - 8]);
                    ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                    code.movq(code.ABI_PARAM1, operand1);
                    code.movq(code.ABI_PARAM2, operand2);
                    code.movq(code.ABI_PARAM3, operand3);
                    code.mov(code.ABI_PARAM4.cvt32(), ctx.FPCR().Value());
#ifdef _WIN32
                    code.lea(rsp, ptr[rsp - (16 + ABI_SHADOW_SPACE)]);
                    code.lea(rax, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
                    code.mov(qword[rsp + ABI_SHADOW_SPACE], rax);
                    code.CallFunction(fallback_fn);
                    code.add(rsp, 16 + ABI_SHADOW_SPACE);
#else
                    code.lea(code.ABI_PARAM5, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
                    code.CallFunction(fallback_fn);
#endif
                    code.movq(result, code.ABI_RETURN);
                    ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                    code.add(rsp, 8);
                    code.jmp(*end);
                }

                if (needs_nan_correction) {
                    code.L(nan);

                    // AArch64 preferentially returns the first SNaN over the first QNaN
                    // For x64 vfmadd231ss, x64 returns the first of {op2, op3, op1} that is a NaN, irregardless of signalling state

                    Xbyak::Label has_nan, indeterminate, op1_snan, op1_done, op2_done, op3_done;

                    if (needs_rounding_correction) {
                        // FPMulAdd unpacks every operand before NaN handling; with FZ a
                        // denormal input is flushed and raises IDC.
                        for (const auto& operand : {operand1, operand2, operand3}) {
                            Xbyak::Label normal;
                            code.vandps(xmm0, operand, code.Const(xword, FP::FPInfo<FPT>::exponent_mask));
                            code.ptest(xmm0, xmm0);
                            code.jnz(normal);
                            code.vandps(xmm0, operand, code.Const(xword, FP::FPInfo<FPT>::mantissa_mask));
                            code.ptest(xmm0, xmm0);
                            code.jz(normal);
                            code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc], 0x80);
                            code.L(normal);
                        }
                    }

                    code.vmovaps(xmm0, code.Const(xword, FP::FPInfo<FPT>::mantissa_msb));

                    FCODE(ucomis)(operand2, operand3);
                    code.jp(has_nan, code.T_NEAR);
                    FCODE(ucomis)(operand1, operand1);
                    code.jnp(indeterminate, code.T_NEAR);

                    // AArch64 specifically emits a default NaN for the case when the addend is a QNaN and the two other arguments are {inf, zero}
                    code.ptest(operand1, xmm0);
                    code.jz(op1_snan, code.T_NEAR);
                    // Check {op2, op3} for {inf, zero}/{zero, inf} by bit class, not by
                    // multiplying: a real product raises inexact/overflow/underflow,
                    // and FPMulAdd raises nothing when it returns the QNaN addend.
                    // With FZ, inputs with a zero exponent count as zero.
                    {
                        Xbyak::Label op2_zero, invalid;
                        const u64 zero_class_mask = ctx.FPCR().FZ() ? FP::FPInfo<FPT>::exponent_mask : (fsize == 32 ? f32_non_sign_mask : f64_non_sign_mask);
                        const auto is_zero = [&](const Xbyak::Xmm& operand) {
                            code.vandps(xmm0, operand, code.Const(xword, zero_class_mask));
                            code.ptest(xmm0, xmm0);
                        };
                        const auto is_infinity = [&](const Xbyak::Xmm& operand) {
                            code.vandps(xmm0, operand, code.Const(xword, fsize == 32 ? f32_non_sign_mask : f64_non_sign_mask));
                            code.vxorps(xmm0, xmm0, code.Const(xword, FP::FPInfo<FPT>::Infinity(false)));
                            code.ptest(xmm0, xmm0);
                        };
                        is_zero(operand2);
                        code.jz(op2_zero);
                        is_infinity(operand2);
                        code.jnz(*end);
                        is_zero(operand3);
                        code.jz(invalid);
                        code.jmp(*end);
                        code.L(op2_zero);
                        is_infinity(operand3);
                        code.jnz(*end);
                        // FPMulAdd's {inf, zero} with a QNaN addend is an Invalid Operation (IOC).
                        code.L(invalid);
                        code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc], 1);
                        code.jmp(indeterminate);
                    }

                    code.L(indeterminate);
                    code.vmovaps(result, code.Const(xword, FP::FPInfo<FPT>::DefaultNaN()));
                    code.jmp(*end);

                    code.L(has_nan);

                    FCODE(ucomis)(operand1, operand1);
                    code.jnp(op1_done, code.T_NEAR);
                    code.movaps(result, operand1);  // this is done because of NaN behavior of vfmadd231s (priority of op2, op3, op1)
                    code.ptest(operand1, xmm0);
                    code.jnz(op1_done, code.T_NEAR);
                    code.L(op1_snan);
                    code.vorps(result, operand1, xmm0);
                    code.jmp(*end);
                    code.L(op1_done);

                    FCODE(ucomis)(operand2, operand2);
                    code.jnp(op2_done);
                    code.ptest(operand2, xmm0);
                    code.jnz(op2_done);
                    code.vorps(result, operand2, xmm0);
                    if (negate_product) {
                        code.xorps(result, code.Const(xword, FP::FPInfo<FPT>::sign_mask));
                    }
                    code.jmp(*end);
                    code.L(op2_done);

                    FCODE(ucomis)(operand3, operand3);
                    code.jnp(op3_done, code.T_NEAR);
                    code.ptest(operand3, xmm0);
                    code.jnz(op3_done, code.T_NEAR);
                    code.vorps(result, operand3, xmm0);
                    code.jmp(*end);
                    code.L(op3_done);

                    // at this point, all SNaNs have been handled
                    // if op1 was not a QNaN and op2 is, negate the result
                    if (negate_product) {
                        FCODE(ucomis)(operand1, operand1);
                        code.jp(*end);
                        FCODE(ucomis)(operand2, operand2);
                        code.jnp(*end);
                        code.xorps(result, code.Const(xword, FP::FPInfo<FPT>::sign_mask));
                    }

                    code.jmp(*end);
                }
            });

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }

        if (ctx.HasOptimization(OptimizationFlag::Unsafe_UnfuseFMA)) {
            const Xbyak::Xmm operand1 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            const Xbyak::Xmm operand2 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
            const Xbyak::Xmm operand3 = ctx.reg_alloc.UseXmm(code, args[2]);

            if (negate_product) {
                code.xorps(operand2, code.Const(xword, FP::FPInfo<FPT>::sign_mask));
            }
            FCODE(muls)(operand2, operand3);
            FCODE(adds)(operand1, operand2);

            ctx.reg_alloc.DefineValue(code, inst, operand1);
            return;
        }
    }

    ctx.reg_alloc.HostCall(code, inst, args[0], args[1], args[2]);
    code.mov(code.ABI_PARAM4.cvt32(), ctx.FPCR().Value());
#ifdef _WIN32
    ctx.reg_alloc.AllocStackSpace(code, 16 + ABI_SHADOW_SPACE);
    code.lea(rax, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.mov(qword[rsp + ABI_SHADOW_SPACE], rax);
    code.CallFunction(fallback_fn);
    ctx.reg_alloc.ReleaseStackSpace(code, 16 + ABI_SHADOW_SPACE);
#else
    code.lea(code.ABI_PARAM5, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.CallFunction(fallback_fn);
#endif
}

void EmitX64::EmitFPMulAdd16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMulAdd<16>(code, ctx, inst, false);
}

void EmitX64::EmitFPMulAdd32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMulAdd<32>(code, ctx, inst, false);
}

void EmitX64::EmitFPMulAdd64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMulAdd<64>(code, ctx, inst, false);
}

void EmitX64::EmitFPMulSub16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMulAdd<16>(code, ctx, inst, true);
}

void EmitX64::EmitFPMulSub32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMulAdd<32>(code, ctx, inst, true);
}

void EmitX64::EmitFPMulSub64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMulAdd<64>(code, ctx, inst, true);
}

template<size_t fsize>
static void EmitFPMulX(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const bool do_default_nan = ctx.FPCR().DN();

    const Xbyak::Xmm op1 = ctx.reg_alloc.UseXmm(code, args[0]);
    const Xbyak::Xmm op2 = ctx.reg_alloc.UseXmm(code, args[1]);
    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    const Xbyak::Reg64 tmp = do_default_nan ? INVALID_REG : ctx.reg_alloc.ScratchGpr(code);

    SharedLabel end = ctx.GenSharedLabel(), nan = ctx.GenSharedLabel();

    if (code.HasHostFeature(HostFeature::AVX)) {
        FCODE(vmuls)(result, op1, op2);
    } else {
        code.movaps(result, op1);
        FCODE(muls)(result, op2);
    }
    FCODE(ucomis)(result, result);
    code.jp(*nan, code.T_NEAR);
    code.L(*end);

    ctx.deferred_emits.emplace_back([=, &code] {
        Xbyak::Label op_are_nans;

        code.L(*nan);
        FCODE(ucomis)(op1, op2);
        code.jp(op_are_nans);
        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vxorps(result, op1, op2);
        } else {
            code.movaps(result, op1);
            code.xorps(result, op2);
        }
        code.andps(result, code.Const(xword, FP::FPInfo<FPT>::sign_mask));
        code.orps(result, code.Const(xword, FP::FPValue<FPT, false, 0, 2>()));
        code.jmp(*end, code.T_NEAR);
        code.L(op_are_nans);
        if (do_default_nan) {
            code.movaps(result, code.Const(xword, FP::FPInfo<FPT>::DefaultNaN()));
            code.jmp(*end, code.T_NEAR);
        } else {
            EmitPostProcessNaNs<fsize>(code, result, op1, op2, tmp, *end);
        }
    });

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPMulX32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMulX<32>(code, ctx, inst);
}

void EmitX64::EmitFPMulX64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPMulX<64>(code, ctx, inst);
}

template<size_t fsize>
static void EmitFPRecipEstimate(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    if constexpr (fsize != 16) {
        if (ctx.HasOptimization(OptimizationFlag::Unsafe_ReducedErrorFP)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);
            const Xbyak::Xmm operand = ctx.reg_alloc.UseXmm(code, args[0]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);

            if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
                FCODE(vrcp14s)(result, operand, operand);
            } else {
                if constexpr (fsize == 32) {
                    code.rcpss(result, operand);
                } else {
                    code.cvtsd2ss(result, operand);
                    code.rcpss(result, result);
                    code.cvtss2sd(result, result);
                }
            }

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }
    }

    if constexpr (fsize == 32) {
        if (ctx.HasOptimization(OptimizationFlag::InlineRecipEstimate)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);
            const Xbyak::Reg32 operand = ctx.reg_alloc.UseGpr(code, args[0]).cvt32();
            const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr(code).cvt32();
            const Xbyak::Reg64 index = ctx.reg_alloc.ScratchGpr(code);
            const Xbyak::Reg64 table = ctx.reg_alloc.ScratchGpr(code);
            const u32 fpcr = ctx.FPCR().Value();

            SharedLabel fallback = ctx.GenSharedLabel(), end = ctx.GenSharedLabel();

            // Biased exponent 1-252: a normal estimate with no exception. Zero,
            // denormal, tiny-result, infinite and NaN inputs use the reference.
            code.mov(result, operand);
            code.shr(result, 23);
            code.movzx(result, result.cvt8());
            code.lea(index.cvt32(), code.ptr[result.cvt64() - 1]);
            code.cmp(index.cvt32(), 251);
            code.ja(*fallback, code.T_NEAR);
            code.neg(result);
            code.add(result, 253);
            code.shl(result, 23);
            code.mov(index.cvt32(), operand);
            code.and_(index.cvt32(), 0x80000000);
            code.or_(result, index.cvt32());
            code.mov(index.cvt32(), operand);
            code.shr(index.cvt32(), 15);
            code.movzx(index.cvt32(), index.cvt8());
            code.mov(table, reinterpret_cast<u64>(FP::FPRecipEstimateTable32()));
            code.or_(result, code.dword[table + index * 4]);
            code.L(*end);

            ctx.deferred_emits.emplace_back([=, &code] {
                code.L(*fallback);
                code.lea(rsp, ptr[rsp - 8]);
                ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLocRegIdx(result.getIdx()));
                code.mov(code.ABI_PARAM1.cvt32(), operand);
                code.mov(code.ABI_PARAM2.cvt32(), fpcr);
                code.lea(code.ABI_PARAM3, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
                code.CallFunction(&FP::FPRecipEstimate<u32>);
                code.mov(result, code.ABI_RETURN.cvt32());
                ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLocRegIdx(result.getIdx()));
                code.add(rsp, 8);
                code.jmp(*end, code.T_NEAR);
            });

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }
    }

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(code, inst, args[0]);
    code.mov(code.ABI_PARAM2.cvt32(), ctx.FPCR().Value());
    code.lea(code.ABI_PARAM3, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.CallFunction(&FP::FPRecipEstimate<FPT>);
}

void EmitX64::EmitFPRecipEstimate16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRecipEstimate<16>(code, ctx, inst);
}

void EmitX64::EmitFPRecipEstimate32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRecipEstimate<32>(code, ctx, inst);
}

void EmitX64::EmitFPRecipEstimate64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRecipEstimate<64>(code, ctx, inst);
}

template<size_t fsize>
static void EmitFPRecipExponent(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(code, inst, args[0]);
    code.mov(code.ABI_PARAM2.cvt32(), ctx.FPCR().Value());
    code.lea(code.ABI_PARAM3, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.CallFunction(&FP::FPRecipExponent<FPT>);
}

void EmitX64::EmitFPRecipExponent16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRecipExponent<16>(code, ctx, inst);
}

void EmitX64::EmitFPRecipExponent32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRecipExponent<32>(code, ctx, inst);
}

void EmitX64::EmitFPRecipExponent64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRecipExponent<64>(code, ctx, inst);
}

// x86 FMA raises Invalid for infinity times zero, but Arm's FRECPS returns +2.0
// with no Invalid. Zero both operands in lanes holding an infinity-zero pair so
// the FMA computes 2 - 0 * 0 = 2.0 with no flag; other lanes and flags from
// earlier operations are unchanged. Integer compares raise no FP exceptions:
// |a| + |b| == infinity with |a| zero or infinity holds only for such a pair.
// Under FZ, DAZ makes a denormal times an infinity Invalid as well; operands
// with such a pair jump unchanged to the fallback, which also sets IDC.
template<size_t fsize>
static void ZeroInfinityTimesZeroPairs(BlockOfCode& code, bool fz, Xbyak::Label& fallback, Xbyak::Xmm a, Xbyak::Xmm b, Xbyak::Xmm t1, Xbyak::Xmm t2, Xbyak::Xmm t3) {
    const u64 abs = fsize == 32 ? 0x7FFFFFFF'7FFFFFFFull : 0x7FFFFFFF'FFFFFFFFull;
    const u64 inf = fsize == 32 ? 0x7F800000'7F800000ull : 0x7FF00000'00000000ull;
    const u64 denormal_max = fsize == 32 ? 0x007FFFFF'007FFFFFull : 0x000FFFFF'FFFFFFFFull;
    if (fz) {
        // The sum reaches infinity after flushing but not before: a denormal pairs with an infinity.
        code.vpand(t1, a, code.Const(xword, abs, abs));
        code.vpand(t2, b, code.Const(xword, abs, abs));
        ICODE(vpcmpgt)(t3, t1, code.Const(xword, denormal_max, denormal_max));
        code.vpand(t1, t1, t3);
        ICODE(vpcmpgt)(t3, t2, code.Const(xword, denormal_max, denormal_max));
        code.vpand(t2, t2, t3);
        ICODE(vpadd)(t1, t1, t2);
        ICODE(vpcmpeq)(t1, t1, code.Const(xword, inf, inf));
        code.vpand(t2, a, code.Const(xword, abs, abs));
        code.vpand(t3, b, code.Const(xword, abs, abs));
        ICODE(vpadd)(t2, t2, t3);
        ICODE(vpcmpeq)(t2, t2, code.Const(xword, inf, inf));
        code.vpandn(t1, t2, t1);
        code.vptest(t1, t1);
        code.jnz(fallback, code.T_NEAR);
    }
    code.vpand(t1, a, code.Const(xword, abs, abs));
    code.vpand(t2, b, code.Const(xword, abs, abs));
    ICODE(vpadd)(t2, t2, t1);
    ICODE(vpcmpeq)(t2, t2, code.Const(xword, inf, inf));
    ICODE(vpcmpeq)(t3, t1, code.Const(xword, inf, inf));
    ICODE(vpcmpeq)(t1, t1, code.Const(xword, 0, 0));
    code.vpor(t1, t1, t3);
    code.vpand(t1, t1, t2);
    code.vpandn(a, t1, a);
    code.vpandn(b, t1, b);
}

template<size_t fsize>
static void EmitFPRecipStepFused(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if constexpr (fsize != 16) {
        if (code.HasHostFeature(HostFeature::FMA)) {
            SharedLabel end = ctx.GenSharedLabel(), fallback = ctx.GenSharedLabel();

            const Xbyak::Xmm operand1 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            const Xbyak::Xmm operand2 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm tmp1 = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm tmp2 = ctx.reg_alloc.ScratchXmm(code);

            ZeroInfinityTimesZeroPairs<fsize>(code, ctx.FPCR().FZ(), *fallback, operand1, operand2, tmp1, tmp2, result);
            code.movaps(result, code.Const(xword, FP::FPValue<FPT, false, 0, 2>()));
            FCODE(vfnmadd231s)(result, operand1, operand2);
            FCODE(ucomis)(result, result);
            code.jp(*fallback, code.T_NEAR);
            code.L(*end);

            ctx.deferred_emits.emplace_back([=, &code, &ctx] {
                code.L(*fallback);
                code.lea(rsp, ptr[rsp - 8]);
                ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                code.movq(code.ABI_PARAM1, operand1);
                code.movq(code.ABI_PARAM2, operand2);
                code.mov(code.ABI_PARAM3.cvt32(), ctx.FPCR().Value());
                code.lea(code.ABI_PARAM4, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
                code.CallFunction(&FP::FPRecipStepFused<FPT>);
                code.movq(result, code.ABI_RETURN);
                ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                code.add(rsp, 8);

                code.jmp(*end, code.T_NEAR);
            });

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }

        if (ctx.HasOptimization(OptimizationFlag::Unsafe_UnfuseFMA)) {
            const Xbyak::Xmm operand1 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            const Xbyak::Xmm operand2 = ctx.reg_alloc.UseXmm(code, args[1]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);

            code.movaps(result, code.Const(xword, FP::FPValue<FPT, false, 0, 2>()));
            FCODE(muls)(operand1, operand2);
            FCODE(subs)(result, operand1);

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }
    }

    ctx.reg_alloc.HostCall(code, inst, args[0], args[1]);
    code.mov(code.ABI_PARAM3.cvt32(), ctx.FPCR().Value());
    code.lea(code.ABI_PARAM4, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.CallFunction(&FP::FPRecipStepFused<FPT>);
}

void EmitX64::EmitFPRecipStepFused16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRecipStepFused<16>(code, ctx, inst);
}

void EmitX64::EmitFPRecipStepFused32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRecipStepFused<32>(code, ctx, inst);
}

void EmitX64::EmitFPRecipStepFused64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRecipStepFused<64>(code, ctx, inst);
}

/// @brief An assembly thunk for the general rounding of FP
/// Conciously making this be a template, because the cost of comparing "fsize" for every
/// round is not worth it. Remember we are making only 3 copies (u16,u32,u64)
/// Extra args layout:
/// 0-7    rounding_mode
/// 8-15   exact (!= 0)
template<typename FPT>
static u64 EmitFPRoundThunk(u64 input, FP::FPSR& fpsr, FP::FPCR fpcr, u32 extra_args) {
    auto const exact = ((extra_args >> 8) & 0xff) != 0;
    auto const rounding_mode = FP::RoundingMode(extra_args & 0xff);
    return FP::FPRoundInt<FPT>(FPT(input), fpcr, rounding_mode, exact, fpsr);
}

template<size_t fsize>
static void RecordRoundInputDenormal(BlockOfCode& code, std::optional<Xbyak::Reg64> denormal_temp, Xbyak::Xmm operand) {
    if (!denormal_temp) return;
    // DAZ flushes the operand without setting MXCSR.DE. Detect it using integer
    // bits before ROUND, without creating precision/invalid exceptions.
    const Xbyak::Reg64 temp = *denormal_temp;
    if constexpr (fsize == 32) {
        code.movd(temp.cvt32(), operand);
        code.and_(temp.cvt32(), u32(0x7fffffff));
        code.sub(temp.cvt32(), 1);
        code.cmp(temp.cvt32(), u32(0x007fffff));
    } else {
        code.movq(temp, operand);
        code.btr(temp, 63);
        code.sub(temp, 1);
        code.cmp(temp, code.Const(qword, u64(0x000fffffffffffff)));
    }
    Xbyak::Label normal;
    code.jae(normal, code.T_NEAR); // zero wraps; the smallest normal is equal.
    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc], u32(0x80));
    code.L(normal);
}

void EmitRoundAway(BlockOfCode& code, size_t fsize, bool packed, u8 immediate, Xbyak::Xmm result,
                   Xbyak::Xmm input, Xbyak::Xmm sign, Xbyak::Xmm delta) {
    // Round to nearest-even first. Only a tie rounded toward zero needs
    // correction. On those lanes (x - rounded) has x's sign and magnitude
    // exactly 0.5. The subtraction is exact by Sterbenz, or subtracts zero.
    const auto mask_sign = fsize == 32 ? code.BConst<32>(xword, 0x80000000u) : code.BConst<64>(xword, 0x8000000000000000ull);
    const auto half = fsize == 32 ? code.BConst<32>(xword, 0x3f000000u) : code.BConst<64>(xword, 0x3fe0000000000000ull);
    const auto one = fsize == 32 ? code.BConst<32>(xword, 0x3f800000u) : code.BConst<64>(xword, 0x3ff0000000000000ull);

    code.movaps(sign, input);
    if (packed)
        FCODE(roundp)(result, input, immediate);
    else
        FCODE(rounds)(result, input, immediate);

    // If x == rounded use 0 - rounded. It cannot equal a half and
    // avoids Infinity - Infinity, which would spuriously raise IOC.
    code.movaps(delta, result);
    if (packed)
        FCODE(cmpeqp)(delta, sign);
    else
        FCODE(cmpeqs)(delta, sign);
    code.andnps(delta, sign);
    code.andps(sign, mask_sign);
    if (packed)
        FCODE(subp)(delta, result);
    else
        FCODE(subs)(delta, result);
    code.xorps(delta, sign);
    if (packed)
        FCODE(cmpeqp)(delta, half);
    else
        FCODE(cmpeqs)(delta, half);

    // Add a signed one or a signed zero. In particular -0 + -0 is -0
    // in every rounding mode. The addition cannot round or overflow.
    code.andps(delta, one);
    code.orps(delta, sign);
    if (packed)
        FCODE(addp)(result, delta);
    else
        FCODE(adds)(result, delta);
}

static void EmitFPRound(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, size_t fsize) {
    auto const rounding_mode = FP::RoundingMode(inst->GetArg(1).GetU8());
    bool const exact = inst->GetArg(2).GetU1();
    const bool away = rounding_mode == FP::RoundingMode::ToNearest_TieAwayFromZero;
    const auto round_imm = ConvertRoundingModeToX64Immediate(away ? FP::RoundingMode::ToNearest_TieEven : rounding_mode);
    if (fsize != 16 && code.HasHostFeature(HostFeature::SSE41) && round_imm) {
        // ARM non-exact rounding leaves IXC unchanged. ROUND bit 3 suppresses PE.
        // Venture: exact rounding (FRINTX) raises PE (FPSR.IXC) when the value changes.
        const auto immediate = static_cast<u8>(*round_imm | (exact ? 0 : 0b1000));
        // Venture: allocated here because FPTwoOp's NaN branch precedes the
        // callback, and a spill made there would happen on one path only.
        const std::optional<Xbyak::Reg64> denormal_temp = ctx.FPCR().FZ() ? std::optional{ctx.reg_alloc.ScratchGpr(code)} : std::nullopt;
        const auto sign = away ? ctx.reg_alloc.ScratchXmm(code) : xmm0;
        const auto delta = away ? ctx.reg_alloc.ScratchXmm(code) : xmm0;
        const auto emit = [&](Xbyak::Xmm result) {
            if (fsize == 64)
                RecordRoundInputDenormal<64>(code, denormal_temp, result);
            else
                RecordRoundInputDenormal<32>(code, denormal_temp, result);
            if (away) {
                EmitRoundAway(code, fsize, false, immediate, result, result, sign, delta);
                // Keep the software result under Venture's relaxed NaN policy,
                // where the wrapper skips the usual default-NaN fixup.
                if (ctx.FPCR().DN() && ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN))
                    fsize == 64 ? ForceToDefaultNaN<64>(code, result) : ForceToDefaultNaN<32>(code, result);
            } else {
                FCODE(rounds)(result, result, immediate);
            }
        };
        fsize == 64 ? FPTwoOp<64>(code, ctx, inst, emit) : FPTwoOp<32>(code, ctx, inst, emit);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        // See EmitFPRoundThunk
        auto const extra_args = u32(rounding_mode) | (u32(exact) << 8);
        ctx.reg_alloc.HostCall(code, inst, args[0]);
        code.lea(code.ABI_PARAM2, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
        code.mov(code.ABI_PARAM3.cvt32(), ctx.FPCR().Value());
        code.mov(code.ABI_PARAM4.cvt32(), extra_args);
        switch (fsize) {
        case 64: code.CallFunction(EmitFPRoundThunk<u64>); break;
        case 32: code.CallFunction(EmitFPRoundThunk<u32>); break;
        case 16: code.CallFunction(EmitFPRoundThunk<u16>); break;
        default: UNREACHABLE();
        }
    }
}

void EmitX64::EmitFPRoundInt16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRound(code, ctx, inst, 16);
}

void EmitX64::EmitFPRoundInt32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRound(code, ctx, inst, 32);
}

void EmitX64::EmitFPRoundInt64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRound(code, ctx, inst, 64);
}

template<size_t fsize>
static void EmitFPRSqrtEstimate(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    if constexpr (fsize != 16) {
        if (ctx.HasOptimization(OptimizationFlag::Unsafe_ReducedErrorFP)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);
            const Xbyak::Xmm operand = ctx.reg_alloc.UseXmm(code, args[0]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);

            if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
                FCODE(vrsqrt14s)(result, operand, operand);
            } else {
                if constexpr (fsize == 32) {
                    code.rsqrtss(result, operand);
                } else {
                    code.cvtsd2ss(result, operand);
                    code.rsqrtss(result, result);
                    code.cvtss2sd(result, result);
                }
            }

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }

        if (ctx.HasOptimization(OptimizationFlag::InlineRecipEstimate)) {
            constexpr int width = FP::FPInfo<FPT>::explicit_mantissa_width;
            constexpr int bias = FP::FPInfo<FPT>::exponent_bias;
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);
            const auto operand = ctx.reg_alloc.UseXmm(code, args[0]);
            const auto result = ctx.reg_alloc.ScratchXmm(code);
            const auto index = ctx.reg_alloc.ScratchGpr(code);
            const auto exponent = ctx.reg_alloc.ScratchGpr(code);
            const auto table = ctx.reg_alloc.ScratchGpr(code);
            const auto fpcr = ctx.FPCR().Value();
            SharedLabel fallback = ctx.GenSharedLabel(), end = ctx.GenSharedLabel();

            // For a positive normal of biased exponent E, the output
            // exponent is floor((3*bias - 1 - E) / 2). Since bias is odd
            // this is (3*bias - 3)/2 - ((E-1) >> 1). The table stores
            // the first term together with the fraction.
            if constexpr (fsize == 32) {
                code.movd(index.cvt32(), operand);
                code.shr(index.cvt32(), width - 7);
            } else {
                code.movq(index, operand);
                code.shr(index, width - 7);
            }
            // Check sign and exponent in a single unsigned comparison.
            code.lea(exponent.cvt32(), ptr[index - 128]);
            code.cmp(exponent.cvt32(), 2 * bias * 128);
            code.jae(*fallback, code.T_NEAR);
            code.movzx(index.cvt32(), index.cvt8());
            code.shr(exponent.cvt32(), 8);
            code.mov(table, reinterpret_cast<u64>(FP::FPRSqrtEstimateTable<FPT>()));
            if constexpr (fsize == 32) {
                code.mov(index.cvt32(), dword[table + index * 4]);
                code.shl(exponent.cvt32(), width);
                code.sub(index.cvt32(), exponent.cvt32());
                code.movd(result, index.cvt32());
            } else {
                code.mov(index, qword[table + index * 8]);
                code.shl(exponent, width);
                code.sub(index, exponent);
                code.movq(result, index);
            }
            code.L(*end);

            // Signed zero gives signed infinity and sets cumulative DZC.
            // All other exceptional values still use the reference, with
            // the original bits (including the NaN payload).
            ctx.deferred_emits.emplace_back([=, &code] {
                code.L(*fallback);
                if (!FP::FPCR{fpcr}.DZE()) {
                    Xbyak::Label slow;
                    if constexpr (fsize == 32) {
                        code.movd(index.cvt32(), operand);
                        code.test(index.cvt32(), 0x7fffffff);
                        code.jnz(slow);
                        code.or_(index.cvt32(), 0x7f800000);
                        code.movd(result, index.cvt32());
                    } else {
                        code.movq(index, operand);
                        code.mov(exponent, index);
                        code.shl(exponent, 1);
                        code.jnz(slow);
                        code.mov(table, 0x7ff0'0000'0000'0000ULL);
                        code.or_(index, table);
                        code.movq(result, index);
                    }
                    code.or_(dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc], 1u << 1);
                    code.jmp(*end, code.T_NEAR);
                    code.L(slow);
                }
                code.lea(rsp, ptr[rsp - 8]);
                ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                code.movq(code.ABI_PARAM1, operand);
                code.mov(code.ABI_PARAM2.cvt32(), fpcr);
                code.lea(code.ABI_PARAM3, ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
                code.CallFunction(&FP::FPRSqrtEstimate<FPT>);
                if constexpr (fsize == 32)
                    code.movd(result, code.ABI_RETURN.cvt32());
                else
                    code.movq(result, code.ABI_RETURN);
                ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                code.add(rsp, 8);
                code.jmp(*end, code.T_NEAR);
            });
            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }
    }

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(code, inst, args[0]);
    code.mov(code.ABI_PARAM2.cvt32(), ctx.FPCR().Value());
    code.lea(code.ABI_PARAM3, ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.CallFunction(&FP::FPRSqrtEstimate<FPT>);
}

void EmitX64::EmitFPRSqrtEstimate16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRSqrtEstimate<16>(code, ctx, inst);
}

void EmitX64::EmitFPRSqrtEstimate32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRSqrtEstimate<32>(code, ctx, inst);
}

void EmitX64::EmitFPRSqrtEstimate64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRSqrtEstimate<64>(code, ctx, inst);
}

template<size_t fsize>
static void EmitFPRSqrtStepFused(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if constexpr (fsize != 16) {
        if (code.HasHostFeature(HostFeature::FMA | HostFeature::AVX)) {
            SharedLabel end = ctx.GenSharedLabel(), fallback = ctx.GenSharedLabel();

            const Xbyak::Xmm operand1 = ctx.reg_alloc.UseXmm(code, args[0]);
            const Xbyak::Xmm operand2 = ctx.reg_alloc.UseXmm(code, args[1]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);

            code.vmovaps(result, code.Const(xword, FP::FPValue<FPT, false, 0, 3>()));
            FCODE(vfnmadd231s)(result, operand1, operand2);

            // Detect if the intermediate result is infinity or NaN or nearly an infinity.
            // Why do we need to care about infinities? This is because x86 doesn't allow us
            // to fuse the divide-by-two with the rest of the FMA operation. Therefore the
            // intermediate value may overflow and we would like to handle this case.
            const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();
            code.vpextrw(tmp, result, fsize == 32 ? 1 : 3);
            code.and_(tmp.cvt16(), fsize == 32 ? 0x7f80 : 0x7ff0);
            code.cmp(tmp.cvt16(), fsize == 32 ? 0x7f00 : 0x7fe0);
            ctx.reg_alloc.Release(tmp);

            code.jae(*fallback, code.T_NEAR);

            FCODE(vmuls)(result, result, code.Const(xword, FP::FPValue<FPT, false, -1, 1>()));
            code.L(*end);

            ctx.deferred_emits.emplace_back([=, &code, &ctx] {
                code.L(*fallback);

                code.lea(rsp, ptr[rsp - 8]);
                ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                code.movq(code.ABI_PARAM1, operand1);
                code.movq(code.ABI_PARAM2, operand2);
                code.mov(code.ABI_PARAM3.cvt32(), ctx.FPCR().Value());
                code.lea(code.ABI_PARAM4, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
                code.CallFunction(&FP::FPRSqrtStepFused<FPT>);
                code.movq(result, code.ABI_RETURN);
                ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                code.add(rsp, 8);

                code.jmp(*end, code.T_NEAR);
            });

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }

        if (ctx.HasOptimization(OptimizationFlag::Unsafe_UnfuseFMA)) {
            const Xbyak::Xmm operand1 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            const Xbyak::Xmm operand2 = ctx.reg_alloc.UseXmm(code, args[1]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);

            code.movaps(result, code.Const(xword, FP::FPValue<FPT, false, 0, 3>()));
            FCODE(muls)(operand1, operand2);
            FCODE(subs)(result, operand1);
            FCODE(muls)(result, code.Const(xword, FP::FPValue<FPT, false, -1, 1>()));

            ctx.reg_alloc.DefineValue(code, inst, operand1);
            return;
        }
    }

    ctx.reg_alloc.HostCall(code, inst, args[0], args[1]);
    code.mov(code.ABI_PARAM3.cvt32(), ctx.FPCR().Value());
    code.lea(code.ABI_PARAM4, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.CallFunction(&FP::FPRSqrtStepFused<FPT>);
}

void EmitX64::EmitFPRSqrtStepFused16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRSqrtStepFused<16>(code, ctx, inst);
}

void EmitX64::EmitFPRSqrtStepFused32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRSqrtStepFused<32>(code, ctx, inst);
}

void EmitX64::EmitFPRSqrtStepFused64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPRSqrtStepFused<64>(code, ctx, inst);
}

void EmitX64::EmitFPSqrt32(EmitContext& ctx, IR::Inst* inst) {
    FPTwoOp<32>(code, ctx, inst, &Xbyak::CodeGenerator::sqrtss);
}

void EmitX64::EmitFPSqrt64(EmitContext& ctx, IR::Inst* inst) {
    FPTwoOp<64>(code, ctx, inst, &Xbyak::CodeGenerator::sqrtsd);
}

void EmitX64::EmitFPSub32(EmitContext& ctx, IR::Inst* inst) {
    FPThreeOp<32>(code, ctx, inst, &Xbyak::CodeGenerator::subss);
}

void EmitX64::EmitFPSub64(EmitContext& ctx, IR::Inst* inst) {
    FPThreeOp<64>(code, ctx, inst, &Xbyak::CodeGenerator::subsd);
}

static Xbyak::Reg64 SetFpscrNzcvFromFlags(BlockOfCode& code, EmitContext& ctx) {
    // UCOMIS/COMIS leave ZF:PF:CF = 000 (greater), 001 (less),
    // 100 (equal) or 111 (unordered). MOV and CMOV keep these flags live.
    // Unordered must override both less and equal, so test parity last.
    const auto nzcv = ctx.reg_alloc.ScratchGpr(code);
    const auto other = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.mov(nzcv.cvt32(), NZCV::ToX64(0x20000000u));
    code.mov(other, NZCV::ToX64(0x80000000u));
    code.cmovb(nzcv.cvt32(), other);
    code.mov(other, NZCV::ToX64(0x60000000u));
    code.cmovz(nzcv.cvt32(), other);
    code.mov(other, NZCV::ToX64(0x30000000u));
    code.cmovp(nzcv.cvt32(), other);
    return nzcv;
}

template<size_t fsize>
static void EmitFPCompare(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Xmm reg_a = ctx.reg_alloc.UseXmm(code, args[0]);
    const Xbyak::Xmm reg_b = ctx.reg_alloc.UseXmm(code, args[1]);
    const bool exc_on_qnan = args[2].GetImmediateU1();

    // Venture: the select right after this compare tests its FLAGS directly,
    // or blends XMM operands with a compare mask.
    const IR::Inst* const select = ctx.fp_flags_select;
    // VBLENDVPS selects on bit 31 of the mask, which both compare widths set;
    // VBLENDVPD selects on bit 63, which VCMPSS leaves as the first operand's.
    const bool blend_width = select && (select->GetOpcode() == IR::Opcode::ConditionalSelectFlags32 ||
                                        (fsize == 64 && select->GetOpcode() == IR::Opcode::ConditionalSelectFlags64));
    if (blend_width && code.HasHostFeature(HostFeature::AVX)) {
        const IR::Value then_ = select->GetArg(1), else_ = select->GetArg(2);
        const IR::Cond cond = select->GetArg(0).GetCond();
        if (cond != IR::Cond::AL && cond != IR::Cond::NV && !then_.IsImmediate() && !else_.IsImmediate() &&
            ctx.reg_alloc.IsValueInXmm(then_.GetInst()) && ctx.reg_alloc.IsValueInXmm(else_.GetInst())) {
            const Xbyak::Xmm mask = ctx.reg_alloc.ScratchXmm(code);
            if constexpr (fsize == 32) {
                code.vcmpss(mask, reg_a, reg_b, FPSelectPredicate(cond, exc_on_qnan));
            } else {
                code.vcmpsd(mask, reg_a, reg_b, FPSelectPredicate(cond, exc_on_qnan));
            }
            ctx.fp_select_blend = true;
            ctx.reg_alloc.DefineValue(code, inst, mask);
            return;
        }
    }
    const bool swap = select && FPFlagsSelectSwapsOperands(select->GetArg(0).GetCond());
    const Xbyak::Xmm lhs = swap ? reg_b : reg_a;
    const Xbyak::Xmm rhs = swap ? reg_a : reg_b;
    if constexpr (fsize == 32) {
        exc_on_qnan ? code.comiss(lhs, rhs) : code.ucomiss(lhs, rhs);
    } else {
        exc_on_qnan ? code.comisd(lhs, rhs) : code.ucomisd(lhs, rhs);
    }

    if (select) {
        // No NZCV value is built; the value shares a non-immediate operand's
        // location until the select releases it.
        ctx.reg_alloc.DefineValue(code, inst, args[0].IsImmediate() ? reg_b : reg_a);
        return;
    }
    const Xbyak::Reg64 nzcv = SetFpscrNzcvFromFlags(code, ctx);
    ctx.reg_alloc.DefineValue(code, inst, nzcv);
}

void EmitX64::EmitFPCompare32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPCompare<32>(code, ctx, inst);
}

void EmitX64::EmitFPCompare64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPCompare<64>(code, ctx, inst);
}

void EmitX64::EmitFPHalfToDouble(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto rounding_mode = static_cast<FP::RoundingMode>(args[1].GetImmediateU8());

    if (code.HasHostFeature(HostFeature::F16C) && !ctx.FPCR().AHP() && !ctx.FPCR().FZ16()) {
        const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
        const Xbyak::Xmm value = ctx.reg_alloc.UseXmm(code, args[0]);

        // Double-conversion here is acceptable as this is expanding precision.
        code.vcvtph2ps(result, value);
        code.vcvtps2pd(result, result);
        if (ctx.FPCR().DN()) {
            ForceToDefaultNaN<64>(code, result);
        }

        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }

    ctx.reg_alloc.HostCall(code, inst, args[0]);
    code.mov(code.ABI_PARAM2.cvt32(), ctx.FPCR().Value());
    code.mov(code.ABI_PARAM3.cvt32(), static_cast<u32>(rounding_mode));
    code.lea(code.ABI_PARAM4, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.CallFunction(&FP::FPConvert<u64, u16>);
}

void EmitX64::EmitFPHalfToSingle(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto rounding_mode = static_cast<FP::RoundingMode>(args[1].GetImmediateU8());

    if (code.HasHostFeature(HostFeature::F16C) && !ctx.FPCR().AHP() && !ctx.FPCR().FZ16()) {
        const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
        const Xbyak::Xmm value = ctx.reg_alloc.UseXmm(code, args[0]);

        code.vcvtph2ps(result, value);
        if (ctx.FPCR().DN()) {
            ForceToDefaultNaN<32>(code, result);
        }

        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }

    ctx.reg_alloc.HostCall(code, inst, args[0]);
    code.mov(code.ABI_PARAM2.cvt32(), ctx.FPCR().Value());
    code.mov(code.ABI_PARAM3.cvt32(), static_cast<u32>(rounding_mode));
    code.lea(code.ABI_PARAM4, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.CallFunction(&FP::FPConvert<u32, u16>);
}

void EmitX64::EmitFPSingleToDouble(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto rounding_mode = static_cast<FP::RoundingMode>(args[1].GetImmediateU8());

    // We special-case the non-IEEE-defined ToOdd rounding mode.
    if (rounding_mode == ctx.FPCR().RMode() && rounding_mode != FP::RoundingMode::ToOdd) {
        const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, args[0]);

        code.cvtss2sd(result, result);
        if (ctx.FPCR().DN()) {
            ForceToDefaultNaN<64>(code, result);
        }
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        ctx.reg_alloc.HostCall(code, inst, args[0]);
        code.mov(code.ABI_PARAM2.cvt32(), ctx.FPCR().Value());
        code.mov(code.ABI_PARAM3.cvt32(), static_cast<u32>(rounding_mode));
        code.lea(code.ABI_PARAM4, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
        code.CallFunction(&FP::FPConvert<u64, u32>);
    }
}

void EmitX64::EmitFPSingleToHalf(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto rounding_mode = static_cast<FP::RoundingMode>(args[1].GetImmediateU8());
    const auto round_imm = ConvertRoundingModeToX64Immediate(rounding_mode);

    if (code.HasHostFeature(HostFeature::F16C) && !ctx.FPCR().AHP() && !ctx.FPCR().FZ16()) {
        const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        const std::optional<Xbyak::Reg64> denormal_temp = ctx.FPCR().FZ() ? std::optional{ctx.reg_alloc.ScratchGpr(code)} : std::nullopt;

        if (ctx.HasOptimization(OptimizationFlag::LowLaneAliasing)) {
            // An aliased U32 keeps its vector's other lanes; VCVTPS2PH converts
            // all four, so clear lanes 1-3 to keep their MXCSR flags out of FPSR.
            code.vinsertps(result, result, result, 0b00001110);
        }
        // Venture: with FZ the single input is flushed, which raises IDC (FPConvert
        // unpacks it with FPCR.FZ); DAZ flushes it without setting MXCSR.DE.
        RecordRoundInputDenormal<32>(code, denormal_temp, result);
        if (ctx.FPCR().DN()) {
            ForceToDefaultNaN<32>(code, result);
        }
        code.vcvtps2ph(result, result, u8(*round_imm));

        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }

    ctx.reg_alloc.HostCall(code, inst, args[0]);
    code.mov(code.ABI_PARAM2.cvt32(), ctx.FPCR().Value());
    code.mov(code.ABI_PARAM3.cvt32(), u32(rounding_mode));
    code.lea(code.ABI_PARAM4, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.CallFunction(&FP::FPConvert<u16, u32>);
}

void EmitX64::EmitFPDoubleToHalf(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto rounding_mode = static_cast<FP::RoundingMode>(args[1].GetImmediateU8());

    // NOTE: Do not double-convert here as that is inaccurate.
    //       To be accurate, the first conversion would need to be "round-to-odd", which x64 doesn't support.

    ctx.reg_alloc.HostCall(code, inst, args[0]);
    code.mov(code.ABI_PARAM2.cvt32(), ctx.FPCR().Value());
    code.mov(code.ABI_PARAM3.cvt32(), static_cast<u32>(rounding_mode));
    code.lea(code.ABI_PARAM4, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.CallFunction(&FP::FPConvert<u16, u64>);
}

void EmitX64::EmitFPDoubleToSingle(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto rounding_mode = static_cast<FP::RoundingMode>(args[1].GetImmediateU8());

    // We special-case the non-IEEE-defined ToOdd rounding mode.
    if (rounding_mode == ctx.FPCR().RMode() && rounding_mode != FP::RoundingMode::ToOdd) {
        const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, args[0]);

        code.cvtsd2ss(result, result);
        if (ctx.FPCR().DN()) {
            ForceToDefaultNaN<32>(code, result);
        }
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        ctx.reg_alloc.HostCall(code, inst, args[0]);
        code.mov(code.ABI_PARAM2.cvt32(), ctx.FPCR().Value());
        code.mov(code.ABI_PARAM3.cvt32(), static_cast<u32>(rounding_mode));
        code.lea(code.ABI_PARAM4, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
        code.CallFunction(&FP::FPConvert<u32, u64>);
    }
}

/// @brief Thunk used in assembly
/// The extra args is conformed as follows:
/// 0-7     fbits
/// 8-15    rounding
/// 16-23   isize
/// 24-31   unsigned_ (!= 0)
/// Better than spamming thousands of templates aye?
template<size_t fsize>
static u64 EmitFPToFixedThunk(u64 input, FP::FPSR& fpsr, FP::FPCR fpcr, u32 extra_args) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    auto const unsigned_ = ((extra_args >> 24) & 0xff) != 0;
    auto const isize = ((extra_args >> 16) & 0xff);
    auto const rounding = FP::RoundingMode((extra_args >> 8) & 0xff);
    auto const fbits = ((extra_args >> 0) & 0xff);
    return FP::FPToFixed<FPT>(isize, FPT(input), fbits, unsigned_, fpcr, rounding, fpsr);
}

template<size_t fsize, bool unsigned_, size_t isize>
static void EmitFPToFixed(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const size_t fbits = args[1].GetImmediateU8();
    const auto rounding_mode = FP::RoundingMode(args[2].GetImmediateU8());

    if constexpr (fsize != 16) {
        const auto round_imm = ConvertRoundingModeToX64Immediate(rounding_mode);

        // cvttsd2si truncates during operation so rounding (and thus SSE4.1) not required
        const bool truncating = rounding_mode == FP::RoundingMode::TowardsZero;

        if constexpr (isize == 64 && !unsigned_) {
            if (truncating && fbits == 0) {
                const auto src = ctx.reg_alloc.UseXmm(code, args[0]);
                const auto result = ctx.reg_alloc.ScratchGpr(code).cvt64();
                const auto zero = ctx.reg_alloc.ScratchGpr(code).cvt64();
                // CVTT sets IE/PE (guest IOC/IXC) at the original precision.
                // Only positive overflow clears CF. Turn its indefinite INT_MIN
                // into INT_MAX by subtracting one. NaNs set both PF and CF,
                // so the conditional zero survives the ADC.
                constexpr u64 two63 = fsize == 32 ? u64(127 + 63) << 23 : u64(1023 + 63) << 52;
                code.xor_(zero.cvt32(), zero.cvt32());
                FCODE(ucomis)(src, code.Const(xword, two63));
                if constexpr (fsize == 32)
                    code.cvttss2si(result, src);
                else
                    code.cvttsd2si(result, src);
                code.cmovp(result, zero);
                code.adc(result, -1);
                ctx.reg_alloc.DefineValue(code, inst, result);
                return;
            }
        }

        if (round_imm && (truncating || code.HasHostFeature(HostFeature::SSE41))) {
            const Xbyak::Xmm src = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            const Xbyak::Reg64 result = ctx.reg_alloc.ScratchGpr(code).cvt64();

            if constexpr (fsize == 64) {
                if (fbits != 0) {
                    const u64 scale_factor = static_cast<u64>((fbits + 1023) << 52);
                    code.mulsd(src, code.Const(xword, scale_factor));
                }

                if (!truncating) {
                    code.roundsd(src, src, *round_imm);
                }
            } else {
                if (fbits != 0) {
                    const u32 scale_factor = static_cast<u32>((fbits + 127) << 23);
                    code.mulss(src, code.Const(xword, scale_factor));
                }

                if (!truncating) {
                    code.roundss(src, src, *round_imm);
                }

                code.cvtss2sd(src, src);
            }

            if constexpr (isize == 64) {
                const Xbyak::Xmm scratch = ctx.reg_alloc.ScratchXmm(code);

                if (!unsigned_) {
                    SharedLabel saturate_max = ctx.GenSharedLabel(), end = ctx.GenSharedLabel();

                    ZeroIfNaN<64>(code, src, scratch);

                    code.movsd(scratch, code.Const(xword, f64_max_s64_lim));
                    code.comisd(scratch, src);
                    code.jna(*saturate_max, code.T_NEAR);
                    code.cvttsd2si(result, src);  // 64 bit gpr
                    code.L(*end);

                    ctx.deferred_emits.emplace_back([=, &code] {
                        code.L(*saturate_max);
                        code.mov(result, 0x7FFF'FFFF'FFFF'FFFF);
                        code.jmp(*end, code.T_NEAR);
                    });
                } else {
                    Xbyak::Label below_max;

                    const Xbyak::Reg64 result2 = ctx.reg_alloc.ScratchGpr(code).cvt64();

                    code.pxor(xmm0, xmm0);

                    code.movaps(scratch, src);
                    code.subsd(scratch, code.Const(xword, f64_max_s64_lim));

                    // these both result in zero if src/scratch are NaN
                    code.maxsd(src, xmm0);
                    code.maxsd(scratch, xmm0);

                    code.cvttsd2si(result, src);
                    code.cvttsd2si(result2, scratch);
                    code.or_(result, result2);

                    // when src < 2^63, result2 == 0, and result contains the final result
                    // when src >= 2^63, result contains 0x800.... and result2 contains the non-MSB bits
                    // MSB if result2 is 1 when src >= 2^64

                    code.sar(result2, 63);
                    code.or_(result, result2);
                }
            } else if constexpr (isize == 32) {
                if (!unsigned_) {
                    const Xbyak::Xmm scratch = ctx.reg_alloc.ScratchXmm(code);

                    ZeroIfNaN<64>(code, src, scratch);
                    code.minsd(src, code.Const(xword, f64_max_s32));
                    // maxsd not required as cvttsd2si results in 0x8000'0000 when out of range
                    code.cvttsd2si(result.cvt32(), src);  // 32 bit gpr
                } else {
                    code.pxor(xmm0, xmm0);
                    code.maxsd(src, xmm0);  // results in a zero if src is NaN
                    code.minsd(src, code.Const(xword, f64_max_u32));
                    code.cvttsd2si(result, src);  // 64 bit gpr
                }
            } else {
                const Xbyak::Xmm scratch = ctx.reg_alloc.ScratchXmm(code);

                ZeroIfNaN<64>(code, src, scratch);
                code.maxsd(src, code.Const(xword, unsigned_ ? f64_min_u16 : f64_min_s16));
                code.minsd(src, code.Const(xword, unsigned_ ? f64_max_u16 : f64_max_s16));
                code.cvttsd2si(result, src);  // 64 bit gpr
            }

            ctx.reg_alloc.DefineValue(code, inst, result);

            return;
        }
    }
    // See EmitFPToFixedThunk
    auto const extra_args = (u32(unsigned_) << 24) | (u32(isize) << 16)
        | (u32(rounding_mode) << 8) | (u32(fbits));
    ctx.reg_alloc.HostCall(code, inst, args[0]);
    code.lea(code.ABI_PARAM2, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.mov(code.ABI_PARAM3.cvt32(), ctx.FPCR().Value());
    code.mov(code.ABI_PARAM4.cvt32(), extra_args);
    code.CallFunction(EmitFPToFixedThunk<fsize>);
}

void EmitX64::EmitFPDoubleToFixedS16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<64, false, 16>(code, ctx, inst);
}

void EmitX64::EmitFPDoubleToFixedS32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<64, false, 32>(code, ctx, inst);
}

void EmitX64::EmitFPDoubleToFixedS64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<64, false, 64>(code, ctx, inst);
}

void EmitX64::EmitFPDoubleToFixedU16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<64, true, 16>(code, ctx, inst);
}

void EmitX64::EmitFPDoubleToFixedU32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<64, true, 32>(code, ctx, inst);
}

void EmitX64::EmitFPDoubleToFixedU64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<64, true, 64>(code, ctx, inst);
}

void EmitX64::EmitFPHalfToFixedS16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<16, false, 16>(code, ctx, inst);
}

void EmitX64::EmitFPHalfToFixedS32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<16, false, 32>(code, ctx, inst);
}

void EmitX64::EmitFPHalfToFixedS64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<16, false, 64>(code, ctx, inst);
}

void EmitX64::EmitFPHalfToFixedU16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<16, true, 16>(code, ctx, inst);
}

void EmitX64::EmitFPHalfToFixedU32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<16, true, 32>(code, ctx, inst);
}

void EmitX64::EmitFPHalfToFixedU64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<16, true, 64>(code, ctx, inst);
}

void EmitX64::EmitFPSingleToFixedS16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<32, false, 16>(code, ctx, inst);
}

void EmitX64::EmitFPSingleToFixedS32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<32, false, 32>(code, ctx, inst);
}

void EmitX64::EmitFPSingleToFixedS64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<32, false, 64>(code, ctx, inst);
}

void EmitX64::EmitFPSingleToFixedU16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<32, true, 16>(code, ctx, inst);
}

void EmitX64::EmitFPSingleToFixedU32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<32, true, 32>(code, ctx, inst);
}

void EmitX64::EmitFPSingleToFixedU64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPToFixed<32, true, 64>(code, ctx, inst);
}

/// Venture: CVTSI2SS/SD write lane 0 and keep the rest of their destination: a
/// dependency on its last writer, and stale lanes above the result. Zeroing the
/// register first (a renamer idiom) removes both.
static Xbyak::Xmm ScratchConversionXmm(BlockOfCode& code, EmitContext& ctx) {
    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    code.xorps(result, result);
    return result;
}

void EmitX64::EmitFPFixedS16ToSingle(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg16 from = ctx.reg_alloc.UseGpr(code, args[0]).cvt16();
    const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();
    const Xbyak::Xmm result = ScratchConversionXmm(code, ctx);
    const size_t fbits = args[1].GetImmediateU8();
    [[maybe_unused]] const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());  // Not required

    code.movsx(tmp, from);
    code.cvtsi2ss(result, tmp);

    if (fbits != 0) {
        const u32 scale_factor = static_cast<u32>((127 - fbits) << 23);
        code.mulss(result, code.Const(xword, scale_factor));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPFixedU16ToSingle(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg16 from = ctx.reg_alloc.UseGpr(code, args[0]).cvt16();
    const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();
    const Xbyak::Xmm result = ScratchConversionXmm(code, ctx);
    const size_t fbits = args[1].GetImmediateU8();
    [[maybe_unused]] const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());  // Not required

    code.movzx(tmp, from);
    code.cvtsi2ss(result, tmp);

    if (fbits != 0) {
        const u32 scale_factor = static_cast<u32>((127 - fbits) << 23);
        code.mulss(result, code.Const(xword, scale_factor));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPFixedS32ToSingle(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg32 from = ctx.reg_alloc.UseGpr(code, args[0]).cvt32();
    const Xbyak::Xmm result = ScratchConversionXmm(code, ctx);
    const size_t fbits = args[1].GetImmediateU8();
    const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());

    if (rounding_mode == ctx.FPCR().RMode() || ctx.HasOptimization(OptimizationFlag::Unsafe_IgnoreStandardFPCRValue)) {
        code.cvtsi2ss(result, from);
    } else {
        ASSERT(rounding_mode == FP::RoundingMode::ToNearest_TieEven);
        code.EnterStandardASIMD();
        code.cvtsi2ss(result, from);
        code.LeaveStandardASIMD();
    }

    if (fbits != 0) {
        const u32 scale_factor = static_cast<u32>((127 - fbits) << 23);
        code.mulss(result, code.Const(xword, scale_factor));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPFixedU32ToSingle(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Xmm result = ScratchConversionXmm(code, ctx);
    const size_t fbits = args[1].GetImmediateU8();
    const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());

    const auto op = [&] {
        if (code.HasHostFeature(HostFeature::AVX512F)) {
            const Xbyak::Reg64 from = ctx.reg_alloc.UseGpr(code, args[0]);
            code.vcvtusi2ss(result, result, from.cvt32());
        } else {
            // We are using a 64-bit GPR register to ensure we don't end up treating the input as signed
            const Xbyak::Reg64 from = ctx.reg_alloc.UseScratchGpr(code, args[0]);
            code.mov(from.cvt32(), from.cvt32());  // TODO: Verify if this is necessary
            code.cvtsi2ss(result, from);
        }
    };

    if (rounding_mode == ctx.FPCR().RMode() || ctx.HasOptimization(OptimizationFlag::Unsafe_IgnoreStandardFPCRValue)) {
        op();
    } else {
        ASSERT(rounding_mode == FP::RoundingMode::ToNearest_TieEven);
        code.EnterStandardASIMD();
        op();
        code.LeaveStandardASIMD();
    }

    if (fbits != 0) {
        const u32 scale_factor = static_cast<u32>((127 - fbits) << 23);
        code.mulss(result, code.Const(xword, scale_factor));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPFixedS16ToDouble(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg16 from = ctx.reg_alloc.UseGpr(code, args[0]).cvt16();
    const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();
    const Xbyak::Xmm result = ScratchConversionXmm(code, ctx);
    const size_t fbits = args[1].GetImmediateU8();
    [[maybe_unused]] const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());  // Not required

    code.movsx(tmp, from);
    code.cvtsi2sd(result, tmp);

    if (fbits != 0) {
        const u64 scale_factor = static_cast<u64>((1023 - fbits) << 52);
        code.mulsd(result, code.Const(xword, scale_factor));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPFixedU16ToDouble(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg16 from = ctx.reg_alloc.UseGpr(code, args[0]).cvt16();
    const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();
    const Xbyak::Xmm result = ScratchConversionXmm(code, ctx);
    const size_t fbits = args[1].GetImmediateU8();
    [[maybe_unused]] const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());  // Not required

    code.movzx(tmp, from);
    code.cvtsi2sd(result, tmp);

    if (fbits != 0) {
        const u64 scale_factor = static_cast<u64>((1023 - fbits) << 52);
        code.mulsd(result, code.Const(xword, scale_factor));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPFixedS32ToDouble(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg32 from = ctx.reg_alloc.UseGpr(code, args[0]).cvt32();
    const Xbyak::Xmm result = ScratchConversionXmm(code, ctx);
    const size_t fbits = args[1].GetImmediateU8();
    [[maybe_unused]] const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());  // Not required

    code.cvtsi2sd(result, from);

    if (fbits != 0) {
        const u64 scale_factor = static_cast<u64>((1023 - fbits) << 52);
        code.mulsd(result, code.Const(xword, scale_factor));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPFixedU32ToDouble(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Xmm to = ctx.reg_alloc.ScratchXmm(code);
    const size_t fbits = args[1].GetImmediateU8();
    [[maybe_unused]] const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());  // Not required

    code.xorps(to, to);

    if (code.HasHostFeature(HostFeature::AVX512F)) {
        const Xbyak::Reg64 from = ctx.reg_alloc.UseGpr(code, args[0]);
        code.vcvtusi2sd(to, to, from.cvt32());
    } else {
        // We are using a 64-bit GPR register to ensure we don't end up treating the input as signed
        const Xbyak::Reg64 from = ctx.reg_alloc.UseScratchGpr(code, args[0]);
        code.mov(from.cvt32(), from.cvt32());  // TODO: Verify if this is necessary
        code.cvtsi2sd(to, from);
    }

    if (fbits != 0) {
        const u64 scale_factor = static_cast<u64>((1023 - fbits) << 52);
        code.mulsd(to, code.Const(xword, scale_factor));
    }

    ctx.reg_alloc.DefineValue(code, inst, to);
}

void EmitX64::EmitFPFixedS64ToDouble(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg64 from = ctx.reg_alloc.UseGpr(code, args[0]);
    const Xbyak::Xmm result = ScratchConversionXmm(code, ctx);
    const size_t fbits = args[1].GetImmediateU8();
    const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());
    ASSERT(rounding_mode == ctx.FPCR().RMode());

    code.cvtsi2sd(result, from);

    if (fbits != 0) {
        const u64 scale_factor = static_cast<u64>((1023 - fbits) << 52);
        code.mulsd(result, code.Const(xword, scale_factor));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPFixedS64ToSingle(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg64 from = ctx.reg_alloc.UseGpr(code, args[0]);
    const Xbyak::Xmm result = ScratchConversionXmm(code, ctx);
    const size_t fbits = args[1].GetImmediateU8();
    const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());
    ASSERT(rounding_mode == ctx.FPCR().RMode());

    code.cvtsi2ss(result, from);

    if (fbits != 0) {
        const u32 scale_factor = static_cast<u32>((127 - fbits) << 23);
        code.mulss(result, code.Const(xword, scale_factor));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPFixedU64ToDouble(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg64 from = ctx.reg_alloc.UseGpr(code, args[0]);
    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    const size_t fbits = args[1].GetImmediateU8();
    const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());
    ASSERT(rounding_mode == ctx.FPCR().RMode());

    if (code.HasHostFeature(HostFeature::AVX512F)) {
        code.xorps(result, result);
        code.vcvtusi2sd(result, result, from);
    } else {
        const Xbyak::Xmm tmp = ctx.reg_alloc.ScratchXmm(code);

        code.movq(tmp, from);
        code.punpckldq(tmp, code.Const(xword, 0x4530000043300000, 0));
        code.subpd(tmp, code.Const(xword, 0x4330000000000000, 0x4530000000000000));
        code.pshufd(result, tmp, 0b01001110);
        code.addpd(result, tmp);
        if (ctx.FPCR().RMode() == FP::RoundingMode::TowardsMinusInfinity) {
            code.pand(result, code.Const(xword, f64_non_sign_mask));
        }
    }

    if (fbits != 0) {
        const u64 scale_factor = static_cast<u64>((1023 - fbits) << 52);
        code.mulsd(result, code.Const(xword, scale_factor));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPFixedU64ToSingle(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    const size_t fbits = args[1].GetImmediateU8();
    const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());
    ASSERT(rounding_mode == ctx.FPCR().RMode());

    if (code.HasHostFeature(HostFeature::AVX512F)) {
        const Xbyak::Reg64 from = ctx.reg_alloc.UseGpr(code, args[0]);
        code.xorps(result, result);
        code.vcvtusi2ss(result, result, from);
    } else {
        const Xbyak::Reg64 from = ctx.reg_alloc.UseScratchGpr(code, args[0]);
        // Venture: allocated before the branch so that any spill happens on both paths.
        const Xbyak::Reg64 tmp = ctx.reg_alloc.ScratchGpr(code);
        code.pxor(result, result);

        Xbyak::Label negative;
        Xbyak::Label end;

        code.test(from, from);
        code.js(negative);

        code.cvtsi2ss(result, from);
        code.jmp(end);

        code.L(negative);
        code.mov(tmp, from);
        code.shr(tmp, 1);
        code.and_(from.cvt32(), 1);
        code.or_(from, tmp);
        code.cvtsi2ss(result, from);
        code.addss(result, result);

        code.L(end);
    }

    if (fbits != 0) {
        const u32 scale_factor = static_cast<u32>((127 - fbits) << 23);
        code.mulss(result, code.Const(xword, scale_factor));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}
}  // namespace Dynarmic::Backend::X64

#undef FCODE
#undef ICODE
