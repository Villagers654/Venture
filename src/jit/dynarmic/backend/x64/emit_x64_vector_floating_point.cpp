// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <array>
#include <bit>
#include <iterator>
#include <limits>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>

#include "common/assert.h"
#include "dynarmic/mcl/function_info.hpp"
#include "dynarmic/mcl/integer_of_size.hpp"
#include "dynarmic/backend/x64/xbyak.h"

#include "dynarmic/backend/x64/abi.h"
#include "dynarmic/backend/x64/block_of_code.h"
#include "dynarmic/backend/x64/constants.h"
#include "dynarmic/backend/x64/emit_x64.h"
#include "dynarmic/common/fp/fpcr.h"
#include "dynarmic/common/fp/info.h"
#include "dynarmic/common/fp/op.h"
#include "dynarmic/common/fp/process_exception.h"
#include "dynarmic/common/fp/rounding_mode.h"
#include "dynarmic/common/fp/util.h"
#include "dynarmic/interface/optimization_flags.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/microinstruction.h"

#define FCODE(NAME) [&](auto... args) { if (fsize == 32) code.NAME##s(args...); else code.NAME##d(args...); }
#define ICODE(NAME) [&](auto... args) { if (fsize == 32) code.NAME##d(args...); else code.NAME##q(args...); }

namespace Dynarmic::Backend::X64 {

using namespace Xbyak::util;

namespace {

template<typename Lambda>
void MaybeStandardFPSCRValue(BlockOfCode& code, EmitContext& ctx, bool fpcr_controlled, Lambda lambda) {
    const bool switch_mxcsr = ctx.FPCR(fpcr_controlled) != ctx.FPCR();

    if (switch_mxcsr && !ctx.HasOptimization(OptimizationFlag::Unsafe_IgnoreStandardFPCRValue)) {
        code.EnterStandardASIMD();
        lambda();
        code.LeaveStandardASIMD();
    } else {
        lambda();
    }
}

template<size_t fsize, template<typename> class Indexer, size_t narg>
struct NaNHandler {
public:
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    using function_type = void (*)(std::array<VectorArray<FPT>, narg>&, FP::FPCR);

    static function_type GetDefault() {
        return GetDefaultImpl(std::make_index_sequence<narg - 1>{});
    }

private:
    template<size_t... argi>
    static function_type GetDefaultImpl(std::index_sequence<argi...>) {
        const auto result = [](std::array<VectorArray<FPT>, narg>& values, FP::FPCR) {
            VectorArray<FPT>& result = values[0];
            for (size_t elementi = 0; elementi < result.size(); ++elementi) {
                const auto current_values = Indexer<FPT>{}(elementi, values[argi + 1]...);
                if (auto r = FP::ProcessNaNs(std::get<argi>(current_values)...)) {
                    result[elementi] = *r;
                } else if (FP::IsNaN(result[elementi])) {
                    result[elementi] = FP::FPInfo<FPT>::DefaultNaN();
                }
            }
        };

        return static_cast<function_type>(result);
    }
};

template<size_t fsize, size_t nargs, typename NaNHandler>
void HandleNaNs(BlockOfCode& code, EmitContext& ctx, bool fpcr_controlled, std::array<Xbyak::Xmm, nargs + 1> xmms, const Xbyak::Xmm& nan_mask, NaNHandler nan_handler) {
    static_assert(fsize == 32 || fsize == 64, "fsize must be either 32 or 64");

    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.ptest(nan_mask, nan_mask);
    } else {
        const Xbyak::Reg32 bitmask = ctx.reg_alloc.ScratchGpr(code).cvt32();
        code.movmskps(bitmask, nan_mask);
        code.cmp(bitmask, 0);
    }

    SharedLabel end = ctx.GenSharedLabel(), nan = ctx.GenSharedLabel();

    code.jnz(*nan, code.T_NEAR);
    code.L(*end);

    ctx.deferred_emits.emplace_back([=, &code, &ctx] {
        code.L(*nan);

        const Xbyak::Xmm result = xmms[0];

        code.lea(rsp, ptr[rsp - 8]);
        ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));

        const size_t stack_space = xmms.size() * 16;
        code.lea(rsp, ptr[rsp - static_cast<u32>(stack_space + ABI_SHADOW_SPACE)]);
        for (size_t i = 0; i < xmms.size(); ++i) {
            code.movaps(xword[rsp + ABI_SHADOW_SPACE + i * 16], xmms[i]);
        }
        code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE + 0 * 16]);
        code.mov(code.ABI_PARAM2, ctx.FPCR(fpcr_controlled).Value());

        code.CallFunction(nan_handler);

        code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + 0 * 16]);
        code.add(rsp, static_cast<u32>(stack_space + ABI_SHADOW_SPACE));
        ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
        code.add(rsp, 8);
        code.jmp(*end, code.T_NEAR);
    });
}

template<size_t fsize>
Xbyak::Address GetVectorOf(BlockOfCode& code, u64 value) {
    return code.BConst<fsize>(xword, value);
}

template<size_t fsize, u64 value>
Xbyak::Address GetVectorOf(BlockOfCode& code) {
    return code.BConst<fsize>(xword, value);
}

template<size_t fsize>
Xbyak::Address GetNaNVector(BlockOfCode& code) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    return GetVectorOf<fsize, FP::FPInfo<FPT>::DefaultNaN()>(code);
}

template<size_t fsize>
Xbyak::Address GetNegativeZeroVector(BlockOfCode& code) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    return GetVectorOf<fsize, FP::FPInfo<FPT>::Zero(true)>(code);
}

template<size_t fsize>
Xbyak::Address GetNonSignMaskVector(BlockOfCode& code) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    constexpr FPT non_sign_mask = FP::FPInfo<FPT>::exponent_mask | FP::FPInfo<FPT>::mantissa_mask;
    return GetVectorOf<fsize, non_sign_mask>(code);
}

template<size_t fsize>
Xbyak::Address GetSmallestNormalVector(BlockOfCode& code) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    constexpr FPT smallest_normal_number = FP::FPValue<FPT, false, FP::FPInfo<FPT>::exponent_min, 1>();
    return GetVectorOf<fsize, smallest_normal_number>(code);
}

template<size_t fsize, bool sign, int exponent, mcl::unsigned_integer_of_size<fsize> value>
Xbyak::Address GetVectorOf(BlockOfCode& code) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    return GetVectorOf<fsize, FP::FPValue<FPT, sign, exponent, value>()>(code);
}

template<size_t fsize>
void ForceToDefaultNaN(BlockOfCode& code, FP::FPCR fpcr, Xbyak::Xmm result) {
    if (fpcr.DN()) {
        if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
            const Xbyak::Opmask nan_mask = k1;
            FCODE(vfpclassp)(nan_mask, result, u8(FpClass::QNaN | FpClass::SNaN));
            FCODE(vblendmp)(result | nan_mask, result, GetNaNVector<fsize>(code));
        } else if (code.HasHostFeature(HostFeature::AVX)) {
            const Xbyak::Xmm nan_mask = xmm0;
            FCODE(vcmpunordp)(nan_mask, result, result);
            FCODE(blendvp)(result, GetNaNVector<fsize>(code));
        } else {
            const Xbyak::Xmm nan_mask = xmm0;
            code.movaps(nan_mask, result);
            FCODE(cmpordp)(nan_mask, nan_mask);
            code.andps(result, nan_mask);
            code.andnps(nan_mask, GetNaNVector<fsize>(code));
            code.orps(result, nan_mask);
        }
    }
}

template<size_t fsize>
void DenormalsAreZero(BlockOfCode& code, FP::FPCR fpcr, std::initializer_list<Xbyak::Xmm> to_daz, Xbyak::Xmm tmp) {
    if (fpcr.FZ()) {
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

            FCODE(vmovap)(tmp, code.BConst<fsize>(xword, denormal_to_zero));

            for (const Xbyak::Xmm& xmm : to_daz) {
                FCODE(vfixupimmp)(xmm, xmm, tmp, u8(0));
            }
            return;
        }

        if (fpcr.RMode() != FP::RoundingMode::TowardsMinusInfinity) {
            code.movaps(tmp, GetNegativeZeroVector<fsize>(code));
        } else {
            code.xorps(tmp, tmp);
        }
        for (const Xbyak::Xmm& xmm : to_daz) {
            FCODE(addp)(xmm, tmp);
        }
    }
}

template<typename T>
struct DefaultIndexer {
    std::tuple<T> operator()(size_t i, const VectorArray<T>& a) {
        return std::make_tuple(a[i]);
    }

    std::tuple<T, T> operator()(size_t i, const VectorArray<T>& a, const VectorArray<T>& b) {
        return std::make_tuple(a[i], b[i]);
    }

    std::tuple<T, T, T> operator()(size_t i, const VectorArray<T>& a, const VectorArray<T>& b, const VectorArray<T>& c) {
        return std::make_tuple(a[i], b[i], c[i]);
    }
};

template<typename T>
struct PairedIndexer {
    std::tuple<T, T> operator()(size_t i, const VectorArray<T>& a, const VectorArray<T>& b) {
        constexpr size_t halfway = std::tuple_size_v<VectorArray<T>> / 2;
        const size_t which_array = i / halfway;
        i %= halfway;
        switch (which_array) {
        case 0:
            return std::make_tuple(a[2 * i], a[2 * i + 1]);
        case 1:
            return std::make_tuple(b[2 * i], b[2 * i + 1]);
        }
        UNREACHABLE();
    }
};

template<typename T>
struct PairedLowerIndexer {
    std::tuple<T, T> operator()(size_t i, const VectorArray<T>& a, const VectorArray<T>& b) {
        constexpr size_t array_size = std::tuple_size_v<VectorArray<T>>;
        if constexpr (array_size == 4) {
            switch (i) {
            case 0:
                return std::make_tuple(a[0], a[1]);
            case 1:
                return std::make_tuple(b[0], b[1]);
            default:
                return std::make_tuple(0, 0);
            }
        } else if constexpr (array_size == 2) {
            if (i == 0) {
                return std::make_tuple(a[0], b[0]);
            }
            return std::make_tuple(0, 0);
        } else {
            UNREACHABLE();
        }
    }
};

template<size_t fsize, template<typename> class Indexer, size_t fpcr_controlled_arg_index = 1, typename Function>
void EmitTwoOpVectorOperation(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Function fn, typename NaNHandler<fsize, Indexer, 2>::function_type nan_handler = NaNHandler<fsize, Indexer, 2>::GetDefault()) {
    static_assert(fsize == 32 || fsize == 64, "fsize must be either 32 or 64");

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const bool fpcr_controlled = args[fpcr_controlled_arg_index].GetImmediateU1();

    if (ctx.FPCR(fpcr_controlled).DN() || ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN)) {
        Xbyak::Xmm result;

        if constexpr (std::is_member_function_pointer_v<Function>) {
            result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
                (code.*fn)(result);
            });
        } else {
            const Xbyak::Xmm xmm_a = ctx.reg_alloc.UseXmm(code, args[0]);
            result = ctx.reg_alloc.ScratchXmm(code);
            MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
                fn(result, xmm_a);
            });
        }

        if (!ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN)) {
            ForceToDefaultNaN<fsize>(code, ctx.FPCR(fpcr_controlled), result);
        }

        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    const Xbyak::Xmm xmm_a = ctx.reg_alloc.UseXmm(code, args[0]);
    const Xbyak::Xmm nan_mask = ctx.reg_alloc.ScratchXmm(code);

    if constexpr (std::is_member_function_pointer_v<Function>) {
        code.movaps(result, xmm_a);
        (code.*fn)(result);
    } else {
        fn(result, xmm_a);
    }

    if (code.HasHostFeature(HostFeature::AVX)) {
        FCODE(vcmpunordp)(nan_mask, result, result);
    } else {
        code.movaps(nan_mask, result);
        FCODE(cmpunordp)(nan_mask, nan_mask);
    }

    HandleNaNs<fsize, 1>(code, ctx, fpcr_controlled, {result, xmm_a}, nan_mask, nan_handler);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

// DAZ makes both zeros and nonzero subnormals compare equal to zero.
// Inspect their original magnitude bits before a NaN in the other operand
// can mask them out. Only the nonzero magnitudes contribute to FPSR.IDC.
template<size_t fsize, typename OnDenormal>
static void HandleMinMaxInputDenormals(BlockOfCode& code, EmitContext& ctx, Xbyak::Xmm a, Xbyak::Xmm b,
                                      Xbyak::Xmm tmp, OnDenormal on_denormal) {
    const auto zero = code.Const(xword, u64(0));
    const auto mask = xmm0;
    if (code.HasHostFeature(HostFeature::AVX)) {
        FCODE(vcmpeqp)(mask, a, zero);
        FCODE(vcmpeqp)(tmp, b, zero);
        code.vandps(mask, mask, a);
        code.vandps(tmp, tmp, b);
        code.vorps(mask, mask, tmp);
    } else {
        code.movaps(mask, a);
        code.movaps(tmp, b);
        FCODE(cmpeqp)(mask, zero);
        FCODE(cmpeqp)(tmp, zero);
        code.andps(mask, a);
        code.andps(tmp, b);
        code.orps(mask, tmp);
    }
    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.ptest(mask, GetNonSignMaskVector<fsize>(code));
    } else {
        // SSE2 has no PTEST. Testing all four words also covers a double
        // whose only nonzero mantissa bit is in its low word.
        const auto bits = ctx.reg_alloc.ScratchGpr(code).cvt32();
        code.andps(mask, GetNonSignMaskVector<fsize>(code));
        code.pcmpeqd(mask, zero);
        code.movmskps(bits, mask);
        code.cmp(bits, 15);
    }
    Xbyak::Label normal;
    code.jz(normal, code.T_NEAR);
    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc], u32(0x80));
    on_denormal();
    code.L(normal);
}

enum class CheckInputNaN {
    Yes,
    No,
};

using SseOp = void (Xbyak::CodeGenerator::*)(const Xbyak::Xmm&, const Xbyak::Operand&);
using VexOp = void (Xbyak::CodeGenerator::*)(const Xbyak::Xmm&, const Xbyak::Operand&, const Xbyak::Operand&);

/// The non-destructive AVX form of a packed arithmetic instruction, if any.
template<typename Function>
VexOp VectorVexForm(Function fn) {
    if constexpr (std::is_same_v<Function, SseOp>) {
        using G = Xbyak::CodeGenerator;
        struct Form { SseOp sse; VexOp vex; };
        constexpr Form forms[]{
            {&G::addps, &G::vaddps}, {&G::addpd, &G::vaddpd}, {&G::subps, &G::vsubps}, {&G::subpd, &G::vsubpd},
            {&G::mulps, &G::vmulps}, {&G::mulpd, &G::vmulpd}, {&G::divps, &G::vdivps}, {&G::divpd, &G::vdivpd}};
        for (const Form& form : forms)
            if (fn == form.sse) return form.vex;
    }
    return nullptr;
}

