// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <algorithm>
#include <bit>
#include <bitset>
#include <cstdlib>
#include <type_traits>

#include "common/assert.h"
#include "dynarmic/mcl/bit.hpp"
#include "common/common_types.h"
#include "dynarmic/mcl/function_info.hpp"
#include "dynarmic/backend/x64/xbyak.h"

#include "dynarmic/backend/x64/abi.h"
#include "dynarmic/backend/x64/block_of_code.h"
#include "dynarmic/backend/x64/constants.h"
#include "dynarmic/backend/x64/emit_x64.h"
#include "dynarmic/common/math_util.h"
#include "dynarmic/interface/optimization_flags.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/microinstruction.h"
#include "dynarmic/ir/opcodes.h"

namespace Dynarmic::Backend::X64 {

using namespace Xbyak::util;

/// Venture: source and result registers for a host form with a separate
/// destination (PSHUFD, MOVQ, VPERMILPD...). At the source's last use the
/// result takes its register; otherwise the result is a fresh register, so a
/// still-live source is read in place instead of copied first.
static std::pair<Xbyak::Xmm, Xbyak::Xmm> UseSourceAndResult(BlockOfCode& code, EmitContext& ctx, Argument& arg) {
    if (arg.IsImmediate() || ctx.reg_alloc.IsLastUse(arg)) {
        const Xbyak::Xmm result = ctx.reg_alloc.UseScratchXmm(code, arg);
        return {result, result};
    }
    const Xbyak::Xmm source = ctx.reg_alloc.UseXmm(code, arg);
    return {source, ctx.reg_alloc.ScratchXmm(code)};
}

/// Venture: the only user of a lane 1-3 VectorGetElement32 when it moves the
/// element into a vector with one INSERTPS (so the element need not be
/// shuffled down first): ZeroExtendWordToLong, or VectorSetElement32's element.
static bool HasLaneInsertUser(const EmitContext& ctx, IR::Inst* inst) {
    if (inst->UseCount() != 1) {
        return false;
    }
    size_t scanned = 0;
    for (auto it = std::next(IR::Block::iterator{*inst}); it != ctx.block.instructions.end() && scanned < 64; ++it, ++scanned) {
        const IR::Inst& user = *it;
        for (size_t i = 0; i < user.NumArgs(); ++i) {
            const IR::Value arg = user.GetArg(i);
            if (arg.IsImmediate() || arg.GetInst() != inst) {
                continue;
            }
            switch (user.GetOpcode()) {
            case IR::Opcode::ZeroExtendWordToLong:
                return true;
            case IR::Opcode::VectorSetElement32:
                return i == 2;
            default:
                return false;
            }
        }
    }
    return false;
}

/// Venture: a broadcast immediate as one constant (zero as XORPS).
static Xbyak::Xmm BroadcastConstant(BlockOfCode& code, EmitContext& ctx, u64 replicated) {
    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    if (replicated == 0) {
        code.xorps(result, result);
    } else {
        code.movaps(result, code.Const(xword, replicated, replicated));
    }
    return result;
}

template<typename Function>
static void EmitVectorOperation(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Function fn) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);

    (code.*fn)(xmm_a, xmm_b);

    ctx.reg_alloc.DefineValue(code, inst, xmm_a);
}

template<typename Lambda>
static void EmitOneArgumentFallback(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Lambda lambda) {
    const auto fn = static_cast<mcl::equivalent_function_type<Lambda>*>(lambda);
    constexpr u32 stack_space = 2 * 16;
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const arg1 = ctx.reg_alloc.UseXmm(code, args[0]);
    ctx.reg_alloc.AllocStackSpace(code, stack_space + ABI_SHADOW_SPACE);
    code.movaps(xword[rsp + ABI_SHADOW_SPACE + 1 * 16], arg1);
    ctx.reg_alloc.EndOfAllocScope();

    ctx.reg_alloc.HostCall(code, nullptr);
    code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE + 0 * 16]);
    code.lea(code.ABI_PARAM2, ptr[rsp + ABI_SHADOW_SPACE + 1 * 16]);

    code.CallFunction(fn);
    ctx.reg_alloc.EndOfAllocScope();
    auto const result = ctx.reg_alloc.ScratchXmm(code);
    code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + 0 * 16]);

    ctx.reg_alloc.ReleaseStackSpace(code, stack_space + ABI_SHADOW_SPACE);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

template<typename Lambda>
static void EmitOneArgumentFallbackWithSaturation(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Lambda lambda) {
    const auto fn = static_cast<mcl::equivalent_function_type<Lambda>*>(lambda);
    constexpr u32 stack_space = 2 * 16;
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const arg1 = ctx.reg_alloc.UseXmm(code, args[0]);
    ctx.reg_alloc.AllocStackSpace(code, stack_space + ABI_SHADOW_SPACE);
    code.movaps(xword[rsp + ABI_SHADOW_SPACE + 1 * 16], arg1);
    ctx.reg_alloc.EndOfAllocScope();

    ctx.reg_alloc.HostCall(code, nullptr);
    code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE + 0 * 16]);
    code.lea(code.ABI_PARAM2, ptr[rsp + ABI_SHADOW_SPACE + 1 * 16]);

    code.CallFunction(fn);
    ctx.reg_alloc.EndOfAllocScope();
    auto const result = ctx.reg_alloc.ScratchXmm(code);
    code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + 0 * 16]);

    ctx.reg_alloc.ReleaseStackSpace(code, stack_space + ABI_SHADOW_SPACE);

    code.or_(code.byte[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], code.ABI_RETURN.cvt8());

    ctx.reg_alloc.DefineValue(code, inst, result);
}

template<typename Lambda>
static void EmitTwoArgumentFallbackWithSaturation(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Lambda lambda) {
    const auto fn = static_cast<mcl::equivalent_function_type<Lambda>*>(lambda);
    constexpr u32 stack_space = 3 * 16;
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const arg1 = ctx.reg_alloc.UseXmm(code, args[0]);
    auto const arg2 = ctx.reg_alloc.UseXmm(code, args[1]);
    ctx.reg_alloc.AllocStackSpace(code, stack_space + ABI_SHADOW_SPACE);
    code.movaps(xword[rsp + ABI_SHADOW_SPACE + 1 * 16], arg1);
    code.movaps(xword[rsp + ABI_SHADOW_SPACE + 2 * 16], arg2);
    ctx.reg_alloc.EndOfAllocScope();

    ctx.reg_alloc.HostCall(code, nullptr);
    code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE + 0 * 16]);
    code.lea(code.ABI_PARAM2, ptr[rsp + ABI_SHADOW_SPACE + 1 * 16]);
    code.lea(code.ABI_PARAM3, ptr[rsp + ABI_SHADOW_SPACE + 2 * 16]);

    code.CallFunction(fn);
    ctx.reg_alloc.EndOfAllocScope();
    auto const result = ctx.reg_alloc.ScratchXmm(code);
    code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + 0 * 16]);

    ctx.reg_alloc.ReleaseStackSpace(code, stack_space + ABI_SHADOW_SPACE);

    code.or_(code.byte[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], code.ABI_RETURN.cvt8());

    ctx.reg_alloc.DefineValue(code, inst, result);
}

template<typename Lambda>
static void EmitTwoArgumentFallbackWithSaturationAndImmediate(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Lambda lambda) {
    const auto fn = static_cast<mcl::equivalent_function_type<Lambda>*>(lambda);
    constexpr u32 stack_space = 2 * 16;
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const arg1 = ctx.reg_alloc.UseXmm(code, args[0]);
    const u8 arg2 = args[1].GetImmediateU8();
    ctx.reg_alloc.AllocStackSpace(code, stack_space + ABI_SHADOW_SPACE);
    code.movaps(xword[rsp + ABI_SHADOW_SPACE + 1 * 16], arg1);
    ctx.reg_alloc.EndOfAllocScope();

    ctx.reg_alloc.HostCall(code, nullptr);
    code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE + 0 * 16]);
    code.lea(code.ABI_PARAM2, ptr[rsp + ABI_SHADOW_SPACE + 1 * 16]);

    code.mov(code.ABI_PARAM3, arg2);
    code.CallFunction(fn);
    ctx.reg_alloc.EndOfAllocScope();
    auto const result = ctx.reg_alloc.ScratchXmm(code);
    code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + 0 * 16]);

    ctx.reg_alloc.ReleaseStackSpace(code, stack_space + ABI_SHADOW_SPACE);

    code.or_(code.byte[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], code.ABI_RETURN.cvt8());

    ctx.reg_alloc.DefineValue(code, inst, result);
}

template<typename Lambda>
static void EmitTwoArgumentFallback(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Lambda lambda) {
    const auto fn = static_cast<mcl::equivalent_function_type<Lambda>*>(lambda);
    constexpr u32 stack_space = 3 * 16;
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const arg1 = ctx.reg_alloc.UseXmm(code, args[0]);
    auto const arg2 = ctx.reg_alloc.UseXmm(code, args[1]);
    ctx.reg_alloc.AllocStackSpace(code, stack_space + ABI_SHADOW_SPACE);
    code.movaps(xword[rsp + ABI_SHADOW_SPACE + 1 * 16], arg1);
    code.movaps(xword[rsp + ABI_SHADOW_SPACE + 2 * 16], arg2);
    ctx.reg_alloc.EndOfAllocScope();

    ctx.reg_alloc.HostCall(code, nullptr);
    code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE + 0 * 16]);
    code.lea(code.ABI_PARAM2, ptr[rsp + ABI_SHADOW_SPACE + 1 * 16]);
    code.lea(code.ABI_PARAM3, ptr[rsp + ABI_SHADOW_SPACE + 2 * 16]);

    code.CallFunction(fn);
    ctx.reg_alloc.EndOfAllocScope();
    auto const result = ctx.reg_alloc.ScratchXmm(code);
    code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + 0 * 16]);

    ctx.reg_alloc.ReleaseStackSpace(code, stack_space + ABI_SHADOW_SPACE);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorGetElement8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();

    // TODO: DefineValue directly on Argument for index == 0

    auto const source = ctx.reg_alloc.UseXmm(code, args[0]);
    const Xbyak::Reg32 dest = ctx.reg_alloc.ScratchGpr(code).cvt32();

    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pextrb(dest, source, index);
    } else {
        code.pextrw(dest, source, u8(index / 2));
        if (index % 2 == 1) {
            code.shr(dest, 8);
        } else {
            code.and_(dest, 0xFF);  // TODO: Remove when zext handling is corrected
        }
    }

    ctx.reg_alloc.DefineValue(code, inst, dest);
}

void EmitX64::EmitVectorGetElement16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();

    // TODO: DefineValue directly on Argument for index == 0

    auto const source = ctx.reg_alloc.UseXmm(code, args[0]);
    const Xbyak::Reg32 dest = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.pextrw(dest, source, index);
    ctx.reg_alloc.DefineValue(code, inst, dest);
}

void EmitX64::EmitVectorGetElement32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();

    if (index == 0 && ctx.HasOptimization(OptimizationFlag::LowLaneAliasing)) {
        // The IR result is U32: only the low lane is defined. Keep its host
        // location so scalar FP users need no XMM -> GPR -> XMM round trip.
        // Integer users still request a width-correct move through RegAlloc.
        ctx.reg_alloc.DefineValue(code, inst, args[0]);
        return;
    }
    if (ctx.HasOptimization(OptimizationFlag::LowLaneAliasing) && code.HasHostFeature(HostFeature::SSE41) && HasLaneInsertUser(ctx, inst)) {
        // The only user moves the element into a vector: it reads lane `index`
        // of the source with its INSERTPS. The value aliases the 128-bit source
        // location, so spills and moves keep every lane.
        ctx.lane_aliases.push_back(inst);
        ctx.reg_alloc.DefineValue(code, inst, args[0]);
        return;
    }
    if (ctx.HasOptimization(OptimizationFlag::LowLaneAliasing)) {
        // Only the low lane of the U32 is defined: shuffle the element down and
        // keep it in the vector domain. Scalar FP users read it in place; integer
        // users get a MOVD from RegAlloc, the same two uops as PEXTRD.
        const Xbyak::Xmm source = ctx.reg_alloc.UseXmm(code, args[0]);
        const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
        if (index == 1 && code.HasHostFeature(HostFeature::SSSE3)) {  // SSSE3 implies MOVSHDUP's SSE3
            code.movshdup(result, source);
        } else if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpermilps(result, source, index);
        } else {
            code.pshufd(result, source, index);
        }
        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }

    const Xbyak::Reg32 dest = ctx.reg_alloc.ScratchGpr(code).cvt32();

    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const source = ctx.reg_alloc.UseXmm(code, args[0]);
        code.pextrd(dest, source, index);
    } else {
        auto const source = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        code.pshufd(source, source, index);
        code.movd(dest, source);
    }

    ctx.reg_alloc.DefineValue(code, inst, dest);
}

void EmitX64::EmitVectorGetElement64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();

    if (index == 0 && ctx.HasOptimization(OptimizationFlag::LowLaneAliasing)) {
        // As for 32-bit lanes: only the low 64 bits of the U64 are defined.
        ctx.reg_alloc.DefineValue(code, inst, args[0]);
        return;
    }

    if (index == 0) {
        const Xbyak::Reg64 dest = ctx.reg_alloc.ScratchGpr(code).cvt64();
        auto const source = ctx.reg_alloc.UseXmm(code, args[0]);
        code.movq(dest, source);
        ctx.reg_alloc.DefineValue(code, inst, dest);
        return;
    }

    const Xbyak::Reg64 dest = ctx.reg_alloc.ScratchGpr(code).cvt64();

    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const source = ctx.reg_alloc.UseXmm(code, args[0]);
        code.pextrq(dest, source, 1);
    } else {
        auto const source = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        code.punpckhqdq(source, source);
        code.movq(dest, source);
    }

    ctx.reg_alloc.DefineValue(code, inst, dest);
}

void EmitX64::EmitVectorSetElement8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();
    auto const source_vector = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        const Xbyak::Reg8 source_elem = ctx.reg_alloc.UseGpr(code, args[2]).cvt8();

        code.pinsrb(source_vector, source_elem.cvt32(), index);

        ctx.reg_alloc.DefineValue(code, inst, source_vector);
    } else {
        const Xbyak::Reg32 source_elem = ctx.reg_alloc.UseScratchGpr(code, args[2]).cvt32();
        const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();

        code.pextrw(tmp, source_vector, index / 2);
        if (index % 2 == 0) {
            code.and_(tmp, 0xFF00);
            code.and_(source_elem, 0x00FF);
            code.or_(tmp, source_elem);
        } else {
            code.and_(tmp, 0x00FF);
            code.shl(source_elem, 8);
            code.or_(tmp, source_elem);
        }
        code.pinsrw(source_vector, tmp, index / 2);

        ctx.reg_alloc.DefineValue(code, inst, source_vector);
    }
}

void EmitX64::EmitVectorSetElement16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();

    auto const source_vector = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const Xbyak::Reg16 source_elem = ctx.reg_alloc.UseGpr(code, args[2]).cvt16();

    code.pinsrw(source_vector, source_elem.cvt32(), index);

    ctx.reg_alloc.DefineValue(code, inst, source_vector);
}

void EmitX64::EmitVectorSetElement32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();

    if (ctx.IsLaneAlias(inst->GetArg(2))) {
        // INS Vd.S[i], Vn.S[j]: the element is lane j of its source vector.
        const u8 lane = inst->GetArg(2).GetInst()->GetArg(1).GetU8();
        const Xbyak::Xmm source_elem = ctx.reg_alloc.UseXmm(code, args[2]);
        auto const source_vector = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        code.insertps(source_vector, source_elem, u8((lane << 6) | (index << 4)));
        ctx.reg_alloc.DefineValue(code, inst, source_vector);
        return;
    }

    if (code.HasHostFeature(HostFeature::SSE41) && !args[2].IsImmediate() && args[2].IsInXmm(ctx.reg_alloc)) {
        // An element already in the low lane of an XMM register (low-lane
        // aliasing, as INS Vd.S[i], Vn.S[j] leaves it) needs no GPR round trip.
        const Xbyak::Xmm source_elem = ctx.reg_alloc.UseXmm(code, args[2]);
        auto const source_vector = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        if (index == 0) {
            code.blendps(source_vector, source_elem, 0b0001);
        } else {
            code.insertps(source_vector, source_elem, u8(index << 4));
        }
        ctx.reg_alloc.DefineValue(code, inst, source_vector);
        return;
    }
    auto const source_vector = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        const Xbyak::Reg32 source_elem = ctx.reg_alloc.UseGpr(code, args[2]).cvt32();

        code.pinsrd(source_vector, source_elem, index);

        ctx.reg_alloc.DefineValue(code, inst, source_vector);
    } else {
        const Xbyak::Reg32 source_elem = ctx.reg_alloc.UseScratchGpr(code, args[2]).cvt32();

        code.pinsrw(source_vector, source_elem, index * 2);
        code.shr(source_elem, 16);
        code.pinsrw(source_vector, source_elem, index * 2 + 1);

        ctx.reg_alloc.DefineValue(code, inst, source_vector);
    }
}

void EmitX64::EmitVectorSetElement64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();

    if (code.HasHostFeature(HostFeature::SSE41) && !args[2].IsImmediate() && args[2].IsInXmm(ctx.reg_alloc)) {
        // As for 32-bit elements: take the low 64 bits of the XMM register.
        const Xbyak::Xmm source_elem = ctx.reg_alloc.UseXmm(code, args[2]);
        auto const source_vector = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        if (index == 0) {
            code.pblendw(source_vector, source_elem, 0b00001111);
        } else {
            code.punpcklqdq(source_vector, source_elem);
        }
        ctx.reg_alloc.DefineValue(code, inst, source_vector);
        return;
    }
    auto const source_vector = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        const Xbyak::Reg64 source_elem = ctx.reg_alloc.UseGpr(code, args[2]);

        code.pinsrq(source_vector, source_elem, index);

        ctx.reg_alloc.DefineValue(code, inst, source_vector);
    } else {
        const Xbyak::Reg64 source_elem = ctx.reg_alloc.UseGpr(code, args[2]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);

        code.movq(tmp, source_elem);

        if (index == 0) {
            code.movsd(source_vector, tmp);
        } else {
            code.punpcklqdq(source_vector, tmp);
        }

        ctx.reg_alloc.DefineValue(code, inst, source_vector);
    }
}

static void EmitVectorAbs(size_t esize, EmitContext& ctx, IR::Inst* inst, BlockOfCode& code) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    switch (esize) {
    case 8:
        if (code.HasHostFeature(HostFeature::SSSE3)) {
            code.pabsb(data, data);
        } else {
            auto const temp = ctx.reg_alloc.ScratchXmm(code);
            code.pxor(temp, temp);
            code.psubb(temp, data);
            code.pminub(data, temp);
        }
        break;
    case 16:
        if (code.HasHostFeature(HostFeature::SSSE3)) {
            code.pabsw(data, data);
        } else {
            auto const temp = ctx.reg_alloc.ScratchXmm(code);
            code.pxor(temp, temp);
            code.psubw(temp, data);
            code.pmaxsw(data, temp);
        }
        break;
    case 32:
        if (code.HasHostFeature(HostFeature::SSSE3)) {
            code.pabsd(data, data);
        } else {
            auto const temp = ctx.reg_alloc.ScratchXmm(code);
            code.movdqa(temp, data);
            code.psrad(temp, 31);
            code.pxor(data, temp);
            code.psubd(data, temp);
        }
        break;
    case 64:
        if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
            code.vpabsq(data, data);
        } else {
            auto const temp = ctx.reg_alloc.ScratchXmm(code);
            code.pshufd(temp, data, 0b11110101);
            code.psrad(temp, 31);
            code.pxor(data, temp);
            code.psubq(data, temp);
        }
        break;
    }
    ctx.reg_alloc.DefineValue(code, inst, data);
}

void EmitX64::EmitVectorAbs8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorAbs(8, ctx, inst, code);
}

void EmitX64::EmitVectorAbs16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorAbs(16, ctx, inst, code);
}

void EmitX64::EmitVectorAbs32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorAbs(32, ctx, inst, code);
}

void EmitX64::EmitVectorAbs64(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorAbs(64, ctx, inst, code);
}

void EmitX64::EmitVectorAdd8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::paddb);
}

void EmitX64::EmitVectorAdd16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::paddw);
}

void EmitX64::EmitVectorAdd32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::paddd);
}

void EmitX64::EmitVectorAdd64(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::paddq);
}

void EmitX64::EmitVectorAnd(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pand);
}

void EmitX64::EmitVectorAndNot(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const xmm_a = ctx.reg_alloc.UseXmm(code, args[0]);
    auto const xmm_b = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    code.pandn(xmm_b, xmm_a);

    ctx.reg_alloc.DefineValue(code, inst, xmm_b);
}

static void ArithmeticShiftRightByte(EmitContext& ctx, BlockOfCode& code, auto const& result, u8 shift_amount) {
    if (code.HasHostFeature(HostFeature::GFNI)) {
        const u64 shift_matrix = shift_amount < 8
                                   ? (0x0102040810204080 << (shift_amount * 8)) | (0x8080808080808080 >> (64 - shift_amount * 8))
                                   : 0x8080808080808080;
        code.gf2p8affineqb(result, code.Const(xword, shift_matrix, shift_matrix), 0);
        return;
    }

    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.punpckhbw(tmp, result);
    code.punpcklbw(result, result);
    code.psraw(tmp, 8 + shift_amount);
    code.psraw(result, 8 + shift_amount);
    code.packsswb(result, tmp);
}

void EmitX64::EmitVectorArithmeticShiftRight8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const u8 shift_amount = args[1].GetImmediateU8();

    ArithmeticShiftRightByte(ctx, code, result, shift_amount);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorArithmeticShiftRight16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const u8 shift_amount = args[1].GetImmediateU8();

    code.psraw(result, shift_amount);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorArithmeticShiftRight32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const u8 shift_amount = args[1].GetImmediateU8();

    code.psrad(result, shift_amount);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorArithmeticShiftRight64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const u8 shift_amount = (std::min)(args[1].GetImmediateU8(), u8(63));

    if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
        code.vpsraq(result, result, shift_amount);
    } else {
        auto const tmp1 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);

        const u64 sign_bit = 0x80000000'00000000u >> shift_amount;

        code.pxor(tmp2, tmp2);
        code.psrlq(result, shift_amount);
        code.movdqa(tmp1, code.Const(xword, sign_bit, sign_bit));
        code.pand(tmp1, result);
        code.psubq(tmp2, tmp1);
        code.por(result, tmp2);
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

template<typename T> constexpr T VShift(T x, T y) {
    s8 const shift_amount = s8(u8(y));
    s64 const bit_size = s64(mcl::bitsizeof<T>);
    if (std::is_signed_v<T>) {
        if (shift_amount >= bit_size)
            return 0;
        // Parentheses necessary, as MSVC doesn't appear to consider cast parentheses
        // as a grouping in terms of precedence, causing warning C4554 to fire. See:
        // https://developercommunity.visualstudio.com/content/problem/144783/msvc-2017-does-not-understand-that-static-cast-cou.html
        if (shift_amount <= -bit_size)
            return x >> (T(bit_size - 1));
    } else if (shift_amount <= -bit_size || shift_amount >= bit_size) {
        return 0;
    }
    if (shift_amount < 0)
        return x >> T(-shift_amount);
    using unsigned_type = std::make_unsigned_t<T>;
    return T(unsigned_type(x) << unsigned_type(shift_amount));
}

void EmitX64::EmitVectorArithmeticVShift8(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<s8>& result, const VectorArray<s8>& a, const VectorArray<s8>& b) {
        std::transform(a.begin(), a.end(), b.begin(), result.begin(), VShift<s8>);
    });
}

void EmitX64::EmitVectorArithmeticVShift16(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512BW)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const left_shift = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const right_shift = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        code.vmovdqa32(tmp, code.Const(xword, 0x00FF00FF00FF00FF, 0x00FF00FF00FF00FF));
        code.vpxord(right_shift, right_shift, right_shift);
        code.vpsubw(right_shift, right_shift, left_shift);
        code.vpsllw(xmm0, left_shift, 8);
        code.vpsraw(xmm0, xmm0, 15);
        code.vpmovb2m(k1, xmm0);
        code.vpandd(right_shift, right_shift, tmp);
        code.vpandd(left_shift, left_shift, tmp);
        code.vpsravw(tmp, result, right_shift);
        code.vpsllvw(result, result, left_shift);
        code.vpblendmb(result | k1, result, tmp);
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<s16>& result, const VectorArray<s16>& a, const VectorArray<s16>& b) {
            std::transform(a.begin(), a.end(), b.begin(), result.begin(), VShift<s16>);
        });
    }
}

void EmitX64::EmitVectorArithmeticVShift32(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::AVX2)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        code.vpabsb(tmp2, tmp1);
        code.vpslld(tmp1, tmp1, 24);
        code.vpand(tmp2, tmp2, code.Const(xword, 0x000000FF000000FF, 0x000000FF000000FF));
        code.vpsravd(tmp3, tmp0, tmp2);
        code.vpsllvd(tmp0, tmp0, tmp2);
        code.vblendvps(tmp0, tmp0, tmp3, tmp1);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    } else {
        EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<s32>& result, const VectorArray<s32>& a, const VectorArray<s32>& b) {
            std::transform(a.begin(), a.end(), b.begin(), result.begin(), VShift<s32>);
        });
    }
}

void EmitX64::EmitVectorArithmeticVShift64(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const left_shift = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const right_shift = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        code.vmovdqa32(tmp, code.Const(xword, 0x00000000000000FF, 0x00000000000000FF));
        code.vpxorq(right_shift, right_shift, right_shift);
        code.vpsubq(right_shift, right_shift, left_shift);
        code.vpsllq(xmm0, left_shift, 56);
        code.vpmovq2m(k1, xmm0);
        code.vpandq(right_shift, right_shift, tmp);
        code.vpandq(left_shift, left_shift, tmp);
        code.vpsravq(tmp, result, right_shift);
        code.vpsllvq(result, result, left_shift);
        code.vpblendmq(result | k1, result, tmp);
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<s64>& result, const VectorArray<s64>& a, const VectorArray<s64>& b) {
            std::transform(a.begin(), a.end(), b.begin(), result.begin(), VShift<s64>);
        });
    }
}