template<size_t fsize, template<typename> class Indexer, typename Function>
void EmitThreeOpVectorOperation(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Function fn, CheckInputNaN check_input_nan = CheckInputNaN::No, typename NaNHandler<fsize, Indexer, 3>::function_type nan_handler = NaNHandler<fsize, Indexer, 3>::GetDefault()) {
    static_assert(fsize == 32 || fsize == 64, "fsize must be either 32 or 64");

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const bool fpcr_controlled = args[2].GetImmediateU1();

    if (ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN) && code.HasHostFeature(HostFeature::AVX) &&
        args[0].IsInXmm(ctx.reg_alloc) && !ctx.reg_alloc.IsLastUse(args[0])) {
        // The first operand stays live: write the result to a new register
        // instead of copying that operand first.
        if (const VexOp vex = VectorVexForm(fn)) {
            const Xbyak::Xmm xmm_a = ctx.reg_alloc.UseXmm(code, args[0]);
            const Xbyak::Xmm xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
            MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
                (code.*vex)(result, xmm_a, xmm_b);
            });
            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }
    }

    if (ctx.FPCR(fpcr_controlled).DN() || ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN)) {
        const Xbyak::Xmm xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        const Xbyak::Xmm xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);

        if constexpr (std::is_member_function_pointer_v<Function>) {
            MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
                (code.*fn)(xmm_a, xmm_b);
            });
        } else {
            MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
                fn(xmm_a, xmm_b);
            });
        }

        if (!ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN)) {
            ForceToDefaultNaN<fsize>(code, ctx.FPCR(fpcr_controlled), xmm_a);
        }

        ctx.reg_alloc.DefineValue(code, inst, xmm_a);
        return;
    }

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    const Xbyak::Xmm xmm_a = ctx.reg_alloc.UseXmm(code, args[0]);
    const Xbyak::Xmm xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
    const Xbyak::Xmm nan_mask = ctx.reg_alloc.ScratchXmm(code);

    code.movaps(result, xmm_a);

    Xbyak::Xmm operand_b = xmm_b;
    if (check_input_nan == CheckInputNaN::Yes) {
        // Accurate min/max rebuilds NaNs from the original operands. Only
        // record IDC here, leaving the flush to the sanitized copies below.
        if (ctx.FPCR(fpcr_controlled).FZ())
            HandleMinMaxInputDenormals<fsize>(code, ctx, xmm_a, xmm_b, nan_mask, [] {});
        if (code.HasHostFeature(HostFeature::AVX)) {
            FCODE(vcmpunordp)(nan_mask, xmm_a, xmm_b);
        } else {
            code.movaps(nan_mask, xmm_b);
            FCODE(cmpunordp)(nan_mask, xmm_a);
        }
        // HandleNaNs rebuilds the NaN lanes from the inputs, so the operation
        // sees zeros there: x86 max/min raise MXCSR.IE for a quiet NaN, which
        // the guest saw as IOC. The quiet compare above raises IE for a
        // signalling NaN, as the guest instruction does.
        operand_b = ctx.reg_alloc.ScratchXmm(code);
        code.movaps(operand_b, nan_mask);
        code.andnps(operand_b, xmm_b);
        code.movaps(result, nan_mask);
        code.andnps(result, xmm_a);
    }

    if constexpr (std::is_member_function_pointer_v<Function>) {
        (code.*fn)(result, operand_b);
    } else {
        fn(result, operand_b);
    }

    if (check_input_nan == CheckInputNaN::Yes) {
        FCODE(cmpunordp)(nan_mask, result);
    } else if (code.HasHostFeature(HostFeature::AVX)) {
        FCODE(vcmpunordp)(nan_mask, result, result);
    } else {
        code.movaps(nan_mask, result);
        FCODE(cmpunordp)(nan_mask, nan_mask);
    }

    HandleNaNs<fsize, 2>(code, ctx, fpcr_controlled, {result, xmm_a, xmm_b}, nan_mask, nan_handler);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

template<typename F>
void EmitTwoOpFallbackWithoutRegAlloc(BlockOfCode& code, EmitContext& ctx, Xbyak::Xmm result, Xbyak::Xmm arg1, F lambda, bool fpcr_controlled) {
    const auto fn = static_cast<mcl::equivalent_function_type<F>*>(lambda);

    const u32 fpcr = ctx.FPCR(fpcr_controlled).Value();

    constexpr u32 stack_space = 2 * 16;
    code.lea(rsp, ptr[rsp - (stack_space + ABI_SHADOW_SPACE)]);
    code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE + 0 * 16]);
    code.lea(code.ABI_PARAM2, ptr[rsp + ABI_SHADOW_SPACE + 1 * 16]);
    code.mov(code.ABI_PARAM3.cvt32(), fpcr);
    code.lea(code.ABI_PARAM4, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);

    code.movaps(xword[code.ABI_PARAM2], arg1);
    code.CallFunction(fn);
    code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + 0 * 16]);

    code.add(rsp, stack_space + ABI_SHADOW_SPACE);
}


// Spill preparation can relocate any live caller-save register. Snapshot the
// operands before releasing them, and choose the result register after the call.
template<size_t count, size_t fpcr_index, typename Lambda>
void EmitFPVectorFallback(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Lambda lambda) {
    const auto fn = static_cast<mcl::equivalent_function_type<Lambda>*>(lambda);
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto fpcr = ctx.FPCR(args[fpcr_index].GetImmediateU1()).Value();
#ifdef _WIN32
    constexpr size_t extra = count > 1 ? 16 : 0;
#else
    constexpr size_t extra = 0;
#endif
    constexpr size_t frame = ABI_SHADOW_SPACE + extra + (count + 1) * 16;
    std::array<Xbyak::Xmm, count> operands;
    for (size_t i = 0; i < count; ++i)
        operands[i] = ctx.reg_alloc.UseXmm(code, args[i]);
    ctx.reg_alloc.AllocStackSpace(code, frame);
    for (size_t i = 0; i < count; ++i)
        code.movaps(xword[rsp + ABI_SHADOW_SPACE + extra + (i + 1) * 16], operands[i]);
    ctx.reg_alloc.EndOfAllocScope();
    ctx.reg_alloc.HostCall(code, nullptr);
    for (size_t i = 0; i <= count; ++i)
        code.lea(code.ABI_PARAMS[i], ptr[rsp + ABI_SHADOW_SPACE + extra + i * 16]);
    if constexpr (count == 1) {
        code.mov(code.ABI_PARAM3.cvt32(), fpcr);
        code.lea(code.ABI_PARAM4, ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    } else {
#ifdef _WIN32
        if constexpr (count == 2) code.mov(code.ABI_PARAM4.cvt32(), fpcr);
        else code.mov(qword[rsp + ABI_SHADOW_SPACE], fpcr);
        code.lea(rax, ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
        code.mov(qword[rsp + ABI_SHADOW_SPACE + (count == 3 ? 8 : 0)], rax);
#else
        if constexpr (count == 2) {
            code.mov(code.ABI_PARAM4.cvt32(), fpcr);
            code.lea(code.ABI_PARAM5, ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
        } else {
            code.mov(code.ABI_PARAM5.cvt32(), fpcr);
            code.lea(code.ABI_PARAM6, ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
        }
#endif
    }
    code.CallFunction(fn);
    ctx.reg_alloc.EndOfAllocScope();
    const auto result = ctx.reg_alloc.ScratchXmm(code);
    code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + extra]);
    ctx.reg_alloc.ReleaseStackSpace(code, frame);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

template<size_t fpcr_controlled_arg_index = 1, typename F>
void EmitTwoOpFallback(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, F lambda) {
    EmitFPVectorFallback<1, fpcr_controlled_arg_index>(code, ctx, inst, lambda);
}

template<typename Lambda>
void EmitThreeOpFallbackWithoutRegAlloc(BlockOfCode& code, EmitContext& ctx, Xbyak::Xmm result, Xbyak::Xmm arg1, Xbyak::Xmm arg2, Lambda lambda, bool fpcr_controlled) {
    const auto fn = static_cast<mcl::equivalent_function_type<Lambda>*>(lambda);

    const u32 fpcr = ctx.FPCR(fpcr_controlled).Value();

#ifdef _WIN32
    constexpr u32 stack_space = 4 * 16;
    code.lea(rsp, ptr[rsp - (stack_space + ABI_SHADOW_SPACE)]);
    code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE + 1 * 16]);
    code.lea(code.ABI_PARAM2, ptr[rsp + ABI_SHADOW_SPACE + 2 * 16]);
    code.lea(code.ABI_PARAM3, ptr[rsp + ABI_SHADOW_SPACE + 3 * 16]);
    code.mov(code.ABI_PARAM4.cvt32(), fpcr);
    code.lea(rax, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.mov(qword[rsp + ABI_SHADOW_SPACE + 0], rax);
#else
    constexpr u32 stack_space = 3 * 16;
    code.lea(rsp, ptr[rsp - (stack_space + ABI_SHADOW_SPACE)]);
    code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE + 0 * 16]);
    code.lea(code.ABI_PARAM2, ptr[rsp + ABI_SHADOW_SPACE + 1 * 16]);
    code.lea(code.ABI_PARAM3, ptr[rsp + ABI_SHADOW_SPACE + 2 * 16]);
    code.mov(code.ABI_PARAM4.cvt32(), fpcr);
    code.lea(code.ABI_PARAM5, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
#endif

    code.movaps(xword[code.ABI_PARAM2], arg1);
    code.movaps(xword[code.ABI_PARAM3], arg2);
    code.CallFunction(fn);

#ifdef _WIN32
    code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + 1 * 16]);
#else
    code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + 0 * 16]);
#endif

    code.add(rsp, stack_space + ABI_SHADOW_SPACE);
}

template<typename Lambda>
void EmitThreeOpFallback(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Lambda lambda) {
    EmitFPVectorFallback<2, 2>(code, ctx, inst, lambda);
}

enum class LoadPreviousResult {
    Yes,
    No,
};

template<LoadPreviousResult load_previous_result = LoadPreviousResult::No, typename Lambda>
void EmitFourOpFallbackWithoutRegAlloc(BlockOfCode& code, EmitContext& ctx, Xbyak::Xmm result, Xbyak::Xmm arg1, Xbyak::Xmm arg2, Xbyak::Xmm arg3, Lambda lambda, bool fpcr_controlled) {
    const auto fn = static_cast<mcl::equivalent_function_type<Lambda>*>(lambda);

#ifdef _WIN32
    constexpr u32 stack_space = 5 * 16;
    code.lea(rsp, ptr[rsp - (stack_space + ABI_SHADOW_SPACE)]);
    code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE + 1 * 16]);
    code.lea(code.ABI_PARAM2, ptr[rsp + ABI_SHADOW_SPACE + 2 * 16]);
    code.lea(code.ABI_PARAM3, ptr[rsp + ABI_SHADOW_SPACE + 3 * 16]);
    code.lea(code.ABI_PARAM4, ptr[rsp + ABI_SHADOW_SPACE + 4 * 16]);
    code.mov(qword[rsp + ABI_SHADOW_SPACE + 0], ctx.FPCR(fpcr_controlled).Value());
    code.lea(rax, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
    code.mov(qword[rsp + ABI_SHADOW_SPACE + 8], rax);
#else
    constexpr u32 stack_space = 4 * 16;
    code.lea(rsp, ptr[rsp - (stack_space + ABI_SHADOW_SPACE)]);
    code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE + 0 * 16]);
    code.lea(code.ABI_PARAM2, ptr[rsp + ABI_SHADOW_SPACE + 1 * 16]);
    code.lea(code.ABI_PARAM3, ptr[rsp + ABI_SHADOW_SPACE + 2 * 16]);
    code.lea(code.ABI_PARAM4, ptr[rsp + ABI_SHADOW_SPACE + 3 * 16]);
    code.mov(code.ABI_PARAM5.cvt32(), ctx.FPCR(fpcr_controlled).Value());
    code.lea(code.ABI_PARAM6, code.ptr[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc]);
#endif

    if constexpr (load_previous_result == LoadPreviousResult::Yes) {
        code.movaps(xword[code.ABI_PARAM1], result);
    }
    code.movaps(xword[code.ABI_PARAM2], arg1);
    code.movaps(xword[code.ABI_PARAM3], arg2);
    code.movaps(xword[code.ABI_PARAM4], arg3);
    code.CallFunction(fn);

#ifdef _WIN32
    code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + 1 * 16]);
#else
    code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + 0 * 16]);
#endif

    code.add(rsp, stack_space + ABI_SHADOW_SPACE);
}

template<typename Lambda>
void EmitFourOpFallback(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Lambda lambda) {
    EmitFPVectorFallback<3, 3>(code, ctx, inst, lambda);
}

}  // anonymous namespace

template<size_t fsize>
void FPVectorAbs(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Xmm a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    code.andps(a, GetNonSignMaskVector<fsize>(code));
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitFPVectorAbs16(EmitContext& ctx, IR::Inst* inst) {
    FPVectorAbs<16>(code, ctx, inst);
}

void EmitX64::EmitFPVectorAbs32(EmitContext& ctx, IR::Inst* inst) {
    FPVectorAbs<32>(code, ctx, inst);
}

void EmitX64::EmitFPVectorAbs64(EmitContext& ctx, IR::Inst* inst) {
    FPVectorAbs<64>(code, ctx, inst);
}

void EmitX64::EmitFPVectorAdd32(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpVectorOperation<32, DefaultIndexer>(code, ctx, inst, &Xbyak::CodeGenerator::addps);
}

void EmitX64::EmitFPVectorAdd64(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpVectorOperation<64, DefaultIndexer>(code, ctx, inst, &Xbyak::CodeGenerator::addpd);
}

void EmitX64::EmitFPVectorDiv32(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpVectorOperation<32, DefaultIndexer>(code, ctx, inst, &Xbyak::CodeGenerator::divps);
}

void EmitX64::EmitFPVectorDiv64(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpVectorOperation<64, DefaultIndexer>(code, ctx, inst, &Xbyak::CodeGenerator::divpd);
}

void EmitX64::EmitFPVectorEqual16(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpFallback(code, ctx, inst, [](VectorArray<u16>& result, const VectorArray<u16>& op1, const VectorArray<u16>& op2, FP::FPCR fpcr, FP::FPSR& fpsr) {
        for (size_t i = 0; i < result.size(); i++) {
            result[i] = FP::FPCompareEQ(op1[i], op2[i], fpcr, fpsr) ? 0xFFFF : 0;
        }
    });
}

void EmitX64::EmitFPVectorEqual32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const bool fpcr_controlled = args[2].GetImmediateU1();
    const Xbyak::Xmm a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const Xbyak::Xmm b = ctx.FPCR(fpcr_controlled).FZ() ? ctx.reg_alloc.UseScratchXmm(code, args[1]) : ctx.reg_alloc.UseXmm(code, args[1]);

    MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
        DenormalsAreZero<32>(code, ctx.FPCR(fpcr_controlled), {a, b}, xmm0);
        code.cmpeqps(a, b);
    });

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitFPVectorEqual64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const bool fpcr_controlled = args[2].GetImmediateU1();
    const Xbyak::Xmm a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const Xbyak::Xmm b = ctx.FPCR(fpcr_controlled).FZ() ? ctx.reg_alloc.UseScratchXmm(code, args[1]) : ctx.reg_alloc.UseXmm(code, args[1]);

    MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
        DenormalsAreZero<64>(code, ctx.FPCR(fpcr_controlled), {a, b}, xmm0);
        code.cmpeqpd(a, b);
    });

    ctx.reg_alloc.DefineValue(code, inst, a);
}

static bool UseF16CForVectorConversion(BlockOfCode& code, EmitContext& ctx, bool fpcr_controlled) {
    // A64 conversion ignores FZ16 (FPUnpackCV / FPRoundCV). Keep A32's
    // feature checks and the software path for alternative half formats.
    return code.HasHostFeature(HostFeature::F16C) && !ctx.FPCR().AHP() && (fpcr_controlled || !ctx.FPCR().FZ16());
}

// F16C implies AVX. An unordered comparison both catches signaling NaNs
// before narrowing (setting IOC) and avoids a masked default-NaN load.
static void DefaultNaNForHalfConversion(BlockOfCode& code, EmitContext& ctx, bool fpcr_controlled, Xbyak::Xmm value) {
    if (!fpcr_controlled) {
        // A32 ASIMD uses the existing standard FPSCR path.
        ForceToDefaultNaN<32>(code, ctx.FPCR(false), value);
    } else if (ctx.FPCR().DN()) {
        code.vcmpunordps(xmm0, value, value);
        code.vblendvps(value, value, GetNaNVector<32>(code), xmm0);
    }
}

template<FP::RoundingMode rounding_mode>
static void EmitFPVectorFromHalf32Thunk(VectorArray<u32>& output, const VectorArray<u16>& input, FP::FPCR fpcr, FP::FPSR& fpsr) {
    for (size_t i = 0; i < output.size(); ++i)
        output[i] = FP::FPConvert<u32, u16>(input[i], fpcr, rounding_mode, fpsr);
}

void EmitX64::EmitFPVectorFromHalf32(EmitContext& ctx, IR::Inst* inst) {
    const auto rounding_mode = FP::RoundingMode(inst->GetArg(1).GetU8());
    const bool fpcr_controlled = inst->GetArg(2).GetU1();

    if (UseF16CForVectorConversion(code, ctx, fpcr_controlled)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);

        const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
        const Xbyak::Xmm value = ctx.reg_alloc.UseXmm(code, args[0]);

        code.vcvtph2ps(result, value);
        DefaultNaNForHalfConversion(code, ctx, fpcr_controlled, result);

        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        switch (rounding_mode) {
        case FP::RoundingMode::ToNearest_TieEven:
            EmitTwoOpFallback<2>(code, ctx, inst, EmitFPVectorFromHalf32Thunk<FP::RoundingMode::ToNearest_TieEven>);
            break;
        case FP::RoundingMode::TowardsPlusInfinity:
            EmitTwoOpFallback<2>(code, ctx, inst, EmitFPVectorFromHalf32Thunk<FP::RoundingMode::TowardsPlusInfinity>);
            break;
        case FP::RoundingMode::TowardsMinusInfinity:
            EmitTwoOpFallback<2>(code, ctx, inst, EmitFPVectorFromHalf32Thunk<FP::RoundingMode::TowardsMinusInfinity>);
            break;
        case FP::RoundingMode::TowardsZero:
            EmitTwoOpFallback<2>(code, ctx, inst, EmitFPVectorFromHalf32Thunk<FP::RoundingMode::TowardsZero>);
            break;
        case FP::RoundingMode::ToNearest_TieAwayFromZero:
            EmitTwoOpFallback<2>(code, ctx, inst, EmitFPVectorFromHalf32Thunk<FP::RoundingMode::ToNearest_TieAwayFromZero>);
            break;
        default:
            UNREACHABLE();
        }
    }
}

void EmitX64::EmitFPVectorFromSignedFixed32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Xmm xmm = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const int fbits = args[1].GetImmediateU8();
    const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());
    const bool fpcr_controlled = args[3].GetImmediateU1();
    ASSERT(rounding_mode == ctx.FPCR(fpcr_controlled).RMode());

    MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
        code.cvtdq2ps(xmm, xmm);
        if (fbits != 0) {
            code.mulps(xmm, GetVectorOf<32>(code, static_cast<u32>(127 - fbits) << 23));
        }
    });

    ctx.reg_alloc.DefineValue(code, inst, xmm);
}

void EmitX64::EmitFPVectorFromSignedFixed64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Xmm xmm = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const int fbits = args[1].GetImmediateU8();
    const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());
    const bool fpcr_controlled = args[3].GetImmediateU1();
    ASSERT(rounding_mode == ctx.FPCR(fpcr_controlled).RMode());

    MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
        if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
            code.vcvtqq2pd(xmm, xmm);
        } else if (code.HasHostFeature(HostFeature::SSE41)) {
            const Xbyak::Xmm xmm_tmp = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Reg64 tmp = ctx.reg_alloc.ScratchGpr(code);

            // First quadword
            code.movq(tmp, xmm);
            code.cvtsi2sd(xmm, tmp);

            // Second quadword
            code.pextrq(tmp, xmm, 1);
            code.cvtsi2sd(xmm_tmp, tmp);

            // Combine
            code.unpcklpd(xmm, xmm_tmp);
        } else {
            const Xbyak::Xmm high_xmm = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm xmm_tmp = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Reg64 tmp = ctx.reg_alloc.ScratchGpr(code);

            // First quadword
            code.movhlps(high_xmm, xmm);
            code.movq(tmp, xmm);
            code.cvtsi2sd(xmm, tmp);

            // Second quadword
            code.movq(tmp, high_xmm);
            code.cvtsi2sd(xmm_tmp, tmp);

            // Combine
            code.unpcklpd(xmm, xmm_tmp);
        }

        if (fbits != 0) {
            code.mulpd(xmm, GetVectorOf<64>(code, static_cast<u64>(1023 - fbits) << 52));
        }
    });

    ctx.reg_alloc.DefineValue(code, inst, xmm);
}

void EmitX64::EmitFPVectorFromUnsignedFixed32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Xmm xmm = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const int fbits = args[1].GetImmediateU8();
    const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());
    const bool fpcr_controlled = args[3].GetImmediateU1();
    ASSERT(rounding_mode == ctx.FPCR(fpcr_controlled).RMode());

    MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
        if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
            code.vcvtudq2ps(xmm, xmm);
        } else {
            const Xbyak::Address mem_4B000000 = code.BConst<32>(xword, 0x4B000000);
            const Xbyak::Address mem_53000000 = code.BConst<32>(xword, 0x53000000);
            const Xbyak::Address mem_D3000080 = code.BConst<32>(xword, 0xD3000080);

            const Xbyak::Xmm tmp = ctx.reg_alloc.ScratchXmm(code);

            if (code.HasHostFeature(HostFeature::AVX)) {
                code.vpblendw(tmp, xmm, mem_4B000000, 0b10101010);
                code.vpsrld(xmm, xmm, 16);
                code.vpblendw(xmm, xmm, mem_53000000, 0b10101010);
                code.vaddps(xmm, xmm, mem_D3000080);
                code.vaddps(xmm, tmp, xmm);
            } else {
                const Xbyak::Address mem_0xFFFF = code.BConst<32>(xword, 0x0000FFFF);

                code.movdqa(tmp, mem_0xFFFF);

                code.pand(tmp, xmm);
                code.por(tmp, mem_4B000000);
                code.psrld(xmm, 16);
                code.por(xmm, mem_53000000);
                code.addps(xmm, mem_D3000080);
                code.addps(xmm, tmp);
            }
        }

        if (fbits != 0) {
            code.mulps(xmm, GetVectorOf<32>(code, static_cast<u32>(127 - fbits) << 23));
        }

        if (ctx.FPCR(fpcr_controlled).RMode() == FP::RoundingMode::TowardsMinusInfinity) {
            code.pand(xmm, code.BConst<32>(xword, 0x7FFFFFFF));
        }
    });

    ctx.reg_alloc.DefineValue(code, inst, xmm);
}

void EmitX64::EmitFPVectorFromUnsignedFixed64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Xmm xmm = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const int fbits = args[1].GetImmediateU8();
    const FP::RoundingMode rounding_mode = static_cast<FP::RoundingMode>(args[2].GetImmediateU8());
    const bool fpcr_controlled = args[3].GetImmediateU1();
    ASSERT(rounding_mode == ctx.FPCR(fpcr_controlled).RMode());

    MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
        if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
            code.vcvtuqq2pd(xmm, xmm);
        } else {
            const Xbyak::Address unpack = code.Const(xword, 0x4530000043300000, 0);
            const Xbyak::Address subtrahend = code.Const(xword, 0x4330000000000000, 0x4530000000000000);

            const Xbyak::Xmm unpack_reg = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm subtrahend_reg = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm tmp1 = ctx.reg_alloc.ScratchXmm(code);

            if (code.HasHostFeature(HostFeature::AVX)) {
                code.vmovapd(unpack_reg, unpack);
                code.vmovapd(subtrahend_reg, subtrahend);

                code.vunpcklps(tmp1, xmm, unpack_reg);
                code.vsubpd(tmp1, tmp1, subtrahend_reg);

                code.vpermilps(xmm, xmm, 0b01001110);

                code.vunpcklps(xmm, xmm, unpack_reg);
                code.vsubpd(xmm, xmm, subtrahend_reg);

                code.vhaddpd(xmm, tmp1, xmm);
            } else {
                const Xbyak::Xmm tmp2 = ctx.reg_alloc.ScratchXmm(code);

                code.movapd(unpack_reg, unpack);
                code.movapd(subtrahend_reg, subtrahend);

                code.pshufd(tmp1, xmm, 0b01001110);

                code.punpckldq(xmm, unpack_reg);
                code.subpd(xmm, subtrahend_reg);
                code.pshufd(tmp2, xmm, 0b01001110);
                code.addpd(xmm, tmp2);

                code.punpckldq(tmp1, unpack_reg);
                code.subpd(tmp1, subtrahend_reg);

                code.pshufd(unpack_reg, tmp1, 0b01001110);
                code.addpd(unpack_reg, tmp1);

                code.unpcklpd(xmm, unpack_reg);
            }
        }

        if (fbits != 0) {
            code.mulpd(xmm, GetVectorOf<64>(code, static_cast<u64>(1023 - fbits) << 52));
        }

        if (ctx.FPCR(fpcr_controlled).RMode() == FP::RoundingMode::TowardsMinusInfinity) {
            code.pand(xmm, code.BConst<64>(xword, 0x7FFFFFFFFFFFFFFF));
        }
    });

    ctx.reg_alloc.DefineValue(code, inst, xmm);
}

void EmitX64::EmitFPVectorGreater32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const bool fpcr_controlled = args[2].GetImmediateU1();
    const Xbyak::Xmm a = ctx.FPCR(fpcr_controlled).FZ() ? ctx.reg_alloc.UseScratchXmm(code, args[0]) : ctx.reg_alloc.UseXmm(code, args[0]);
    const Xbyak::Xmm b = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
        DenormalsAreZero<32>(code, ctx.FPCR(fpcr_controlled), {a, b}, xmm0);
        code.cmpltps(b, a);
    });

    ctx.reg_alloc.DefineValue(code, inst, b);
}

void EmitX64::EmitFPVectorGreater64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const bool fpcr_controlled = args[2].GetImmediateU1();
    const Xbyak::Xmm a = ctx.FPCR(fpcr_controlled).FZ() ? ctx.reg_alloc.UseScratchXmm(code, args[0]) : ctx.reg_alloc.UseXmm(code, args[0]);
    const Xbyak::Xmm b = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
        DenormalsAreZero<64>(code, ctx.FPCR(fpcr_controlled), {a, b}, xmm0);
        code.cmpltpd(b, a);
    });

    ctx.reg_alloc.DefineValue(code, inst, b);
}

void EmitX64::EmitFPVectorGreaterEqual32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const bool fpcr_controlled = args[2].GetImmediateU1();
    const Xbyak::Xmm a = ctx.FPCR(fpcr_controlled).FZ() ? ctx.reg_alloc.UseScratchXmm(code, args[0]) : ctx.reg_alloc.UseXmm(code, args[0]);
    const Xbyak::Xmm b = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
        DenormalsAreZero<32>(code, ctx.FPCR(fpcr_controlled), {a, b}, xmm0);
        code.cmpleps(b, a);
    });

    ctx.reg_alloc.DefineValue(code, inst, b);
}

void EmitX64::EmitFPVectorGreaterEqual64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const bool fpcr_controlled = args[2].GetImmediateU1();
    const Xbyak::Xmm a = ctx.FPCR(fpcr_controlled).FZ() ? ctx.reg_alloc.UseScratchXmm(code, args[0]) : ctx.reg_alloc.UseXmm(code, args[0]);
    const Xbyak::Xmm b = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
        DenormalsAreZero<64>(code, ctx.FPCR(fpcr_controlled), {a, b}, xmm0);
        code.cmplepd(b, a);
    });

    ctx.reg_alloc.DefineValue(code, inst, b);
}