void EmitX64::EmitVectorBroadcastLower8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    if (code.HasHostFeature(HostFeature::AVX2)) {
        code.vpbroadcastb(a, a);
        code.vmovq(a, a);
    } else if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        code.pxor(tmp, tmp);
        code.pshufb(a, tmp);
        code.movq(a, a);
    } else {
        code.punpcklbw(a, a);
        code.pshuflw(a, a, 0);
    }
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorBroadcastLower16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    code.pshuflw(a, a, 0);

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorBroadcastLower32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    code.pshuflw(a, a, 0b01000100);

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorBroadcast8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    if (code.HasHostFeature(HostFeature::AVX2)) {
        code.vpbroadcastb(a, a);
    } else if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        code.pxor(tmp, tmp);
        code.pshufb(a, tmp);
    } else {
        code.punpcklbw(a, a);
        code.pshuflw(a, a, 0);
        code.punpcklqdq(a, a);
    }
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorBroadcast16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    if (code.HasHostFeature(HostFeature::AVX2)) {
        code.vpbroadcastw(a, a);
    } else {
        code.pshuflw(a, a, 0);
        code.punpcklqdq(a, a);
    }
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorBroadcast32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (args[0].IsImmediate()) {
        ctx.reg_alloc.DefineValue(code, inst, BroadcastConstant(code, ctx, (args[0].GetImmediateU64() & 0xFFFF'FFFF) * 0x0000'0001'0000'0001));
        return;
    }
    const auto [source, result] = UseSourceAndResult(code, ctx, args[0]);
    if (code.HasHostFeature(HostFeature::AVX2)) {
        code.vpbroadcastd(result, source);
    } else {
        code.pshufd(result, source, 0);
    }
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorBroadcast64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (args[0].IsImmediate()) {
        ctx.reg_alloc.DefineValue(code, inst, BroadcastConstant(code, ctx, args[0].GetImmediateU64()));
        return;
    }
    const auto [source, result] = UseSourceAndResult(code, ctx, args[0]);
    if (code.HasHostFeature(HostFeature::AVX2)) {
        code.vpbroadcastq(result, source);
    } else {
        code.pshufd(result, source, 0b01'00'01'00);
    }
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorBroadcastElementLower8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();
    ASSERT(index < 16);
    if (index > 0) {
        code.psrldq(a, index);
    }
    if (code.HasHostFeature(HostFeature::AVX2)) {
        code.vpbroadcastb(a, a);
        code.vmovq(a, a);
    } else if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        code.pxor(tmp, tmp);
        code.pshufb(a, tmp);
        code.movq(a, a);
    } else {
        code.punpcklbw(a, a);
        code.pshuflw(a, a, 0);
    }
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorBroadcastElementLower16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();
    ASSERT(index < 8);
    if (index > 0) {
        code.psrldq(a, u8(index * 2));
    }
    code.pshuflw(a, a, 0);
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorBroadcastElementLower32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();
    ASSERT(index < 4);

    if (index < 2) {
        // PSHUFLW keeps the upper half, as the PSRLDQ form did for these lanes.
        const auto [source, result] = UseSourceAndResult(code, ctx, args[0]);
        code.pshuflw(result, source, index == 0 ? 0b01'00'01'00 : 0b11'10'11'10);
        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }
    if (code.HasHostFeature(HostFeature::AVX)) {
        const auto [source, result] = UseSourceAndResult(code, ctx, args[0]);
        code.vpsrldq(result, source, u8(index * 4));
        code.pshuflw(result, result, 0b01'00'01'00);
        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    code.psrldq(a, u8(index * 4));
    code.pshuflw(a, a, 0b01'00'01'00);
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorBroadcastElement8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();
    ASSERT(index < 16);
    if (index > 0) {
        code.psrldq(a, index);
    }
    if (code.HasHostFeature(HostFeature::AVX2)) {
        code.vpbroadcastb(a, a);
    } else if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);

        code.pxor(tmp, tmp);
        code.pshufb(a, tmp);
    } else {
        code.punpcklbw(a, a);
        code.pshuflw(a, a, 0);
        code.punpcklqdq(a, a);
    }
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorBroadcastElement16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();
    ASSERT(index < 8);
    if (index == 0 && code.HasHostFeature(HostFeature::AVX2)) {
        code.vpbroadcastw(a, a);
    } else {
        if (index < 4) {
            code.pshuflw(a, a, mcl::bit::replicate_element<2, u8>(index));
            code.punpcklqdq(a, a);
        } else {
            code.pshufhw(a, a, mcl::bit::replicate_element<2, u8>(u8(index - 4)));
            code.punpckhqdq(a, a);
        }
    }
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorBroadcastElement32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();
    ASSERT(index < 4);

    const auto [source, result] = UseSourceAndResult(code, ctx, args[0]);
    code.pshufd(result, source, mcl::bit::replicate_element<2, u8>(index));

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorBroadcastElement64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[1].IsImmediate());
    const u8 index = args[1].GetImmediateU8();
    ASSERT(index < 2);

    const auto [source, result] = UseSourceAndResult(code, ctx, args[0]);
    if (code.HasHostFeature(HostFeature::AVX)) {
        code.vpermilpd(result, source, mcl::bit::replicate_element<1, u8>(index));
    } else {
        code.pshufd(result, source, index == 0 ? 0b01'00'01'00 : 0b11'10'11'10);
    }
    ctx.reg_alloc.DefineValue(code, inst, result);
}

template<typename T>
static void EmitVectorCountLeadingZeros(VectorArray<T>& result, const VectorArray<T>& data) {
    for (size_t i = 0; i < result.size(); i++) {
        T element = data[i];

        size_t count = mcl::bitsizeof<T>;
        while (element != 0) {
            element >>= 1;
            --count;
        }

        result[i] = static_cast<T>(count);
    }
}

void EmitX64::EmitVectorCountLeadingZeros8(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::GFNI)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        // Reverse bits:
        code.gf2p8affineqb(data, code.BConst<64>(xword, 0x8040201008040201), 0);
        // Perform a tzcnt:
        // Isolate lowest set bit
        code.pcmpeqb(result, result);
        code.paddb(result, data);
        code.pandn(result, data);
        // Convert lowest set bit into an index
        code.gf2p8affineqb(result, code.BConst<64>(xword, 0xaaccf0ff'00000000), 8);
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp1, code.Const(xword, 0x0101010102020304, 0x0000000000000000));
        code.movdqa(tmp2, tmp1);
        code.pshufb(tmp2, data);
        code.psrlw(data, 4);
        code.pand(data, code.Const(xword, 0x0F0F0F0F0F0F0F0F, 0x0F0F0F0F0F0F0F0F));
        code.pshufb(tmp1, data);
        code.movdqa(data, code.Const(xword, 0x0404040404040404, 0x0404040404040404));
        code.pcmpeqb(data, tmp1);
        code.pand(data, tmp2);
        code.paddb(data, tmp1);
        ctx.reg_alloc.DefineValue(code, inst, data);
    } else {
        EmitOneArgumentFallback(code, ctx, inst, EmitVectorCountLeadingZeros<u8>);
    }
}

void EmitX64::EmitVectorCountLeadingZeros16(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512CD)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        // unpack 16-bit(128-bit) XMM into 32-bit(256-bit) YMM vector
        // then just lzcnt that, narrow all 8 dwords back to 16-bit
        // (vpackusdw is in-lane and would only keep the low 4 results)
        // then subtract 16-bit cuz of the zext32
        /*4*/ code.vpmovzxwd(tmp0.cvt256(), tmp0);
        /*4*/ code.vplzcntd(tmp0.cvt256(), tmp0.cvt256());
        /*4*/ code.vpmovdw(tmp0, tmp0.cvt256());
        /*1*/ code.vpaddw(tmp0, tmp0, code.BConst<16>(xword, 65520));
        /*4*/ code.vzeroupper();
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    } else if (code.HasHostFeature(HostFeature::AVX)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        auto const zeros = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        code.vpsrlw(tmp, data, 1);
        code.vpor(data, data, tmp);
        code.vpsrlw(tmp, data, 2);
        code.vpor(data, data, tmp);
        code.vpsrlw(tmp, data, 4);
        code.vpor(data, data, tmp);
        code.vpsrlw(tmp, data, 8);
        code.vpor(data, data, tmp);
        code.vpcmpeqw(zeros, zeros, zeros);
        code.vpcmpeqw(tmp, tmp, tmp);
        code.vpcmpeqw(zeros, zeros, data);
        code.vpmullw(data, data, code.Const(xword, 0xf0d3f0d3f0d3f0d3, 0xf0d3f0d3f0d3f0d3));
        code.vpsllw(tmp, tmp, 15);
        code.vpsllw(zeros, zeros, 7);
        code.vpsrlw(data, data, 12);
        code.vmovdqa(result, code.Const(xword, 0x0903060a040b0c10, 0x0f080e0207050d01));
        code.vpor(tmp, tmp, zeros);
        code.vpor(data, data, tmp);
        code.vpshufb(result, result, data);
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        auto const zeros = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp, data);
        code.psrlw(tmp, 1);
        code.por(data, tmp);
        code.movdqa(tmp, data);
        code.psrlw(tmp, 2);
        code.por(data, tmp);
        code.movdqa(tmp, data);
        code.psrlw(tmp, 4);
        code.por(data, tmp);
        code.movdqa(tmp, data);
        code.psrlw(tmp, 8);
        code.por(data, tmp);
        code.pcmpeqw(zeros, zeros);
        code.pcmpeqw(tmp, tmp);
        code.pcmpeqw(zeros, data);
        code.pmullw(data, code.Const(xword, 0xf0d3f0d3f0d3f0d3, 0xf0d3f0d3f0d3f0d3));
        code.psllw(tmp, 15);
        code.psllw(zeros, 7);
        code.psrlw(data, 12);
        code.movdqa(result, code.Const(xword, 0x0903060a040b0c10, 0x0f080e0207050d01));
        code.por(tmp, zeros);
        code.por(data, tmp);
        code.pshufb(result, data);
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        EmitOneArgumentFallback(code, ctx, inst, EmitVectorCountLeadingZeros<u16>);
    }
}

void EmitX64::EmitVectorCountLeadingZeros32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512CD)) {
        auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        code.vplzcntd(data, data);
        ctx.reg_alloc.DefineValue(code, inst, data);
    } else {
        // Each lane keeps only its highest set bit, a power of two (or zero, or
        // INT32_MIN) that converts to float exactly: the conversion raises no
        // MXCSR flag and ignores the guest's rounding mode. The earlier tricks
        // converted values with more than 24 significant bits, which raised
        // PE, and the guest saw IXC from an integer instruction.
        auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const temp = ctx.reg_alloc.ScratchXmm(code);
        for (int shift : {1, 2, 4, 8, 16}) {
            code.movdqa(temp, data);
            code.psrld(temp, shift);
            code.por(data, temp);
        }
        code.movdqa(temp, data);
        code.psrld(temp, 1);
        code.pandn(temp, data);  // temp = data & ~(data >> 1)
        code.cvtdq2ps(temp, temp);
        code.psrld(temp, 23);
        code.pand(temp, code.Const(xword, 0x000000FF000000FF, 0x000000FF000000FF));
        code.movdqa(data, code.Const(xword, 0x0000009E0000009E, 0x0000009E0000009E));
        code.psubd(data, temp);  // 158 - exponent; 158 for a zero lane
        code.pminsw(data, code.Const(xword, 0x0000002000000020, 0x0000002000000020));
        ctx.reg_alloc.DefineValue(code, inst, data);
    }
}

void EmitX64::EmitVectorDeinterleaveEven8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const rhs = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(tmp, code.Const(xword, 0x00FF00FF00FF00FF, 0x00FF00FF00FF00FF));
    code.pand(lhs, tmp);
    code.pand(rhs, tmp);
    code.packuswb(lhs, rhs);

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveEven16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const rhs = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const zero = ctx.reg_alloc.ScratchXmm(code);
        code.pxor(zero, zero);

        code.pblendw(lhs, zero, 0b10101010);
        code.pblendw(rhs, zero, 0b10101010);
        code.packusdw(lhs, rhs);
    } else {
        code.pslld(lhs, 16);
        code.psrad(lhs, 16);

        code.pslld(rhs, 16);
        code.psrad(rhs, 16);

        code.packssdw(lhs, rhs);
    }

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveEven32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const rhs = ctx.reg_alloc.UseXmm(code, args[1]);

    code.shufps(lhs, rhs, 0b10001000);

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveEven64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const rhs = ctx.reg_alloc.UseXmm(code, args[1]);

    code.shufpd(lhs, rhs, 0b00);

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveEvenLower8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto const rhs = ctx.reg_alloc.UseXmm(code, args[1]);

        code.punpcklbw(lhs, rhs);
        code.pshufb(lhs, code.Const(xword, 0x0D'09'05'01'0C'08'04'00, 0x8080808080808080));
    } else {
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        auto const rhs = ctx.reg_alloc.UseScratchXmm(code, args[1]);

        code.movdqa(tmp, code.Const(xword, 0x00FF00FF00FF00FF, 0x00FF00FF00FF00FF));
        code.pand(lhs, tmp);
        code.pand(rhs, tmp);
        code.packuswb(lhs, rhs);
        code.pshufd(lhs, lhs, 0b11011000);
        code.movq(lhs, lhs);
    }

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveEvenLower16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto const rhs = ctx.reg_alloc.UseXmm(code, args[1]);

        code.punpcklwd(lhs, rhs);
        code.pshufb(lhs, code.Const(xword, 0x0B0A'0302'0908'0100, 0x8080'8080'8080'8080));
    } else {
        auto const rhs = ctx.reg_alloc.UseScratchXmm(code, args[1]);

        code.pslld(lhs, 16);
        code.psrad(lhs, 16);

        code.pslld(rhs, 16);
        code.psrad(rhs, 16);

        code.packssdw(lhs, rhs);
        code.pshufd(lhs, lhs, 0b11011000);
        code.movq(lhs, lhs);
    }

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveEvenLower32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const rhs = ctx.reg_alloc.UseXmm(code, args[1]);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        // copy bytes 0:3 of rhs to lhs, zero out upper 8 bytes
        code.insertps(lhs, rhs, 0b00011100);
    } else {
        code.unpcklps(lhs, rhs);
        code.movq(lhs, lhs);
    }

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveOdd8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const rhs = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    code.psraw(lhs, 8);
    code.psraw(rhs, 8);
    code.packsswb(lhs, rhs);

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveOdd16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const rhs = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    code.psrad(lhs, 16);
    code.psrad(rhs, 16);
    code.packssdw(lhs, rhs);

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveOdd32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const rhs = ctx.reg_alloc.UseXmm(code, args[1]);

    code.shufps(lhs, rhs, 0b11011101);

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveOdd64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const rhs = ctx.reg_alloc.UseXmm(code, args[1]);

    code.shufpd(lhs, rhs, 0b11);

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveOddLower8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto const rhs = ctx.reg_alloc.UseXmm(code, args[1]);

        code.punpcklbw(lhs, rhs);
        code.pshufb(lhs, code.Const(xword, 0x0F'0B'07'03'0E'0A'06'02, 0x8080808080808080));
    } else {
        auto const rhs = ctx.reg_alloc.UseScratchXmm(code, args[1]);

        code.psraw(lhs, 8);
        code.psraw(rhs, 8);
        code.packsswb(lhs, rhs);
        code.pshufd(lhs, lhs, 0b11011000);
        code.movq(lhs, lhs);
    }

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveOddLower16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto const rhs = ctx.reg_alloc.UseXmm(code, args[1]);

        code.punpcklwd(lhs, rhs);
        code.pshufb(lhs, code.Const(xword, 0x0F0E'0706'0D0C'0504, 0x8080'8080'8080'8080));
    } else {
        auto const rhs = ctx.reg_alloc.UseScratchXmm(code, args[1]);

        code.psrad(lhs, 16);
        code.psrad(rhs, 16);
        code.packssdw(lhs, rhs);
        code.pshufd(lhs, lhs, 0b11011000);
        code.movq(lhs, lhs);
    }

    ctx.reg_alloc.DefineValue(code, inst, lhs);
}

void EmitX64::EmitVectorDeinterleaveOddLower32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const lhs = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const rhs = ctx.reg_alloc.UseScratchXmm(code, args[1]);

        // copy bytes 4:7 of lhs to bytes 0:3 of rhs, zero out upper 8 bytes
        code.insertps(rhs, lhs, 0b01001100);

        ctx.reg_alloc.DefineValue(code, inst, rhs);
    } else {
        auto const lhs = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const rhs = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const zero = ctx.reg_alloc.ScratchXmm(code);

        code.xorps(zero, zero);
        code.unpcklps(lhs, rhs);
        code.unpckhpd(lhs, zero);

        ctx.reg_alloc.DefineValue(code, inst, lhs);
    }
}

void EmitX64::EmitVectorBitwiseSelect(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX | HostFeature::AVX512F | HostFeature::AVX512VL)) {
        // VPTERNLOGD overwrites its first input. Let a dying operand take
        // that position so a still-live mask need not be copied first.
        const auto select = [&](size_t dst, size_t b, size_t c, u8 table) {
            const auto result = ctx.reg_alloc.UseScratchXmm(code, args[dst]);
            const auto lhs = ctx.reg_alloc.UseXmm(code, args[b]);
            const auto rhs = ctx.reg_alloc.UseXmm(code, args[c]);
            code.vpternlogd(result, lhs, rhs, table);
            ctx.reg_alloc.DefineValue(code, inst, result);
        };
        if (ctx.reg_alloc.IsLastUse(args[1]))
            select(1, 0, 2, (Tern::b & Tern::a) | (~Tern::b & Tern::c));
        else if (ctx.reg_alloc.IsLastUse(args[2]))
            select(2, 0, 1, (Tern::b & Tern::c) | (~Tern::b & Tern::a));
        else
            select(0, 1, 2, (Tern::a & Tern::b) | (~Tern::a & Tern::c));
        return;
    }

    const auto mask = ctx.reg_alloc.UseXmm(code, args[0]);
    const auto on_clear = ctx.reg_alloc.UseXmm(code, args[2]);
    if (code.HasHostFeature(HostFeature::AVX)) {
        const auto on_set = ctx.reg_alloc.UseXmm(code, args[1]);
        const auto result = ctx.reg_alloc.ScratchXmm(code);
        code.vandps(result, mask, on_set);
        code.vandnps(xmm0, mask, on_clear);
        code.vorps(result, result, xmm0);
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        const auto result = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        code.pxor(result, on_clear);
        code.pand(result, mask);
        code.pxor(result, on_clear);
        ctx.reg_alloc.DefineValue(code, inst, result);
    }
}

void EmitX64::EmitVectorEor(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pxor);
}

void EmitX64::EmitVectorEqual8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pcmpeqb);
}

void EmitX64::EmitVectorEqual16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pcmpeqw);
}

void EmitX64::EmitVectorEqual32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pcmpeqd);
}

void EmitX64::EmitVectorEqual64(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pcmpeqq);
        return;
    }

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.pcmpeqd(xmm_a, xmm_b);
    code.pshufd(tmp, xmm_a, 0b10110001);
    code.pand(xmm_a, tmp);

    ctx.reg_alloc.DefineValue(code, inst, xmm_a);
}

void EmitX64::EmitVectorEqual128(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);

        code.pcmpeqq(xmm_a, xmm_b);
        code.pshufd(tmp, xmm_a, 0b01001110);
        code.pand(xmm_a, tmp);

        ctx.reg_alloc.DefineValue(code, inst, xmm_a);
    } else {
        auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);

        code.pcmpeqd(xmm_a, xmm_b);
        code.pshufd(tmp, xmm_a, 0b10110001);
        code.pand(xmm_a, tmp);
        code.pshufd(tmp, xmm_a, 0b01001110);
        code.pand(xmm_a, tmp);

        ctx.reg_alloc.DefineValue(code, inst, xmm_a);
    }
}

void EmitX64::EmitVectorExtract(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const u8 position = args[2].GetImmediateU8();
    ASSERT(position % 8 == 0);

    if (position == 0) {
        ctx.reg_alloc.DefineValue(code, inst, args[0]);
        return;
    }

    if (code.HasHostFeature(HostFeature::AVX)) {
        auto const xmm_a = ctx.reg_alloc.UseXmm(code, args[0]);
        const auto [xmm_b, result] = UseSourceAndResult(code, ctx, args[1]);

        code.vpalignr(result, xmm_b, xmm_a, position / 8);
        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }

    if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto const xmm_a = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const xmm_b = ctx.reg_alloc.UseScratchXmm(code, args[1]);

        code.palignr(xmm_b, xmm_a, position / 8);
        ctx.reg_alloc.DefineValue(code, inst, xmm_b);
        return;
    }

    auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const xmm_b = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    code.psrldq(xmm_a, position / 8);
    code.pslldq(xmm_b, (128 - position) / 8);
    code.por(xmm_a, xmm_b);

    ctx.reg_alloc.DefineValue(code, inst, xmm_a);
}

void EmitX64::EmitVectorExtractLower(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    const u8 position = args[2].GetImmediateU8();
    ASSERT(position % 8 == 0);

    if (position != 0) {
        auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);

        code.punpcklqdq(xmm_a, xmm_b);
        code.psrldq(xmm_a, position / 8);
    }
    code.movq(xmm_a, xmm_a);

    ctx.reg_alloc.DefineValue(code, inst, xmm_a);
}

void EmitX64::EmitVectorGreaterS8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pcmpgtb);
}

void EmitX64::EmitVectorGreaterS16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pcmpgtw);
}

void EmitX64::EmitVectorGreaterS32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pcmpgtd);
}

void EmitX64::EmitVectorGreaterS64(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE42)) {
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pcmpgtq);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp2, code.Const(xword, 0x80000000, 0x80000000));
        code.pxor(tmp0, tmp2);
        code.pxor(tmp1, tmp2);
        code.movdqa(tmp2, tmp0);
        code.pcmpeqd(tmp0, tmp1);
        code.pcmpgtd(tmp2, tmp1);
        code.pshufd(tmp1, tmp0, 245);
        code.pshufd(tmp3, tmp2, 160);
        code.pshufd(tmp0, tmp2, 245);
        code.pand(tmp1, tmp3);
        code.por(tmp0, tmp1);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

static void EmitVectorHalvingAddSigned(size_t esize, EmitContext& ctx, IR::Inst* inst, BlockOfCode& code) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(tmp, b);
    code.pand(tmp, a);
    code.pxor(a, b);

    switch (esize) {
    case 8:
        ArithmeticShiftRightByte(ctx, code, a, 1);
        code.paddb(a, tmp);
        break;
    case 16:
        code.psraw(a, 1);
        code.paddw(a, tmp);
        break;
    case 32:
        code.psrad(a, 1);
        code.paddd(a, tmp);
        break;
    }

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorHalvingAddS8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorHalvingAddSigned(8, ctx, inst, code);
}

void EmitX64::EmitVectorHalvingAddS16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorHalvingAddSigned(16, ctx, inst, code);
}

void EmitX64::EmitVectorHalvingAddS32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorHalvingAddSigned(32, ctx, inst, code);
}

static void EmitVectorHalvingAddUnsigned(size_t esize, EmitContext& ctx, IR::Inst* inst, BlockOfCode& code) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(tmp, b);

    switch (esize) {
    case 8:
        code.pavgb(tmp, a);
        code.pxor(a, b);
        code.pand(a, code.Const(xword, 0x0101010101010101, 0x0101010101010101));
        code.psubb(tmp, a);
        break;
    case 16:
        code.pavgw(tmp, a);
        code.pxor(a, b);
        code.pand(a, code.Const(xword, 0x0001000100010001, 0x0001000100010001));
        code.psubw(tmp, a);
        break;
    case 32:
        code.pand(tmp, a);
        code.pxor(a, b);
        code.psrld(a, 1);
        code.paddd(tmp, a);
        break;
    }

    ctx.reg_alloc.DefineValue(code, inst, tmp);
}

void EmitX64::EmitVectorHalvingAddU8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorHalvingAddUnsigned(8, ctx, inst, code);
}

void EmitX64::EmitVectorHalvingAddU16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorHalvingAddUnsigned(16, ctx, inst, code);
}

void EmitX64::EmitVectorHalvingAddU32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorHalvingAddUnsigned(32, ctx, inst, code);
}

static void EmitVectorHalvingSubSigned(size_t esize, EmitContext& ctx, IR::Inst* inst, BlockOfCode& code) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    switch (esize) {
    case 8: {
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp, code.Const(xword, 0x8080808080808080, 0x8080808080808080));
        code.pxor(a, tmp);
        code.pxor(b, tmp);
        code.pavgb(b, a);
        code.psubb(a, b);
        break;
    }
    case 16: {
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp, code.Const(xword, 0x8000800080008000, 0x8000800080008000));
        code.pxor(a, tmp);
        code.pxor(b, tmp);
        code.pavgw(b, a);
        code.psubw(a, b);
        break;
    }
    case 32:
        code.pxor(a, b);
        code.pand(b, a);
        code.psrad(a, 1);
        code.psubd(a, b);
        break;
    }

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorHalvingSubS8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorHalvingSubSigned(8, ctx, inst, code);
}

void EmitX64::EmitVectorHalvingSubS16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorHalvingSubSigned(16, ctx, inst, code);
}

void EmitX64::EmitVectorHalvingSubS32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorHalvingSubSigned(32, ctx, inst, code);
}

static void EmitVectorHalvingSubUnsigned(size_t esize, EmitContext& ctx, IR::Inst* inst, BlockOfCode& code) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    switch (esize) {
    case 8:
        code.pavgb(b, a);
        code.psubb(a, b);
        break;
    case 16:
        code.pavgw(b, a);
        code.psubw(a, b);
        break;
    case 32:
        code.pxor(a, b);
        code.pand(b, a);
        code.psrld(a, 1);
        code.psubd(a, b);
        break;
    }

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorHalvingSubU8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorHalvingSubUnsigned(8, ctx, inst, code);
}

void EmitX64::EmitVectorHalvingSubU16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorHalvingSubUnsigned(16, ctx, inst, code);
}

void EmitX64::EmitVectorHalvingSubU32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorHalvingSubUnsigned(32, ctx, inst, code);
}

static void EmitVectorInterleaveLower(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, int size) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const b = ctx.reg_alloc.UseXmm(code, args[1]);

    switch (size) {
    case 8:
        code.punpcklbw(a, b);
        break;
    case 16:
        code.punpcklwd(a, b);
        break;
    case 32:
        code.punpckldq(a, b);
        break;
    case 64:
        code.punpcklqdq(a, b);
        break;
    }

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorInterleaveLower8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorInterleaveLower(code, ctx, inst, 8);
}

void EmitX64::EmitVectorInterleaveLower16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorInterleaveLower(code, ctx, inst, 16);
}

void EmitX64::EmitVectorInterleaveLower32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorInterleaveLower(code, ctx, inst, 32);
}

void EmitX64::EmitVectorInterleaveLower64(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorInterleaveLower(code, ctx, inst, 64);
}

static void EmitVectorInterleaveUpper(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, int size) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const b = ctx.reg_alloc.UseXmm(code, args[1]);

    switch (size) {
    case 8:
        code.punpckhbw(a, b);
        break;
    case 16:
        code.punpckhwd(a, b);
        break;
    case 32:
        code.punpckhdq(a, b);
        break;
    case 64:
        code.punpckhqdq(a, b);
        break;
    }

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorInterleaveUpper8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorInterleaveUpper(code, ctx, inst, 8);
}

void EmitX64::EmitVectorInterleaveUpper16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorInterleaveUpper(code, ctx, inst, 16);
}

void EmitX64::EmitVectorInterleaveUpper32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorInterleaveUpper(code, ctx, inst, 32);
}

void EmitX64::EmitVectorInterleaveUpper64(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorInterleaveUpper(code, ctx, inst, 64);
}

void EmitX64::EmitVectorLogicalShiftLeft8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const u8 shift_amount = args[1].GetImmediateU8();

    if (shift_amount == 0) {
        // do nothing
    } else if (shift_amount >= 8) {
        code.pxor(result, result);
    } else if (shift_amount == 1) {
        code.paddb(result, result);
    } else if (code.HasHostFeature(HostFeature::GFNI)) {
        const u64 shift_matrix = 0x0102040810204080 >> (shift_amount * 8);
        code.gf2p8affineqb(result, code.Const(xword, shift_matrix, shift_matrix), 0);
    } else {
        const u64 replicand = (0xFFULL << shift_amount) & 0xFF;
        const u64 mask = mcl::bit::replicate_element<u8, u64>(replicand);

        code.psllw(result, shift_amount);
        code.pand(result, code.Const(xword, mask, mask));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorLogicalShiftLeft16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const u8 shift_amount = args[1].GetImmediateU8();

    code.psllw(result, shift_amount);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorLogicalShiftLeft32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const u8 shift_amount = args[1].GetImmediateU8();

    code.pslld(result, shift_amount);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorLogicalShiftLeft64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const u8 shift_amount = args[1].GetImmediateU8();

    code.psllq(result, shift_amount);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorLogicalShiftRight8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const u8 shift_amount = args[1].GetImmediateU8();

    if (shift_amount == 0) {
        // Do nothing
    } else if (shift_amount >= 8) {
        code.pxor(result, result);
    } else if (code.HasHostFeature(HostFeature::GFNI)) {
        const u64 shift_matrix = 0x0102040810204080 << (shift_amount * 8);
        code.gf2p8affineqb(result, code.Const(xword, shift_matrix, shift_matrix), 0);
    } else {
        const u64 replicand = 0xFEULL >> shift_amount;
        const u64 mask = mcl::bit::replicate_element<u8, u64>(replicand);

        code.psrlw(result, shift_amount);
        code.pand(result, code.Const(xword, mask, mask));
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorLogicalShiftRight16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const u8 shift_amount = args[1].GetImmediateU8();

    code.psrlw(result, shift_amount);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorLogicalShiftRight32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const u8 shift_amount = args[1].GetImmediateU8();

    code.psrld(result, shift_amount);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorLogicalShiftRight64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const u8 shift_amount = args[1].GetImmediateU8();

    code.psrlq(result, shift_amount);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorLogicalVShift8(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512BW | HostFeature::GFNI)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const left_shift = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);

        const Xbyak::Opmask negative_mask = k1;
        code.pxor(tmp, tmp);
        code.vpcmpb(negative_mask, left_shift, tmp, CmpInt::LessThan);

        // Reverse bits of negative-shifts
        code.vmovaps(xmm0, code.BConst<64>(xword, 0x8040201008040201));
        code.vgf2p8affineqb(result | negative_mask, result, xmm0, 0);

        // Turn all negative shifts into left-shifts
        code.pabsb(left_shift, left_shift);

        const Xbyak::Opmask valid_index = k2;
        code.vptestnmb(valid_index, left_shift, code.BConst<8>(xword, 0xF8));

        // gf2p8mulb's "x8 + x4 + x3 + x + 1"-polynomial-reduction only applies
        // when the multiplication overflows. Masking away any bits that would have
        // overflowed turns the polynomial-multiplication into regular modulo-multiplication
        code.movdqa(tmp, code.Const(xword, 0x01'03'07'0f'1f'3f'7f'ff, 0));
        code.vpshufb(tmp | valid_index | T_z, tmp, left_shift);
        code.pand(result, tmp);

        // n << 0 == n * 1 | n << 1 == n * 2 | n << 2 == n * 4 | etc
        code.pxor(tmp, tmp);
        code.movsd(tmp, xmm0);
        code.pshufb(tmp, left_shift);

        code.gf2p8mulb(result, tmp);

        // Un-reverse bits of negative-shifts
        code.vgf2p8affineqb(result | negative_mask, result, xmm0, 0);

        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<u8>& result, const VectorArray<u8>& a, const VectorArray<u8>& b) {
            std::transform(a.begin(), a.end(), b.begin(), result.begin(), VShift<u8>);
        });
    }
}

void EmitX64::EmitVectorLogicalVShift16(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512BW)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);

        auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const left_shift = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const right_shift = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);

        code.vmovdqa32(tmp, code.Const(xword, 0x00FF00FF00FF00FF, 0x00FF00FF00FF00FF));
        code.vpxord(right_shift, right_shift, right_shift);
        code.vpsubw(right_shift, right_shift, left_shift);
        code.vpandd(left_shift, left_shift, tmp);
        code.vpandd(right_shift, right_shift, tmp);

        code.vpsllvw(tmp, result, left_shift);
        code.vpsrlvw(result, result, right_shift);
        code.vpord(result, result, tmp);

        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<u16>& result, const VectorArray<u16>& a, const VectorArray<u16>& b) {
            std::transform(a.begin(), a.end(), b.begin(), result.begin(), VShift<u16>);
        });
    }
}

void EmitX64::EmitVectorLogicalVShift32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX2)) {
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        auto const mask = ctx.reg_alloc.ScratchXmm(code);
        // store sign bit of lowest byte of each element of b to select left/right shift later
        code.vpslld(mask, b, u8(32 - 8));
        // sse/avx shifts are only positive, with dedicated left/right forms - shift by lowest byte of abs(b)
        code.vpabsb(b, b);
        code.vpand(b, b, code.BConst<32>(xword, 0xFF));
        // calculate shifts
        code.vpsllvd(result, a, b);
        code.vpsrlvd(a, a, b);
        code.vblendvps(result, result, a, mask);
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp4 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp5 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp6 = ctx.reg_alloc.ScratchXmm(code);
        code.pxor(tmp3, tmp3);
        code.movdqa(tmp2, tmp0);
        code.psubb(tmp3, tmp1);
        code.movdqa(tmp4, tmp2);
        code.movdqa(tmp6, tmp2);
        code.pminub(tmp3, tmp1);
        code.pslld(tmp1, 24);
        code.pand(tmp3, code.Const(xword, 0x000000ff'000000ff, 0x000000ff'000000ff));
        code.psrad(tmp1, 31);
        code.pshuflw(tmp0, tmp3, 254);
        code.pshuflw(tmp5, tmp3, 84);
        code.psrld(tmp4, tmp0);
        code.movdqa(tmp0, tmp2);
        code.psrld(tmp0, tmp5);
        code.punpcklqdq(tmp0, tmp4);
        code.pshufd(tmp4, tmp3, 238);
        code.pslld(tmp3, 23);
        code.paddd(tmp3, code.Const(xword, 0x3F80'00003F80'0000, 0x3F80'00003F80'0000));
        code.pshuflw(tmp5, tmp4, 254);
        code.pshuflw(tmp4, tmp4, 84);
        code.psrld(tmp6, tmp5);
        code.movdqa(tmp5, tmp2);
        code.psrld(tmp5, tmp4);
        code.pshufd(tmp4, tmp2, 245);
        code.punpckhqdq(tmp5, tmp6);
        code.cvttps2dq(tmp3, tmp3);
        code.shufps(tmp0, tmp5, 204);
        code.pmuludq(tmp2, tmp3);
        code.pshufd(tmp3, tmp3, 245);
        code.andps(tmp0, tmp1);
        code.pmuludq(tmp3, tmp4);
        code.pshufd(tmp2, tmp2, 232);
        code.pshufd(tmp3, tmp3, 232);
        code.punpckldq(tmp2, tmp3);
        code.pandn(tmp1, tmp2);
        code.orps(tmp0, tmp1);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorLogicalVShift64(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::AVX2)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        auto const mask = ctx.reg_alloc.ScratchXmm(code);
        // store sign bit of lowest byte of each element of b to select left/right shift later
        code.vpsllq(mask, b, u8(64 - 8));
        // sse/avx shifts are only positive, with dedicated left/right forms - shift by lowest byte of abs(b)
        code.vpabsb(b, b);
        code.vpand(b, b, code.BConst<64>(xword, 0xFF));
        // calculate shifts
        code.vpsllvq(result, a, b);
        code.vpsrlvq(a, a, b);
        code.vblendvpd(result, result, a, mask);
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<u64>& result, const VectorArray<u64>& a, const VectorArray<u64>& b) {
            std::transform(a.begin(), a.end(), b.begin(), result.begin(), VShift<u64>);
        });
    }
}

namespace {

enum class MinMaxOperation {
    Min,
    Max,
};

// Compute the minimum/maximum of two vectors of unsigned 16-bit integers, using only SSE2 instructons.
// The result of the operation is placed in operand a, while b is unmodified.
void FallbackMinMaxU16(BlockOfCode& code, EmitContext& ctx, auto const& a, auto const& b, MinMaxOperation op) {
    if(op == MinMaxOperation::Min) {
        auto const c = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(c, a);
        code.psubusw(c, b);
        code.psubw(a, c);
    } else {
        code.psubusw(a, b);
        code.paddw(a, b);
    }
}

// Compute the minimum/maximum of two vectors of signed 32-bit integers, using only SSE2 instructons.
// The result of the operation is placed in operand a, while b is unmodified.
void FallbackMinMaxS32(BlockOfCode& code, EmitContext& ctx, auto const& a, auto const& b, MinMaxOperation op) {
    auto const c = ctx.reg_alloc.ScratchXmm(code);
    if(op == MinMaxOperation::Min) {
        code.movdqa(c, b);
        code.pcmpgtd(c, a);
    } else {
        code.movdqa(c, a);
        code.pcmpgtd(c, b);
    }

    code.pand(a, c);
    code.pandn(c, b);
    code.por(a, c);
}

// Compute the minimum/maximum of two vectors of unsigned 32-bit integers, using only SSE2 instructons.
// The result of the operation is placed in operand a, while b is unmodified.
void FallbackMinMaxU32(BlockOfCode& code, EmitContext& ctx, auto const& a, auto const& b, MinMaxOperation op) {
    auto const c = ctx.reg_alloc.ScratchXmm(code);
    code.movdqa(c, code.BConst<32>(xword, 0x80000000));

    // bias a and b by XORing their sign bits, then use the signed comparison function
    auto const d = ctx.reg_alloc.ScratchXmm(code);
    if(op == MinMaxOperation::Min) {
        code.movdqa(d, a);
        code.pxor(d, c);
        code.pxor(c, b);
    } else {
        code.movdqa(d, b);
        code.pxor(d, c);
        code.pxor(c, a);
    }
    code.pcmpgtd(c, d);

    code.pand(a, c);
    code.pandn(c, b);
    code.por(a, c);
}
}  // anonymous namespace

void EmitX64::EmitVectorMaxS8(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pmaxsb);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const c = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(c, a);
        code.pcmpgtb(c, b);
        code.pand(a, c);
        code.pandn(c, b);
        code.por(a, c);
        ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorMaxS16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pmaxsw);
}

void EmitX64::EmitVectorMaxS32(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pmaxsd);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp2, tmp0);
        code.pcmpgtd(tmp2, tmp1);
        code.pand(tmp0, tmp2);
        code.pandn(tmp2, tmp1);
        code.por(tmp0, tmp2);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorMaxS64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
        auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
        code.vpmaxsq(xmm_a, xmm_a, xmm_b);
        ctx.reg_alloc.DefineValue(code, inst, xmm_a);
    } else if (code.HasHostFeature(HostFeature::AVX)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
        code.vpcmpgtq(xmm0, y, x);
        code.pblendvb(x, y);
        ctx.reg_alloc.DefineValue(code, inst, x);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp4 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp5 = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp2, code.Const(xword, 0x8000'0000, 0x8000'0000));
        code.movdqa(tmp3, tmp1);
        code.pxor(tmp3, tmp2);
        code.pxor(tmp2, tmp0);
        code.movdqa(tmp4, tmp2);
        code.pcmpeqd(tmp2, tmp3);
        code.pcmpgtd(tmp4, tmp3);
        code.pshufd(tmp2, tmp2, 245);
        code.pshufd(tmp5, tmp4, 160);
        code.pshufd(tmp3, tmp4, 245);
        code.pand(tmp2, tmp5);
        code.por(tmp3, tmp2);
        code.pand(tmp0, tmp3);
        code.pandn(tmp3, tmp1);
        code.por(tmp0, tmp3);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorMaxU8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pmaxub);
}

void EmitX64::EmitVectorMaxU16(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pmaxuw);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseXmm(code, args[1]);
        FallbackMinMaxU16(code, ctx, a, b, MinMaxOperation::Max);
        ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorMaxU32(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pmaxud);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseXmm(code, args[1]);
        FallbackMinMaxU32(code, ctx, a, b, MinMaxOperation::Max);
        ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorMaxU64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
        auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
        code.vpmaxuq(xmm_a, xmm_a, xmm_b);
        ctx.reg_alloc.DefineValue(code, inst, xmm_a);
    } else if (code.HasHostFeature(HostFeature::AVX)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp0 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp1 = ctx.reg_alloc.ScratchXmm(code, HostLoc::XMM0);
        code.vmovdqa(tmp1, code.Const(xword, 0x8000000000000000, 0x8000000000000000));
        code.vpsubq(tmp0, y, tmp1);
        code.vpsubq(tmp1, x, tmp1);
        code.vpcmpgtq(tmp1, tmp0, tmp1);
        code.pblendvb(x, y); // XMM0 is implicit
        ctx.reg_alloc.DefineValue(code, inst, x);
    } else if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp4 = ctx.reg_alloc.ScratchXmm(code);
        auto const tax = ctx.reg_alloc.ScratchGpr(code);
        auto const tdx = ctx.reg_alloc.ScratchGpr(code);
        code.movq(tdx, tmp1);
        code.movq(tax, tmp0);
        code.movhlps(tmp3, tmp0);
        code.cmp(tdx, tax);
        code.movhlps(tmp2, tmp1);
        code.cmovnb(tax, tdx);
        code.movq(tdx, tmp2);
        code.pinsrq(tmp4, tax, 0);
        code.movq(tax, tmp3);
        code.cmp(tdx, tax);
        code.cmovnb(tax, tdx);
        code.pinsrq(tmp4, tax, 1);
        ctx.reg_alloc.DefineValue(code, inst, tmp4);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp4 = ctx.reg_alloc.ScratchXmm(code);
        auto const tax = ctx.reg_alloc.ScratchGpr(code);
        auto const tdx = ctx.reg_alloc.ScratchGpr(code);
        code.movq(tdx, tmp1);
        code.movq(tax, tmp0);
        code.movhlps(tmp3, tmp0);
        code.cmp(tdx, tax);
        code.movhlps(tmp2, tmp1);
        code.cmovnb(tax, tdx);
        code.movq(tdx, tmp2);
        code.movq(tmp4, tax);
        code.movq(tax, tmp3);
        code.cmp(tdx, tax);
        code.cmovnb(tax, tdx);
        code.movq(tmp3, tax);
        code.punpcklqdq(tmp4, tmp3);
        ctx.reg_alloc.DefineValue(code, inst, tmp4);
    }
}

void EmitX64::EmitVectorMinS8(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pminsb);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const c = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(c, b);
        code.pcmpgtb(c, a);
        code.pand(a, c);
        code.pandn(c, b);
        code.por(a, c);
        ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorMinS16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pminsw);
}

void EmitX64::EmitVectorMinS32(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pminsd);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseXmm(code, args[1]);
        FallbackMinMaxS32(code, ctx, a, b, MinMaxOperation::Min);
        ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorMinS64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
        auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
        code.vpminsq(xmm_a, xmm_a, xmm_b);
        ctx.reg_alloc.DefineValue(code, inst, xmm_a);
    } else if (code.HasHostFeature(HostFeature::AVX)) {
        auto const x = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        code.vpcmpgtq(xmm0, y, x);
        code.pblendvb(y, x);
        ctx.reg_alloc.DefineValue(code, inst, y);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp4 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp5 = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp2, code.Const(xword, 0x8000'0000, 0x8000'0000));
        code.movdqa(tmp3, tmp1);
        code.pxor(tmp3, tmp2);
        code.pxor(tmp2, tmp0);
        code.movdqa(tmp4, tmp2);
        code.pcmpeqd(tmp2, tmp3);
        code.pcmpgtd(tmp4, tmp3);
        code.pshufd(tmp3, tmp2, 245);
        code.pshufd(tmp5, tmp4, 160);
        code.pshufd(tmp2, tmp4, 245);
        code.pand(tmp3, tmp5);
        code.por(tmp2, tmp3);
        code.pand(tmp1, tmp2);
        code.pandn(tmp2, tmp0);
        code.por(tmp2, tmp1);
        //code.movdqa(tmp0, tmp2);
        ctx.reg_alloc.DefineValue(code, inst, tmp2);
    }
}

void EmitX64::EmitVectorMinU8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pminub);
}

void EmitX64::EmitVectorMinU16(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pminuw);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseXmm(code, args[1]);
        FallbackMinMaxU16(code, ctx, a, b, MinMaxOperation::Min);
        ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorMinU32(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pminud);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseXmm(code, args[1]);
        FallbackMinMaxU32(code, ctx, a, b, MinMaxOperation::Min);
        ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorMinU64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
        auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
        code.vpminuq(xmm_a, xmm_a, xmm_b);
        ctx.reg_alloc.DefineValue(code, inst, xmm_a);
    } else if (code.HasHostFeature(HostFeature::AVX)) {
        auto const x = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp0 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp1 = ctx.reg_alloc.ScratchXmm(code, HostLoc::XMM0);
        code.vmovdqa(tmp1, code.Const(xword, 0x8000000000000000, 0x8000000000000000));
        code.vpsubq(tmp0, y, tmp1);
        code.vpsubq(tmp1, x, tmp1);
        code.vpcmpgtq(tmp1, tmp0, tmp1);
        code.pblendvb(y, x);
        ctx.reg_alloc.DefineValue(code, inst, y);
    } else if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp4 = ctx.reg_alloc.ScratchXmm(code);
        auto const tax = ctx.reg_alloc.ScratchGpr(code);
        auto const tdx = ctx.reg_alloc.ScratchGpr(code);
        code.movq(tdx, tmp1);
        code.movq(tax, tmp0);
        code.movhlps(tmp3, tmp0);
        code.cmp(tdx, tax);
        code.movhlps(tmp2, tmp1);
        code.cmovbe(tax, tdx);
        code.movq(tdx, tmp2);
        code.pinsrq(tmp4, tax, 0);
        code.movq(tax, tmp3);
        code.cmp(tdx, tax);
        code.cmovbe(tax, tdx);
        code.pinsrq(tmp4, tax, 1);
        ctx.reg_alloc.DefineValue(code, inst, tmp4);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp4 = ctx.reg_alloc.ScratchXmm(code);
        auto const tax = ctx.reg_alloc.ScratchGpr(code);
        auto const tdx = ctx.reg_alloc.ScratchGpr(code);
        code.movq(tdx, tmp1);
        code.movq(tax, tmp0);
        code.movhlps(tmp3, tmp0);
        code.cmp(tdx, tax);
        code.movhlps(tmp2, tmp1);
        code.cmovbe(tax, tdx);
        code.movq(tdx, tmp2);
        code.movq(tmp4, tax);
        code.movq(tax, tmp3);
        code.cmp(tdx, tax);
        code.cmovbe(tax, tdx);
        code.movq(tmp3, tax);
        code.punpcklqdq(tmp4, tmp3);
        ctx.reg_alloc.DefineValue(code, inst, tmp4);
    }
}

void EmitX64::EmitVectorMultiply8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX)) {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        code.vbroadcastss(tmp3, code.Const(dword, 0x00ff'00ff));
        code.vpmullw(tmp2, tmp1, tmp0);
        code.vpandn(tmp0, tmp3, tmp0);
        code.vpand(tmp2, tmp2, tmp3);
        code.vpmaddubsw(tmp0, tmp1, tmp0);
        code.vpsllw(tmp0, tmp0, 8);
        code.vpor(tmp0, tmp2, tmp0);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp4 = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp2, tmp0);
        code.movdqa(tmp3, tmp1);
        code.movdqa(tmp4, code.Const(xword, 0x00FF00FF00FF00FF, 0x00FF00FF00FF00FF));
        code.punpckhbw(tmp2, tmp2);
        code.punpckhbw(tmp3, tmp3);
        code.punpcklbw(tmp0, tmp0);
        code.punpcklbw(tmp1, tmp1);
        code.pmullw(tmp3, tmp2);
        code.pmullw(tmp0, tmp1);
        code.pand(tmp3, tmp4);
        code.pand(tmp0, tmp4);
        code.packuswb(tmp0, tmp3);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorMultiply16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pmullw);
}

void EmitX64::EmitVectorMultiply32(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pmulld);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp, a);
        code.psrlq(a, 32);
        code.pmuludq(tmp, b);
        code.psrlq(b, 32);
        code.pmuludq(a, b);
        code.pshufd(tmp, tmp, 0b00001000);
        code.pshufd(b, a, 0b00001000);
        code.punpckldq(tmp, b);
        ctx.reg_alloc.DefineValue(code, inst, tmp);
    }
}

void EmitX64::EmitVectorMultiply64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512DQ)) {
        auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
        code.vpmullq(xmm_a, xmm_a, xmm_b);
        ctx.reg_alloc.DefineValue(code, inst, xmm_a);
    } else if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseXmm(code, args[1]);
        const Xbyak::Reg64 tmp1 = ctx.reg_alloc.ScratchGpr(code);
        const Xbyak::Reg64 tmp2 = ctx.reg_alloc.ScratchGpr(code);

        code.movq(tmp1, a);
        code.movq(tmp2, b);
        code.imul(tmp2, tmp1);
        code.pextrq(tmp1, a, 1);
        code.movq(a, tmp2);
        code.pextrq(tmp2, b, 1);
        code.imul(tmp1, tmp2);
        code.pinsrq(a, tmp1, 1);

        ctx.reg_alloc.DefineValue(code, inst, a);
    } else {
        auto const a = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp1 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);

        code.movdqa(tmp1, a);
        code.movdqa(tmp2, a);
        code.movdqa(tmp3, b);

        code.psrlq(tmp1, 32);
        code.psrlq(tmp3, 32);

        code.pmuludq(tmp2, b);
        code.pmuludq(tmp3, a);
        code.pmuludq(b, tmp1);

        code.paddq(b, tmp3);
        code.psllq(b, 32);
        code.paddq(tmp2, b);

        ctx.reg_alloc.DefineValue(code, inst, tmp2);
    }
}

void EmitX64::EmitVectorMultiplySignedWiden8(EmitContext&, IR::Inst*) {
    UNREACHABLE();
}

void EmitX64::EmitVectorMultiplySignedWiden16(EmitContext&, IR::Inst*) {
    UNREACHABLE();
}

void EmitX64::EmitVectorMultiplySignedWiden32(EmitContext&, IR::Inst*) {
    UNREACHABLE();
}

void EmitX64::EmitVectorMultiplyUnsignedWiden8(EmitContext&, IR::Inst*) {
    UNREACHABLE();
}

void EmitX64::EmitVectorMultiplyUnsignedWiden16(EmitContext&, IR::Inst*) {
    UNREACHABLE();
}

void EmitX64::EmitVectorMultiplyUnsignedWiden32(EmitContext&, IR::Inst*) {
    UNREACHABLE();
}

// Truncating narrow as one byte shuffle: the low half of each element, upper 64 bits zero.
static void EmitVectorNarrowShuffle(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Argument& source, u64 lower_indices) {
    const Xbyak::Address mask = code.Const(xword, lower_indices, 0x8080808080808080);
    if (code.HasHostFeature(HostFeature::AVX)) {
        auto const a = ctx.reg_alloc.UseXmm(code, source);
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        code.vpshufb(result, a, mask);
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        auto const a = ctx.reg_alloc.UseScratchXmm(code, source);
        code.pshufb(a, mask);
        ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorNarrow16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512BW)) {
        auto const a = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);

        code.vpmovwb(result, a);

        ctx.reg_alloc.DefineValue(code, inst, result);
    } else if (code.HasHostFeature(HostFeature::SSSE3)) {
        EmitVectorNarrowShuffle(code, ctx, inst, args[0], 0x0E0C0A0806040200);
    } else {
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const zeros = ctx.reg_alloc.ScratchXmm(code);

    code.pxor(zeros, zeros);
    code.pand(a, code.Const(xword, 0x00FF00FF00FF00FF, 0x00FF00FF00FF00FF));
    code.packuswb(a, zeros);

    ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorNarrow32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
        auto const a = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        code.vpmovdw(result, a);
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else if (code.HasHostFeature(HostFeature::SSSE3)) {
        EmitVectorNarrowShuffle(code, ctx, inst, args[0], 0x0D0C090805040100);
    } else {
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const zeros = ctx.reg_alloc.ScratchXmm(code);
    code.pxor(zeros, zeros);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pblendw(a, zeros, 0b10101010);
        code.packusdw(a, zeros);
    } else {
        code.pslld(a, 16);
        code.psrad(a, 16);
        code.packssdw(a, zeros);
    }
    ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorNarrow64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
        auto const a = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);

        code.vpmovqd(result, a);

        ctx.reg_alloc.DefineValue(code, inst, result);
    } else if (code.HasHostFeature(HostFeature::SSSE3)) {
        EmitVectorNarrowShuffle(code, ctx, inst, args[0], 0x0B0A090803020100);
    } else {
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const zeros = ctx.reg_alloc.ScratchXmm(code);
        code.pxor(zeros, zeros);
        code.shufps(a, zeros, 0b00001000);
        ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorNot(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        auto const operand = ctx.reg_alloc.UseXmm(code, args[0]);
        code.vpternlogq(result, operand, operand, u8(~Tern::c));
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const xmm_b = ctx.reg_alloc.ScratchXmm(code);
        code.pcmpeqw(xmm_b, xmm_b);
        code.pxor(xmm_a, xmm_b);
        ctx.reg_alloc.DefineValue(code, inst, xmm_a);
    }
}

void EmitX64::EmitVectorOr(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::por);
}

void EmitX64::EmitVectorPairedAddLower8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);
    code.punpcklqdq(xmm_a, xmm_b);
    code.movdqa(tmp, xmm_a);
    code.psllw(xmm_a, 8);
    code.paddw(xmm_a, tmp);
    code.pxor(tmp, tmp);
    code.psrlw(xmm_a, 8);
    code.packuswb(xmm_a, tmp);
    ctx.reg_alloc.DefineValue(code, inst, xmm_a);
}

void EmitX64::EmitVectorPairedAddLower16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.punpcklqdq(xmm_a, xmm_b);
    if (code.HasHostFeature(HostFeature::SSSE3)) {
        code.pxor(tmp, tmp);
        code.phaddw(xmm_a, tmp);
    } else {
        code.movdqa(tmp, xmm_a);
        code.pslld(xmm_a, 16);
        code.paddd(xmm_a, tmp);
        code.pxor(tmp, tmp);
        code.psrad(xmm_a, 16);
        code.packssdw(xmm_a, tmp);  // Note: packusdw is SSE4.1, hence the arithmetic shift above.
    }

    ctx.reg_alloc.DefineValue(code, inst, xmm_a);
}

void EmitX64::EmitVectorPairedAddLower32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.punpcklqdq(xmm_a, xmm_b);
    if (code.HasHostFeature(HostFeature::SSSE3)) {
        code.pxor(tmp, tmp);
        code.phaddd(xmm_a, tmp);
    } else {
        code.movdqa(tmp, xmm_a);
        code.psllq(xmm_a, 32);
        code.paddq(xmm_a, tmp);
        code.psrlq(xmm_a, 32);
        code.pshufd(xmm_a, xmm_a, 0b11011000);
    }

    ctx.reg_alloc.DefineValue(code, inst, xmm_a);
}