template<size_t fsize, bool is_max>
static void EmitFPVectorMinMax(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    const bool fpcr_controlled = inst->GetArg(2).GetU1();

    // Raw x86 min/max can return a number for a NaN first operand,
    // propagate a signalling second operand, or set IOC for a quiet NaN.
    // In relaxed mode the payload can vary, but the NaN must be quiet.
    const bool dn = ctx.FPCR(fpcr_controlled).DN();
    if (dn || ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        const bool fz = ctx.FPCR(fpcr_controlled).FZ();
        const bool write_b = fz || (!dn && !code.HasHostFeature(HostFeature::AVX));
        const Xbyak::Xmm xmm_b = write_b ? ctx.reg_alloc.UseScratchXmm(code, args[1]) : ctx.reg_alloc.UseXmm(code, args[1]);

        const Xbyak::Xmm mask = xmm0;
        const bool use_range = code.HasHostFeature(HostFeature::AVX512_OrthoFloat);
        // The range path needs no temporary unless it checks for denormals.
        const auto tmp = use_range && !fz ? mask : ctx.reg_alloc.ScratchXmm(code);
        MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
            if (fz) {
                HandleMinMaxInputDenormals<fsize>(code, ctx, result, xmm_b, tmp, [&] {
                    DenormalsAreZero<fsize>(code, ctx.FPCR(fpcr_controlled), {result, xmm_b}, mask);
                });
            }

            if (use_range) {
                constexpr FpRangeSelect range_select = is_max ? FpRangeSelect::Max : FpRangeSelect::Min;
                FCODE(vcmpp)(k1, result, xmm_b, Cmp::Unordered_Q);
                FCODE(vrangep)(result, result, xmm_b, FpRangeLUT(range_select, FpRangeSign::Preserve));
                if (dn)
                    FCODE(vblendmp)(result | k1, result, GetNaNVector<fsize>(code));
                else if constexpr (fsize == 32)
                    code.vpternlogd(result | k1, result, result, 0xff);
                else
                    code.vpternlogq(result | k1, result, result, 0xff);
            } else if (!dn && code.HasHostFeature(HostFeature::AVX)) {
                // The two quiet masks are (a > b || unordered) and
                // (a < b || unordered). Both are clear for a tie and both
                // are set for NaNs, producing an all-ones quiet NaN.
                const auto gt = mask;
                const auto lt = tmp;
                FCODE(vcmpp)(gt, result, xmm_b, Cmp::NotLessEqual_UQ);
                FCODE(vcmpp)(lt, xmm_b, result, Cmp::NotLessEqual_UQ);
                if constexpr (is_max) {
                    // (gt | b) & (lt | a) chooses +0 for a mixed-zero tie.
                    code.vorps(gt, gt, xmm_b);
                    code.vorps(result, result, lt);
                    code.vandps(result, result, gt);
                } else {
                    // (gt ? lt : a) | (~lt & b) chooses -0 for the same tie.
                    FCODE(vblendvp)(result, result, lt, gt);
                    code.vandnps(lt, lt, xmm_b);
                    code.vorps(result, result, lt);
                }
            } else if (code.HasHostFeature(HostFeature::AVX)) {
                const auto eq = tmp;
                const auto nan_mask = ctx.reg_alloc.ScratchXmm(code);
                const auto clean_b = ctx.reg_alloc.ScratchXmm(code);
                FCODE(vcmpeqp)(mask, result, xmm_b);
                FCODE(vcmpunordp)(nan_mask, result, xmm_b);
                code.vandnps(result, nan_mask, result);
                code.vandnps(clean_b, nan_mask, xmm_b);
                if constexpr (is_max) {
                    FCODE(vandp)(eq, result, clean_b);
                    FCODE(vmaxp)(result, result, clean_b);
                } else {
                    FCODE(vorp)(eq, result, clean_b);
                    FCODE(vminp)(result, result, clean_b);
                }
                FCODE(blendvp)(result, eq);
                FCODE(vblendvp)(result, result, GetNaNVector<fsize>(code), nan_mask);
            } else if (!dn) {
                // MIN/MAX select the second operand for signed-zero ties.
                // Combining both operand orders handles the sign without
                // a second comparison. Keep NaNs out of both operations.
                const auto clean_a = tmp;
                code.movaps(mask, result);
                FCODE(cmpordp)(mask, xmm_b);
                code.andps(result, mask);
                code.andps(xmm_b, mask);
                code.movaps(clean_a, result);
                if constexpr (is_max) {
                    FCODE(maxp)(result, xmm_b);
                    FCODE(maxp)(xmm_b, clean_a);
                    code.andps(result, xmm_b);
                } else {
                    FCODE(minp)(result, xmm_b);
                    FCODE(minp)(xmm_b, clean_a);
                    code.orps(result, xmm_b);
                }
                // Invert the full-lane ordered mask, including both words of a double.
                code.pcmpeqd(mask, code.Const(xword, u64(0)));
                code.orps(result, mask);
            } else {
                const auto eq = tmp;
                const auto nan_mask = ctx.reg_alloc.ScratchXmm(code);
                const auto clean_b = ctx.reg_alloc.ScratchXmm(code);
                code.movaps(mask, result);
                code.movaps(eq, result);
                code.movaps(nan_mask, result);
                FCODE(cmpneqp)(mask, xmm_b);
                FCODE(cmpordp)(nan_mask, xmm_b);
                code.andps(result, nan_mask);
                code.movaps(clean_b, xmm_b);
                code.andps(clean_b, nan_mask);

                if constexpr (is_max) {
                    code.andps(eq, xmm_b);
                    FCODE(maxp)(result, clean_b);
                } else {
                    code.orps(eq, xmm_b);
                    FCODE(minp)(result, clean_b);
                }

                code.andps(result, mask);
                code.andnps(mask, eq);
                code.orps(result, mask);

                code.andps(result, nan_mask);
                code.andnps(nan_mask, GetNaNVector<fsize>(code));
                code.orps(result, nan_mask);
            }
        });

        ctx.reg_alloc.DefineValue(code, inst, result);

        return;
    }

    EmitThreeOpVectorOperation<fsize, DefaultIndexer>(
        code, ctx, inst, [&](const Xbyak::Xmm& result, Xbyak::Xmm xmm_b) {
            const Xbyak::Xmm mask = xmm0;
            const Xbyak::Xmm eq = ctx.reg_alloc.ScratchXmm(code);

            if (ctx.FPCR(fpcr_controlled).FZ()) {
                const Xbyak::Xmm prev_xmm_b = xmm_b;
                xmm_b = ctx.reg_alloc.ScratchXmm(code);
                code.movaps(xmm_b, prev_xmm_b);
                DenormalsAreZero<fsize>(code, ctx.FPCR(fpcr_controlled), {result, xmm_b}, mask);
            }

            // What we are doing here is handling the case when the inputs are differently signed zeros.
            // x86-64 treats differently signed zeros as equal while ARM does not.
            // Thus if we AND together things that x86-64 thinks are equal we'll get the positive zero.

            // vrangep{s,d} here ends up not being significantly shorter than the AVX implementation

            if (code.HasHostFeature(HostFeature::AVX)) {
                FCODE(vcmpeqp)(mask, result, xmm_b);
                if constexpr (is_max) {
                    FCODE(vandp)(eq, result, xmm_b);
                    FCODE(vmaxp)(result, result, xmm_b);
                } else {
                    FCODE(vorp)(eq, result, xmm_b);
                    FCODE(vminp)(result, result, xmm_b);
                }
                FCODE(blendvp)(result, eq);
            } else {
                code.movaps(mask, result);
                code.movaps(eq, result);
                FCODE(cmpneqp)(mask, xmm_b);

                if constexpr (is_max) {
                    code.andps(eq, xmm_b);
                    FCODE(maxp)(result, xmm_b);
                } else {
                    code.orps(eq, xmm_b);
                    FCODE(minp)(result, xmm_b);
                }

                code.andps(result, mask);
                code.andnps(mask, eq);
                code.orps(result, mask);
            }
        },
        CheckInputNaN::Yes);
}

template<size_t fsize, bool is_max>
static void EmitFPVectorMinMaxNumeric(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    const bool fpcr_controlled = inst->GetArg(2).GetU1();

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto fpcr = ctx.FPCR(fpcr_controlled);
    if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
        // VRANGE selects numbers over quiet NaNs, quiets signalling NaNs in
        // operand order and breaks signed-zero ties in the requested direction.
        const Xbyak::Xmm xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        const Xbyak::Xmm rhs = ctx.reg_alloc.UseXmm(code, args[1]);
        MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
            if (fpcr.FZ()) {
                const auto temp = ctx.reg_alloc.ScratchXmm(code);
                HandleMinMaxInputDenormals<fsize>(code, ctx, xmm_a, rhs, temp, [] {});
            }
            constexpr auto select = is_max ? FpRangeSelect::Max : FpRangeSelect::Min;
            FCODE(vrangep)(xmm_a, xmm_a, rhs, FpRangeLUT(select, FpRangeSign::Preserve));
            ForceToDefaultNaN<fsize>(code, fpcr, xmm_a);
        });
        ctx.reg_alloc.DefineValue(code, inst, xmm_a);
        return;
    }

    const Xbyak::Xmm xmm_a = ctx.reg_alloc.UseXmm(code, args[0]);
    const Xbyak::Xmm xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
    const Xbyak::Xmm nan_a = xmm0;
    const Xbyak::Xmm nan_b = ctx.reg_alloc.ScratchXmm(code);
    const Xbyak::Xmm unordered = ctx.reg_alloc.ScratchXmm(code);
    const Xbyak::Xmm selected = ctx.reg_alloc.ScratchXmm(code);
    const Xbyak::Xmm tmp = ctx.reg_alloc.ScratchXmm(code);
    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);

    MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
        if (fpcr.FZ()) {
            HandleMinMaxInputDenormals<fsize>(code, ctx, xmm_a, xmm_b, tmp, [] {});
        }

        // If either input is a NaN, select A exactly when A is signalling
        // or B is quiet. Move the quiet bit to the sign position for BLENDV.
        using FPT = mcl::unsigned_integer_of_size<fsize>;
        constexpr u8 shift = fsize - FP::FPInfo<FPT>::explicit_mantissa_width;
        if (code.HasHostFeature(HostFeature::AVX)) {
            FCODE(vcmpunordp)(nan_a, xmm_a, xmm_a);
            FCODE(vcmpunordp)(nan_b, xmm_b, xmm_b);
            code.vorps(unordered, nan_a, nan_b);
            ICODE(vpsll)(result, xmm_a, shift);
            ICODE(vpsll)(tmp, xmm_b, shift);
            code.vandnps(result, result, nan_a);
            code.vandps(tmp, tmp, nan_b);
            code.vorps(result, result, tmp);
            FCODE(vblendvp)(selected, xmm_b, xmm_a, result);

            // On a tie both comparisons are false. AND for maximum
            // and OR for minimum preserve the appropriate zero sign.
            FCODE(vcmpp)(nan_a, xmm_a, xmm_b, Cmp::GreaterThan_OQ);
            FCODE(vcmpp)(nan_b, xmm_b, xmm_a, Cmp::GreaterThan_OQ);
            if constexpr (is_max) {
                code.vorps(nan_a, nan_a, xmm_b);
                code.vorps(nan_b, nan_b, xmm_a);
                code.vandps(result, nan_a, nan_b);
            } else {
                code.vandnps(nan_a, nan_a, xmm_a);
                code.vandnps(nan_b, nan_b, xmm_b);
                code.vorps(result, nan_a, nan_b);
            }
            FCODE(vblendvp)(result, result, selected, unordered);
        } else {
            code.movaps(nan_a, xmm_a);
            code.movaps(nan_b, xmm_b);
            FCODE(cmpunordp)(nan_a, xmm_a);
            FCODE(cmpunordp)(nan_b, xmm_b);
            code.movaps(unordered, nan_a);
            code.orps(unordered, nan_b);
            code.movaps(result, xmm_a);
            code.movaps(tmp, xmm_b);
            ICODE(psll)(result, shift);
            ICODE(psll)(tmp, shift);
            code.andnps(result, nan_a);
            code.andps(tmp, nan_b);
            code.orps(result, tmp);
            code.psrad(result, 31);
            if constexpr (fsize == 64) {
                code.pshufd(result, result, 0b11'11'01'01);
            }
            code.movaps(selected, xmm_a);
            code.andps(selected, result);
            code.andnps(result, xmm_b);
            code.orps(selected, result);
            code.andps(selected, unordered);

            // Clear unordered lanes first. SSE MIN/MAX raise invalid even
            // for quiet NaNs. Combining both orders resolves signed zeros.
            code.movaps(result, unordered);
            code.andnps(result, xmm_a);
            code.andnps(unordered, xmm_b);
            code.movaps(tmp, result);
            if constexpr (is_max) {
                FCODE(maxp)(result, unordered);
                FCODE(maxp)(unordered, tmp);
                code.andps(result, unordered);
            } else {
                FCODE(minp)(result, unordered);
                FCODE(minp)(unordered, tmp);
                code.orps(result, unordered);
            }
            code.orps(result, selected);
        }

        // Adding the correctly signed zero quiets any selected SNaN, flushes
        // denormals under DAZ and leaves both signs of zero unchanged.
        if (fpcr.FZ() || !fpcr.DN()) {
            if (fpcr.RMode() == FP::RoundingMode::TowardsMinusInfinity) {
                code.xorps(tmp, tmp);
                FCODE(addp)(result, tmp);
            } else {
                FCODE(addp)(result, GetNegativeZeroVector<fsize>(code));
            }
        }
        ForceToDefaultNaN<fsize>(code, fpcr, result);
    });
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPVectorMax32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMinMax<32, true>(code, ctx, inst);
}

void EmitX64::EmitFPVectorMax64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMinMax<64, true>(code, ctx, inst);
}

void EmitX64::EmitFPVectorMaxNumeric32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMinMaxNumeric<32, true>(code, ctx, inst);
}

void EmitX64::EmitFPVectorMaxNumeric64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMinMaxNumeric<64, true>(code, ctx, inst);
}

void EmitX64::EmitFPVectorMin32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMinMax<32, false>(code, ctx, inst);
}

void EmitX64::EmitFPVectorMin64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMinMax<64, false>(code, ctx, inst);
}

void EmitX64::EmitFPVectorMinNumeric32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMinMaxNumeric<32, false>(code, ctx, inst);
}

void EmitX64::EmitFPVectorMinNumeric64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMinMaxNumeric<64, false>(code, ctx, inst);
}

void EmitX64::EmitFPVectorMul32(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpVectorOperation<32, DefaultIndexer>(code, ctx, inst, &Xbyak::CodeGenerator::mulps);
}

void EmitX64::EmitFPVectorMul64(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpVectorOperation<64, DefaultIndexer>(code, ctx, inst, &Xbyak::CodeGenerator::mulpd);
}

template<typename FPT, bool needs_rounding_correction, bool needs_nan_correction, bool subtract>
static void EmitFPVectorMulAddFallback(VectorArray<FPT>& result, const VectorArray<FPT>& addend, const VectorArray<FPT>& op1, const VectorArray<FPT>& op2, FP::FPCR fpcr, FP::FPSR& fpsr) {
    for (size_t i = 0; i < result.size(); i++) {
        // The hardware subtract consumed the original multiplier. Restore
        // the IR operand for exact rounding and NaN payload/sign correction.
        const FPT lhs = subtract ? op1[i] ^ FP::FPInfo<FPT>::sign_mask : op1[i];
        if constexpr (needs_rounding_correction) {
            constexpr FPT non_sign_mask = FP::FPInfo<FPT>::exponent_mask | FP::FPInfo<FPT>::mantissa_mask;
            constexpr FPT smallest_normal_number = FP::FPValue<FPT, false, FP::FPInfo<FPT>::exponent_min, 1>();
            if ((result[i] & non_sign_mask) == smallest_normal_number) {
                result[i] = FP::FPMulAdd<FPT>(addend[i], lhs, op2[i], fpcr, fpsr);
                continue;
            }
        }
        if constexpr (needs_nan_correction) {
            if (FP::IsNaN(result[i])) {
                // FPMulAdd unpacks every operand first; with FZ a denormal input raises IDC.
                constexpr auto denormal = [](FPT value) {
                    return (value & FP::FPInfo<FPT>::exponent_mask) == 0 && (value & FP::FPInfo<FPT>::mantissa_mask) != 0;
                };
                if (fpcr.FZ() && (denormal(addend[i]) || denormal(lhs) || denormal(op2[i]))) {
                    FP::FPProcessException(FP::FPExc::InputDenorm, fpcr, fpsr);
                }
                if (FP::IsQNaN(addend[i]) && ((FP::IsZero(lhs, fpcr) && FP::IsInf(op2[i])) || (FP::IsInf(lhs) && FP::IsZero(op2[i], fpcr)))) {
                    // x64 FMA raises no Invalid when the addend is a QNaN; FPMulAdd does.
                    FP::FPProcessException(FP::FPExc::InvalidOp, fpcr, fpsr);
                    result[i] = FP::FPInfo<FPT>::DefaultNaN();
                } else if (auto r = FP::ProcessNaNs(addend[i], lhs, op2[i])) {
                    result[i] = *r;
                } else {
                    result[i] = FP::FPInfo<FPT>::DefaultNaN();
                }
            }
        }
    }
}

template<typename FPT, bool rounding, bool nan>
static auto MulAddCorrection(bool subtract) {
    return subtract ? EmitFPVectorMulAddFallback<FPT, rounding, nan, true> : EmitFPVectorMulAddFallback<FPT, rounding, nan, false>;
}

// FMLS translates as MulAdd(accumulator, Neg(lhs), rhs). Alias just that
// single-use Neg with its original value and consume the sign in VFNMADD.
template<size_t fsize>
static bool FoldProductNegation(BlockOfCode& code, EmitContext& ctx, IR::Inst* neg) {
    if (fsize == 16 || neg->GetOpcode() != (fsize == 32 ? IR::Opcode::FPVectorNeg32 : IR::Opcode::FPVectorNeg64) ||
        neg->UseCount() != 1 || !code.HasHostFeature(HostFeature::AVX | HostFeature::FMA)) {
        return false;
    }
    const auto next = std::next(IR::Block::iterator{*neg});
    return next != ctx.block.instructions.end() &&
           next->GetOpcode() == (fsize == 32 ? IR::Opcode::FPVectorMulAdd32 : IR::Opcode::FPVectorMulAdd64) &&
           !next->GetArg(1).IsImmediate() && next->GetArg(1).GetInst() == neg;
}

template<size_t fsize>
void EmitFPVectorMulAdd(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    const auto fallback_fn = [](VectorArray<FPT>& result, const VectorArray<FPT>& addend, const VectorArray<FPT>& op1, const VectorArray<FPT>& op2, FP::FPCR fpcr, FP::FPSR& fpsr) {
        for (size_t i = 0; i < result.size(); i++) {
            result[i] = FP::FPMulAdd<FPT>(addend[i], op1[i], op2[i], fpcr, fpsr);
        }
    };

    if constexpr (fsize != 16) {
        const auto lhs = inst->GetArg(1);
        const bool subtract = !lhs.IsImmediate() && FoldProductNegation<fsize>(code, ctx, lhs.GetInst());
        const auto emit_fma = [&](Xbyak::Xmm result, Xbyak::Xmm b, Xbyak::Xmm c) {
            if (subtract) {
                FCODE(vfnmadd231p)(result, b, c);
            } else {
                FCODE(vfmadd231p)(result, b, c);
            }
        };
        const bool fpcr_controlled = inst->GetArg(3).GetU1();
        const bool needs_rounding_correction = ctx.FPCR(fpcr_controlled).FZ();
        const bool needs_nan_correction = !(ctx.FPCR(fpcr_controlled).DN() || ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN));

        if (code.HasHostFeature(HostFeature::FMA) && !needs_rounding_correction && !needs_nan_correction) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);

            const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            const Xbyak::Xmm xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
            const Xbyak::Xmm xmm_c = ctx.reg_alloc.UseXmm(code, args[2]);

            MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
                emit_fma(result, xmm_b, xmm_c);
                ForceToDefaultNaN<fsize>(code, ctx.FPCR(fpcr_controlled), result);
            });

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }

        if (code.HasHostFeature(HostFeature::FMA | HostFeature::AVX)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);

            const Xbyak::Xmm xmm_a = ctx.reg_alloc.UseXmm(code, args[0]);
            const Xbyak::Xmm xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
            const Xbyak::Xmm xmm_c = ctx.reg_alloc.UseXmm(code, args[2]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm tmp = ctx.reg_alloc.ScratchXmm(code);

            SharedLabel end = ctx.GenSharedLabel(), fallback = ctx.GenSharedLabel();

            MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
                code.movaps(result, xmm_a);
                emit_fma(result, xmm_b, xmm_c);

                if (needs_rounding_correction && needs_nan_correction) {
                    code.vandps(tmp, result, GetNonSignMaskVector<fsize>(code));
                    FCODE(vcmpeq_uqp)(tmp, tmp, GetSmallestNormalVector<fsize>(code));
                } else if (needs_rounding_correction) {
                    code.vandps(tmp, result, GetNonSignMaskVector<fsize>(code));
                    ICODE(vpcmpeq)(tmp, tmp, GetSmallestNormalVector<fsize>(code));
                } else if (needs_nan_correction) {
                    FCODE(vcmpunordp)(tmp, result, result);
                }
                code.vptest(tmp, tmp);
                code.jnz(*fallback, code.T_NEAR);
                code.L(*end);
                ForceToDefaultNaN<fsize>(code, ctx.FPCR(fpcr_controlled), result);
            });

            ctx.deferred_emits.emplace_back([=, &code, &ctx] {
                code.L(*fallback);
                code.lea(rsp, ptr[rsp - 8]);
                ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                if (needs_rounding_correction && needs_nan_correction) {
                    EmitFourOpFallbackWithoutRegAlloc<LoadPreviousResult::Yes>(code, ctx, result, xmm_a, xmm_b, xmm_c, MulAddCorrection<FPT, true, true>(subtract), fpcr_controlled);
                } else if (needs_rounding_correction) {
                    EmitFourOpFallbackWithoutRegAlloc<LoadPreviousResult::Yes>(code, ctx, result, xmm_a, xmm_b, xmm_c, MulAddCorrection<FPT, true, false>(subtract), fpcr_controlled);
                } else if (needs_nan_correction) {
                    EmitFourOpFallbackWithoutRegAlloc<LoadPreviousResult::Yes>(code, ctx, result, xmm_a, xmm_b, xmm_c, MulAddCorrection<FPT, false, true>(subtract), fpcr_controlled);
                }
                ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                code.add(rsp, 8);
                code.jmp(*end, code.T_NEAR);
            });

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }

        if (ctx.HasOptimization(OptimizationFlag::Unsafe_UnfuseFMA)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);

            const Xbyak::Xmm operand1 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            const Xbyak::Xmm operand2 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
            const Xbyak::Xmm operand3 = ctx.reg_alloc.UseXmm(code, args[2]);

            FCODE(mulp)(operand2, operand3);
            FCODE(addp)(operand1, operand2);

            ctx.reg_alloc.DefineValue(code, inst, operand1);
            return;
        }
    }

    EmitFourOpFallback(code, ctx, inst, fallback_fn);
}

void EmitX64::EmitFPVectorMulAdd16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMulAdd<16>(code, ctx, inst);
}

void EmitX64::EmitFPVectorMulAdd32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMulAdd<32>(code, ctx, inst);
}

void EmitX64::EmitFPVectorMulAdd64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMulAdd<64>(code, ctx, inst);
}

template<size_t fsize>
static void EmitFPVectorMulX(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const bool fpcr_controlled = args[2].GetImmediateU1();

    if (ctx.FPCR(fpcr_controlled).DN() && code.HasHostFeature(HostFeature::AVX)) {
        const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        const Xbyak::Xmm operand = ctx.reg_alloc.UseXmm(code, args[1]);
        const Xbyak::Xmm tmp = ctx.reg_alloc.ScratchXmm(code);
        const Xbyak::Xmm twos = ctx.reg_alloc.ScratchXmm(code);

        MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
            FCODE(vcmpunordp)(xmm0, result, operand);
            FCODE(vxorp)(twos, result, operand);
            FCODE(mulp)(result, operand);
            FCODE(andp)(twos, GetNegativeZeroVector<fsize>(code));
            FCODE(vcmpunordp)(tmp, result, result);
            FCODE(blendvp)(result, GetNaNVector<fsize>(code));
            FCODE(orp)(twos, GetVectorOf<fsize, false, 0, 2>(code));
            FCODE(andnp)(xmm0, tmp);
            FCODE(blendvp)(result, twos);
        });

        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    const Xbyak::Xmm xmm_a = ctx.reg_alloc.UseXmm(code, args[0]);
    const Xbyak::Xmm xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
    const Xbyak::Xmm nan_mask = ctx.reg_alloc.ScratchXmm(code);

    code.movaps(nan_mask, xmm_b);
    code.movaps(result, xmm_a);
    FCODE(cmpunordp)(nan_mask, xmm_a);
    FCODE(mulp)(result, xmm_b);
    FCODE(cmpunordp)(nan_mask, result);

    const auto nan_handler = Common::FptrCast(
        [](std::array<VectorArray<FPT>, 3>& values, FP::FPCR fpcr) {
            VectorArray<FPT>& result = values[0];
            for (size_t elementi = 0; elementi < result.size(); ++elementi) {
                if (auto r = FP::ProcessNaNs(values[1][elementi], values[2][elementi])) {
                    result[elementi] = fpcr.DN() ? FP::FPInfo<FPT>::DefaultNaN() : *r;
                } else if (FP::IsNaN(result[elementi])) {
                    const FPT sign = (values[1][elementi] ^ values[2][elementi]) & FP::FPInfo<FPT>::sign_mask;
                    result[elementi] = sign | FP::FPValue<FPT, false, 0, 2>();
                }
            }
        });

    HandleNaNs<fsize, 2>(code, ctx, fpcr_controlled, {result, xmm_a, xmm_b}, nan_mask, nan_handler);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitFPVectorMulX32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMulX<32>(code, ctx, inst);
}

void EmitX64::EmitFPVectorMulX64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorMulX<64>(code, ctx, inst);
}

template<size_t fsize>
void FPVectorNeg(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    constexpr FPT sign_mask = FP::FPInfo<FPT>::sign_mask;

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (FoldProductNegation<fsize>(code, ctx, inst)) {
        ctx.reg_alloc.DefineValue(code, inst, args[0]);
        return;
    }

    const Xbyak::Xmm a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const Xbyak::Address mask = code.BConst<fsize>(xword, sign_mask);

    code.xorps(a, mask);

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitFPVectorNeg16(EmitContext& ctx, IR::Inst* inst) {
    FPVectorNeg<16>(code, ctx, inst);
}

void EmitX64::EmitFPVectorNeg32(EmitContext& ctx, IR::Inst* inst) {
    FPVectorNeg<32>(code, ctx, inst);
}

void EmitX64::EmitFPVectorNeg64(EmitContext& ctx, IR::Inst* inst) {
    FPVectorNeg<64>(code, ctx, inst);
}

void EmitX64::EmitFPVectorPairedAdd32(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpVectorOperation<32, PairedIndexer>(code, ctx, inst, &Xbyak::CodeGenerator::haddps);
}

void EmitX64::EmitFPVectorPairedAdd64(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpVectorOperation<64, PairedIndexer>(code, ctx, inst, &Xbyak::CodeGenerator::haddpd);
}

void EmitX64::EmitFPVectorPairedAddLower32(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpVectorOperation<32, PairedLowerIndexer>(code, ctx, inst, [&](Xbyak::Xmm result, Xbyak::Xmm xmm_b) {
        const Xbyak::Xmm zero = ctx.reg_alloc.ScratchXmm(code);
        code.xorps(zero, zero);
        code.punpcklqdq(result, xmm_b);
        code.haddps(result, zero);
    });
}

void EmitX64::EmitFPVectorPairedAddLower64(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpVectorOperation<64, PairedLowerIndexer>(code, ctx, inst, [&](Xbyak::Xmm result, Xbyak::Xmm xmm_b) {
        const Xbyak::Xmm zero = ctx.reg_alloc.ScratchXmm(code);
        code.xorps(zero, zero);
        code.punpcklqdq(result, xmm_b);
        code.haddpd(result, zero);
    });
}

template<size_t fsize>
static void EmitRecipEstimate(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    if constexpr (fsize != 16) {
        if (ctx.HasOptimization(OptimizationFlag::Unsafe_ReducedErrorFP)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);
            const Xbyak::Xmm operand = ctx.reg_alloc.UseXmm(code, args[0]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);

            if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
                FCODE(vrcp14p)(result, operand);
            } else {
                if constexpr (fsize == 32) {
                    code.rcpps(result, operand);
                } else {
                    code.cvtpd2ps(result, operand);
                    code.rcpps(result, result);
                    code.cvtps2pd(result, result);
                }
            }

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }
    }

    const auto fallback_fn = [](VectorArray<FPT>& result, const VectorArray<FPT>& operand, FP::FPCR fpcr, FP::FPSR& fpsr) {
        for (size_t i = 0; i < result.size(); i++) {
            result[i] = FP::FPRecipEstimate<FPT>(operand[i], fpcr, fpsr);
        }
    };

    if constexpr (fsize == 32) {
        if (ctx.HasOptimization(OptimizationFlag::InlineRecipEstimate) && code.HasHostFeature(HostFeature::AVX2)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);
            const bool fpcr_controlled = args[1].GetImmediateU1();
            const bool zero_lanes_inline = !ctx.FPCR(fpcr_controlled).DZE();

            const Xbyak::Xmm operand = ctx.reg_alloc.UseXmm(code, args[0]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm exponent = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm zero = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm tmp = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm mask = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Reg64 table = ctx.reg_alloc.ScratchGpr(code);

            SharedLabel fallback = ctx.GenSharedLabel(), zero_found = ctx.GenSharedLabel(), end = ctx.GenSharedLabel();

            // A lane with biased exponent 1-252 has a normal estimate and raises
            // nothing. An exact zero gives a signed infinity and DZC, as the
            // reference does (upper lanes of 64-bit vectors are zero). Any other
            // lane sends the whole vector to the reference.
            code.vpsrld(exponent, operand, 23);
            code.vpand(exponent, exponent, code.Const(xword, 0x000000FF'000000FF, 0x000000FF'000000FF));
            code.vpaddd(tmp, exponent, code.Const(xword, 0xFFFFFFFF'FFFFFFFF, 0xFFFFFFFF'FFFFFFFF));
            code.vpminud(mask, tmp, code.Const(xword, 0x000000FB'000000FB, 0x000000FB'000000FB));
            code.vpcmpeqd(mask, mask, tmp);
            if (zero_lanes_inline) {
                code.vpand(zero, operand, code.Const(xword, 0x7FFFFFFF'7FFFFFFF, 0x7FFFFFFF'7FFFFFFF));
                code.vpxor(tmp, tmp, tmp);
                code.vpcmpeqd(zero, zero, tmp);
                code.vpor(mask, mask, zero);
            }
            code.vmovmskps(table.cvt32(), mask);
            code.cmp(table.cvt32(), 0xF);
            code.jne(*fallback, code.T_NEAR);

            // Every mask lane is set, so the gather reads all four entries.
            code.vpsrld(tmp, operand, 15);
            code.vpand(tmp, tmp, code.Const(xword, 0x000000FF'000000FF, 0x000000FF'000000FF));
            code.mov(table, reinterpret_cast<u64>(FP::FPRecipEstimateTable32()));
            code.vpxor(result, result, result);
            code.vpgatherdd(result, code.ptr[table + tmp * 4], mask);
            code.vmovdqa(tmp, code.Const(xword, 0x000000FD'000000FD, 0x000000FD'000000FD));
            code.vpsubd(tmp, tmp, exponent);
            code.vpslld(tmp, tmp, 23);
            code.vpor(result, result, tmp);
            code.vpand(tmp, operand, code.Const(xword, 0x80000000'80000000, 0x80000000'80000000));
            code.vpor(result, result, tmp);
            if (zero_lanes_inline) {
                code.vptest(zero, zero);
                code.jnz(*zero_found, code.T_NEAR);
            }
            code.L(*end);

            ctx.deferred_emits.emplace_back([=, &code, &ctx] {
                if (zero_lanes_inline) {
                    code.L(*zero_found);
                    code.vpand(tmp, operand, code.Const(xword, 0x80000000'80000000, 0x80000000'80000000));
                    code.vpor(tmp, tmp, code.Const(xword, 0x7F800000'7F800000, 0x7F800000'7F800000));
                    code.vblendvps(result, result, tmp, zero);
                    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc], 1u << 1);  // DZC
                    code.jmp(*end, code.T_NEAR);
                }
                code.L(*fallback);
                code.lea(rsp, ptr[rsp - 8]);
                ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                EmitTwoOpFallbackWithoutRegAlloc(code, ctx, result, operand, fallback_fn, fpcr_controlled);
                ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                code.add(rsp, 8);
                code.jmp(*end, code.T_NEAR);
            });

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }
    }

    EmitTwoOpFallback(code, ctx, inst, fallback_fn);
}