void EmitX64::EmitVectorPairedAdd8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    auto const c = ctx.reg_alloc.ScratchXmm(code);
    auto const d = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(c, a);
    code.movdqa(d, b);
    code.psllw(a, 8);
    code.psllw(b, 8);
    code.paddw(a, c);
    code.paddw(b, d);
    code.psrlw(a, 8);
    code.psrlw(b, 8);
    code.packuswb(a, b);

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorPairedAdd16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseXmm(code, args[1]);

        code.phaddw(a, b);

        ctx.reg_alloc.DefineValue(code, inst, a);
    } else {
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const c = ctx.reg_alloc.ScratchXmm(code);
        auto const d = ctx.reg_alloc.ScratchXmm(code);

        code.movdqa(c, a);
        code.movdqa(d, b);
        code.pslld(a, 16);
        code.pslld(b, 16);
        code.paddd(a, c);
        code.paddd(b, d);
        code.psrad(a, 16);
        code.psrad(b, 16);
        code.packssdw(a, b);

        ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorPairedAdd32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseXmm(code, args[1]);

        code.phaddd(a, b);

        ctx.reg_alloc.DefineValue(code, inst, a);
    } else {
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const c = ctx.reg_alloc.ScratchXmm(code);
        auto const d = ctx.reg_alloc.ScratchXmm(code);

        code.movdqa(c, a);
        code.movdqa(d, b);
        code.psllq(a, 32);
        code.psllq(b, 32);
        code.paddq(a, c);
        code.paddq(b, d);
        code.shufps(a, b, 0b11011101);

        ctx.reg_alloc.DefineValue(code, inst, a);
    }
}

void EmitX64::EmitVectorPairedAdd64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const b = ctx.reg_alloc.UseXmm(code, args[1]);
    auto const c = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(c, a);
    code.punpcklqdq(a, b);
    code.punpckhqdq(c, b);
    code.paddq(a, c);

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorPairedAddSignedWiden8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const c = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(c, a);
    code.psllw(a, 8);
    code.psraw(c, 8);
    code.psraw(a, 8);
    code.paddw(a, c);

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorPairedAddSignedWiden16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const c = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(c, a);
    code.pslld(a, 16);
    code.psrad(c, 16);
    code.psrad(a, 16);
    code.paddd(a, c);

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorPairedAddSignedWiden32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
        auto const c = ctx.reg_alloc.ScratchXmm(code);
        code.vpsraq(c, a, 32);
        code.vpsllq(a, a, 32);
        code.vpsraq(a, a, 32);
        code.vpaddq(a, a, c);
    } else {
        auto const tmp1 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const c = ctx.reg_alloc.ScratchXmm(code);

        code.movdqa(c, a);
        code.psllq(a, 32);
        code.movdqa(tmp1, code.Const(xword, 0x80000000'00000000, 0x80000000'00000000));
        code.movdqa(tmp2, tmp1);
        code.pand(tmp1, a);
        code.pand(tmp2, c);
        code.psrlq(a, 32);
        code.psrlq(c, 32);
        code.psrad(tmp1, 31);
        code.psrad(tmp2, 31);
        code.por(a, tmp1);
        code.por(c, tmp2);
        code.paddq(a, c);
    }
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorPairedAddUnsignedWiden8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const c = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(c, a);
    code.psllw(a, 8);
    code.psrlw(c, 8);
    code.psrlw(a, 8);
    code.paddw(a, c);

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorPairedAddUnsignedWiden16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const c = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(c, a);
    code.pslld(a, 16);
    code.psrld(c, 16);
    code.psrld(a, 16);
    code.paddd(a, c);

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorPairedAddUnsignedWiden32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const c = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(c, a);
    code.psllq(a, 32);
    code.psrlq(c, 32);
    code.psrlq(a, 32);
    code.paddq(a, c);

    ctx.reg_alloc.DefineValue(code, inst, a);
}

template<typename T, typename Function>
static void PairedOperation(VectorArray<T>& result, const VectorArray<T>& x, const VectorArray<T>& y, Function fn) {
    const size_t range = x.size() / 2;
    for (size_t i = 0; i < range; i++)
        result[i] = fn(x[2 * i], x[2 * i + 1]);
    for (size_t i = 0; i < range; i++)
        result[range + i] = fn(y[2 * i], y[2 * i + 1]);
}

template<typename T, typename Function>
static void LowerPairedOperation(VectorArray<T>& result, const VectorArray<T>& x, const VectorArray<T>& y, Function fn) {
    const size_t range = x.size() / 4;

    for (size_t i = 0; i < range; i++) {
        result[i] = fn(x[2 * i], x[2 * i + 1]);
    }

    for (size_t i = 0; i < range; i++) {
        result[range + i] = fn(y[2 * i], y[2 * i + 1]);
    }
}

template<typename T>
static void PairedMax(VectorArray<T>& result, const VectorArray<T>& x, const VectorArray<T>& y) {
    PairedOperation(result, x, y, [](auto a, auto b) { return (std::max)(a, b); });
}

template<typename T>
static void LowerPairedMax(VectorArray<T>& result, const VectorArray<T>& x, const VectorArray<T>& y) {
    LowerPairedOperation(result, x, y, [](auto a, auto b) { return (std::max)(a, b); });
}

template<typename T>
static void LowerPairedMin(VectorArray<T>& result, const VectorArray<T>& x, const VectorArray<T>& y) {
    LowerPairedOperation(result, x, y, [](auto a, auto b) { return (std::min)(a, b); });
}

template<typename Function>
static void EmitVectorPairedMinMax8(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Function fn) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(tmp, code.Const(xword, 0x0E'0C'0A'08'06'04'02'00, 0x0F'0D'0B'09'07'05'03'01));
    code.pshufb(x, tmp);
    code.pshufb(y, tmp);
    code.movaps(tmp, x);
    code.shufps(tmp, y, 0b01'00'01'00);
    code.shufps(x, y, 0b11'10'11'10);
    if constexpr (std::is_member_function_pointer_v<Function>) {
        (code.*fn)(x, tmp);
    } else {
        fn(x, tmp);
    }

    ctx.reg_alloc.DefineValue(code, inst, x);
}

template<typename Function>
static void EmitVectorPairedMinMaxLower8(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Function fn) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    code.punpcklqdq(x, y);
    code.pshufb(x, code.Const(xword, 0x0E'0C'0A'08'06'04'02'00, 0x0F'0D'0B'09'07'05'03'01));
    code.movhlps(y, x);
    code.movq(x, x);
    if constexpr (std::is_member_function_pointer_v<Function>) {
        (code.*fn)(x, y);
    } else {
        fn(x, y);
    }
    ctx.reg_alloc.DefineValue(code, inst, x);
}

template<typename Function>
static void EmitVectorPairedMinMax16(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst, Function fn) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    // swap idxs 1 and 2 within 64-bit lanes so that both registers contain [even, odd, even, odd]-indexed pairs of elements
    code.pshuflw(x, x, 0b11'01'10'00);
    code.pshuflw(y, y, 0b11'01'10'00);

    code.pshufhw(x, x, 0b11'01'10'00);
    code.pshufhw(y, y, 0b11'01'10'00);

    // move pairs of even/odd-indexed elements into one register each

    // tmp = x[0, 2], x[4, 6], y[0, 2], y[4, 6]
    code.movaps(tmp, x);
    code.shufps(tmp, y, 0b10'00'10'00);
    // x   = x[1, 3], x[5, 7], y[1, 3], y[5, 7]
    code.shufps(x, y, 0b11'01'11'01);

    if constexpr (std::is_member_function_pointer_v<Function>) {
        (code.*fn)(x, tmp);
    } else {
        fn(x, tmp);
    }

    ctx.reg_alloc.DefineValue(code, inst, x);
}


void EmitX64::EmitVectorPairedMaxS8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);
    code.movdqa(tmp, code.Const(xword, 0x0E'0C'0A'08'06'04'02'00, 0x0F'0D'0B'09'07'05'03'01));
    code.pshufb(x, tmp);
    code.pshufb(y, tmp);
    code.movaps(tmp, x);
    code.shufps(tmp, y, 0b01'00'01'00);
    code.shufps(x, y, 0b11'10'11'10);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pmaxsb(x, tmp);
    } else {
        auto const a = x;
        auto const b = tmp;
        auto const c = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(c, a);
        code.pcmpgtb(c, b);
        code.pand(a, c);
        code.pandn(c, b);
        code.por(a, c);
    }
    ctx.reg_alloc.DefineValue(code, inst, x);
}

void EmitX64::EmitVectorPairedMaxS16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorPairedMinMax16(code, ctx, inst, &Xbyak::CodeGenerator::pmaxsw);
}

void EmitX64::EmitVectorPairedMaxS32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(tmp, x);
    code.shufps(tmp, y, 0b10001000);
    code.shufps(x, y, 0b11011101);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pmaxsd(x, tmp);
    } else {
        FallbackMinMaxS32(code, ctx, x, tmp, MinMaxOperation::Max);
    }

    ctx.reg_alloc.DefineValue(code, inst, x);
}

void EmitX64::EmitVectorPairedMaxU8(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSSE3)) {
        EmitVectorPairedMinMax8(code, ctx, inst, &Xbyak::CodeGenerator::pmaxub);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        auto const constant_00ff = code.Const(xword, 0x00FF00FF00FF00FF, 0x00FF00FF00FF00FF);
        code.movdqa(tmp2, constant_00ff);
        code.movdqa(tmp3, tmp1);
        code.pand(tmp3, tmp2);
        code.pand(tmp2, tmp0);
        code.packuswb(tmp2, tmp3);
        code.psrlw(tmp1, 8);
        code.psrlw(tmp0, 8);
        code.packuswb(tmp0, tmp1);
        code.pmaxub(tmp0, tmp2);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorPairedMaxU16(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorPairedMinMax16(code, ctx, inst, &Xbyak::CodeGenerator::pmaxuw);
    } else {
        EmitVectorPairedMinMax16(code, ctx, inst, [&](const auto& lhs, const auto& rhs) {
            FallbackMinMaxU16(code, ctx, lhs, rhs, MinMaxOperation::Max);
        });
    }
}

void EmitX64::EmitVectorPairedMaxU32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(tmp, x);
    code.shufps(tmp, y, 0b10001000);
    code.shufps(x, y, 0b11011101);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pmaxud(x, tmp);
    } else {
        FallbackMinMaxU32(code, ctx, x, tmp, MinMaxOperation::Max);
    }

    ctx.reg_alloc.DefineValue(code, inst, x);
}

void EmitX64::EmitVectorPairedMinS8(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorPairedMinMax8(code, ctx, inst, &Xbyak::CodeGenerator::pminsb);
    } else {
        EmitVectorPairedMinMax8(code, ctx, inst, [&](const auto& a, const auto& b) {
            auto const c = ctx.reg_alloc.ScratchXmm(code);
            code.movdqa(c, b);
            code.pcmpgtb(c, a);
            code.pand(a, c);
            code.pandn(c, b);
            code.por(a, c);
        });
    }
}

void EmitX64::EmitVectorPairedMinS16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorPairedMinMax16(code, ctx, inst, &Xbyak::CodeGenerator::pminsw);
}

void EmitX64::EmitVectorPairedMinS32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(tmp, x);
    code.shufps(tmp, y, 0b10001000);
    code.shufps(x, y, 0b11011101);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pminsd(x, tmp);
    } else {
        FallbackMinMaxS32(code, ctx, x, tmp, MinMaxOperation::Min);
    }
    ctx.reg_alloc.DefineValue(code, inst, x);
}

void EmitX64::EmitVectorPairedMinU8(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSSE3)) {
        EmitVectorPairedMinMax8(code, ctx, inst, &Xbyak::CodeGenerator::pminub);
    } else {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        auto const constant_00ff = code.Const(xword, 0x00FF00FF00FF00FF, 0x00FF00FF00FF00FF);
        code.movdqa(tmp2, tmp1);
        code.psrlw(tmp2, 8);
        code.movdqa(tmp3, tmp0);
        code.psrlw(tmp3, 8);
        code.packuswb(tmp3, tmp2);
        code.movdqa(tmp2, constant_00ff);
        code.pand(tmp1, tmp2);
        code.pand(tmp0, tmp2);
        code.packuswb(tmp0, tmp1);
        code.pminub(tmp0, tmp3);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorPairedMinU16(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorPairedMinMax16(code, ctx, inst, &Xbyak::CodeGenerator::pminuw);
    } else {
        EmitVectorPairedMinMax16(code, ctx, inst, [&](const auto& lhs, const auto& rhs) {
            FallbackMinMaxU16(code, ctx, lhs, rhs, MinMaxOperation::Min);
        });
    }
}

void EmitX64::EmitVectorPairedMinU32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(tmp, x);
    code.shufps(tmp, y, 0b10001000);
    code.shufps(x, y, 0b11011101);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pminud(x, tmp);
    } else {
        FallbackMinMaxU32(code, ctx, x, tmp, MinMaxOperation::Min);
    }

    ctx.reg_alloc.DefineValue(code, inst, x);
}

void EmitX64::EmitVectorPairedMaxLowerS8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.punpcklqdq(x, y);
        code.pshufb(x, code.Const(xword, 0x0E'0C'0A'08'06'04'02'00, 0x0F'0D'0B'09'07'05'03'01));
        code.movhlps(y, x);
        code.movq(x, x);
        code.pmaxsb(x, y);
    } else {
        auto const c = ctx.reg_alloc.ScratchXmm(code);
        code.punpcklqdq(x, y);
        code.pshufb(x, code.Const(xword, 0x0E'0C'0A'08'06'04'02'00, 0x0F'0D'0B'09'07'05'03'01));
        code.movhlps(y, x);
        code.movq(x, x);
        code.movdqa(c, x);
        code.pcmpgtb(c, y);
        code.pand(x, c);
        code.pandn(c, y);
        code.por(x, c);
    }
    ctx.reg_alloc.DefineValue(code, inst, x);
}

void EmitX64::EmitVectorPairedMaxLowerS16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        // swap idxs 1 and 2 so that both registers contain even then odd-indexed pairs of elements
        code.pshuflw(x, x, 0b11'01'10'00);
        code.pshuflw(y, y, 0b11'01'10'00);
        // move pairs of even/odd-indexed elements into one register each
        // tmp = x[0, 2], y[0, 2], 0s...
        code.movaps(tmp, y);
        code.insertps(tmp, x, 0b01001100);
        // x   = x[1, 3], y[1, 3], 0s...
        code.insertps(x, y, 0b00011100);
        code.pmaxsw(x, tmp);
        ctx.reg_alloc.DefineValue(code, inst, x);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        code.punpcklwd(tmp0, tmp1);
        code.pshufd(tmp1, tmp0, 232);
        code.pshuflw(tmp1, tmp1, 216);
        code.pshufd(tmp0, tmp0, 231);
        code.pshuflw(tmp0, tmp0, 114);
        code.pmaxsw(tmp0, tmp1);
        code.movq(tmp0, tmp0);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorPairedMaxLowerS32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        // tmp = x[1], y[1], 0, 0
        code.movaps(tmp, y);
        code.insertps(tmp, x, 0b01001100);
        // x   = x[0], y[0], 0, 0
        code.insertps(x, y, 0b00011100);
        code.pmaxsd(x, tmp);
        ctx.reg_alloc.DefineValue(code, inst, x);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        code.punpckldq(tmp0, tmp1);
        code.pshufd(tmp1, tmp0, 238);
        code.movdqa(tmp2, tmp0);
        code.pcmpgtd(tmp2, tmp1);
        code.pand(tmp0, tmp2);
        code.pandn(tmp2, tmp1);
        code.por(tmp2, tmp0);
        code.movq(tmp0, tmp2);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorPairedMaxLowerU8(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSSE3)) {
        EmitVectorPairedMinMaxLower8(code, ctx, inst, &Xbyak::CodeGenerator::pmaxub);
        return;
    }

    EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<u8>& result, const VectorArray<u8>& a, const VectorArray<u8>& b) {
        LowerPairedMax(result, a, b);
    });
}

void EmitX64::EmitVectorPairedMaxLowerU16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        // swap idxs 1 and 2 so that both registers contain even then odd-indexed pairs of elements
        code.pshuflw(x, x, 0b11'01'10'00);
        code.pshuflw(y, y, 0b11'01'10'00);
        // move pairs of even/odd-indexed elements into one register each
        // tmp = x[0, 2], y[0, 2], 0s...
        code.movaps(tmp, y);
        code.insertps(tmp, x, 0b01001100);
        // x   = x[1, 3], y[1, 3], 0s...
        code.insertps(x, y, 0b00011100);
        code.pmaxuw(x, tmp);
        ctx.reg_alloc.DefineValue(code, inst, x);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        code.punpcklwd(tmp0, tmp1);
        code.pshufd(tmp1, tmp0, 232);
        code.pshuflw(tmp1, tmp1, 216);
        code.pshufd(tmp0, tmp0, 231);
        code.pshuflw(tmp0, tmp0, 114);
        code.psubusw(tmp0, tmp1);
        code.paddw(tmp0, tmp1);
        code.movq(tmp0, tmp0);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorPairedMaxLowerU32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        // tmp = x[1], y[1], 0, 0
        code.movaps(tmp, y);
        code.insertps(tmp, x, 0b01001100);
        // x   = x[0], y[0], 0, 0
        code.insertps(x, y, 0b00011100);
        code.pmaxud(x, tmp);
        ctx.reg_alloc.DefineValue(code, inst, x);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        code.punpckldq(tmp0, tmp1);
        code.pshufd(tmp1, tmp0, 238);
        code.movdqa(tmp2, code.Const(xword, 0x8000'00008000'0000, 0x8000'00008000'0000));
        code.movdqa(tmp3, tmp0);
        code.pxor(tmp3, tmp2);
        code.pxor(tmp2, tmp1);
        code.pcmpgtd(tmp3, tmp2);
        code.pand(tmp0, tmp3);
        code.pandn(tmp3, tmp1);
        code.por(tmp3, tmp0);
        code.movq(tmp0, tmp3);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorPairedMinLowerS8(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorPairedMinMaxLower8(code, ctx, inst, &Xbyak::CodeGenerator::pminsb);
    } else {
        EmitVectorPairedMinMaxLower8(code, ctx, inst, [&](const auto& a, const auto& b) {
            auto const c = ctx.reg_alloc.ScratchXmm(code);
            code.movdqa(c, b);
            code.pcmpgtb(c, a);
            code.pand(a, c);
            code.pandn(c, b);
            code.por(a, c);
        });
    }
}

void EmitX64::EmitVectorPairedMinLowerS16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        // swap idxs 1 and 2 so that both registers contain even then odd-indexed pairs of elements
        code.pshuflw(x, x, 0b11'01'10'00);
        code.pshuflw(y, y, 0b11'01'10'00);
        // move pairs of even/odd-indexed elements into one register each
        // tmp = x[0, 2], y[0, 2], 0s...
        code.movaps(tmp, y);
        code.insertps(tmp, x, 0b01001100);
        // x   = x[1, 3], y[1, 3], 0s...
        code.insertps(x, y, 0b00011100);
        code.pminsw(x, tmp);
        ctx.reg_alloc.DefineValue(code, inst, x);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        code.punpcklwd(tmp0, tmp1);
        code.pshufd(tmp1, tmp0, 231);
        code.pshuflw(tmp1, tmp1, 114);
        code.pshufd(tmp0, tmp0, 232);
        code.pshuflw(tmp0, tmp0, 216);
        code.pminsw(tmp0, tmp1);
        code.movq(tmp0, tmp0);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorPairedMinLowerS32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        // tmp = x[1], y[1], 0, 0
        code.movaps(tmp, y);
        code.insertps(tmp, x, 0b01001100);
        // x   = x[0], y[0], 0, 0
        code.insertps(x, y, 0b00011100);
        code.pminsd(x, tmp);
        ctx.reg_alloc.DefineValue(code, inst, x);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        code.punpckldq(tmp0, tmp1);
        code.pshufd(tmp1, tmp0, 238);
        code.movdqa(tmp2, tmp0);
        code.pcmpgtd(tmp2, tmp1);
        code.pand(tmp1, tmp2);
        code.pandn(tmp2, tmp0);
        code.por(tmp2, tmp1);
        code.movq(tmp0, tmp2);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorPairedMinLowerU8(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSSE3)) {
        EmitVectorPairedMinMaxLower8(code, ctx, inst, &Xbyak::CodeGenerator::pminub);
        return;
    }

    EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<u8>& result, const VectorArray<u8>& a, const VectorArray<u8>& b) {
        LowerPairedMin(result, a, b);
    });
}

void EmitX64::EmitVectorPairedMinLowerU16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        // swap idxs 1 and 2 so that both registers contain even then odd-indexed pairs of elements
        code.pshuflw(x, x, 0b11'01'10'00);
        code.pshuflw(y, y, 0b11'01'10'00);
        // move pairs of even/odd-indexed elements into one register each
        // tmp = x[0, 2], y[0, 2], 0s...
        code.movaps(tmp, y);
        code.insertps(tmp, x, 0b01001100);
        // x   = x[1, 3], y[1, 3], 0s...
        code.insertps(x, y, 0b00011100);
        code.pminuw(x, tmp);
        ctx.reg_alloc.DefineValue(code, inst, x);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        code.punpcklwd(tmp0, tmp1);
        code.pshufd(tmp1, tmp0, 231);
        code.pshuflw(tmp1, tmp1, 114);
        code.pshufd(tmp0, tmp0, 232);
        code.pshuflw(tmp0, tmp0, 216);
        code.movdqa(tmp2, tmp1);
        code.psubusw(tmp2, tmp0);
        code.psubw(tmp1, tmp2);
        code.movq(tmp0, tmp1);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

void EmitX64::EmitVectorPairedMinLowerU32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        // tmp = x[1], y[1], 0, 0
        code.movaps(tmp, y);
        code.insertps(tmp, x, 0b01001100);
        // x   = x[0], y[0], 0, 0
        code.insertps(x, y, 0b00011100);
        code.pminud(x, tmp);
        ctx.reg_alloc.DefineValue(code, inst, x);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        code.punpckldq(tmp0, tmp1);
        code.pshufd(tmp1, tmp0, 238);
        code.movdqa(tmp2, code.Const(xword, 0x8000'00008000'0000, 0x8000'00008000'0000));
        code.movdqa(tmp3, tmp0);
        code.pxor(tmp3, tmp2);
        code.pxor(tmp2, tmp1);
        code.pcmpgtd(tmp3, tmp2);
        code.pand(tmp1, tmp3);
        code.pandn(tmp3, tmp0);
        code.por(tmp3, tmp1);
        code.movq(tmp0, tmp3);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    }
}

template<typename D, typename T>
static D PolynomialMultiply(T lhs, T rhs) {
    constexpr size_t bit_size = mcl::bitsizeof<T>;
    const std::bitset<bit_size> operand(lhs);
    D res = 0;
    for (size_t i = 0; i < bit_size; i++)
        if (operand[i])
            res ^= rhs << i;
    return res;
}

void EmitX64::EmitVectorPolynomialMultiply8(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        auto const alternate = ctx.reg_alloc.ScratchXmm(code);
        auto const mask = ctx.reg_alloc.ScratchXmm(code);
        const Xbyak::Reg32 counter = ctx.reg_alloc.ScratchGpr(code).cvt32();

        Xbyak::Label loop;

        code.pxor(result, result);
        code.movdqa(mask, code.Const(xword, 0x0101010101010101, 0x0101010101010101));
        code.mov(counter, 8);

        code.L(loop);
        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpand(xmm0, xmm_b, mask);
            code.vpxor(alternate, result, xmm_a);
        } else {
            code.movdqa(xmm0, xmm_b);
            code.movdqa(alternate, result);
            code.pand(xmm0, mask);
            code.pxor(alternate, xmm_a);
        }
        code.pcmpeqb(xmm0, mask);
        code.paddb(mask, mask);
        code.paddb(xmm_a, xmm_a);
        code.pblendvb(result, alternate);
        code.sub(counter, 1);
        code.jnz(loop);

        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }

    EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<u8>& result, const VectorArray<u8>& a, const VectorArray<u8>& b) {
        std::transform(a.begin(), a.end(), b.begin(), result.begin(), PolynomialMultiply<u8, u8>);
    });
}

void EmitX64::EmitVectorPolynomialMultiplyLong8(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const xmm_b = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        auto const alternate = ctx.reg_alloc.ScratchXmm(code);
        auto const mask = ctx.reg_alloc.ScratchXmm(code);
        const Xbyak::Reg32 counter = ctx.reg_alloc.ScratchGpr(code).cvt32();

        Xbyak::Label loop;

        code.pmovzxbw(xmm_a, xmm_a);
        code.pmovzxbw(xmm_b, xmm_b);
        code.pxor(result, result);
        code.movdqa(mask, code.Const(xword, 0x0001000100010001, 0x0001000100010001));
        code.mov(counter, 8);

        code.L(loop);
        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpand(xmm0, xmm_b, mask);
            code.vpxor(alternate, result, xmm_a);
        } else {
            code.movdqa(xmm0, xmm_b);
            code.movdqa(alternate, result);
            code.pand(xmm0, mask);
            code.pxor(alternate, xmm_a);
        }
        code.pcmpeqw(xmm0, mask);
        code.paddw(mask, mask);
        code.paddw(xmm_a, xmm_a);
        code.pblendvb(result, alternate);
        code.sub(counter, 1);
        code.jnz(loop);

        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }

    EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<u16>& result, const VectorArray<u8>& a, const VectorArray<u8>& b) {
        for (size_t i = 0; i < result.size(); i++) {
            result[i] = PolynomialMultiply<u16, u8>(a[i], b[i]);
        }
    });
}

void EmitX64::EmitVectorPolynomialMultiplyLong64(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::PCLMULQDQ)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const xmm_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const xmm_b = ctx.reg_alloc.UseXmm(code, args[1]);

        code.pclmulqdq(xmm_a, xmm_b, 0x00);

        ctx.reg_alloc.DefineValue(code, inst, xmm_a);
        return;
    }

    EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<u64>& result, const VectorArray<u64>& a, const VectorArray<u64>& b) {
        const auto handle_high_bits = [](u64 lhs, u64 rhs) {
            constexpr size_t bit_size = mcl::bitsizeof<u64>;
            u64 result = 0;

            for (size_t i = 1; i < bit_size; i++) {
                if (mcl::bit::get_bit(i, lhs)) {
                    result ^= rhs >> (bit_size - i);
                }
            }

            return result;
        };

        result[0] = PolynomialMultiply<u64, u64>(a[0], b[0]);
        result[1] = handle_high_bits(a[0], b[0]);
    });
}

void EmitX64::EmitVectorPopulationCount(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::AVX512VL | HostFeature::AVX512BITALG)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);
        auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);

        code.vpopcntb(data, data);

        ctx.reg_alloc.DefineValue(code, inst, data);
        return;
    }

    if (code.HasHostFeature(HostFeature::SSSE3)) {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);

        auto const low_a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const high_a = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp1 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);

        code.movdqa(high_a, low_a);
        code.psrlw(high_a, 4);
        code.movdqa(tmp1, code.Const(xword, 0x0F0F0F0F0F0F0F0F, 0x0F0F0F0F0F0F0F0F));
        code.pand(high_a, tmp1);  // High nibbles
        code.pand(low_a, tmp1);   // Low nibbles

        code.movdqa(tmp1, code.Const(xword, 0x0302020102010100, 0x0403030203020201));
        code.movdqa(tmp2, tmp1);
        code.pshufb(tmp1, low_a);
        code.pshufb(tmp2, high_a);

        code.paddb(tmp1, tmp2);

        ctx.reg_alloc.DefineValue(code, inst, tmp1);
        return;
    }

    EmitOneArgumentFallback(code, ctx, inst, [](VectorArray<u8>& result, const VectorArray<u8>& a) {
        std::transform(a.begin(), a.end(), result.begin(), [](u8 val) {
            return static_cast<u8>(std::popcount(val));
        });
    });
}