void EmitX64::EmitFPVectorRecipEstimate16(EmitContext& ctx, IR::Inst* inst) {
    EmitRecipEstimate<16>(code, ctx, inst);
}

void EmitX64::EmitFPVectorRecipEstimate32(EmitContext& ctx, IR::Inst* inst) {
    EmitRecipEstimate<32>(code, ctx, inst);
}

void EmitX64::EmitFPVectorRecipEstimate64(EmitContext& ctx, IR::Inst* inst) {
    EmitRecipEstimate<64>(code, ctx, inst);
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
static void EmitRecipStepFused(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    const auto fallback_fn = [](VectorArray<FPT>& result, const VectorArray<FPT>& op1, const VectorArray<FPT>& op2, FP::FPCR fpcr, FP::FPSR& fpsr) {
        for (size_t i = 0; i < result.size(); i++) {
            result[i] = FP::FPRecipStepFused<FPT>(op1[i], op2[i], fpcr, fpsr);
        }
    };

    if constexpr (fsize != 16) {
        if (code.HasHostFeature(HostFeature::FMA | HostFeature::AVX)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);
            const bool fpcr_controlled = args[2].GetImmediateU1();

            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm operand1 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            const Xbyak::Xmm operand2 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
            const Xbyak::Xmm tmp = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm tmp2 = ctx.reg_alloc.ScratchXmm(code);

            SharedLabel end = ctx.GenSharedLabel(), fallback = ctx.GenSharedLabel();

            MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
                ZeroInfinityTimesZeroPairs<fsize>(code, ctx.FPCR(fpcr_controlled).FZ(), *fallback, operand1, operand2, tmp, tmp2, result);
                code.movaps(result, GetVectorOf<fsize, false, 0, 2>(code));
                FCODE(vfnmadd231p)(result, operand1, operand2);

                FCODE(vcmpunordp)(tmp, result, result);
                code.vptest(tmp, tmp);
                code.jnz(*fallback, code.T_NEAR);
                code.L(*end);
            });

            ctx.deferred_emits.emplace_back([=, &code, &ctx] {
                code.L(*fallback);
                code.lea(rsp, ptr[rsp - 8]);
                ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                EmitThreeOpFallbackWithoutRegAlloc(code, ctx, result, operand1, operand2, fallback_fn, fpcr_controlled);
                ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                code.add(rsp, 8);
                code.jmp(*end, code.T_NEAR);
            });

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }

        if (ctx.HasOptimization(OptimizationFlag::Unsafe_UnfuseFMA)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);

            const Xbyak::Xmm operand1 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            const Xbyak::Xmm operand2 = ctx.reg_alloc.UseXmm(code, args[1]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);

            code.movaps(result, GetVectorOf<fsize, false, 0, 2>(code));
            FCODE(mulp)(operand1, operand2);
            FCODE(subp)(result, operand1);

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }
    }

    EmitThreeOpFallback(code, ctx, inst, fallback_fn);
}

void EmitX64::EmitFPVectorRecipStepFused16(EmitContext& ctx, IR::Inst* inst) {
    EmitRecipStepFused<16>(code, ctx, inst);
}

void EmitX64::EmitFPVectorRecipStepFused32(EmitContext& ctx, IR::Inst* inst) {
    EmitRecipStepFused<32>(code, ctx, inst);
}

void EmitX64::EmitFPVectorRecipStepFused64(EmitContext& ctx, IR::Inst* inst) {
    EmitRecipStepFused<64>(code, ctx, inst);
}

template<typename FPT, FP::RoundingMode rounding_mode, bool exact>
static void EmitFPVectorRoundIntThunk(VectorArray<FPT>& output, const VectorArray<FPT>& input, FP::FPCR fpcr, FP::FPSR& fpsr) {
    for (size_t i = 0; i < output.size(); ++i)
        output[i] = FPT(FP::FPRoundInt<FPT>(input[i], fpcr, rounding_mode, exact, fpsr));
}

template<size_t fsize>
void EmitFPVectorRoundInt(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    const auto rounding = FP::RoundingMode(inst->GetArg(1).GetU8());
    const bool exact = inst->GetArg(2).GetU1();

    if constexpr (fsize != 16) {
        if (code.HasHostFeature(HostFeature::SSE41)) {
            const bool away = rounding == FP::RoundingMode::ToNearest_TieAwayFromZero;
            const auto round_imm = ConvertRoundingModeToX64Immediate(away ? FP::RoundingMode::ToNearest_TieEven : rounding);
            EmitTwoOpVectorOperation<fsize, DefaultIndexer, 3>(code, ctx, inst, [&](const Xbyak::Xmm& result, const Xbyak::Xmm& xmm_a) {
                if (ctx.FPCR(inst->GetArg(3).GetU1()).FZ()) {
                    // A32 standard FPCR and A64 FZ require IDC for a nonzero
                    // subnormal input. Host DAZ supplies zero but omits DE.
                    const auto mask = ctx.reg_alloc.ScratchXmm(code);
                    code.movaps(mask, xmm_a);
                    code.pand(mask, code.BConst<fsize>(xword, FP::FPInfo<mcl::unsigned_integer_of_size<fsize>>::exponent_mask));
                    ICODE(pcmpeq)(mask, code.Const(xword, u64(0)));
                    code.movaps(result, xmm_a);
                    code.pand(result, code.BConst<fsize>(xword, (FP::FPInfo<mcl::unsigned_integer_of_size<fsize>>::exponent_mask | FP::FPInfo<mcl::unsigned_integer_of_size<fsize>>::mantissa_mask)));
                    ICODE(pcmpeq)(result, code.Const(xword, u64(0)));
                    code.pandn(result, mask);
                    code.ptest(result, result);
                    Xbyak::Label normal;
                    code.jz(normal, code.T_NEAR);
                    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc], u32(0x80));
                    code.L(normal);
                }
                // Non-exact ARM rounds preserve IXC, including a pre-existing IXC:
                // ROUND bit 3 suppresses PE. Venture: exact rounds (FRINTX) leave
                // it clear, so PE (FPSR.IXC) is raised exactly when a lane changes.
                const auto immediate = static_cast<u8>(*round_imm | (exact ? 0 : 0b1000));
                if (away) {
                    const auto sign = ctx.reg_alloc.ScratchXmm(code);
                    const auto delta = ctx.reg_alloc.ScratchXmm(code);
                    EmitRoundAway(code, fsize, true, immediate, result, xmm_a, sign, delta);
                    // Preserve default NaNs even under the runtime's relaxed
                    // policy. In particular A32 SIMD uses the standard FPSCR.
                    if (ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN))
                        ForceToDefaultNaN<fsize>(code, ctx.FPCR(inst->GetArg(3).GetU1()), result);
                } else {
                    FCODE(roundp)(result, xmm_a, immediate);
                }
            });
            return;
        }
    }

    // Do not make a LUT out of this, let the compiler do it's thing
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    switch (rounding) {
    case FP::RoundingMode::ToNearest_TieEven:
        exact
            ? EmitTwoOpFallback<3>(code, ctx, inst, EmitFPVectorRoundIntThunk<FPT, FP::RoundingMode::ToNearest_TieEven, true>)
            : EmitTwoOpFallback<3>(code, ctx, inst, EmitFPVectorRoundIntThunk<FPT, FP::RoundingMode::ToNearest_TieEven, false>);
        break;
    case FP::RoundingMode::TowardsPlusInfinity:
        exact
            ? EmitTwoOpFallback<3>(code, ctx, inst, EmitFPVectorRoundIntThunk<FPT, FP::RoundingMode::TowardsPlusInfinity, true>)
            : EmitTwoOpFallback<3>(code, ctx, inst, EmitFPVectorRoundIntThunk<FPT, FP::RoundingMode::TowardsPlusInfinity, false>);
        break;
    case FP::RoundingMode::TowardsMinusInfinity:
        exact
            ? EmitTwoOpFallback<3>(code, ctx, inst, EmitFPVectorRoundIntThunk<FPT, FP::RoundingMode::TowardsMinusInfinity, true>)
            : EmitTwoOpFallback<3>(code, ctx, inst, EmitFPVectorRoundIntThunk<FPT, FP::RoundingMode::TowardsMinusInfinity, false>);
        break;
    case FP::RoundingMode::TowardsZero:
        exact
            ? EmitTwoOpFallback<3>(code, ctx, inst, EmitFPVectorRoundIntThunk<FPT, FP::RoundingMode::TowardsZero, true>)
            : EmitTwoOpFallback<3>(code, ctx, inst, EmitFPVectorRoundIntThunk<FPT, FP::RoundingMode::TowardsZero, false>);
        break;
    case FP::RoundingMode::ToNearest_TieAwayFromZero:
        exact
            ? EmitTwoOpFallback<3>(code, ctx, inst, EmitFPVectorRoundIntThunk<FPT, FP::RoundingMode::ToNearest_TieAwayFromZero, true>)
            : EmitTwoOpFallback<3>(code, ctx, inst, EmitFPVectorRoundIntThunk<FPT, FP::RoundingMode::ToNearest_TieAwayFromZero, false>);
        break;
    default:
        UNREACHABLE();
    }
}

void EmitX64::EmitFPVectorRoundInt16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorRoundInt<16>(code, ctx, inst);
}

void EmitX64::EmitFPVectorRoundInt32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorRoundInt<32>(code, ctx, inst);
}

void EmitX64::EmitFPVectorRoundInt64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorRoundInt<64>(code, ctx, inst);
}

// FRSQRTE of a positive normal uses 256 input buckets. For bucket midpoint
// a/1024 (up to an even power of two), the wanted significand is
// round(8192/sqrt(a)). VRSQRT14 has relative error below 2^-14.
// Adding 1/2 before truncating would fail for some near ties. Instead
// add the following bias, in units of 1/128, indexed by bits 4:1 of the bucket.
constexpr std::array<u8, 16> rsqrt_bias{67, 64, 67, 63, 64, 64, 64, 67,
                                       64, 63, 64, 66, 64, 65, 64, 64};

// Check both ends of the architectural error interval for all inputs
// using only integer arithmetic. No assumptions about a particular
// processor's choice of estimate within that interval.
static_assert([] {
    for (unsigned i = 0; i < 256; ++i) {
        const u64 a = (257 + 2 * (i & 127)) * (i < 128 ? 2 : 1);
        const u64 wanted = FP::RSqrtSignificand(i);
        const u64 low = 128 * wanted - rsqrt_bias[(i >> 1) & 15];
        const u64 high = low + 128;
        // (8192 +/- 0.5) * 128, squared after rearranging.
        if (a * low * low > (16383ULL * 64) * (16383ULL * 64) ||
            a * high * high <= (16385ULL * 64) * (16385ULL * 64))
            return false;
    }
    return true;
}());

template<size_t fsize>
static void EmitNormalRSqrtEstimate(BlockOfCode& code, Xbyak::Xmm result, Xbyak::Xmm operand, Xbyak::Xmm value) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    constexpr auto bytes = std::bit_cast<std::array<u64, 2>>(rsqrt_bias);
    constexpr int width = FP::FPInfo<FPT>::explicit_mantissa_width;
    constexpr int shift = width - 8;
    constexpr u64 midpoint = u64{1} << shift;
    code.vpand(result, operand, GetVectorOf<fsize, FPT(~(2 * midpoint - 1))>(code));
    code.vpor(result, result, GetVectorOf<fsize, midpoint>(code));
    FCODE(vrsqrt14p)(result, result);
    // Place the index directly in the byte receiving the correction.
    constexpr int byte_shift = (shift - 7) & ~7;
    ICODE(vpsrl)(value, operand, width - 6 - byte_shift);
    code.vpand(value, value, GetVectorOf<fsize, FPT(15) << byte_shift>(code));
    code.vmovdqa(xmm0, code.Const(xword, bytes[0], bytes[1]));
    code.vpshufb(value, xmm0, value);
    code.vpand(value, value, GetVectorOf<fsize, FPT(255) << byte_shift>(code));
    if constexpr (shift - 7 != byte_shift)
        ICODE(vpsll)(value, value, shift - 7 - byte_shift);
    ICODE(vpadd)(result, result, value);
    code.vpand(result, result, GetVectorOf<fsize, FPT(~(midpoint - 1))>(code));
}

template<size_t fsize>
static void EmitRSqrtEstimate(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    const auto fallback_fn = [](VectorArray<FPT>& result, const VectorArray<FPT>& operand, FP::FPCR fpcr, FP::FPSR& fpsr) {
        for (size_t i = 0; i < result.size(); i++) {
            result[i] = FP::FPRSqrtEstimate<FPT>(operand[i], fpcr, fpsr);
        }
    };

    if constexpr (fsize != 16) {
        if (ctx.HasOptimization(OptimizationFlag::Unsafe_ReducedErrorFP)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);
            const Xbyak::Xmm operand = ctx.reg_alloc.UseXmm(code, args[0]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);

            if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
                FCODE(vrsqrt14p)(result, operand);
            } else {
                if constexpr (fsize == 32) {
                    code.rsqrtps(result, operand);
                } else {
                    code.cvtpd2ps(result, operand);
                    code.rsqrtps(result, result);
                    code.cvtps2pd(result, result);
                }
            }

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }

        if (ctx.HasOptimization(OptimizationFlag::InlineRecipEstimate)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);
            const bool fpcr_controlled = args[1].GetImmediateU1();

            const Xbyak::Xmm operand = ctx.reg_alloc.UseXmm(code, args[0]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm value = ctx.reg_alloc.ScratchXmm(code);

            SharedLabel bad_values = ctx.GenSharedLabel(), end = ctx.GenSharedLabel();

            const bool can_vptest = code.HasHostFeature(HostFeature::AVX | HostFeature::SSE41);
            std::optional<Xbyak::Reg32> zero_test;
            // Classify without touching MXCSR. Only positive normals
            // may enter the arithmetic or table path.
            if (can_vptest && code.HasHostFeature(HostFeature::AVX512_OrthoFloat | HostFeature::SSSE3)) {
                FCODE(vfpclassp)(k1, operand, 0xff);
                code.kortestw(k1, k1);
                code.jnz(*bad_values, code.T_NEAR);
                EmitNormalRSqrtEstimate<fsize>(code, result, operand, value);
            } else {
                // Allocate before branching so the fallback also executes
                // any spills. PINSRD is optional, baseline x64 has SSE2.
                const auto table = ctx.reg_alloc.ScratchGpr(code);
                const auto lane = ctx.reg_alloc.ScratchGpr(code).cvt32();
                const bool insert = code.HasHostFeature(HostFeature::SSE41);
                const auto extra = fsize == 32 && !insert ? ctx.reg_alloc.ScratchXmm(code) : xmm0;
                if (!can_vptest)
                    zero_test = lane;  // Also available to the deferred all-zero test.
                constexpr int width = FP::FPInfo<FPT>::explicit_mantissa_width;
                constexpr int bias = FP::FPInfo<FPT>::exponent_bias;
                // Translate [smallest normal, infinity) to start at
                // INT_MIN, so one signed comparison excludes both ends.
                constexpr FPT offset = (FPT(1) << (fsize - 1)) - (FPT(1) << width);
                constexpr FPT last = FP::FPInfo<FPT>::Infinity(false) - 1 + offset;
                // Both bounds fall on whole exponents. For doubles
                // classify only the high dword of each lane.
                code.movaps(value, operand);
                ICODE(padd)(value, GetVectorOf<fsize, offset>(code));
                code.movaps(result, value);
                code.pcmpgtd(result, GetVectorOf<fsize, last>(code));
                code.movmskps(lane, result);
                code.test(lane, fsize == 32 ? 0b1111 : 0b1010);
                code.jnz(*bad_values, code.T_NEAR);

                // The same table and exponent identity as scalar FRSQRTE.
                code.mov(table, reinterpret_cast<u64>(FP::FPRSqrtEstimateTable<FPT>()));
                code.movaps(xmm0, operand);
                ICODE(psrl)(xmm0, width - 7);
                code.pand(xmm0, GetVectorOf<fsize, 255>(code));
                code.pextrw(lane, xmm0, 0);
                if constexpr (fsize == 32) {
                    const auto entry = dword[table + lane.cvt64() * 4];
                    code.movd(result, entry);
                    if (insert) {
                        for (unsigned i = 1; i < 4; ++i) {
                            code.pextrw(lane, xmm0, 2 * i);
                            code.pinsrd(result, entry, i);
                        }
                    } else {
                        code.pextrw(lane, xmm0, 2);
                        code.movd(extra, entry);
                        code.punpckldq(result, extra);
                        code.pextrw(lane, xmm0, 4);
                        code.movd(extra, entry);
                        code.pextrw(lane, xmm0, 6);
                        code.movd(xmm0, entry);
                        code.punpckldq(extra, xmm0);
                        code.punpcklqdq(result, extra);
                    }
                } else {
                    const auto entry = qword[table + lane.cvt64() * 8];
                    code.movq(result, entry);
                    code.pextrw(lane, xmm0, 4);
                    code.movhps(result, entry);
                }
                // Classification already subtracted one unit of exponent.
                // Keep only the exponent above its low bit, then halve it.
                code.pand(value, GetVectorOf<fsize, FPT(2 * bias) << width>(code));
                ICODE(psrl)(value, 1);
                ICODE(psub)(result, value);
            }
            code.L(*end);

            const bool zero_inline = !ctx.FPCR(fpcr_controlled).DZE();
            ctx.deferred_emits.emplace_back([=, &code, &ctx] {
                code.L(*bad_values);
                if (zero_inline) {
                    Xbyak::Label slow;
                    if (!zero_test) {
                        ICODE(vpsll)(value, operand, 1);
                        code.vptest(value, value);
                        code.jnz(slow);
                        code.vpor(result, operand, GetVectorOf<fsize, FP::FPInfo<FPT>::Infinity(false)>(code));
                    } else {
                        code.movaps(value, operand);
                        ICODE(psll)(value, 1);
                        code.pxor(result, result);
                        code.pcmpeqd(result, value);
                        code.movmskps(*zero_test, result);
                        code.cmp(*zero_test, 15);
                        code.jne(slow);
                        code.movaps(result, operand);
                        code.por(result, GetVectorOf<fsize, FP::FPInfo<FPT>::Infinity(false)>(code));
                    }
                    code.or_(dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc], 1u << 1);
                    code.jmp(*end, code.T_NEAR);
                    code.L(slow);
                }
                code.lea(rsp, ptr[rsp - 8]);
                ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                EmitTwoOpFallbackWithoutRegAlloc(code, ctx, result, operand, fallback_fn, fpcr_controlled);
                ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                code.add(rsp, 8);
                code.jmp(*end, code.T_NEAR);
            });

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }
    }

    EmitTwoOpFallback(code, ctx, inst, fallback_fn);
}

void EmitX64::EmitFPVectorRSqrtEstimate16(EmitContext& ctx, IR::Inst* inst) {
    EmitRSqrtEstimate<16>(code, ctx, inst);
}

void EmitX64::EmitFPVectorRSqrtEstimate32(EmitContext& ctx, IR::Inst* inst) {
    EmitRSqrtEstimate<32>(code, ctx, inst);
}

void EmitX64::EmitFPVectorRSqrtEstimate64(EmitContext& ctx, IR::Inst* inst) {
    EmitRSqrtEstimate<64>(code, ctx, inst);
}

template<size_t fsize>
static void EmitRSqrtStepFused(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;

    const auto fallback_fn = [](VectorArray<FPT>& result, const VectorArray<FPT>& op1, const VectorArray<FPT>& op2, FP::FPCR fpcr, FP::FPSR& fpsr) {
        for (size_t i = 0; i < result.size(); i++) {
            result[i] = FP::FPRSqrtStepFused<FPT>(op1[i], op2[i], fpcr, fpsr);
        }
    };

    if constexpr (fsize != 16) {
        if (code.HasHostFeature(HostFeature::FMA | HostFeature::AVX)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);
            const bool fpcr_controlled = args[2].GetImmediateU1();

            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm operand1 = ctx.reg_alloc.UseXmm(code, args[0]);
            const Xbyak::Xmm operand2 = ctx.reg_alloc.UseXmm(code, args[1]);
            const Xbyak::Xmm tmp = ctx.reg_alloc.ScratchXmm(code);
            const Xbyak::Xmm mask = ctx.reg_alloc.ScratchXmm(code);

            SharedLabel end = ctx.GenSharedLabel(), fallback = ctx.GenSharedLabel();

            MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
                code.vmovaps(result, GetVectorOf<fsize, false, 0, 3>(code));
                FCODE(vfnmadd231p)(result, operand1, operand2);

                // An explanation for this is given in EmitFPRSqrtStepFused.
                code.vmovaps(mask, GetVectorOf<fsize, (fsize == 32 ? 0x7f000000 : 0x7fe0000000000000)>(code));
                FCODE(vandp)(tmp, result, mask);
                ICODE(vpcmpeq)(tmp, tmp, mask);
                code.ptest(tmp, tmp);
                code.jnz(*fallback, code.T_NEAR);

                FCODE(vmulp)(result, result, GetVectorOf<fsize, false, -1, 1>(code));
                code.L(*end);
            });

            ctx.deferred_emits.emplace_back([=, &code, &ctx] {
                code.L(*fallback);
                code.lea(rsp, ptr[rsp - 8]);
                ABI_PushCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                EmitThreeOpFallbackWithoutRegAlloc(code, ctx, result, operand1, operand2, fallback_fn, fpcr_controlled);
                ABI_PopCallerSaveRegistersAndAdjustStackExcept(code, HostLocXmmIdx(result.getIdx()));
                code.add(rsp, 8);
                code.jmp(*end, code.T_NEAR);
            });

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }

        if (ctx.HasOptimization(OptimizationFlag::Unsafe_UnfuseFMA)) {
            auto args = ctx.reg_alloc.GetArgumentInfo(inst);

            const Xbyak::Xmm operand1 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            const Xbyak::Xmm operand2 = ctx.reg_alloc.UseXmm(code, args[1]);
            const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);

            code.movaps(result, GetVectorOf<fsize, false, 0, 3>(code));
            FCODE(mulp)(operand1, operand2);
            FCODE(subp)(result, operand1);
            FCODE(mulp)(result, GetVectorOf<fsize, false, -1, 1>(code));

            ctx.reg_alloc.DefineValue(code, inst, result);
            return;
        }
    }

    EmitThreeOpFallback(code, ctx, inst, fallback_fn);
}

void EmitX64::EmitFPVectorRSqrtStepFused16(EmitContext& ctx, IR::Inst* inst) {
    EmitRSqrtStepFused<16>(code, ctx, inst);
}

void EmitX64::EmitFPVectorRSqrtStepFused32(EmitContext& ctx, IR::Inst* inst) {
    EmitRSqrtStepFused<32>(code, ctx, inst);
}

void EmitX64::EmitFPVectorRSqrtStepFused64(EmitContext& ctx, IR::Inst* inst) {
    EmitRSqrtStepFused<64>(code, ctx, inst);
}

void EmitX64::EmitFPVectorSqrt32(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoOpVectorOperation<32, DefaultIndexer>(code, ctx, inst, [this](const Xbyak::Xmm& result, const Xbyak::Xmm& operand) {
        code.sqrtps(result, operand);
    });
}

void EmitX64::EmitFPVectorSqrt64(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoOpVectorOperation<64, DefaultIndexer>(code, ctx, inst, [this](const Xbyak::Xmm& result, const Xbyak::Xmm& operand) {
        code.sqrtpd(result, operand);
    });
}

void EmitX64::EmitFPVectorSub32(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpVectorOperation<32, DefaultIndexer>(code, ctx, inst, &Xbyak::CodeGenerator::subps);
}

void EmitX64::EmitFPVectorSub64(EmitContext& ctx, IR::Inst* inst) {
    EmitThreeOpVectorOperation<64, DefaultIndexer>(code, ctx, inst, &Xbyak::CodeGenerator::subpd);
}

template<FP::RoundingMode rounding_mode>
static void EmitFPVectorToHalf32Thunk(VectorArray<u16>& output, const VectorArray<u32>& input, FP::FPCR fpcr, FP::FPSR& fpsr) {
    for (size_t i = 0; i < output.size(); ++i)
        output[i] = i < input.size() ? FP::FPConvert<u16, u32>(input[i], fpcr, rounding_mode, fpsr) : 0;
}

void EmitX64::EmitFPVectorToHalf32(EmitContext& ctx, IR::Inst* inst) {
    const auto rounding_mode = FP::RoundingMode(inst->GetArg(1).GetU8());
    const bool fpcr_controlled = inst->GetArg(2).GetU1();

    if (UseF16CForVectorConversion(code, ctx, fpcr_controlled)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        const auto round_imm = ConvertRoundingModeToX64Immediate(rounding_mode);

        const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, args[0]);

        if (fpcr_controlled) {
            const auto exc = code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_exc];
            if (ctx.FPCR().FZ()) {
                // DAZ makes both zero and subnormal compare equal to zero.
                // Nonzero magnitude bits distinguish inputs that raise IDC.
                Xbyak::Label normal;
                code.vcmpeqps(xmm0, result, code.Const(xword, u64(0)));
                code.vandps(xmm0, xmm0, result);
                code.vptest(xmm0, GetNonSignMaskVector<32>(code));
                code.jz(normal);
                code.or_(exc, u32(0x80));
                code.L(normal);
            }

            // ARM detects tininess before rounding. F16C can miss UFC when
            // a value strictly between the largest half subnormal and the
            // smallest normal rounds up to the normal. Strip signs and bias
            // the open interval to INT_MIN for one signed comparison.
            constexpr u32 first = (0x387fc000u + 1) << 1;
            constexpr u32 last = (0x38800000u - 1) << 1;
            Xbyak::Label outside;
            code.vpslld(xmm0, result, 1);
            code.vpaddd(xmm0, xmm0, GetVectorOf<32, 0x80000000u - first>(code));
            code.vpcmpgtd(xmm0, xmm0, GetVectorOf<32, 0x80000000u + last - first>(code));
            code.vptest(xmm0, GetVectorOf<32, 0xffffffffu>(code));
            code.jc(outside);
            code.or_(exc, u32(0x8));
            code.L(outside);
        }

        DefaultNaNForHalfConversion(code, ctx, fpcr_controlled, result);
        code.vcvtps2ph(result, result, u8(*round_imm));

        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        switch (rounding_mode) {
        case FP::RoundingMode::ToNearest_TieEven:
            EmitTwoOpFallback<2>(code, ctx, inst, EmitFPVectorToHalf32Thunk<FP::RoundingMode::ToNearest_TieEven>);
            break;
        case FP::RoundingMode::TowardsPlusInfinity:
            EmitTwoOpFallback<2>(code, ctx, inst, EmitFPVectorToHalf32Thunk<FP::RoundingMode::TowardsPlusInfinity>);
            break;
        case FP::RoundingMode::TowardsMinusInfinity:
            EmitTwoOpFallback<2>(code, ctx, inst, EmitFPVectorToHalf32Thunk<FP::RoundingMode::TowardsMinusInfinity>);
            break;
        case FP::RoundingMode::TowardsZero:
            EmitTwoOpFallback<2>(code, ctx, inst, EmitFPVectorToHalf32Thunk<FP::RoundingMode::TowardsZero>);
            break;
        case FP::RoundingMode::ToNearest_TieAwayFromZero:
            EmitTwoOpFallback<2>(code, ctx, inst, EmitFPVectorToHalf32Thunk<FP::RoundingMode::ToNearest_TieAwayFromZero>);
            break;
        default:
            UNREACHABLE();
        }
    }
}