void EmitX64::EmitVectorReverseBits(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    if (code.HasHostFeature(HostFeature::GFNI)) {
        code.gf2p8affineqb(data, code.Const(xword, 0x8040201008040201, 0x8040201008040201), 0);
    } else {
        auto const high_nibble_reg = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(high_nibble_reg, code.Const(xword, 0xF0F0F0F0F0F0F0F0, 0xF0F0F0F0F0F0F0F0));
        code.pand(high_nibble_reg, data);
        code.pxor(data, high_nibble_reg);
        code.psrld(high_nibble_reg, 4);

        if (code.HasHostFeature(HostFeature::SSSE3)) {
            // High lookup
            auto const high_reversed_reg = ctx.reg_alloc.ScratchXmm(code);
            code.movdqa(high_reversed_reg, code.Const(xword, 0xE060A020C0408000, 0xF070B030D0509010));
            code.pshufb(high_reversed_reg, data);

            // Low lookup (low nibble equivalent of the above)
            code.movdqa(data, code.Const(xword, 0x0E060A020C040800, 0x0F070B030D050901));
            code.pshufb(data, high_nibble_reg);
            code.por(data, high_reversed_reg);
        } else {
            code.pslld(data, 4);
            code.por(data, high_nibble_reg);

            code.movdqa(high_nibble_reg, code.Const(xword, 0xCCCCCCCCCCCCCCCC, 0xCCCCCCCCCCCCCCCC));
            code.pand(high_nibble_reg, data);
            code.pxor(data, high_nibble_reg);
            code.psrld(high_nibble_reg, 2);
            code.pslld(data, 2);
            code.por(data, high_nibble_reg);

            code.movdqa(high_nibble_reg, code.Const(xword, 0xAAAAAAAAAAAAAAAA, 0xAAAAAAAAAAAAAAAA));
            code.pand(high_nibble_reg, data);
            code.pxor(data, high_nibble_reg);
            code.psrld(high_nibble_reg, 1);
            code.paddd(data, data);
            code.por(data, high_nibble_reg);
        }
    }

    ctx.reg_alloc.DefineValue(code, inst, data);
}

void EmitX64::EmitVectorReverseElementsInHalfGroups8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    code.movdqa(tmp, data);
    code.psllw(tmp, 8);
    code.psrlw(data, 8);
    code.por(data, tmp);

    ctx.reg_alloc.DefineValue(code, inst, data);
}

void EmitX64::EmitVectorReverseElementsInWordGroups8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    if (code.HasHostFeature(HostFeature::AVX)) {
        code.vpshufb(data, data, code.Const(xword, 0x0405060700010203, 0x0c0d0e0f08090a0b));
    } else if (code.HasHostFeature(HostFeature::SSSE3)) {
        code.pshufb(data, code.Const(xword, 0x0405060700010203, 0x0c0d0e0f08090a0b));
    } else {
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp, data);
        code.psllw(tmp, 8);
        code.psrlw(data, 8);
        code.por(data, tmp);
        code.pshuflw(data, data, 0b10110001);
        code.pshufhw(data, data, 0b10110001);
    }
    ctx.reg_alloc.DefineValue(code, inst, data);
}

void EmitX64::EmitVectorReverseElementsInWordGroups16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    code.pshuflw(data, data, 0b10110001);
    code.pshufhw(data, data, 0b10110001);
    ctx.reg_alloc.DefineValue(code, inst, data);
}

void EmitX64::EmitVectorReverseElementsInLongGroups8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    if (code.HasHostFeature(HostFeature::AVX)) {
        code.vpshufb(data, data, code.Const(xword, 0x0001020304050607, 0x08090a0b0c0d0e0f));
    } else if (code.HasHostFeature(HostFeature::SSSE3)) {
        code.pshufb(data, code.Const(xword, 0x0001020304050607, 0x08090a0b0c0d0e0f));
    } else {
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp, data);
        code.psllw(tmp, 8);
        code.psrlw(data, 8);
        code.por(data, tmp);
        code.pshuflw(data, data, 0b00011011);
        code.pshufhw(data, data, 0b00011011);
    }
    ctx.reg_alloc.DefineValue(code, inst, data);
}

void EmitX64::EmitVectorReverseElementsInLongGroups16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    code.pshuflw(data, data, 0b00011011);
    code.pshufhw(data, data, 0b00011011);

    ctx.reg_alloc.DefineValue(code, inst, data);
}

void EmitX64::EmitVectorReverseElementsInLongGroups32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    // Swap the 32-bit elements of each 64-bit half: lanes 1, 0, 3, 2.
    const auto [source, result] = UseSourceAndResult(code, ctx, args[0]);
    code.pshufd(result, source, 0b10'11'00'01);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorReduceAdd8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const temp = xmm0;

    // Add upper elements to lower elements
    code.pshufd(temp, data, 0b01'00'11'10);
    code.paddb(data, temp);

    // Add adjacent 8-bit values into 64-bit lanes
    code.pxor(temp, temp);
    code.psadbw(data, temp);

    // Zero-extend lower 8-bits
    code.pslldq(data, 15);
    code.psrldq(data, 15);

    ctx.reg_alloc.DefineValue(code, inst, data);
}

// Replicate the sum in every dword. Two ordinary shuffles and adds avoid
// multi-uop horizontal adds on common x86 CPUs and work on SSE2 as well.
static void SumDwords(BlockOfCode& code, Xbyak::Xmm data) {
    code.pshufd(xmm0, data, 0b01'00'11'10);
    code.paddd(data, xmm0);
    code.pshufd(xmm0, data, 0b10'11'00'01);
    code.paddd(data, xmm0);
}

void EmitX64::EmitVectorReduceAdd16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    // Fold adjacent pairs into signed dwords. Their low 16 sum bits
    // are independent of the sign extension, including modular overflow.
    code.pmaddwd(data, code.BConst<16>(xword, 1));
    SumDwords(code, data);
    code.pand(data, code.Const(xword, 0xffff, 0));
    ctx.reg_alloc.DefineValue(code, inst, data);
}

void EmitX64::EmitVectorReduceAdd32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    SumDwords(code, data);
    code.psrldq(data, 12);
    ctx.reg_alloc.DefineValue(code, inst, data);
}

void EmitX64::EmitVectorReduceAdd64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const temp = xmm0;

    // Add upper elements to lower elements
    code.pshufd(temp, data, 0b01'00'11'10);
    code.paddq(data, temp);

    // Zero-extend lower 64-bits
    code.movq(data, data);

    ctx.reg_alloc.DefineValue(code, inst, data);
}

void EmitX64::EmitVectorRotateWholeVectorRight(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const operand = ctx.reg_alloc.UseXmm(code, args[0]);
    auto const result = ctx.reg_alloc.ScratchXmm(code);
    const u8 shift_amount = args[1].GetImmediateU8();
    ASSERT(shift_amount % 32 == 0);
    const u8 shuffle_imm = std::rotr<u8>(0b11100100, shift_amount / 32 * 2);

    code.pshufd(result, operand, shuffle_imm);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

static void EmitVectorRoundingHalvingAddSigned(size_t esize, EmitContext& ctx, IR::Inst* inst, BlockOfCode& code) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    switch (esize) {
    case 8: {
        auto const vec_128 = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(vec_128, code.Const(xword, 0x8080808080808080, 0x8080808080808080));

        code.paddb(a, vec_128);
        code.paddb(b, vec_128);
        code.pavgb(a, b);
        code.paddb(a, vec_128);
        break;
    }
    case 16: {
        auto const vec_32768 = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(vec_32768, code.Const(xword, 0x8000800080008000, 0x8000800080008000));

        code.paddw(a, vec_32768);
        code.paddw(b, vec_32768);
        code.pavgw(a, b);
        code.paddw(a, vec_32768);
        break;
    }
    case 32: {
        auto const tmp1 = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp1, a);

        code.por(a, b);
        code.psrad(tmp1, 1);
        code.psrad(b, 1);
        code.pslld(a, 31);
        code.paddd(b, tmp1);
        code.psrld(a, 31);
        code.paddd(a, b);
        break;
    }
    }

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorRoundingHalvingAddS8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorRoundingHalvingAddSigned(8, ctx, inst, code);
}

void EmitX64::EmitVectorRoundingHalvingAddS16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorRoundingHalvingAddSigned(16, ctx, inst, code);
}

void EmitX64::EmitVectorRoundingHalvingAddS32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorRoundingHalvingAddSigned(32, ctx, inst, code);
}

static void EmitVectorRoundingHalvingAddUnsigned(size_t esize, EmitContext& ctx, IR::Inst* inst, BlockOfCode& code) {
    switch (esize) {
    case 8:
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pavgb);
        return;
    case 16:
        EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::pavgw);
        return;
    case 32: {
        auto args = ctx.reg_alloc.GetArgumentInfo(inst);

        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const b = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp1 = ctx.reg_alloc.ScratchXmm(code);

        code.movdqa(tmp1, a);

        code.por(a, b);
        code.psrld(tmp1, 1);
        code.psrld(b, 1);
        code.pslld(a, 31);
        code.paddd(b, tmp1);
        code.psrld(a, 31);
        code.paddd(a, b);

        ctx.reg_alloc.DefineValue(code, inst, a);
        break;
    }
    }
}

void EmitX64::EmitVectorRoundingHalvingAddU8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorRoundingHalvingAddUnsigned(8, ctx, inst, code);
}

void EmitX64::EmitVectorRoundingHalvingAddU16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorRoundingHalvingAddUnsigned(16, ctx, inst, code);
}

void EmitX64::EmitVectorRoundingHalvingAddU32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorRoundingHalvingAddUnsigned(32, ctx, inst, code);
}

template<typename T, typename U>
static void RoundingShiftLeft(VectorArray<T>& out, const VectorArray<T>& lhs, const VectorArray<U>& rhs) {
    using signed_type = std::make_signed_t<T>;
    using unsigned_type = std::make_unsigned_t<T>;
    constexpr auto bit_size = s64(mcl::bitsizeof<T>);
    for (size_t i = 0; i < out.size(); i++) {
        const s64 extended_shift = s64(mcl::bit::sign_extend<8, u64>(rhs[i] & 0xFF));
        if (extended_shift >= 0) {
            if (extended_shift >= bit_size) {
                out[i] = 0;
            } else {
                out[i] = T(unsigned_type(lhs[i]) << extended_shift);
            }
        } else {
            if ((std::is_unsigned_v<T> && extended_shift < -bit_size) || (std::is_signed_v<T> && extended_shift <= -bit_size)) {
                out[i] = 0;
            } else {
                const s64 shift_value = -extended_shift - 1;
                const T shifted = (lhs[i] & (signed_type(1) << shift_value)) >> shift_value;
                if (extended_shift == -bit_size) {
                    out[i] = shifted;
                } else {
                    out[i] = (lhs[i] >> -extended_shift) + shifted;
                }
            }
        }
    }
}

// The low count byte c is the left shift distance, or 256-n for a right
// shift by n. Its complement in that byte is then n-1. Only one direction
// can contribute because the other distance is at least 128.
// For right shifts keep the last discarded bit in y = data >> (n-1),
// then round using ceil(y/2) = y - floor(y/2). Even a sign-filled -1
// rounds to zero. Both count and mask are scratch registers.
template<size_t esize, bool is_signed>
static void EmitRoundingShiftLanes(BlockOfCode& code, const Xbyak::Xmm& data, const Xbyak::Xmm& count,
                                   const Xbyak::Xmm& mask, const Xbyak::Xmm& result, const Xbyak::Xmm& right) {
    code.vpxor(right, count, mask);
    if constexpr (esize == 16) {
        code.vpsllvw(result, data, count);
        if constexpr (is_signed) {
            code.vpsravw(right, data, right);
            code.vpsraw(count, right, 1);
        } else {
            code.vpsrlvw(right, data, right);
            code.vpsrlw(count, right, 1);
        }
        code.vpsubw(right, right, count);
    } else if constexpr (esize == 32) {
        code.vpsllvd(result, data, count);
        if constexpr (is_signed) {
            code.vpsravd(right, data, right);
            code.vpsrad(count, right, 1);
        } else {
            code.vpsrlvd(right, data, right);
            code.vpsrld(count, right, 1);
        }
        code.vpsubd(right, right, count);
    } else {
        static_assert(esize == 64);
        code.vpsllvq(result, data, count);
        if constexpr (!is_signed) {
            code.vpsrlvq(right, data, right);
            code.vpsrlq(count, right, 1);
            code.vpsubq(right, right, count);
        } else if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
            code.vpsravq(right, data, right);
            code.vpsraq(count, right, 1);
            code.vpsubq(right, right, count);
        } else {
            // AVX2 has no arithmetic qword shift. For negative data,
            // ~y = (~data) >> (n-1) and ceil(y/2) = -ceil((~y)/2).
            code.vpxor(count, count, count);
            code.vpcmpgtq(count, count, data);
            code.vpxor(mask, data, count);
            code.vpsrlvq(right, mask, right);
            code.vpsrlq(mask, right, 1);
            code.vpsubq(right, right, mask);
            code.vpxor(right, right, count);
            code.vpsubq(right, right, count);
        }
    }
    code.vpor(result, result, right);
}

template<typename T>
static void EmitRoundingShiftLeft(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    constexpr size_t esize = mcl::bitsizeof<T>;
    constexpr bool is_signed = std::is_signed_v<T>;
    if (!code.HasHostFeature(HostFeature::AVX2)) {
        EmitTwoArgumentFallback(code, ctx, inst, [](VectorArray<T>& result, const VectorArray<T>& lhs,
                                                   const VectorArray<std::make_signed_t<T>>& rhs) {
            RoundingShiftLeft(result, lhs, rhs);
        });
        return;
    }

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto data = ctx.reg_alloc.UseXmm(code, args[0]);
    const auto shifts = ctx.reg_alloc.UseXmm(code, args[1]);
    const auto count = ctx.reg_alloc.ScratchXmm(code);
    const auto mask = ctx.reg_alloc.ScratchXmm(code);
    const auto result = ctx.reg_alloc.ScratchXmm(code);
    const auto right = ctx.reg_alloc.ScratchXmm(code);

    if constexpr (esize >= 32) {
        code.vmovdqa(mask, code.BConst<esize>(xword, 0xff));
        code.vpand(count, shifts, mask);
        EmitRoundingShiftLanes<esize, is_signed>(code, data, count, mask, result, right);
    } else if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512BW)) {
        if constexpr (esize == 16) {
            code.vmovdqa(mask, code.BConst<16>(xword, 0xff));
            code.vpand(count, shifts, mask);
            EmitRoundingShiftLanes<16, is_signed>(code, data, count, mask, result, right);
        } else {
            const auto wide = ctx.reg_alloc.ScratchXmm(code).cvt256();
            if constexpr (is_signed)
                code.vpmovsxbw(wide, data);
            else
                code.vpmovzxbw(wide, data);
            code.vpmovzxbw(count.cvt256(), shifts);
            code.vpcmpeqw(mask.cvt256(), mask.cvt256(), mask.cvt256());
            code.vpsrlw(mask.cvt256(), mask.cvt256(), 8);
            EmitRoundingShiftLanes<16, is_signed>(code, wide, count.cvt256(), mask.cvt256(), result.cvt256(), right.cvt256());
            code.vpmovwb(result, result.cvt256());
            code.vzeroupper();
        }
    } else {
        // AVX2 shifts dwords. Widen eight lanes at a time, then truncate
        // the wrapping left shifts before packing the results back together.
        const auto wide = ctx.reg_alloc.ScratchXmm(code).cvt256();
        const auto amounts = count.cvt256();
        const auto low_byte = mask.cvt256();
        const auto low = result.cvt256();
        const auto tmp = right.cvt256();
        code.vpcmpeqd(low_byte, low_byte, low_byte);
        code.vpsrld(low_byte, low_byte, 24);
        if constexpr (esize == 16) {
            if constexpr (is_signed)
                code.vpmovsxwd(wide, data);
            else
                code.vpmovzxwd(wide, data);
            code.vpmovzxwd(amounts, shifts);
            code.vpand(amounts, amounts, low_byte);
            EmitRoundingShiftLanes<32, is_signed>(code, wide, amounts, low_byte, low, tmp);
            code.vpslld(low, low, 16);
            code.vpsrad(low, low, 16);
            code.vextracti128(right, low, 1);
            code.vpackssdw(result, result, right);
        } else {
            const auto high = ctx.reg_alloc.ScratchXmm(code).cvt256();
            const auto shift_bytes = [&](const Xbyak::Xmm& values, const Xbyak::Xmm& counts, const Xbyak::Ymm& out) {
                if constexpr (is_signed)
                    code.vpmovsxbd(wide, values);
                else
                    code.vpmovzxbd(wide, values);
                code.vpmovzxbd(amounts, counts);
                EmitRoundingShiftLanes<32, is_signed>(code, wide, amounts, low_byte, out, tmp);
                code.vpand(out, out, low_byte);
            };
            shift_bytes(data, shifts, low);
            code.vpsrldq(wide.cvt128(), data, 8);
            code.vpsrldq(count, shifts, 8);
            shift_bytes(wide.cvt128(), count, high);
            // PACKUSDW works within 128-bit halves. Swap the middle
            // qwords to put the lanes back in guest order.
            code.vpackusdw(low, low, high);
            code.vpermq(low, low, 0xd8);
            code.vextracti128(right, low, 1);
            code.vpackuswb(result, result, right);
        }
        code.vzeroupper();
    }
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorRoundingShiftLeftS8(EmitContext& ctx, IR::Inst* inst) {
    EmitRoundingShiftLeft<s8>(code, ctx, inst);
}

void EmitX64::EmitVectorRoundingShiftLeftS16(EmitContext& ctx, IR::Inst* inst) {
    EmitRoundingShiftLeft<s16>(code, ctx, inst);
}

void EmitX64::EmitVectorRoundingShiftLeftS32(EmitContext& ctx, IR::Inst* inst) {
    EmitRoundingShiftLeft<s32>(code, ctx, inst);
}

void EmitX64::EmitVectorRoundingShiftLeftS64(EmitContext& ctx, IR::Inst* inst) {
    EmitRoundingShiftLeft<s64>(code, ctx, inst);
}

void EmitX64::EmitVectorRoundingShiftLeftU8(EmitContext& ctx, IR::Inst* inst) {
    EmitRoundingShiftLeft<u8>(code, ctx, inst);
}

void EmitX64::EmitVectorRoundingShiftLeftU16(EmitContext& ctx, IR::Inst* inst) {
    EmitRoundingShiftLeft<u16>(code, ctx, inst);
}

void EmitX64::EmitVectorRoundingShiftLeftU32(EmitContext& ctx, IR::Inst* inst) {
    EmitRoundingShiftLeft<u32>(code, ctx, inst);
}

void EmitX64::EmitVectorRoundingShiftLeftU64(EmitContext& ctx, IR::Inst* inst) {
    EmitRoundingShiftLeft<u64>(code, ctx, inst);
}

void EmitX64::EmitVectorSignExtend8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        code.pmovsxbw(a, a);
        ctx.reg_alloc.DefineValue(code, inst, a);
    } else {
        auto const a = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        code.pxor(result, result);
        code.punpcklbw(result, a);
        code.psraw(result, 8);
        ctx.reg_alloc.DefineValue(code, inst, result);
    }
}

void EmitX64::EmitVectorSignExtend16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        code.pmovsxwd(a, a);
        ctx.reg_alloc.DefineValue(code, inst, a);
    } else {
        auto const a = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        code.pxor(result, result);
        code.punpcklwd(result, a);
        code.psrad(result, 16);
        ctx.reg_alloc.DefineValue(code, inst, result);
    }
}

void EmitX64::EmitVectorSignExtend32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pmovsxdq(a, a);
    } else {
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);

        code.movaps(tmp, a);
        code.psrad(tmp, 31);
        code.punpckldq(a, tmp);
    }

    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorSignExtend64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const Xbyak::Reg64 gpr_tmp = ctx.reg_alloc.ScratchGpr(code);

    code.movq(gpr_tmp, data);
    code.sar(gpr_tmp, 63);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pinsrq(data, gpr_tmp, 1);
    } else {
        auto const xmm_tmp = ctx.reg_alloc.ScratchXmm(code);

        code.movq(xmm_tmp, gpr_tmp);
        code.punpcklqdq(data, xmm_tmp);
    }

    ctx.reg_alloc.DefineValue(code, inst, data);
}

static void EmitVectorSignedAbsoluteDifference(size_t esize, EmitContext& ctx, IR::Inst* inst, BlockOfCode& code) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    // only signed 16-bit min/max are available below SSE4.1
    if (code.HasHostFeature(HostFeature::SSE41) || esize == 16) {
        code.movdqa(tmp, x);

        switch (esize) {
        case 8:
            code.pminsb(tmp, y);
            code.pmaxsb(x, y);
            code.psubb(x, tmp);
            break;
        case 16:
            code.pminsw(tmp, y);
            code.pmaxsw(x, y);
            code.psubw(x, tmp);
            break;
        case 32:
            code.pminsd(tmp, y);
            code.pmaxsd(x, y);
            code.psubd(x, tmp);
            break;
        default:
            UNREACHABLE();
        }
    } else {
        code.movdqa(tmp, y);

        switch (esize) {
        case 8:
            code.pcmpgtb(tmp, x);
            code.psubb(x, y);
            code.pxor(x, tmp);
            code.psubb(x, tmp);
            break;
        case 32:
            code.pcmpgtd(tmp, x);
            code.psubd(x, y);
            code.pxor(x, tmp);
            code.psubd(x, tmp);
            break;
        default:
            UNREACHABLE();
        }
    }

    ctx.reg_alloc.DefineValue(code, inst, x);
}

void EmitX64::EmitVectorSignedAbsoluteDifference8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedAbsoluteDifference(8, ctx, inst, code);
}

void EmitX64::EmitVectorSignedAbsoluteDifference16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedAbsoluteDifference(16, ctx, inst, code);
}

void EmitX64::EmitVectorSignedAbsoluteDifference32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedAbsoluteDifference(32, ctx, inst, code);
}

void EmitX64::EmitVectorSignedMultiply16(EmitContext& ctx, IR::Inst* inst) {
    const auto upper_inst = inst->GetAssociatedPseudoOperation(IR::Opcode::GetUpperFromOp);
    const auto lower_inst = inst->GetAssociatedPseudoOperation(IR::Opcode::GetLowerFromOp);

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const x = ctx.reg_alloc.UseXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseXmm(code, args[1]);

    if (upper_inst) {
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpmulhw(result, x, y);
        } else {
            code.movdqa(result, x);
            code.pmulhw(result, y);
        }

        ctx.reg_alloc.DefineValue(code, upper_inst, result);
    }

    if (lower_inst) {
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpmullw(result, x, y);
        } else {
            code.movdqa(result, x);
            code.pmullw(result, y);
        }
        ctx.reg_alloc.DefineValue(code, lower_inst, result);
    }
}

void EmitX64::EmitVectorSignedMultiply32(EmitContext& ctx, IR::Inst* inst) {
    const auto upper_inst = inst->GetAssociatedPseudoOperation(IR::Opcode::GetUpperFromOp);
    const auto lower_inst = inst->GetAssociatedPseudoOperation(IR::Opcode::GetLowerFromOp);

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (lower_inst && !upper_inst && code.HasHostFeature(HostFeature::AVX)) {
        auto const x = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);

        code.vpmulld(result, x, y);

        ctx.reg_alloc.DefineValue(code, lower_inst, result);
        return;
    }

    if (code.HasHostFeature(HostFeature::AVX)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);

        if (lower_inst) {
            auto const lower_result = ctx.reg_alloc.ScratchXmm(code);
            code.vpmulld(lower_result, x, y);
            ctx.reg_alloc.DefineValue(code, lower_inst, lower_result);
        }

        auto const result = ctx.reg_alloc.ScratchXmm(code);

        code.vpmuldq(result, x, y);
        code.vpsrlq(x, x, 32);
        code.vpsrlq(y, y, 32);
        code.vpmuldq(x, x, y);
        code.shufps(result, x, 0b11011101);

        ctx.reg_alloc.DefineValue(code, upper_inst, result);
        return;
    }

    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);
    auto const sign_correction = ctx.reg_alloc.ScratchXmm(code);
    auto const upper_result = ctx.reg_alloc.ScratchXmm(code);
    auto const lower_result = ctx.reg_alloc.ScratchXmm(code);

    // calculate sign correction
    code.movdqa(tmp, x);
    code.movdqa(sign_correction, y);
    code.psrad(tmp, 31);
    code.psrad(sign_correction, 31);
    code.pand(tmp, y);
    code.pand(sign_correction, x);
    code.paddd(sign_correction, tmp);
    code.pand(sign_correction, code.Const(xword, 0x7FFFFFFF7FFFFFFF, 0x7FFFFFFF7FFFFFFF));

    // calculate unsigned multiply
    code.movdqa(tmp, x);
    code.pmuludq(tmp, y);
    code.psrlq(x, 32);
    code.psrlq(y, 32);
    code.pmuludq(x, y);

    // put everything into place
    code.pcmpeqw(upper_result, upper_result);
    code.pcmpeqw(lower_result, lower_result);
    code.psllq(upper_result, 32);
    code.psrlq(lower_result, 32);
    code.pand(upper_result, x);
    code.pand(lower_result, tmp);
    code.psrlq(tmp, 32);
    code.psllq(x, 32);
    code.por(upper_result, tmp);
    code.por(lower_result, x);
    code.psubd(upper_result, sign_correction);

    if (upper_inst) {
        ctx.reg_alloc.DefineValue(code, upper_inst, upper_result);
    }
    if (lower_inst) {
        ctx.reg_alloc.DefineValue(code, lower_inst, lower_result);
    }
}

static void EmitVectorSignedSaturatedAbs(size_t esize, BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const data = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const Xbyak::Reg32 bit = ctx.reg_alloc.ScratchGpr(code).cvt32();

    // SSE absolute value functions return an unsigned result
    // this means abs(SIGNED_MIN) returns its value unchanged, leaving the most significant bit set
    // so doing a movemask operation on the result of abs(data) before processing saturation is enough to determine
    // if the QC bit needs to be set

    // to perform the actual saturation, either do a minimum operation with a vector of SIGNED_MAX,
    // or shift in sign bits to create a mask of (msb == 1 ? -1 : 0), then add to the result vector
    switch (esize) {
    case 8: {
        if (code.HasHostFeature(HostFeature::SSSE3)) {
            code.pabsb(data, data);
        } else {
            auto const temp = ctx.reg_alloc.ScratchXmm(code);
            code.pxor(temp, temp);
            code.psubb(temp, data);
            code.pminub(data, temp);
        }
        code.pmovmskb(bit, data);
        code.pminub(data, code.BConst<8>(xword, 0x7F));
        break;
    }
    case 16: {
        if (code.HasHostFeature(HostFeature::SSSE3)) {
            code.pabsw(data, data);
        } else {
            auto const temp = ctx.reg_alloc.ScratchXmm(code);
            code.pxor(temp, temp);
            code.psubw(temp, data);
            code.pmaxsw(data, temp);
        }
        code.pmovmskb(bit, data);
        code.and_(bit, 0xAAAA);  // toggle mask bits that aren't the msb of an int16 to 0

        if (code.HasHostFeature(HostFeature::SSE41)) {
            code.pminuw(data, code.BConst<16>(xword, 0x7FFF));
        } else {
            auto const tmp = xmm0;
            code.movdqa(tmp, data);
            code.psraw(data, 15);
            code.paddw(data, tmp);
        }
        break;
    }
    case 32: {
        if (code.HasHostFeature(HostFeature::SSSE3)) {
            code.pabsd(data, data);
        } else {
            auto const temp = ctx.reg_alloc.ScratchXmm(code);
            code.movdqa(temp, data);
            code.psrad(temp, 31);
            code.pxor(data, temp);
            code.psubd(data, temp);
        }
        code.movmskps(bit, data);

        if (code.HasHostFeature(HostFeature::SSE41)) {
            code.pminud(data, code.BConst<32>(xword, 0x7FFFFFFF));
        } else {
            auto const tmp = xmm0;
            code.movdqa(tmp, data);
            code.psrad(data, 31);
            code.paddd(data, tmp);
        }
        break;
    }
    case 64: {
        if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
            code.vpabsq(data, data);
        } else {
            auto const temp = ctx.reg_alloc.ScratchXmm(code);
            code.pshufd(temp, data, 0b11110101);
            code.psrad(temp, 31);
            code.pxor(data, temp);
            code.psubq(data, temp);
        }
        code.movmskpd(bit, data);

        auto const tmp = xmm0;
        if (code.HasHostFeature(HostFeature::SSE42)) {
            // create a -1 mask if msb is set
            code.pxor(tmp, tmp);
            code.pcmpgtq(tmp, data);
        } else {
            // replace the lower part of each 64-bit value with the upper 32 bits,
            // then shift in sign bits from there
            code.pshufd(tmp, data, 0b11110101);
            code.psrad(tmp, 31);
        }
        code.paddq(data, tmp);
        break;
    }
    default:
        UNREACHABLE();
    }

    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], bit);
    ctx.reg_alloc.DefineValue(code, inst, data);
}