// Assembly thunk; just remember not to specialise too much otherwise i-cache death!
// template<typename FPT, size_t fbits, FP::RoundingMode rounding_mode>
// static void EmitFPVectorToFixedThunk(VectorArray<FPT>& output, const VectorArray<FPT>& input, FP::FPCR fpcr, FP::FPSR& fpsr) {
//     for (size_t i = 0; i < output.size(); ++i)
//         output[i] = FPT(FP::FPToFixed<FPT>(fsize, input[i], fbits, unsigned_, fpcr, rounding_mode, fpsr));
// }

template<size_t fsize, bool unsigned_, FP::RoundingMode rounding_mode, size_t fbits>
static void EmitFPVectorToFixedThunk(VectorArray<mcl::unsigned_integer_of_size<fsize>>& output, const VectorArray<mcl::unsigned_integer_of_size<fsize>>& input, FP::FPCR fpcr, FP::FPSR& fpsr) {
    using FPT = mcl::unsigned_integer_of_size<fsize>;
    for (size_t i = 0; i < output.size(); ++i)
        output[i] = FPT(FP::FPToFixed<FPT>(fsize, input[i], fbits, unsigned_, fpcr, rounding_mode, fpsr));
}

template<size_t fsize, bool unsigned_>
void EmitFPVectorToFixed(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    const size_t fbits = inst->GetArg(1).GetU8();
    const auto rounding = FP::RoundingMode(inst->GetArg(2).GetU8());
    [[maybe_unused]] const bool fpcr_controlled = inst->GetArg(3).GetU1();

    if (code.HasHostFeature(HostFeature::SSE41) && fsize != 16 && rounding != FP::RoundingMode::ToNearest_TieAwayFromZero) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        const Xbyak::Xmm src = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        MaybeStandardFPSCRValue(code, ctx, fpcr_controlled, [&] {
            const auto round_imm = ConvertRoundingModeToX64Immediate(rounding);
            const auto perform_conversion = [&code, &ctx](const Xbyak::Xmm& src) {
                // MSVC doesn't allow us to use a [&] capture, so we have to do this instead.
                (void)ctx;

                if constexpr (fsize == 32) {
                    code.cvttps2dq(src, src);
                } else {
                    if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
                        code.vcvttpd2qq(src, src);
                    } else {
                        const Xbyak::Reg64 hi = ctx.reg_alloc.ScratchGpr(code);
                        const Xbyak::Reg64 lo = ctx.reg_alloc.ScratchGpr(code);

                        code.cvttsd2si(lo, src);
                        code.punpckhqdq(src, src);
                        code.cvttsd2si(hi, src);
                        code.movq(src, lo);
                        code.pinsrq(src, hi, 1);

                        ctx.reg_alloc.Release(hi);
                        ctx.reg_alloc.Release(lo);
                    }
                }
            };
            if (fbits != 0) {
                const u64 scale_factor = fsize == 32
                    ? u64(fbits + 127) << 23
                    : u64(fbits + 1023) << 52;
                FCODE(mulp)(src, GetVectorOf<fsize>(code, scale_factor));
            }

            FCODE(roundp)(src, src, u8(*round_imm));
            const Xbyak::Xmm nan_mask = xmm0;
            if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
                static constexpr u32 nan_to_zero = FixupLUT(FpFixup::PosZero, FpFixup::PosZero);
                FCODE(vfixupimmp)(src, src, code.BConst<32>(ptr_b, nan_to_zero), u8(0));
            } else if (code.HasHostFeature(HostFeature::AVX)) {
                FCODE(vcmpordp)(nan_mask, src, src);
                FCODE(vandp)(src, src, nan_mask);
            } else {
                code.movaps(nan_mask, src);
                FCODE(cmpordp)(nan_mask, nan_mask);
                code.andps(src, nan_mask);
            }

            constexpr u64 float_upper_limit_signed = fsize == 32 ? 0x4f000000 : 0x43e0000000000000;
            [[maybe_unused]] constexpr u64 float_upper_limit_unsigned = fsize == 32 ? 0x4f800000 : 0x43f0000000000000;

            if constexpr (unsigned_) {
                if (code.HasHostFeature(HostFeature::AVX512_OrthoFloat)) {
                    // Mask positive values
                    code.xorps(xmm0, xmm0);
                    FCODE(vcmpp)(k1, src, xmm0, Cmp::GreaterEqual_OQ);

                    // Convert positive values to unsigned integers, write 0 anywhere else
                    // vcvttp*2u*q already saturates out-of-range values to (0xFFFF...)
                    if (fsize == 32) {
                        code.vcvttps2udq(src | k1 | T_z, src);
                    } else {
                        code.vcvttpd2uqq(src | k1 | T_z, src);
                    }
                } else {
                    // Zero is minimum
                    code.xorps(xmm0, xmm0);
                    FCODE(cmplep)(xmm0, src);
                    FCODE(andp)(src, xmm0);

                    // Will we exceed unsigned range?
                    const Xbyak::Xmm exceed_unsigned = ctx.reg_alloc.ScratchXmm(code);
                    code.movaps(exceed_unsigned, GetVectorOf<fsize, float_upper_limit_unsigned>(code));
                    FCODE(cmplep)(exceed_unsigned, src);
                    // Clamp to the unsigned limit first: subtracting 2^(n-1)
                    // from a larger value is inexact, and its PE reached the
                    // guest as IXC (out of range raises only IOC, from the
                    // conversion below, as with AVX-512's vcvttp*2u*).
                    FCODE(minp)(src, GetVectorOf<fsize, float_upper_limit_unsigned>(code));

                    // Will be exceed signed range?
                    const Xbyak::Xmm tmp = ctx.reg_alloc.ScratchXmm(code);
                    code.movaps(tmp, GetVectorOf<fsize, float_upper_limit_signed>(code));
                    code.movaps(xmm0, tmp);
                    FCODE(cmplep)(xmm0, src);
                    FCODE(andp)(tmp, xmm0);
                    FCODE(subp)(src, tmp);
                    perform_conversion(src);
                    ICODE(psll)(xmm0, u8(fsize - 1));
                    FCODE(orp)(src, xmm0);

                    // Saturate to max
                    FCODE(orp)(src, exceed_unsigned);
                }
            } else {
                using FPT = mcl::unsigned_integer_of_size<fsize>;  // WORKAROUND: For issue 678 on MSVC
                constexpr u64 integer_max = FPT((std::numeric_limits<std::conditional_t<unsigned_, FPT, std::make_signed_t<FPT>>>::max)());
                code.movaps(xmm0, GetVectorOf<fsize, float_upper_limit_signed>(code));
                FCODE(cmplep)(xmm0, src);
                perform_conversion(src);
                FCODE(blendvp)(src, GetVectorOf<fsize, integer_max>(code));
            }
        });
        ctx.reg_alloc.DefineValue(code, inst, src);
        return;
    }
    auto const fpt_fn = [fbits, rounding]() -> void (*)(VectorArray<mcl::unsigned_integer_of_size<fsize>>& output, const VectorArray<mcl::unsigned_integer_of_size<fsize>>& input, FP::FPCR fpcr, FP::FPSR& fpsr) {
#define ROUNDING_MODE_CASE(CASE, N) \
    if (rounding == FP::RoundingMode::CASE && fsize >= (N) && fbits == (N)) return &EmitFPVectorToFixedThunk<fsize, unsigned_, FP::RoundingMode::CASE, N>;
#define ROUNDING_MODE_SWITCH(CASE) \
    ROUNDING_MODE_CASE(CASE, 0x00) \
    ROUNDING_MODE_CASE(CASE, 0x01) \
    ROUNDING_MODE_CASE(CASE, 0x02) \
    ROUNDING_MODE_CASE(CASE, 0x03) \
    ROUNDING_MODE_CASE(CASE, 0x04) \
    ROUNDING_MODE_CASE(CASE, 0x05) \
    ROUNDING_MODE_CASE(CASE, 0x06) \
    ROUNDING_MODE_CASE(CASE, 0x07) \
    ROUNDING_MODE_CASE(CASE, 0x08) \
    ROUNDING_MODE_CASE(CASE, 0x09) \
    ROUNDING_MODE_CASE(CASE, 0x0a) \
    ROUNDING_MODE_CASE(CASE, 0x0b) \
    ROUNDING_MODE_CASE(CASE, 0x0c) \
    ROUNDING_MODE_CASE(CASE, 0x0d) \
    ROUNDING_MODE_CASE(CASE, 0x0e) \
    ROUNDING_MODE_CASE(CASE, 0x0f) \
    ROUNDING_MODE_CASE(CASE, 0x10) \
    ROUNDING_MODE_CASE(CASE, 0x11) \
    ROUNDING_MODE_CASE(CASE, 0x12) \
    ROUNDING_MODE_CASE(CASE, 0x13) \
    ROUNDING_MODE_CASE(CASE, 0x14) \
    ROUNDING_MODE_CASE(CASE, 0x15) \
    ROUNDING_MODE_CASE(CASE, 0x16) \
    ROUNDING_MODE_CASE(CASE, 0x17) \
    ROUNDING_MODE_CASE(CASE, 0x18) \
    ROUNDING_MODE_CASE(CASE, 0x19) \
    ROUNDING_MODE_CASE(CASE, 0x1a) \
    ROUNDING_MODE_CASE(CASE, 0x1b) \
    ROUNDING_MODE_CASE(CASE, 0x1c) \
    ROUNDING_MODE_CASE(CASE, 0x1d) \
    ROUNDING_MODE_CASE(CASE, 0x1e) \
    ROUNDING_MODE_CASE(CASE, 0x1f) \
    ROUNDING_MODE_CASE(CASE, 0x20) \
    ROUNDING_MODE_CASE(CASE, 0x21) \
    ROUNDING_MODE_CASE(CASE, 0x22) \
    ROUNDING_MODE_CASE(CASE, 0x23) \
    ROUNDING_MODE_CASE(CASE, 0x24) \
    ROUNDING_MODE_CASE(CASE, 0x25) \
    ROUNDING_MODE_CASE(CASE, 0x26) \
    ROUNDING_MODE_CASE(CASE, 0x27) \
    ROUNDING_MODE_CASE(CASE, 0x28) \
    ROUNDING_MODE_CASE(CASE, 0x29) \
    ROUNDING_MODE_CASE(CASE, 0x2a) \
    ROUNDING_MODE_CASE(CASE, 0x2b) \
    ROUNDING_MODE_CASE(CASE, 0x2c) \
    ROUNDING_MODE_CASE(CASE, 0x2d) \
    ROUNDING_MODE_CASE(CASE, 0x2e) \
    ROUNDING_MODE_CASE(CASE, 0x2f) \
    ROUNDING_MODE_CASE(CASE, 0x30) \
    ROUNDING_MODE_CASE(CASE, 0x31) \
    ROUNDING_MODE_CASE(CASE, 0x32) \
    ROUNDING_MODE_CASE(CASE, 0x33) \
    ROUNDING_MODE_CASE(CASE, 0x34) \
    ROUNDING_MODE_CASE(CASE, 0x35) \
    ROUNDING_MODE_CASE(CASE, 0x36) \
    ROUNDING_MODE_CASE(CASE, 0x37) \
    ROUNDING_MODE_CASE(CASE, 0x38) \
    ROUNDING_MODE_CASE(CASE, 0x39) \
    ROUNDING_MODE_CASE(CASE, 0x3a) \
    ROUNDING_MODE_CASE(CASE, 0x3b) \
    ROUNDING_MODE_CASE(CASE, 0x3c) \
    ROUNDING_MODE_CASE(CASE, 0x3d) \
    ROUNDING_MODE_CASE(CASE, 0x3e) \
    ROUNDING_MODE_CASE(CASE, 0x3f)

        ROUNDING_MODE_SWITCH(ToNearest_TieEven)
        ROUNDING_MODE_SWITCH(TowardsPlusInfinity)
        ROUNDING_MODE_SWITCH(TowardsMinusInfinity)
        ROUNDING_MODE_SWITCH(TowardsZero)
        ROUNDING_MODE_SWITCH(ToNearest_TieAwayFromZero)
#undef ROUNDING_MODE_SWITCH
#undef ROUNDING_MODE_CASE
        return nullptr;
    }();

    EmitTwoOpFallback<3>(code, ctx, inst, fpt_fn);
}

void EmitX64::EmitFPVectorToSignedFixed16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorToFixed<16, false>(code, ctx, inst);
}

void EmitX64::EmitFPVectorToSignedFixed32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorToFixed<32, false>(code, ctx, inst);
}

void EmitX64::EmitFPVectorToSignedFixed64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorToFixed<64, false>(code, ctx, inst);
}

void EmitX64::EmitFPVectorToUnsignedFixed16(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorToFixed<16, true>(code, ctx, inst);
}

void EmitX64::EmitFPVectorToUnsignedFixed32(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorToFixed<32, true>(code, ctx, inst);
}

void EmitX64::EmitFPVectorToUnsignedFixed64(EmitContext& ctx, IR::Inst* inst) {
    EmitFPVectorToFixed<64, true>(code, ctx, inst);
}

}  // namespace Dynarmic::Backend::X64

#undef FCODE
#undef ICODE