void EmitX64::EmitVectorSignedSaturatedAbs8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedAbs(8, code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedAbs16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedAbs(16, code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedAbs32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedAbs(32, code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedAbs64(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedAbs(64, code, ctx, inst);
}

template<size_t bit_width>
static void EmitVectorSignedSaturatedAccumulateUnsigned(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
    code.movdqa(xmm0, y);
    ctx.reg_alloc.Release(y);

    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const result = ctx.reg_alloc.ScratchXmm(code);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);

    switch (bit_width) {
    case 8:
        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpaddb(result, x, xmm0);
        } else {
            code.movdqa(result, x);
            code.paddb(result, xmm0);
        }
        break;
    case 16:
        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpaddw(result, x, xmm0);
        } else {
            code.movdqa(result, x);
            code.paddw(result, xmm0);
        }
        break;
    case 32:
        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpaddd(result, x, xmm0);
        } else {
            code.movdqa(result, x);
            code.paddd(result, xmm0);
        }
        break;
    case 64:
        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpaddq(result, x, xmm0);
        } else {
            code.movdqa(result, x);
            code.paddq(result, xmm0);
        }
        break;
    }

    if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
        // xmm0 = majority(~y, x, res)
        code.vpternlogd(xmm0, x, result, 0b10001110);
    } else if (code.HasHostFeature(HostFeature::AVX)) {
        code.vpor(tmp, x, result);
        code.pand(x, result);
        code.vpblendvb(xmm0, tmp, x, xmm0);
    } else {
        code.movdqa(tmp, x);
        code.pxor(x, result);
        code.pand(tmp, result);
        code.pandn(xmm0, x);
        code.por(xmm0, tmp);
    }

    ctx.reg_alloc.Release(x);

    switch (bit_width) {
    case 8:
        if (code.HasHostFeature(HostFeature::AVX)) {
            auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
            code.pcmpeqb(tmp2, tmp2);
            code.pxor(tmp, tmp);
            code.vpblendvb(xmm0, tmp, tmp2, xmm0);
            ctx.reg_alloc.Release(tmp2);
        } else {
            code.pand(xmm0, code.Const(xword, 0x8080808080808080, 0x8080808080808080));
            code.movdqa(tmp, xmm0);
            code.psrlw(tmp, 7);
            code.pxor(xmm0, xmm0);
            code.psubb(xmm0, tmp);
        }
        break;
    case 16:
        code.psraw(xmm0, 15);
        break;
    case 32:
        code.psrad(xmm0, 31);
        break;
    case 64:
        if (code.HasHostFeature(HostFeature::AVX512_Ortho)) {
            code.vpsraq(xmm0, xmm0, 63);
        } else {
            code.psrad(xmm0, 31);
            code.pshufd(xmm0, xmm0, 0b11110101);
        }
        break;
    }

    code.movdqa(tmp, xmm0);
    switch (bit_width) {
    case 8:
        code.paddb(tmp, tmp);
        code.psrlw(tmp, 1);
        break;
    case 16:
        code.psrlw(tmp, 1);
        break;
    case 32:
        code.psrld(tmp, 1);
        break;
    case 64:
        code.psrlq(tmp, 1);
        break;
    }

    const Xbyak::Reg32 mask = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.pmovmskb(mask, xmm0);
    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], mask);

    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pblendvb(result, tmp);
    } else {
        code.pandn(xmm0, result);
        code.por(xmm0, tmp);
        code.movdqa(result, xmm0);
    }

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorSignedSaturatedAccumulateUnsigned8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedAccumulateUnsigned<8>(code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedAccumulateUnsigned16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedAccumulateUnsigned<16>(code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedAccumulateUnsigned32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedAccumulateUnsigned<32>(code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedAccumulateUnsigned64(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedAccumulateUnsigned<64>(code, ctx, inst);
}

template<bool is_rounding>
static void EmitVectorSignedSaturatedDoublingMultiply16(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const x = ctx.reg_alloc.UseXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
    auto const upper_tmp = ctx.reg_alloc.ScratchXmm(code);
    auto const lower_tmp = ctx.reg_alloc.ScratchXmm(code);

    if (code.HasHostFeature(HostFeature::AVX)) {
        code.vpmulhw(upper_tmp, x, y);
    } else {
        code.movdqa(upper_tmp, x);
        code.pmulhw(upper_tmp, y);
    }

    if (code.HasHostFeature(HostFeature::AVX)) {
        code.vpmullw(lower_tmp, x, y);
    } else {
        code.movdqa(lower_tmp, x);
        code.pmullw(lower_tmp, y);
    }

    ctx.reg_alloc.Release(x);
    ctx.reg_alloc.Release(y);

    auto const result = ctx.reg_alloc.ScratchXmm(code);

    if (code.HasHostFeature(HostFeature::AVX)) {
        if constexpr (is_rounding) {
            code.vpsrlw(lower_tmp, lower_tmp, 14);
            code.vpaddw(lower_tmp, lower_tmp, code.Const(xword, 0x0001000100010001, 0x0001000100010001));
            code.vpsrlw(lower_tmp, lower_tmp, 1);
        } else {
            code.vpsrlw(lower_tmp, lower_tmp, 15);
        }
        code.vpaddw(upper_tmp, upper_tmp, upper_tmp);
        code.vpaddw(result, upper_tmp, lower_tmp);
        code.vpcmpeqw(upper_tmp, result, code.Const(xword, 0x8000800080008000, 0x8000800080008000));
        code.vpxor(result, result, upper_tmp);
    } else {
        code.paddw(upper_tmp, upper_tmp);
        if constexpr (is_rounding) {
            code.psrlw(lower_tmp, 14);
            code.paddw(lower_tmp, code.Const(xword, 0x0001000100010001, 0x0001000100010001));
            code.psrlw(lower_tmp, 1);
        } else {
            code.psrlw(lower_tmp, 15);
        }
        code.movdqa(result, upper_tmp);
        code.paddw(result, lower_tmp);
        code.movdqa(upper_tmp, code.Const(xword, 0x8000800080008000, 0x8000800080008000));
        code.pcmpeqw(upper_tmp, result);
        code.pxor(result, upper_tmp);
    }

    const Xbyak::Reg32 bit = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.pmovmskb(bit, upper_tmp);
    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], bit);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorSignedSaturatedDoublingMultiplyHigh16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedDoublingMultiply16<false>(code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedDoublingMultiplyHighRounding16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedDoublingMultiply16<true>(code, ctx, inst);
}

template<bool is_rounding>
void EmitVectorSignedSaturatedDoublingMultiply32(BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (code.HasHostFeature(HostFeature::AVX)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const odds = ctx.reg_alloc.ScratchXmm(code);
        auto const even = ctx.reg_alloc.ScratchXmm(code);

        code.vpmuldq(odds, x, y);
        code.vpsrlq(x, x, 32);
        code.vpsrlq(y, y, 32);
        code.vpmuldq(even, x, y);

        ctx.reg_alloc.Release(x);
        ctx.reg_alloc.Release(y);

        code.vpaddq(odds, odds, odds);
        code.vpaddq(even, even, even);

        auto const result = ctx.reg_alloc.ScratchXmm(code);

        if constexpr (is_rounding) {
            code.vmovdqa(result, code.Const(xword, 0x0000000080000000, 0x0000000080000000));
            code.vpaddq(odds, odds, result);
            code.vpaddq(even, even, result);
        }

        code.vpsrlq(result, odds, 32);
        code.vblendps(result, result, even, 0b1010);

        auto const mask = ctx.reg_alloc.ScratchXmm(code);
        const Xbyak::Reg32 bit = ctx.reg_alloc.ScratchGpr(code).cvt32();

        code.vpcmpeqd(mask, result, code.Const(xword, 0x8000000080000000, 0x8000000080000000));
        code.vpxor(result, result, mask);
        code.pmovmskb(bit, mask);
        code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], bit);

        ctx.reg_alloc.Release(mask);
        ctx.reg_alloc.Release(bit);

        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }

    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);
    auto const sign_correction = ctx.reg_alloc.ScratchXmm(code);
    auto const result = ctx.reg_alloc.ScratchXmm(code);

    // calculate sign correction
    code.movdqa(tmp, x);
    code.movdqa(sign_correction, y);
    code.psrad(tmp, 31);
    code.psrad(sign_correction, 31);
    code.pand(tmp, y);
    code.pand(sign_correction, x);
    code.paddd(sign_correction, tmp);
    code.pslld(sign_correction, 1);

    // unsigned multiply
    code.movdqa(tmp, x);
    code.pmuludq(tmp, y);
    code.psrlq(x, 32);
    code.psrlq(y, 32);
    code.pmuludq(x, y);

    // double
    code.paddq(tmp, tmp);
    code.paddq(x, x);

    if constexpr (is_rounding) {
        code.movdqa(result, code.Const(xword, 0x0000000080000000, 0x0000000080000000));
        code.paddq(tmp, result);
        code.paddq(x, result);
    }

    // put everything into place
    code.pcmpeqw(result, result);
    code.psllq(result, 32);
    code.pand(result, x);
    code.psrlq(tmp, 32);
    code.por(result, tmp);
    code.psubd(result, sign_correction);

    const Xbyak::Reg32 bit = ctx.reg_alloc.ScratchGpr(code).cvt32();

    code.movdqa(tmp, code.Const(xword, 0x8000000080000000, 0x8000000080000000));
    code.pcmpeqd(tmp, result);
    code.pxor(result, tmp);
    code.pmovmskb(bit, tmp);
    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], bit);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorSignedSaturatedDoublingMultiplyHigh32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedDoublingMultiply32<false>(code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedDoublingMultiplyHighRounding32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedDoublingMultiply32<true>(code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedDoublingMultiplyLong16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    code.punpcklwd(x, x);
    code.punpcklwd(y, y);
    code.pmaddwd(x, y);

    if (code.HasHostFeature(HostFeature::AVX)) {
        code.vpcmpeqd(y, x, code.Const(xword, 0x8000000080000000, 0x8000000080000000));
        code.vpxor(x, x, y);
    } else {
        code.movdqa(y, code.Const(xword, 0x8000000080000000, 0x8000000080000000));
        code.pcmpeqd(y, x);
        code.pxor(x, y);
    }

    const Xbyak::Reg32 bit = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.pmovmskb(bit, y);
    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], bit);

    ctx.reg_alloc.DefineValue(code, inst, x);
}

void EmitX64::EmitVectorSignedSaturatedDoublingMultiplyLong32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);

    if (code.HasHostFeature(HostFeature::AVX)) {
        code.vpmovsxdq(x, x);
        code.vpmovsxdq(y, y);
        code.vpmuldq(x, x, y);
        code.vpaddq(x, x, x);
    } else {
        const Xbyak::Reg64 a = ctx.reg_alloc.ScratchGpr(code);
        const Xbyak::Reg64 b = ctx.reg_alloc.ScratchGpr(code);
        const Xbyak::Reg64 c = ctx.reg_alloc.ScratchGpr(code);
        const Xbyak::Reg64 d = ctx.reg_alloc.ScratchGpr(code);

        code.movq(c, x);
        code.movq(d, y);
        code.movsxd(a, c.cvt32());
        code.movsxd(b, d.cvt32());
        code.sar(c, 32);
        code.sar(d, 32);
        code.imul(a, b);
        code.imul(c, d);
        code.movq(x, a);
        code.movq(y, c);
        code.punpcklqdq(x, y);
        code.paddq(x, x);

        ctx.reg_alloc.Release(a);
        ctx.reg_alloc.Release(b);
        ctx.reg_alloc.Release(c);
        ctx.reg_alloc.Release(d);
    }

    const Xbyak::Reg32 bit = ctx.reg_alloc.ScratchGpr(code).cvt32();
    if (code.HasHostFeature(HostFeature::AVX)) {
        code.vpcmpeqq(y, x, code.Const(xword, 0x8000000000000000, 0x8000000000000000));
        code.vpxor(x, x, y);
        code.vpmovmskb(bit, y);
    } else {
        code.movdqa(y, code.Const(xword, 0x8000000000000000, 0x8000000000000000));
        code.pcmpeqd(y, x);
        code.shufps(y, y, 0b11110101);
        code.pxor(x, y);
        code.pmovmskb(bit, y);
    }
    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], bit);

    ctx.reg_alloc.DefineValue(code, inst, x);
}

static void EmitNarrowSigned(size_t width, bool signed_result, BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto src = ctx.reg_alloc.UseXmm(code, args[0]);
    const auto dest = ctx.reg_alloc.ScratchXmm(code);
    const auto restored = ctx.reg_alloc.ScratchXmm(code);
    const auto bit = ctx.reg_alloc.ScratchGpr(code).cvt32();

    // Pack against zero, then widen the result for a single saturation
    // check. SSE2 can sign-extend by duplicating the lane and shifting.
    code.movdqa(dest, src);
    code.pxor(xmm0, xmm0);
    if (width == 16) {
        if (signed_result) {
            code.packsswb(dest, xmm0);
        } else {
            code.packuswb(dest, xmm0);
        }
        if (!signed_result) {
            code.movdqa(restored, dest);
            code.punpcklbw(restored, xmm0);
        } else if (code.HasHostFeature(HostFeature::SSE41)) {
            code.pmovsxbw(restored, dest);
        } else {
            code.movdqa(restored, dest);
            code.punpcklbw(restored, dest);
            code.psraw(restored, 8);
        }
    } else if (!signed_result) {
        ASSERT(code.HasHostFeature(HostFeature::SSE41));
        code.packusdw(dest, xmm0);
        code.pmovzxwd(restored, dest);
    } else {
        code.packssdw(dest, xmm0);
        if (code.HasHostFeature(HostFeature::SSE41)) {
            code.pmovsxwd(restored, dest);
        } else {
            code.movdqa(restored, dest);
            code.punpcklwd(restored, dest);
            code.psrad(restored, 16);
        }
    }
    code.pcmpeqd(restored, src);
    code.movmskps(bit, restored);
    code.xor_(bit, 0b1111);
    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], bit);
    ctx.reg_alloc.DefineValue(code, inst, dest);
}

void EmitX64::EmitVectorSignedSaturatedNarrowToSigned16(EmitContext& ctx, IR::Inst* inst) {
    EmitNarrowSigned(16, true, code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedNarrowToSigned32(EmitContext& ctx, IR::Inst* inst) {
    EmitNarrowSigned(32, true, code, ctx, inst);
}

enum class NarrowMode { Unsigned, Signed, SignedToUnsigned };

static void EmitSaturatedNarrow64(NarrowMode mode, BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto src = ctx.reg_alloc.UseXmm(code, args[0]);
    const auto lo = ctx.reg_alloc.ScratchXmm(code);
    const auto hi = ctx.reg_alloc.ScratchXmm(code);
    const auto fits = ctx.reg_alloc.ScratchXmm(code);
    const auto bit = ctx.reg_alloc.ScratchGpr(code).cvt32();

    // Group low and high dwords. A signed result fits if the high
    // dword is the low dword's sign extension. An unsigned one needs zero.
    code.pshufd(lo, src, 0b10001000);
    code.pshufd(hi, src, 0b11011101);
    if (mode == NarrowMode::Signed) {
        code.movdqa(fits, lo);
        code.psrad(fits, 31);
    } else {
        code.pxor(fits, fits);
    }
    code.pcmpeqd(fits, hi);
    code.movmskps(bit, fits);
    code.xor_(bit, 0b1111);
    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], bit);

    if (mode == NarrowMode::Unsigned) {
        code.pcmpeqd(hi, hi);
    } else if (mode == NarrowMode::SignedToUnsigned) {
        // A negative input clamps to zero, a positive overflow to UINT32_MAX.
        code.pxor(xmm0, xmm0);
        code.pcmpgtd(hi, xmm0);
    } else {
        code.psrad(hi, 31);
        code.pxor(hi, code.Const(xword, 0x7fffffff7fffffff, 0x7fffffff7fffffff));
    }
    code.pand(lo, fits);
    code.pandn(fits, hi);
    code.por(lo, fits);
    code.movq(lo, lo);
    ctx.reg_alloc.DefineValue(code, inst, lo);
}

// PACKUS treats the input as signed. Set all bits in overflowing lanes
// before truncating, including values with the source sign bit set.
static void EmitNarrowUnsigned(size_t width, bool signed_input, BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    const auto overflow = ctx.reg_alloc.ScratchXmm(code);
    const auto bit = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.pxor(xmm0, xmm0);
    code.movdqa(overflow, x);
    if (width == 16) {
        code.psrlw(overflow, 8);
        code.pcmpgtw(overflow, xmm0);
        code.por(x, overflow);
        code.pand(x, code.Const(xword, 0x00ff00ff00ff00ff, 0x00ff00ff00ff00ff));
        code.packuswb(x, xmm0);
    } else {
        if (signed_input) {
            const auto negative = ctx.reg_alloc.ScratchXmm(code);
            code.movdqa(negative, x);
            code.psrad(negative, 31);
            code.psrad(overflow, 16);
            code.pcmpgtd(overflow, xmm0);
            code.por(x, overflow);
            code.por(overflow, negative);
            code.pandn(negative, x);
            x = negative;
        } else {
            code.psrld(overflow, 16);
            code.pcmpgtd(overflow, xmm0);
            code.por(x, overflow);
        }
        code.pslld(x, 16);
        code.psrad(x, 16);
        code.packssdw(x, xmm0);
    }
    code.pmovmskb(bit, overflow);
    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], bit);
    ctx.reg_alloc.DefineValue(code, inst, x);
}

void EmitX64::EmitVectorSignedSaturatedNarrowToSigned64(EmitContext& ctx, IR::Inst* inst) {
    EmitSaturatedNarrow64(NarrowMode::Signed, code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedNarrowToUnsigned16(EmitContext& ctx, IR::Inst* inst) {
    EmitNarrowSigned(16, false, code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedNarrowToUnsigned32(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitNarrowSigned(32, false, code, ctx, inst);
        return;
    }
    EmitNarrowUnsigned(32, true, code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedNarrowToUnsigned64(EmitContext& ctx, IR::Inst* inst) {
    EmitSaturatedNarrow64(NarrowMode::SignedToUnsigned, code, ctx, inst);
}

static void EmitVectorSignedSaturatedNeg(size_t esize, BlockOfCode& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const data = ctx.reg_alloc.UseXmm(code, args[0]);
    auto const zero = ctx.reg_alloc.ScratchXmm(code);
    auto const tmp = ctx.reg_alloc.ScratchXmm(code);
    const Xbyak::Address mask = [esize, &code] {
        switch (esize) {
        case 8:
            return code.Const(xword, 0x8080808080808080, 0x8080808080808080);
        case 16:
            return code.Const(xword, 0x8000800080008000, 0x8000800080008000);
        case 32:
            return code.Const(xword, 0x8000000080000000, 0x8000000080000000);
        case 64:
            return code.Const(xword, 0x8000000000000000, 0x8000000000000000);
        default:
            UNREACHABLE();
        }
    }();

    const auto vector_equality = [esize, &code](auto const& x, const auto& y) {
        switch (esize) {
        case 8:
            code.pcmpeqb(x, y);
            break;
        case 16:
            code.pcmpeqw(x, y);
            break;
        case 32:
            code.pcmpeqd(x, y);
            break;
        case 64:
            code.pcmpeqq(x, y);
            break;
        }
    };

    code.movdqa(tmp, data);
    vector_equality(tmp, mask);

    // Perform negation
    code.pxor(zero, zero);
    switch (esize) {
    case 8:
        code.psubsb(zero, data);
        break;
    case 16:
        code.psubsw(zero, data);
        break;
    case 32:
        code.psubd(zero, data);
        code.pxor(zero, tmp);
        break;
    case 64:
        code.psubq(zero, data);
        code.pxor(zero, tmp);
        break;
    }

    // Check if any elements matched the mask prior to performing saturation. If so, set the Q bit.
    const Xbyak::Reg32 bit = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.pmovmskb(bit, tmp);
    code.or_(code.dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], bit);

    ctx.reg_alloc.DefineValue(code, inst, zero);
}

void EmitX64::EmitVectorSignedSaturatedNeg8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedNeg(8, code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedNeg16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedNeg(16, code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedNeg32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorSignedSaturatedNeg(32, code, ctx, inst);
}

void EmitX64::EmitVectorSignedSaturatedNeg64(EmitContext& ctx, IR::Inst* inst) {
    if (code.HasHostFeature(HostFeature::SSE41)) {
        EmitVectorSignedSaturatedNeg(64, code, ctx, inst);
        return;
    }

    EmitOneArgumentFallbackWithSaturation(code, ctx, inst, [](VectorArray<s64>& result, const VectorArray<s64>& data) {
        bool qc_flag = false;

        for (size_t i = 0; i < result.size(); i++) {
            if (static_cast<u64>(data[i]) == 0x8000000000000000) {
                result[i] = 0x7FFFFFFFFFFFFFFF;
                qc_flag = true;
            } else {
                result[i] = -data[i];
            }
        }

        return qc_flag;
    });
}

// MSVC requires the capture within the saturate lambda, but it's
// determined to be unnecessary via clang and GCC.
#ifdef __clang__
#    pragma clang diagnostic push
#    pragma clang diagnostic ignored "-Wunused-lambda-capture"
#endif
template<typename T, typename U = std::make_unsigned_t<T>>
    requires std::is_signed_v<T>
static bool VectorSignedSaturatedShiftLeft(VectorArray<T>& dst, const VectorArray<T>& data, const VectorArray<T>& shift_values) {
    bool qc_flag = false;

    constexpr size_t bit_size_minus_one = mcl::bitsizeof<T> - 1;

    const auto saturate = [bit_size_minus_one](T value) {
        return static_cast<T>((static_cast<U>(value) >> bit_size_minus_one) + (U{1} << bit_size_minus_one) - 1);
    };

    for (size_t i = 0; i < dst.size(); i++) {
        const T element = data[i];
        const T shift = std::clamp<T>(static_cast<T>(mcl::bit::sign_extend<8>(static_cast<U>(shift_values[i] & 0xFF))),
                                      -static_cast<T>(bit_size_minus_one), (std::numeric_limits<T>::max)());

        if (element == 0) {
            dst[i] = 0;
        } else if (shift < 0) {
            dst[i] = static_cast<T>(element >> -shift);
        } else if (static_cast<U>(shift) > bit_size_minus_one) {
            dst[i] = saturate(element);
            qc_flag = true;
        } else {
            const T shifted = T(U(element) << shift);

            if ((shifted >> shift) != element) {
                dst[i] = saturate(element);
                qc_flag = true;
            } else {
                dst[i] = shifted;
            }
        }
    }

    return qc_flag;
}
#ifdef __clang__
#    pragma clang diagnostic pop
#endif

void EmitX64::EmitVectorSignedSaturatedShiftLeft8(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturation(code, ctx, inst, VectorSignedSaturatedShiftLeft<s8>);
}

void EmitX64::EmitVectorSignedSaturatedShiftLeft16(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturation(code, ctx, inst, VectorSignedSaturatedShiftLeft<s16>);
}

void EmitX64::EmitVectorSignedSaturatedShiftLeft32(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturation(code, ctx, inst, VectorSignedSaturatedShiftLeft<s32>);
}

void EmitX64::EmitVectorSignedSaturatedShiftLeft64(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturation(code, ctx, inst, VectorSignedSaturatedShiftLeft<s64>);
}

template<typename T>
    requires std::is_signed_v<T>
static bool VectorSignedSaturatedShiftLeftUnsigned(VectorArray<T>& dst, const VectorArray<T>& data, u8 shift_amount) {
    using U = std::make_unsigned_t<T>;
    bool qc_flag = false;
    for (size_t i = 0; i < dst.size(); i++) {
        auto const element = data[i];
        // Truncate to the element width: U(element) << n promotes u8/u16 to int,
        // which would hide the bits shifted out and skip the saturation.
        U const shifted = static_cast<U>(U(element) << shift_amount);
        U const shifted_test = static_cast<U>(shifted >> shift_amount);
        T result = 0;  // not int: a 64-bit result must not be truncated
        if (element > 0 && shifted_test != U(element))
            result = T((std::numeric_limits<U>::max)());
        if (element > 0 && shifted_test == U(element))
            result = T(shifted);
        qc_flag |= element < 0 || (element > 0 && shifted_test != U(element));
        dst[i] = result;
    }
    return qc_flag;
}

void EmitX64::EmitVectorSignedSaturatedShiftLeftUnsigned8(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturationAndImmediate(code, ctx, inst, VectorSignedSaturatedShiftLeftUnsigned<s8>);
}

void EmitX64::EmitVectorSignedSaturatedShiftLeftUnsigned16(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturationAndImmediate(code, ctx, inst, VectorSignedSaturatedShiftLeftUnsigned<s16>);
}

void EmitX64::EmitVectorSignedSaturatedShiftLeftUnsigned32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const imm8 = args[1].GetImmediateU8();
    if (code.HasHostFeature(HostFeature::AVX2)) {
        auto const tmp_flag = ctx.reg_alloc.ScratchGpr(code);
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        if (imm8 == 0) {
            auto const tmp1 = ctx.reg_alloc.ScratchXmm(code);
            auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
            code.vpshufd(tmp1, tmp0, 85);
            code.vpshufd(tmp2, tmp0, 238);
            code.vpor(tmp1, tmp1, tmp2);
            code.vpshufd(tmp2, tmp0, 255);
            code.vpor(tmp2, tmp2, tmp0);
            code.vpor(tmp1, tmp1, tmp2);
            code.vmovd(tmp_flag.cvt32(), tmp1);
            code.shr(tmp_flag.cvt32(), 31);
            code.vpxor(tmp1, tmp1, tmp1);
            code.vpmaxsd(tmp0, tmp0, tmp1);
        } else {
            auto const tmp1 = ctx.reg_alloc.ScratchXmm(code);
            auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
            auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
            auto const tmp4 = ctx.reg_alloc.ScratchXmm(code);
            auto const cmp_value = u32(1ULL << 31) >> (imm8 - 1);
            code.vpshufd(tmp1, tmp0, 238);
            code.vpor(tmp1, tmp1, tmp0);
            code.vpshufd(tmp2, tmp1, 85);
            code.vpor(tmp1, tmp1, tmp2);
            code.vmovd(tmp_flag.cvt32(), tmp1);
            code.cmp(tmp_flag.cvt32(), cmp_value);
            code.vpslld(tmp1, tmp0, imm8);
            code.vpbroadcastd(tmp2, code.Const(dword, cmp_value - 2));
            code.vpbroadcastd(tmp3, code.Const(dword, cmp_value - 1));
            code.vpcmpgtd(tmp3, tmp0, tmp3);
            code.vpcmpeqd(tmp4, tmp4, tmp4);
            code.vpaddd(tmp0, tmp0, tmp4);
            code.vpminud(tmp2, tmp0, tmp2);
            code.vpcmpeqd(tmp0, tmp0, tmp2);
            code.vblendvps(tmp0, tmp3, tmp1, tmp0);
            code.setae(tmp_flag.cvt8());
        }
        code.or_(code.byte[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], tmp_flag.cvt8());
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    } else {
        auto const tmp_flag = ctx.reg_alloc.ScratchGpr(code);
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        if (imm8 == 0) {
            auto const tmp1 = ctx.reg_alloc.ScratchXmm(code);
            auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
            code.pshufd(tmp1, tmp0, 85);
            code.pshufd(tmp2, tmp0, 238);
            code.por(tmp2, tmp1);
            code.pshufd(tmp1, tmp0, 255);
            code.por(tmp1, tmp0);
            code.por(tmp1, tmp2);
            code.movd(tmp_flag.cvt32(), tmp1);
            code.shr(tmp_flag.cvt32(), 31);
            code.pxor(tmp1, tmp1);
            code.movdqa(tmp2, tmp0);
            code.pcmpgtd(tmp2, tmp1);
            code.pand(tmp0, tmp2);
        } else {
            auto const tmp1 = ctx.reg_alloc.ScratchXmm(code);
            auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
            auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
            u64 const cmp_value = u64(1ULL << 31) >> (imm8 - 1);
            u64 const cmp_one = cmp_value - 1;
            u64 const cmp_add = (cmp_value - 2) + 0x80000000;
            code.pshufd(tmp1, tmp0, 238);
            code.por(tmp1, tmp0);
            code.pshufd(tmp2, tmp1, 85);
            code.por(tmp2, tmp1);
            code.movd(tmp_flag.cvt32(), tmp2);
            code.cmp(tmp_flag.cvt32(), cmp_value);
            code.movdqa(tmp1, tmp0);
            code.pslld(tmp1, imm8);
            code.movdqa(tmp2, tmp0);
            code.pcmpgtd(tmp2, code.Const(xword, cmp_one | (cmp_one << 32), cmp_one | (cmp_one << 32)));
            code.pcmpeqd(tmp3, tmp3);
            code.paddd(tmp0, tmp3);
            code.pxor(tmp0, code.Const(xword, 0x80000000'80000000, 0x80000000'80000000));
            code.pcmpgtd(tmp0, code.Const(xword, cmp_add | (cmp_add << 32), cmp_add | (cmp_add << 32)));
            code.pand(tmp2, tmp0);
            code.pandn(tmp0, tmp1);
            code.por(tmp0, tmp2);
            code.setae(tmp_flag.cvt8());
        }
        code.or_(code.byte[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_fpsr_qc], tmp_flag.cvt8());
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
//        EmitTwoArgumentFallbackWithSaturationAndImmediate(code, ctx, inst, VectorSignedSaturatedShiftLeftUnsigned<s32>);
    }
}

void EmitX64::EmitVectorSignedSaturatedShiftLeftUnsigned64(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturationAndImmediate(code, ctx, inst, VectorSignedSaturatedShiftLeftUnsigned<s64>);
}

void EmitX64::EmitVectorSub8(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::psubb);
}

void EmitX64::EmitVectorSub16(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::psubw);
}

void EmitX64::EmitVectorSub32(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::psubd);
}

void EmitX64::EmitVectorSub64(EmitContext& ctx, IR::Inst* inst) {
    EmitVectorOperation(code, ctx, inst, &Xbyak::CodeGenerator::psubq);
}

void EmitX64::EmitVectorTable(EmitContext&, IR::Inst* inst) {
    // Do nothing. We *want* to hold on to the refcount for our arguments, so VectorTableLookup can use our arguments.
    ASSERT(inst->UseCount() == 1 && "Table cannot be used multiple times");
}

void EmitX64::EmitVectorTableLookup64(EmitContext& ctx, IR::Inst* inst) {
    ASSERT(inst->GetArg(1).GetInst()->GetOpcode() == IR::Opcode::VectorTable);

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto table = ctx.reg_alloc.GetArgumentInfo(inst->GetArg(1).GetInst());

    const size_t table_size = std::count_if(table.begin(), table.end(), [](const auto& elem) { return !elem.IsVoid(); });
    const bool is_defaults_zero = inst->GetArg(0).IsZero();

    if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512BW | HostFeature::AVX512VBMI)) {
        auto const indicies = table_size <= 2 ? ctx.reg_alloc.UseXmm(code, args[2]) : ctx.reg_alloc.UseScratchXmm(code, args[2]);

        const u64 index_count = mcl::bit::replicate_element<u8, u64>(static_cast<u8>(table_size * 8));

        code.vpcmpub(k1, indicies, code.Const(xword, index_count, 0), CmpInt::LessThan);

        switch (table_size) {
        case 1: {
            auto const xmm_table0 = ctx.reg_alloc.UseXmm(code, table[0]);
            if (is_defaults_zero) {
                auto const result = ctx.reg_alloc.ScratchXmm(code);
                code.vpermb(result | k1 | T_z, indicies, xmm_table0);
                ctx.reg_alloc.DefineValue(code, inst, result);
            } else {
                auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
                code.vpermb(result | k1, indicies, xmm_table0);
                ctx.reg_alloc.DefineValue(code, inst, result);
            }
            break;
        }
        case 2: {
            auto const xmm_table0_lower = ctx.reg_alloc.UseXmm(code, table[0]);
            auto const xmm_table0_upper = ctx.reg_alloc.UseXmm(code, table[1]);
            code.vpunpcklqdq(xmm0, xmm_table0_lower, xmm_table0_upper);
            if (is_defaults_zero) {
                auto const result = ctx.reg_alloc.ScratchXmm(code);
                code.vpermb(result | k1 | T_z, indicies, xmm0);
                ctx.reg_alloc.DefineValue(code, inst, result);
            } else {
                auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
                code.vpermb(result | k1, indicies, xmm0);
                ctx.reg_alloc.DefineValue(code, inst, result);
            }
            break;
        }
        case 3: {
            auto const xmm_table0_lower = ctx.reg_alloc.UseXmm(code, table[0]);
            auto const xmm_table0_upper = ctx.reg_alloc.UseXmm(code, table[1]);
            auto const xmm_table1 = ctx.reg_alloc.UseXmm(code, table[2]);
            code.vpunpcklqdq(xmm0, xmm_table0_lower, xmm_table0_upper);
            if (is_defaults_zero) {
                code.vpermi2b(indicies | k1 | T_z, xmm0, xmm_table1);
                ctx.reg_alloc.DefineValue(code, inst, indicies);
            } else {
                auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
                code.vpermi2b(indicies, xmm0, xmm_table1);
                code.vmovdqu8(result | k1, indicies);
                ctx.reg_alloc.DefineValue(code, inst, result);
            }
            break;
        }
        case 4: {
            auto const xmm_table0_lower = ctx.reg_alloc.UseXmm(code, table[0]);
            auto const xmm_table0_upper = ctx.reg_alloc.UseXmm(code, table[1]);
            auto const xmm_table1 = ctx.reg_alloc.UseScratchXmm(code, table[2]);
            auto const xmm_table1_upper = ctx.reg_alloc.UseXmm(code, table[3]);
            code.vpunpcklqdq(xmm0, xmm_table0_lower, xmm_table0_upper);
            code.vpunpcklqdq(xmm_table1, xmm_table1, xmm_table1_upper);
            if (is_defaults_zero) {
                code.vpermi2b(indicies | k1 | T_z, xmm0, xmm_table1);
                ctx.reg_alloc.DefineValue(code, inst, indicies);
            } else {
                auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
                code.vpermi2b(indicies, xmm0, xmm_table1);
                code.vmovdqu8(result | k1, indicies);
                ctx.reg_alloc.DefineValue(code, inst, result);
            }
            break;
        }
        default:
            UNREACHABLE();
            break;
        }
        return;
    }

    const std::array<u64, 5> sat_const{
        0,
        0x7878787878787878,
        0x7070707070707070,
        0x6868686868686868,
        0x6060606060606060,
    };

    if (code.HasHostFeature(HostFeature::SSSE3) && is_defaults_zero && table_size == 1) {
        auto const indicies = ctx.reg_alloc.UseScratchXmm(code, args[2]);
        auto const xmm_table0 = ctx.reg_alloc.UseXmm(code, table[0]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);

        code.xorps(result, result);
        code.movsd(result, xmm_table0);
        code.paddusb(indicies, code.Const(xword, 0x7070707070707070, 0xFFFFFFFFFFFFFFFF));
        code.pshufb(result, indicies);

        ctx.reg_alloc.DefineValue(code, inst, result);
        return;
    }

    if (code.HasHostFeature(HostFeature::SSSE3) && is_defaults_zero && table_size == 2) {
        auto const indicies = ctx.reg_alloc.UseScratchXmm(code, args[2]);
        auto const xmm_table0 = ctx.reg_alloc.UseScratchXmm(code, table[0]);
        auto const xmm_table0_upper = ctx.reg_alloc.UseXmm(code, table[1]);

        code.punpcklqdq(xmm_table0, xmm_table0_upper);
        code.paddusb(indicies, code.Const(xword, 0x7070707070707070, 0xFFFFFFFFFFFFFFFF));
        code.pshufb(xmm_table0, indicies);

        ctx.reg_alloc.DefineValue(code, inst, xmm_table0);
        return;
    }

    if (code.HasHostFeature(HostFeature::SSE41) && table_size <= 2) {
        auto const indicies = ctx.reg_alloc.UseXmm(code, args[2]);
        auto const defaults = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const xmm_table0 = ctx.reg_alloc.UseScratchXmm(code, table[0]);

        if (table_size == 2) {
            auto const xmm_table0_upper = ctx.reg_alloc.UseXmm(code, table[1]);
            code.punpcklqdq(xmm_table0, xmm_table0_upper);
            ctx.reg_alloc.Release(xmm_table0_upper);
        }

        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpaddusb(xmm0, indicies, code.Const(xword, sat_const[table_size], 0xFFFFFFFFFFFFFFFF));
        } else {
            code.movaps(xmm0, indicies);
            code.paddusb(xmm0, code.Const(xword, sat_const[table_size], 0xFFFFFFFFFFFFFFFF));
        }
        code.pshufb(xmm_table0, indicies);
        code.pblendvb(xmm_table0, defaults);

        ctx.reg_alloc.DefineValue(code, inst, xmm_table0);
        return;
    }

    if (code.HasHostFeature(HostFeature::SSE41) && is_defaults_zero) {
        auto const indicies = ctx.reg_alloc.UseScratchXmm(code, args[2]);
        auto const xmm_table0 = ctx.reg_alloc.UseScratchXmm(code, table[0]);
        auto const xmm_table1 = ctx.reg_alloc.UseScratchXmm(code, table[2]);

        {
            auto const xmm_table0_upper = ctx.reg_alloc.UseXmm(code, table[1]);
            code.punpcklqdq(xmm_table0, xmm_table0_upper);
            ctx.reg_alloc.Release(xmm_table0_upper);
        }
        if (table_size == 3) {
            code.pxor(xmm0, xmm0);
            code.punpcklqdq(xmm_table1, xmm0);
        } else {
            ASSERT(table_size == 4);
            auto const xmm_table1_upper = ctx.reg_alloc.UseXmm(code, table[3]);
            code.punpcklqdq(xmm_table1, xmm_table1_upper);
            ctx.reg_alloc.Release(xmm_table1_upper);
        }

        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpaddusb(xmm0, indicies, code.Const(xword, 0x7070707070707070, 0xFFFFFFFFFFFFFFFF));
        } else {
            code.movaps(xmm0, indicies);
            code.paddusb(xmm0, code.Const(xword, 0x7070707070707070, 0xFFFFFFFFFFFFFFFF));
        }
        code.paddusb(indicies, code.Const(xword, 0x6060606060606060, 0xFFFFFFFFFFFFFFFF));
        code.pshufb(xmm_table0, xmm0);
        code.pshufb(xmm_table1, indicies);
        code.pblendvb(xmm_table0, xmm_table1);

        ctx.reg_alloc.DefineValue(code, inst, xmm_table0);
        return;
    }

    if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const indicies = ctx.reg_alloc.UseScratchXmm(code, args[2]);
        auto const defaults = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const xmm_table0 = ctx.reg_alloc.UseScratchXmm(code, table[0]);
        auto const xmm_table1 = ctx.reg_alloc.UseScratchXmm(code, table[2]);

        {
            auto const xmm_table0_upper = ctx.reg_alloc.UseXmm(code, table[1]);
            code.punpcklqdq(xmm_table0, xmm_table0_upper);
            ctx.reg_alloc.Release(xmm_table0_upper);
        }
        if (table_size == 4) {
            auto const xmm_table1_upper = ctx.reg_alloc.UseXmm(code, table[3]);
            code.punpcklqdq(xmm_table1, xmm_table1_upper);
            ctx.reg_alloc.Release(xmm_table1_upper);
        }

        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpaddusb(xmm0, indicies, code.Const(xword, 0x7070707070707070, 0xFFFFFFFFFFFFFFFF));
        } else {
            code.movaps(xmm0, indicies);
            code.paddusb(xmm0, code.Const(xword, 0x7070707070707070, 0xFFFFFFFFFFFFFFFF));
        }
        code.pshufb(xmm_table0, indicies);
        code.pshufb(xmm_table1, indicies);
        code.pblendvb(xmm_table0, xmm_table1);
        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpaddusb(xmm0, indicies, code.Const(xword, sat_const[table_size], 0xFFFFFFFFFFFFFFFF));
        } else {
            code.movaps(xmm0, indicies);
            code.paddusb(xmm0, code.Const(xword, sat_const[table_size], 0xFFFFFFFFFFFFFFFF));
        }
        code.pblendvb(xmm_table0, defaults);

        ctx.reg_alloc.DefineValue(code, inst, xmm_table0);
        return;
    }

    const u32 stack_space = static_cast<u32>(6 * 8);
    ctx.reg_alloc.AllocStackSpace(code, stack_space + ABI_SHADOW_SPACE);
    for (size_t i = 0; i < table_size; ++i) {
        auto const table_value = ctx.reg_alloc.UseXmm(code, table[i]);
        code.movq(qword[rsp + ABI_SHADOW_SPACE + i * 8], table_value);
        ctx.reg_alloc.Release(table_value);
    }
    auto const defaults = ctx.reg_alloc.UseXmm(code, args[0]);
    auto const indicies = ctx.reg_alloc.UseXmm(code, args[2]);
    code.movq(qword[rsp + ABI_SHADOW_SPACE + 4 * 8], defaults);
    code.movq(qword[rsp + ABI_SHADOW_SPACE + 5 * 8], indicies);
    ctx.reg_alloc.EndOfAllocScope();
    ctx.reg_alloc.HostCall(code, nullptr);
    code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE]);
    code.lea(code.ABI_PARAM2, ptr[rsp + ABI_SHADOW_SPACE + 4 * 8]);
    code.lea(code.ABI_PARAM3, ptr[rsp + ABI_SHADOW_SPACE + 5 * 8]);
    code.mov(code.ABI_PARAM4.cvt32(), table_size);
    code.CallLambda([](const HalfVectorArray<u8>* table, HalfVectorArray<u8>& result, const HalfVectorArray<u8>& indicies, size_t table_size) {
        for (size_t i = 0; i < result.size(); ++i) {
            const size_t index = indicies[i] / table[0].size();
            const size_t elem = indicies[i] % table[0].size();
            if (index < table_size)
                result[i] = table[index][elem];
        }
    });
    ctx.reg_alloc.EndOfAllocScope();
    auto const result = ctx.reg_alloc.ScratchXmm(code);
    code.movq(result, qword[rsp + ABI_SHADOW_SPACE + 4 * 8]);
    ctx.reg_alloc.ReleaseStackSpace(code, stack_space + ABI_SHADOW_SPACE);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitVectorTableLookup128(EmitContext& ctx, IR::Inst* inst) {
    ASSERT(inst->GetArg(1).GetInst()->GetOpcode() == IR::Opcode::VectorTable);

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto table = ctx.reg_alloc.GetArgumentInfo(inst->GetArg(1).GetInst());

    const size_t table_size = std::count_if(table.begin(), table.end(), [](const auto& elem) { return !elem.IsVoid(); });
    const bool is_defaults_zero = !inst->GetArg(0).IsImmediate() && inst->GetArg(0).GetInst()->GetOpcode() == IR::Opcode::ZeroVector;

    if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512BW | HostFeature::AVX512VBMI) && table_size == 4) {
        auto const indicies = ctx.reg_alloc.UseScratchXmm(code, args[2]);

        code.vpcmpub(k1, indicies, code.BConst<8>(xword, 2 * 16), CmpInt::LessThan);
        code.vpcmpub(k2, indicies, code.BConst<8>(xword, 4 * 16), CmpInt::LessThan);

        // Handle vector-table 0,1
        auto const xmm_table0 = ctx.reg_alloc.UseXmm(code, table[0]);
        auto const xmm_table1 = ctx.reg_alloc.UseXmm(code, table[1]);

        code.vpermi2b(indicies | k1, xmm_table0, xmm_table1);

        ctx.reg_alloc.Release(xmm_table0);
        ctx.reg_alloc.Release(xmm_table1);

        // Handle vector-table 2,3
        auto const xmm_table2 = ctx.reg_alloc.UseXmm(code, table[2]);
        auto const xmm_table3 = ctx.reg_alloc.UseXmm(code, table[3]);

        code.kandnw(k1, k1, k2);
        code.vpermi2b(indicies | k1, xmm_table2, xmm_table3);

        if (is_defaults_zero) {
            code.vmovdqu8(indicies | k2 | T_z, indicies);
            ctx.reg_alloc.DefineValue(code, inst, indicies);
        } else {
            auto const defaults = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            code.vmovdqu8(defaults | k2, indicies);
            ctx.reg_alloc.DefineValue(code, inst, defaults);
        }
    } else if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512BW | HostFeature::AVX512VBMI) && table_size == 3) {
        auto const indicies = ctx.reg_alloc.UseScratchXmm(code, args[2]);

        code.vpcmpub(k1, indicies, code.BConst<8>(xword, 2 * 16), CmpInt::LessThan);
        code.vpcmpub(k2, indicies, code.BConst<8>(xword, 3 * 16), CmpInt::LessThan);

        // Handle vector-table 0,1
        auto const xmm_table0 = ctx.reg_alloc.UseXmm(code, table[0]);
        auto const xmm_table1 = ctx.reg_alloc.UseXmm(code, table[1]);

        code.vpermi2b(indicies | k1, xmm_table0, xmm_table1);

        ctx.reg_alloc.Release(xmm_table0);
        ctx.reg_alloc.Release(xmm_table1);

        // Handle vector-table 2
        auto const xmm_table2 = ctx.reg_alloc.UseXmm(code, table[2]);

        code.kandnw(k1, k1, k2);
        code.vpermb(indicies | k1, indicies, xmm_table2);

        if (is_defaults_zero) {
            code.vmovdqu8(indicies | k2 | T_z, indicies);
            ctx.reg_alloc.DefineValue(code, inst, indicies);
        } else {
            auto const defaults = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            code.vmovdqu8(defaults | k2, indicies);
            ctx.reg_alloc.DefineValue(code, inst, defaults);
        }
    } else if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512BW | HostFeature::AVX512VBMI) && table_size == 2) {
        auto const indicies = ctx.reg_alloc.UseScratchXmm(code, args[2]);
        auto const xmm_table0 = ctx.reg_alloc.UseXmm(code, table[0]);
        auto const xmm_table1 = ctx.reg_alloc.UseXmm(code, table[1]);

        code.vpcmpub(k1, indicies, code.BConst<8>(xword, 2 * 16), CmpInt::LessThan);

        if (is_defaults_zero) {
            code.vpermi2b(indicies | k1 | T_z, xmm_table0, xmm_table1);
            ctx.reg_alloc.DefineValue(code, inst, indicies);
        } else {
            auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            code.vpermi2b(indicies, xmm_table0, xmm_table1);
            code.vmovdqu8(result | k1, indicies);
            ctx.reg_alloc.DefineValue(code, inst, result);
        }
    } else if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512BW | HostFeature::AVX512VBMI) && table_size == 1) {
        auto const indicies = ctx.reg_alloc.UseXmm(code, args[2]);
        auto const xmm_table0 = ctx.reg_alloc.UseXmm(code, table[0]);
        code.vpcmpub(k1, indicies, code.BConst<8>(xword, 1 * 16), CmpInt::LessThan);
        if (is_defaults_zero) {
            auto const result = ctx.reg_alloc.ScratchXmm(code);
            code.vpermb(result | k1 | T_z, indicies, xmm_table0);
            ctx.reg_alloc.DefineValue(code, inst, result);
        } else {
            auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
            code.vpermb(result | k1, indicies, xmm_table0);
            ctx.reg_alloc.DefineValue(code, inst, result);
        }
    } else if (code.HasHostFeature(HostFeature::SSSE3) && is_defaults_zero && table_size == 1) {
        auto const indicies = ctx.reg_alloc.UseScratchXmm(code, args[2]);
        auto const xmm_table0 = ctx.reg_alloc.UseScratchXmm(code, table[0]);

        code.paddusb(indicies, code.Const(xword, 0x7070707070707070, 0x7070707070707070));
        code.pshufb(xmm_table0, indicies);

        ctx.reg_alloc.DefineValue(code, inst, xmm_table0);
    } else if (code.HasHostFeature(HostFeature::SSE41) && table_size == 1) {
        auto const indicies = ctx.reg_alloc.UseXmm(code, args[2]);
        auto const defaults = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const xmm_table0 = ctx.reg_alloc.UseScratchXmm(code, table[0]);

        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpaddusb(xmm0, indicies, code.Const(xword, 0x7070707070707070, 0x7070707070707070));
        } else {
            code.movaps(xmm0, indicies);
            code.paddusb(xmm0, code.Const(xword, 0x7070707070707070, 0x7070707070707070));
        }
        code.pshufb(xmm_table0, indicies);
        code.pblendvb(xmm_table0, defaults);

        ctx.reg_alloc.DefineValue(code, inst, xmm_table0);
    } else if (code.HasHostFeature(HostFeature::SSE41) && is_defaults_zero && table_size == 2) {
        auto const indicies = ctx.reg_alloc.UseScratchXmm(code, args[2]);
        auto const xmm_table0 = ctx.reg_alloc.UseScratchXmm(code, table[0]);
        auto const xmm_table1 = ctx.reg_alloc.UseScratchXmm(code, table[1]);

        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpaddusb(xmm0, indicies, code.Const(xword, 0x7070707070707070, 0x7070707070707070));
        } else {
            code.movaps(xmm0, indicies);
            code.paddusb(xmm0, code.Const(xword, 0x7070707070707070, 0x7070707070707070));
        }
        code.paddusb(indicies, code.Const(xword, 0x6060606060606060, 0x6060606060606060));
        code.pshufb(xmm_table0, xmm0);
        code.pshufb(xmm_table1, indicies);
        code.pblendvb(xmm_table0, xmm_table1);

        ctx.reg_alloc.DefineValue(code, inst, xmm_table0);
        return;
    } else if (code.HasHostFeature(HostFeature::AVX512_Ortho | HostFeature::AVX512BW)) {
        auto const indicies = ctx.reg_alloc.UseXmm(code, args[2]);
        auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const masked = ctx.reg_alloc.ScratchXmm(code);

        code.vpandd(masked, indicies, code.Const(xword_b, 0xF0F0F0F0F0F0F0F0, 0xF0F0F0F0F0F0F0F0));

        for (size_t i = 0; i < table_size; ++i) {
            auto const xmm_table = ctx.reg_alloc.UseScratchXmm(code, table[i]);
            const Xbyak::Opmask table_mask = k1;
            const u64 table_index = mcl::bit::replicate_element<u8, u64>(i * 16);

            code.vpcmpeqb(table_mask, masked, code.Const(xword, table_index, table_index));

            if (table_index == 0 && is_defaults_zero) {
                code.vpshufb(result | table_mask | T_z, xmm_table, indicies);
            } else {
                code.vpshufb(result | table_mask, xmm_table, indicies);
            }

            ctx.reg_alloc.Release(xmm_table);
        }

        ctx.reg_alloc.DefineValue(code, inst, result);
    } else if (code.HasHostFeature(HostFeature::SSE41)) {
        auto const indicies = ctx.reg_alloc.UseXmm(code, args[2]);
        auto const result = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const masked = ctx.reg_alloc.ScratchXmm(code);

        code.movaps(masked, code.Const(xword, 0xF0F0F0F0F0F0F0F0, 0xF0F0F0F0F0F0F0F0));
        code.pand(masked, indicies);

        for (size_t i = 0; i < table_size; ++i) {
            auto const xmm_table = ctx.reg_alloc.UseScratchXmm(code, table[i]);

            const u64 table_index = mcl::bit::replicate_element<u8, u64>(i * 16);

            if (table_index == 0) {
                code.pxor(xmm0, xmm0);
                code.pcmpeqb(xmm0, masked);
            } else if (code.HasHostFeature(HostFeature::AVX)) {
                code.vpcmpeqb(xmm0, masked, code.Const(xword, table_index, table_index));
            } else {
                code.movaps(xmm0, code.Const(xword, table_index, table_index));
                code.pcmpeqb(xmm0, masked);
            }
            code.pshufb(xmm_table, indicies);
            code.pblendvb(result, xmm_table);

            ctx.reg_alloc.Release(xmm_table);
        }

        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        const u32 stack_space = static_cast<u32>((table_size + 2) * 16);
        ctx.reg_alloc.AllocStackSpace(code, stack_space + ABI_SHADOW_SPACE);
        for (size_t i = 0; i < table_size; ++i) {
            auto const table_value = ctx.reg_alloc.UseXmm(code, table[i]);
            code.movaps(xword[rsp + ABI_SHADOW_SPACE + i * 16], table_value);
            ctx.reg_alloc.Release(table_value);
        }
        auto const defaults = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const indicies = ctx.reg_alloc.UseXmm(code, args[2]);
        code.movaps(xword[rsp + ABI_SHADOW_SPACE + table_size * 16], defaults);
        code.movaps(xword[rsp + ABI_SHADOW_SPACE + (table_size + 1) * 16], indicies);
        ctx.reg_alloc.EndOfAllocScope();
        ctx.reg_alloc.HostCall(code, nullptr);
        code.lea(code.ABI_PARAM1, ptr[rsp + ABI_SHADOW_SPACE]);
        code.lea(code.ABI_PARAM2, ptr[rsp + ABI_SHADOW_SPACE + (table_size + 0) * 16]);
        code.lea(code.ABI_PARAM3, ptr[rsp + ABI_SHADOW_SPACE + (table_size + 1) * 16]);
        code.mov(code.ABI_PARAM4.cvt32(), table_size);
        code.CallLambda([](const VectorArray<u8>* table, VectorArray<u8>& result, const VectorArray<u8>& indicies, size_t table_size) {
            for (size_t i = 0; i < result.size(); ++i) {
                const size_t index = indicies[i] / table[0].size();
                const size_t elem = indicies[i] % table[0].size();
                if (index < table_size) {
                    result[i] = table[index][elem];
                }
            }
        });
        ctx.reg_alloc.EndOfAllocScope();
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        code.movaps(result, xword[rsp + ABI_SHADOW_SPACE + (table_size + 0) * 16]);
        ctx.reg_alloc.ReleaseStackSpace(code, stack_space + ABI_SHADOW_SPACE);
        ctx.reg_alloc.DefineValue(code, inst, result);
    }
}

void EmitX64::EmitVectorTranspose8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const lower = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const upper = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    const bool part = args[2].GetImmediateU1();

    if (!part) {
        code.pand(lower, code.Const(xword, 0x00FF00FF00FF00FF, 0x00FF00FF00FF00FF));
        code.psllw(upper, 8);
    } else {
        code.psrlw(lower, 8);
        code.pand(upper, code.Const(xword, 0xFF00FF00FF00FF00, 0xFF00FF00FF00FF00));
    }
    code.por(lower, upper);

    ctx.reg_alloc.DefineValue(code, inst, lower);
}

void EmitX64::EmitVectorTranspose16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const lower = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const upper = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    const bool part = args[2].GetImmediateU1();

    if (!part) {
        code.pand(lower, code.Const(xword, 0x0000FFFF0000FFFF, 0x0000FFFF0000FFFF));
        code.pslld(upper, 16);
    } else {
        code.psrld(lower, 16);
        code.pand(upper, code.Const(xword, 0xFFFF0000FFFF0000, 0xFFFF0000FFFF0000));
    }
    code.por(lower, upper);

    ctx.reg_alloc.DefineValue(code, inst, lower);
}

void EmitX64::EmitVectorTranspose32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const lower = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const upper = ctx.reg_alloc.UseXmm(code, args[1]);
    const bool part = args[2].GetImmediateU1();

    code.shufps(lower, upper, !part ? 0b10001000 : 0b11011101);
    code.pshufd(lower, lower, 0b11011000);

    ctx.reg_alloc.DefineValue(code, inst, lower);
}

void EmitX64::EmitVectorTranspose64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto const lower = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const upper = ctx.reg_alloc.UseXmm(code, args[1]);
    const bool part = args[2].GetImmediateU1();

    code.shufpd(lower, upper, !part ? 0b00 : 0b11);

    ctx.reg_alloc.DefineValue(code, inst, lower);
}


void EmitX64::EmitVectorUnsignedAbsoluteDifference8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX)) {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        code.vpminub(tmp2, tmp0, tmp1);
        code.vpmaxub(tmp0, tmp0, tmp1);
        code.vpsubb(tmp0, tmp0, tmp2);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    } else {
        auto const temp = ctx.reg_alloc.ScratchXmm(code);
        auto const x = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        code.movdqa(temp, x);
        code.psubusb(temp, y);
        code.psubusb(y, x);
        code.por(temp, y);
        ctx.reg_alloc.DefineValue(code, inst, temp);
    }
}

void EmitX64::EmitVectorUnsignedAbsoluteDifference16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX)) {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        code.vpminuw(tmp2, tmp0, tmp1);
        code.vpmaxuw(tmp0, tmp0, tmp1);
        code.vpsubw(tmp0, tmp0, tmp2);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    } else {
        auto const temp = ctx.reg_alloc.ScratchXmm(code);
        auto const x = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        code.movdqa(temp, x);
        code.psubusw(temp, y);
        code.psubusw(y, x);
        code.por(temp, y);
        ctx.reg_alloc.DefineValue(code, inst, temp);
    }
}

void EmitX64::EmitVectorUnsignedAbsoluteDifference32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (code.HasHostFeature(HostFeature::AVX)) {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        code.vpminud(tmp2, tmp0, tmp1);
        code.vpmaxud(tmp0, tmp0, tmp1);
        code.vpsubd(tmp0, tmp0, tmp2);
        ctx.reg_alloc.DefineValue(code, inst, tmp0);
    } else if (code.HasHostFeature(HostFeature::SSE41)) {
        // See https://stackoverflow.com/questions/3380785/compute-the-absolute-difference-between-unsigned-integers-using-sse/3527267#3527267
        auto const temp = ctx.reg_alloc.ScratchXmm(code);
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
        code.movdqa(temp, x);
        code.pminud(x, y);
        code.pmaxud(temp, y);
        code.psubd(temp, x);
        ctx.reg_alloc.DefineValue(code, inst, temp);
    } else {
        auto const tmp0 = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const tmp1 = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp2 = ctx.reg_alloc.ScratchXmm(code);
        auto const tmp3 = ctx.reg_alloc.ScratchXmm(code);
        code.movdqa(tmp2, code.Const(xword, 0x8000'00008000'0000, 0x8000'00008000'0000));
        code.movdqa(tmp3, tmp1);
        code.pxor(tmp3, tmp2);
        code.pxor(tmp2, tmp0);
        code.pcmpgtd(tmp2, tmp3);
        code.psubd(tmp0, tmp1);
        code.pxor(tmp0, tmp2);
        code.psubd(tmp2, tmp0);
        //code.movdqa(tmp0, tmp2);
        ctx.reg_alloc.DefineValue(code, inst, tmp2);
    }
}

void EmitX64::EmitVectorUnsignedMultiply16(EmitContext& ctx, IR::Inst* inst) {
    const auto upper_inst = inst->GetAssociatedPseudoOperation(IR::Opcode::GetUpperFromOp);
    const auto lower_inst = inst->GetAssociatedPseudoOperation(IR::Opcode::GetLowerFromOp);

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const x = ctx.reg_alloc.UseXmm(code, args[0]);
    auto const y = ctx.reg_alloc.UseXmm(code, args[1]);

    if (upper_inst) {
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpmulhuw(result, x, y);
        } else {
            code.movdqa(result, x);
            code.pmulhuw(result, y);
        }

        ctx.reg_alloc.DefineValue(code, upper_inst, result);
    }

    if (lower_inst) {
        auto const result = ctx.reg_alloc.ScratchXmm(code);
        if (code.HasHostFeature(HostFeature::AVX)) {
            code.vpmullw(result, x, y);
        } else {
            code.movdqa(result, x);
            code.pmullw(result, y);
        }
        ctx.reg_alloc.DefineValue(code, lower_inst, result);
    }
}

void EmitX64::EmitVectorUnsignedMultiply32(EmitContext& ctx, IR::Inst* inst) {
    const auto upper_inst = inst->GetAssociatedPseudoOperation(IR::Opcode::GetUpperFromOp);
    const auto lower_inst = inst->GetAssociatedPseudoOperation(IR::Opcode::GetLowerFromOp);

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (lower_inst && !upper_inst && code.HasHostFeature(HostFeature::AVX)) {
        auto const x = ctx.reg_alloc.UseXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseXmm(code, args[1]);
        auto const result = ctx.reg_alloc.ScratchXmm(code);

        code.vpmulld(result, x, y);

        ctx.reg_alloc.DefineValue(code, lower_inst, result);
    } else if (code.HasHostFeature(HostFeature::AVX)) {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);

        if (lower_inst) {
            auto const lower_result = ctx.reg_alloc.ScratchXmm(code);
            code.vpmulld(lower_result, x, y);
            ctx.reg_alloc.DefineValue(code, lower_inst, lower_result);
        }

        auto const result = ctx.reg_alloc.ScratchXmm(code);

        code.vpmuludq(result, x, y);
        code.vpsrlq(x, x, 32);
        code.vpsrlq(y, y, 32);
        code.vpmuludq(x, x, y);
        code.shufps(result, x, 0b11011101);

        ctx.reg_alloc.DefineValue(code, upper_inst, result);
    } else {
        auto const x = ctx.reg_alloc.UseScratchXmm(code, args[0]);
        auto const y = ctx.reg_alloc.UseScratchXmm(code, args[1]);
        auto const tmp = ctx.reg_alloc.ScratchXmm(code);
        auto const upper_result = upper_inst ? ctx.reg_alloc.ScratchXmm(code) : Xbyak::Xmm{-1};
        auto const lower_result = lower_inst ? ctx.reg_alloc.ScratchXmm(code) : Xbyak::Xmm{-1};

        // calculate unsigned multiply
        code.movdqa(tmp, x);
        code.pmuludq(tmp, y);
        code.psrlq(x, 32);
        code.psrlq(y, 32);
        code.pmuludq(x, y);

        // put everything into place - only if needed
        if (upper_inst) code.pcmpeqw(upper_result, upper_result);
        if (lower_inst) code.pcmpeqw(lower_result, lower_result);
        if (upper_inst) code.psllq(upper_result, 32);
        if (lower_inst) code.psrlq(lower_result, 32);
        if (upper_inst) code.pand(upper_result, x);
        if (lower_inst) code.pand(lower_result, tmp);
        if (upper_inst) code.psrlq(tmp, 32);
        if (lower_inst) code.psllq(x, 32);
        if (upper_inst) code.por(upper_result, tmp);
        if (lower_inst) code.por(lower_result, x);
        if (upper_inst) ctx.reg_alloc.DefineValue(code, upper_inst, upper_result);
        if (lower_inst) ctx.reg_alloc.DefineValue(code, lower_inst, lower_result);
    }
}

void EmitX64::EmitVectorUnsignedRecipEstimate(EmitContext& ctx, IR::Inst* inst) {
    EmitOneArgumentFallback(code, ctx, inst, [](VectorArray<u32>& result, const VectorArray<u32>& a) {
        for (size_t i = 0; i < result.size(); i++) {
            if ((a[i] & 0x80000000) == 0) {
                result[i] = 0xFFFFFFFF;
                continue;
            }

            const u32 input = mcl::bit::get_bits<23, 31>(a[i]);
            const u32 estimate = Common::RecipEstimate(input);

            result[i] = (0b100000000 | estimate) << 23;
        }
    });
}

void EmitX64::EmitVectorUnsignedRecipSqrtEstimate(EmitContext& ctx, IR::Inst* inst) {
    EmitOneArgumentFallback(code, ctx, inst, [](VectorArray<u32>& result, const VectorArray<u32>& a) {
        for (size_t i = 0; i < result.size(); i++) {
            if ((a[i] & 0xC0000000) == 0) {
                result[i] = 0xFFFFFFFF;
                continue;
            }

            const u32 input = mcl::bit::get_bits<23, 31>(a[i]);
            const u32 estimate = Common::RecipSqrtEstimate(input);

            result[i] = (0b100000000 | estimate) << 23;
        }
    });
}

// Simple generic case for 8, 16, and 32-bit values. 64-bit values
// will need to be special-cased as we can't simply use a larger integral size.
template<typename T, typename U = std::make_unsigned_t<T>>
    requires std::is_signed_v<T>
static bool EmitVectorUnsignedSaturatedAccumulateSigned(VectorArray<U>& result, const VectorArray<T>& lhs, const VectorArray<T>& rhs) {
    static_assert(mcl::bitsizeof<T> < 64, "T must be less than 64 bits in size.");
    bool qc_flag = false;
    for (size_t i = 0; i < result.size(); i++) {
        // We treat rhs' members as unsigned, so cast to unsigned before signed to inhibit sign-extension.
        // We use the unsigned equivalent of T, as we want zero-extension to occur, rather than a plain move.
        const s64 x = s64{lhs[i]};
        const s64 y = s64(std::make_unsigned_t<U>(rhs[i]));
        const s64 sum = x + y;

        if (sum > (std::numeric_limits<U>::max)()) {
            result[i] = (std::numeric_limits<U>::max)();
            qc_flag = true;
        } else if (sum < 0) {
            result[i] = (std::numeric_limits<U>::min)();
            qc_flag = true;
        } else {
            result[i] = U(sum);
        }
    }
    return qc_flag;
}

void EmitX64::EmitVectorUnsignedSaturatedAccumulateSigned8(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturation(code, ctx, inst, EmitVectorUnsignedSaturatedAccumulateSigned<s8>);
}

void EmitX64::EmitVectorUnsignedSaturatedAccumulateSigned16(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturation(code, ctx, inst, EmitVectorUnsignedSaturatedAccumulateSigned<s16>);
}

void EmitX64::EmitVectorUnsignedSaturatedAccumulateSigned32(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturation(code, ctx, inst, EmitVectorUnsignedSaturatedAccumulateSigned<s32>);
}

void EmitX64::EmitVectorUnsignedSaturatedAccumulateSigned64(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturation(code, ctx, inst, [](VectorArray<u64>& result, const VectorArray<u64>& lhs, const VectorArray<u64>& rhs) {
        bool qc_flag = false;

        for (size_t i = 0; i < result.size(); i++) {
            const u64 x = lhs[i];
            const u64 y = rhs[i];
            const u64 res = x + y;

            // Check sign bits to determine if an overflow occurred.
            if ((~x & y & ~res) & 0x8000000000000000) {
                result[i] = UINT64_MAX;
                qc_flag = true;
            } else if ((x & ~y & res) & 0x8000000000000000) {
                result[i] = 0;
                qc_flag = true;
            } else {
                result[i] = res;
            }
        }

        return qc_flag;
    });
}

void EmitX64::EmitVectorUnsignedSaturatedNarrow16(EmitContext& ctx, IR::Inst* inst) {
    EmitNarrowUnsigned(16, false, code, ctx, inst);
}

void EmitX64::EmitVectorUnsignedSaturatedNarrow32(EmitContext& ctx, IR::Inst* inst) {
    EmitNarrowUnsigned(32, false, code, ctx, inst);
}

void EmitX64::EmitVectorUnsignedSaturatedNarrow64(EmitContext& ctx, IR::Inst* inst) {
    EmitSaturatedNarrow64(NarrowMode::Unsigned, code, ctx, inst);
}

template<typename T, typename S = std::make_signed_t<T>>
    requires std::is_unsigned_v<T>
static bool VectorUnsignedSaturatedShiftLeft(VectorArray<T>& dst, const VectorArray<T>& data, const VectorArray<T>& shift_values) {
    bool qc_flag = false;
    constexpr size_t bit_size = mcl::bitsizeof<T>;
    constexpr S negative_bit_size = -S(bit_size);
    for (size_t i = 0; i < dst.size(); i++) {
        const T element = data[i];
        const S shift = std::clamp(S(mcl::bit::sign_extend<8>(T(shift_values[i] & 0xFF))), negative_bit_size, (std::numeric_limits<S>::max)());
        if (element == 0 || shift <= negative_bit_size) {
            dst[i] = 0;
        } else if (shift < 0) {
            dst[i] = T(element >> -shift);
        } else if (shift >= S(bit_size)) {
            dst[i] = (std::numeric_limits<T>::max)();
            qc_flag = true;
        } else {
            const T shifted = element << shift;
            if ((shifted >> shift) != element) {
                dst[i] = (std::numeric_limits<T>::max)();
                qc_flag = true;
            } else {
                dst[i] = shifted;
            }
        }
    }

    return qc_flag;
}

void EmitX64::EmitVectorUnsignedSaturatedShiftLeft8(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturation(code, ctx, inst, VectorUnsignedSaturatedShiftLeft<u8>);
}

void EmitX64::EmitVectorUnsignedSaturatedShiftLeft16(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturation(code, ctx, inst, VectorUnsignedSaturatedShiftLeft<u16>);
}

void EmitX64::EmitVectorUnsignedSaturatedShiftLeft32(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturation(code, ctx, inst, VectorUnsignedSaturatedShiftLeft<u32>);
}

void EmitX64::EmitVectorUnsignedSaturatedShiftLeft64(EmitContext& ctx, IR::Inst* inst) {
    EmitTwoArgumentFallbackWithSaturation(code, ctx, inst, VectorUnsignedSaturatedShiftLeft<u64>);
}

void EmitX64::EmitVectorZeroExtend8(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pmovzxbw(a, a);
    } else {
        auto const zeros = ctx.reg_alloc.ScratchXmm(code);
        code.pxor(zeros, zeros);
        code.punpcklbw(a, zeros);
    }
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorZeroExtend16(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pmovzxwd(a, a);
    } else {
        auto const zeros = ctx.reg_alloc.ScratchXmm(code);
        code.pxor(zeros, zeros);
        code.punpcklwd(a, zeros);
    }
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorZeroExtend32(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    if (code.HasHostFeature(HostFeature::SSE41)) {
        code.pmovzxdq(a, a);
    } else {
        auto const zeros = ctx.reg_alloc.ScratchXmm(code);
        code.pxor(zeros, zeros);
        code.punpckldq(a, zeros);
    }
    ctx.reg_alloc.DefineValue(code, inst, a);
}

void EmitX64::EmitVectorZeroExtend64(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto const a = ctx.reg_alloc.UseScratchXmm(code, args[0]);
    auto const zeros = ctx.reg_alloc.ScratchXmm(code);
    code.pxor(zeros, zeros);
    code.punpcklqdq(a, zeros);
    ctx.reg_alloc.DefineValue(code, inst, a);
}

// Venture: the listed operations compute each lane independently, or move data
// only within each 64-bit half, and map all-zero lanes to all-zero lanes as
// emitted here, so zero upper halves in their vector operands give a zero upper
// half in the result. 64-bit (2S, 4H, 8B, 1D) vector arithmetic keeps feeding
// such values to VectorZeroUpper and SetD.
bool IsUpperZeroVector(BlockOfCode& code, const EmitContext& ctx, const IR::Value& value, int depth) {
    // Lane knowledge, like low-lane aliasing; without it every MOVQ stays.
    if (value.IsImmediate() || depth > 8 || !ctx.HasOptimization(OptimizationFlag::LowLaneAliasing)) {
        return false;
    }
    const IR::Inst* const inst = value.GetInstRecursive();
    const auto operand = [&](size_t index) { return IsUpperZeroVector(code, ctx, inst->GetArg(index), depth + 1); };
    switch (inst->GetOpcode()) {
    case IR::Opcode::ZeroExtendLongToQuad:
    case IR::Opcode::VectorZeroUpper:
    case IR::Opcode::ZeroVector:
    case IR::Opcode::A64GetS:             // MOVD / MOVQ loads
    case IR::Opcode::A64GetD:
    case IR::Opcode::VectorExtractLower:  // ends with MOVQ
    case IR::Opcode::VectorNarrow16:      // packs against zeros (or VPMOV*)
    case IR::Opcode::VectorNarrow32:
    case IR::Opcode::VectorNarrow64:
    case IR::Opcode::VectorSignedSaturatedNarrowToSigned64:
    case IR::Opcode::VectorSignedSaturatedNarrowToUnsigned32:
    case IR::Opcode::VectorSignedSaturatedNarrowToUnsigned64:
    case IR::Opcode::VectorUnsignedSaturatedNarrow16:
    case IR::Opcode::VectorUnsignedSaturatedNarrow32:
    case IR::Opcode::VectorUnsignedSaturatedNarrow64:
    case IR::Opcode::VectorSignedSaturatedNarrowToSigned16:
    case IR::Opcode::VectorSignedSaturatedNarrowToSigned32:
    case IR::Opcode::VectorSignedSaturatedNarrowToUnsigned16:
        return true;
    case IR::Opcode::VectorBitwiseSelect:
        return operand(1) && operand(2);
    case IR::Opcode::VectorAnd:
    case IR::Opcode::VectorOr:
    case IR::Opcode::VectorEor:
    case IR::Opcode::VectorAdd8:
    case IR::Opcode::VectorAdd16:
    case IR::Opcode::VectorAdd32:
    case IR::Opcode::VectorAdd64:
    case IR::Opcode::VectorSub8:
    case IR::Opcode::VectorSub16:
    case IR::Opcode::VectorSub32:
    case IR::Opcode::VectorSub64:
    case IR::Opcode::FPVectorAdd32:
    case IR::Opcode::FPVectorAdd64:
    case IR::Opcode::FPVectorMul32:
    case IR::Opcode::FPVectorMul64:
        // +0 + +0 and +0 * +0 are +0 in every rounding mode; NaN fixups touch NaN lanes only.
        return operand(0) && operand(1);
    case IR::Opcode::FPVectorSub32:
    case IR::Opcode::FPVectorSub64:
        // +0 - +0 is -0 when rounding toward minus infinity.
        return ctx.FPCR(inst->GetArg(2).GetU1()).RMode() == FP::RoundingMode::ToNearest_TieEven && operand(0) && operand(1);
    case IR::Opcode::VectorReverseElementsInLongGroups8:
    case IR::Opcode::VectorReverseElementsInLongGroups16:
    case IR::Opcode::VectorReverseElementsInLongGroups32:
    case IR::Opcode::VectorBroadcastElementLower16:
    case IR::Opcode::VectorBroadcastElementLower32:
        // PSHUFB/PSHUFLW/PSHUFHW within each half; PSRLDQ shifts zeros in from the top.
        return operand(0);
    case IR::Opcode::VectorSetElement32:
        return code.HasHostFeature(HostFeature::SSE41) && inst->GetArg(1).GetU8() < 2 && operand(0);
    case IR::Opcode::VectorSetElement64:
        return code.HasHostFeature(HostFeature::SSE41) && inst->GetArg(1).GetU8() == 0 && operand(0);
    default:
        return false;
    }
}

// Venture: NaN results of the scalar three-operand FP ops do not depend on
// operand order when they are the default NaN or, with InaccurateNaN, any NaN;
// other results of add and multiply never do.
static bool OrderFreeScalarNaN(const EmitContext& ctx) {
    return ctx.HasOptimization(OptimizationFlag::Unsafe_InaccurateNaN) || ctx.FPCR().DN();
}

static bool CommutesScalarFP(IR::Opcode opcode) {
    return opcode == IR::Opcode::FPAdd32 || opcode == IR::Opcode::FPAdd64 || opcode == IR::Opcode::FPMul32 || opcode == IR::Opcode::FPMul64;
}

bool SwapsScalarFPOperands(BlockOfCode& code, const EmitContext& ctx, const IR::Inst* inst) {
    return CommutesScalarFP(inst->GetOpcode()) && OrderFreeScalarNaN(ctx) &&
           !IsZeroAboveScalar(code, ctx, inst->GetArg(0), 1) && IsZeroAboveScalar(code, ctx, inst->GetArg(1), 1);
}

// Venture: a U32 or U64 that the backend keeps in a GPR reaches an XMM
// register through MOVD/MOVQ (spills reload with MOVSS/MOVSD, register copies
// keep all lanes), immediates load as XORPS or a {value, 0} constant, and the
// operations below leave the lanes above their width zero when their listed
// operands do. A false answer only costs the INSERTPS / MOVQ.
bool IsZeroAboveScalar(BlockOfCode& code, const EmitContext& ctx, const IR::Value& value, int depth) {
    if (value.IsImmediate()) {
        return true;
    }
    if (depth > 8) {
        return false;
    }
    const IR::Inst* const inst = value.GetInstRecursive();
    const auto operand = [&](size_t index) { return IsZeroAboveScalar(code, ctx, inst->GetArg(index), depth + 1); };
    switch (inst->GetOpcode()) {
    case IR::Opcode::A64GetX:
    case IR::Opcode::A64ReadMemory64:       // MOV to a GPR or MOVQ, also in the fallbacks
    case IR::Opcode::ZeroExtendWordToLong:  // INSERTPS clears lanes 1-3; otherwise a GPR or such an alias
    case IR::Opcode::FPAbs32:               // ANDPS with {mask, 0}
    case IR::Opcode::FPAbs64:
    case IR::Opcode::FPFixedS16ToSingle:  // converted into a zeroed register
    case IR::Opcode::FPFixedU16ToSingle:
    case IR::Opcode::FPFixedS32ToSingle:
    case IR::Opcode::FPFixedU32ToSingle:
    case IR::Opcode::FPFixedS64ToSingle:
    case IR::Opcode::FPFixedU64ToSingle:
    case IR::Opcode::FPFixedS16ToDouble:
    case IR::Opcode::FPFixedU16ToDouble:
    case IR::Opcode::FPFixedS32ToDouble:
    case IR::Opcode::FPFixedU32ToDouble:
    case IR::Opcode::FPFixedS64ToDouble:
        return true;
    case IR::Opcode::FPFixedU64ToDouble:
        return code.HasHostFeature(HostFeature::AVX512F);  // otherwise both halves hold the sum
    case IR::Opcode::FPNeg32:  // XORPS with {sign, 0}
    case IR::Opcode::FPNeg64:
        return operand(0);
    case IR::Opcode::ConditionalSelectFlags32:  // CMOV in a GPR, or a lane blend of the two
    case IR::Opcode::ConditionalSelectFlags64:
        return operand(1) && operand(2);
    case IR::Opcode::FPAdd32:
    case IR::Opcode::FPAdd64:
    case IR::Opcode::FPSub32:
    case IR::Opcode::FPSub64:
    case IR::Opcode::FPMul32:
    case IR::Opcode::FPMul64:
    case IR::Opcode::FPDiv32:
    case IR::Opcode::FPDiv64:
        // FPThreeOp: the result is in the first operand's register or has it as
        // the VEX first source, and default-NaN fixups blend lane 0 only. Accurate
        // NaN propagation may copy the second operand instead.
        if (!OrderFreeScalarNaN(ctx)) {
            return operand(0) && operand(1);
        }
        return operand(0) || (CommutesScalarFP(inst->GetOpcode()) && operand(1));  // SwapsScalarFPOperands
    case IR::Opcode::VectorGetElement32: {
        if (!ctx.HasOptimization(OptimizationFlag::LowLaneAliasing)) {
            return true;  // extracted into a GPR
        }
        // Lane 0 aliases the vector, other lanes are shuffled down or aliased.
        if (inst->GetArg(0).IsImmediate() || inst->GetArg(1).GetU8() != 0) {
            return false;
        }
        const IR::Inst* const vector = inst->GetArg(0).GetInstRecursive();
        const IR::Opcode source = vector->GetOpcode();
        return source == IR::Opcode::ZeroVector || source == IR::Opcode::A64GetS ||
               (source == IR::Opcode::ZeroExtendLongToQuad && !vector->GetArg(0).IsImmediate() &&
                vector->GetArg(0).GetInstRecursive()->GetOpcode() == IR::Opcode::ZeroExtendWordToLong);
    }
    case IR::Opcode::VectorGetElement64:
        if (ctx.HasOptimization(OptimizationFlag::LowLaneAliasing) && inst->GetArg(1).GetU8() == 0) {
            return IsUpperZeroVector(code, ctx, inst->GetArg(0), depth + 1);  // aliases the vector
        }
        return true;  // extracted into a GPR
    default:
        return WritesZeroExtendedWord(inst);  // in a GPR
    }
}

void EmitX64::EmitVectorZeroUpper(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (IsUpperZeroVector(code, ctx, inst->GetArg(0))) {
        ctx.reg_alloc.DefineValue(code, inst, args[0]);
        return;
    }
    const auto [source, result] = UseSourceAndResult(code, ctx, args[0]);
    code.movq(result, source);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void EmitX64::EmitZeroVector(EmitContext& ctx, IR::Inst* inst) {
    auto const a = ctx.reg_alloc.ScratchXmm(code);
    code.pxor(a, a);
    ctx.reg_alloc.DefineValue(code, inst, a);
}

}  // namespace Dynarmic::Backend::X64
