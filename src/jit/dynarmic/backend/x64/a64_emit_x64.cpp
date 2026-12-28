#include <optional>
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/x64/a64_emit_x64.h"

#include <algorithm>
#include <array>
#include <bit>
#include <iterator>
#include <fmt/format.h>
#include <fmt/ostream.h>
#include "common/assert.h"
#include "common/common_types.h"
#include "dynarmic/ir/terminal.h"
#include "dynarmic/mcl/integer_of_size.hpp"
#include <boost/container/static_vector.hpp>

#include "dynarmic/backend/x64/a64_jitstate.h"
#include "dynarmic/backend/x64/abi.h"
#include "dynarmic/backend/x64/block_of_code.h"
#include "dynarmic/backend/x64/devirtualize.h"
#include "dynarmic/backend/x64/emit_x64.h"
#include "dynarmic/backend/x64/nzcv_util.h"
#include "dynarmic/backend/x64/perf_map.h"
#include "dynarmic/interface/profiling.h"
#include "dynarmic/backend/x64/shared_code.h"
#include "dynarmic/backend/x64/stack_layout.h"
#include "dynarmic/frontend/A64/a64_location_descriptor.h"
#include "dynarmic/frontend/A64/a64_types.h"
#include "dynarmic/ir/acc_type.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/cond.h"
#include "dynarmic/ir/microinstruction.h"
#include "dynarmic/ir/opcodes.h"

// TODO: Have ARM flags in host flags and not have them use up GPR registers unless necessary.
// TODO: Actually implement that proper instruction selector you've always wanted to sweetheart.

namespace Dynarmic::Backend::X64 {

using namespace Xbyak::util;

namespace {

// Add/Sub forms that EmitAdd/EmitSub emit as LEA, which leaves host FLAGS intact.
// Materializing an immediate lhs can use XOR, so only a register lhs qualifies.
bool PreservesFlagsWithLea(IR::Inst& inst) {
    const auto opcode = inst.GetOpcode();
    const bool is_add = opcode == IR::Opcode::Add32 || opcode == IR::Opcode::Add64;
    const bool is_sub = opcode == IR::Opcode::Sub32 || opcode == IR::Opcode::Sub64;
    if (!(is_add || is_sub) || inst.GetArg(0).IsImmediate() || !inst.GetArg(1).IsImmediate() ||
        !inst.GetArg(2).IsUnsignedImmediate(is_sub ? 1 : 0) ||
        inst.GetAssociatedPseudoOperation(IR::Opcode::GetCarryFromOp) ||
        inst.GetAssociatedPseudoOperation(IR::Opcode::GetOverflowFromOp) ||
        inst.GetAssociatedPseudoOperation(IR::Opcode::GetNZCVFromOp)) {
        return false;
    }
    const s64 displacement = static_cast<s64>(inst.GetArg(1).GetImmediateAsU64());
    return displacement >= -s64(0x80000000) && displacement <= s64(0x7fffffff) &&
           (!is_sub || displacement != -s64(0x80000000));
}

// Instructions the emit loop lets sit between a flag-setting Add/Sub and the
// terminal: they emit only MOV/LEA (register-allocation moves included).
bool PreservesHostFlags(IR::Inst& inst) {
    switch (inst.GetOpcode()) {
    case IR::Opcode::Void:
    case IR::Opcode::A64GetX:
    case IR::Opcode::A64GetW:
    case IR::Opcode::A64SetX:
    case IR::Opcode::A64SetW:
        return true;
    default:
        return PreservesFlagsWithLea(inst);
    }
}

// A cached X register may supply its low word directly only when every
// consumer ignores the high bits. Keep the zero-extension guarantee for
// widening, stores, cold exits and unrecognized operations.
bool ReadsLowWord(const IR::Inst& user) {
    switch (user.GetOpcode()) {
    case IR::Opcode::Add32:
    case IR::Opcode::Sub32:
    case IR::Opcode::Mul32:
    case IR::Opcode::And32:
    case IR::Opcode::AndNot32:
    case IR::Opcode::Or32:
    case IR::Opcode::Eor32:
    case IR::Opcode::Not32:
    case IR::Opcode::SignedDiv32:
    case IR::Opcode::UnsignedDiv32:
    case IR::Opcode::ByteReverseWord:
    case IR::Opcode::CountLeadingZeros32:
        return true;
    case IR::Opcode::LogicalShiftLeft32:
    case IR::Opcode::LogicalShiftRight32:
    case IR::Opcode::ArithmeticShiftRight32:
    case IR::Opcode::BitRotateRight32:
    case IR::Opcode::ExtractRegister32:
        return WritesZeroExtendedWord(&user);
    default:
        return false;
    }
}

bool CanUseCachedWord(const IR::Inst& get, IR::Block::iterator user, IR::Block::iterator end, const NextUseTable& uses) {
    if (get.UseCount() != 1)
        return uses.AllUsersMatch(get, ReadsLowWord);
    // Keep the common single-use path local to avoid a table lookup per
    // input. A second word read may precede the binary operation.
    if (user != end && user->GetOpcode() == IR::Opcode::A64GetW)
        ++user;
    if (user == end || !ReadsLowWord(*user))
        return false;
    for (size_t i = 0; i < user->NumArgs(); ++i)
        if (user->GetArg(i).GetInstIfPresent() == &get)
            return true;
    return false;
}

// Venture: values the emit loop may compute directly in the cached register
// the next A64SetX/SetSP (64-bit) or A64SetW (word) writes: register-only
// emitters with no memory access, host call or exit that could observe that
// register early. Every path of a word producer ends in a 32-bit write of its
// result register, which zeroes bits 32-63 as A64SetW must.
bool IsResultHintable(const IR::Inst& value, bool word) {
    const auto opcode = value.GetOpcode();
    if (word) {
        switch (opcode) {
        case IR::Opcode::A64GetW:
        case IR::Opcode::Add32:
        case IR::Opcode::Sub32:
        case IR::Opcode::Mul32:
        case IR::Opcode::And32:
        case IR::Opcode::AndNot32:
        case IR::Opcode::Or32:
        case IR::Opcode::Eor32:
        case IR::Opcode::Not32:
        case IR::Opcode::ByteReverseWord:
        case IR::Opcode::CountLeadingZeros32:
        case IR::Opcode::ReplicateBit32:
        case IR::Opcode::ConditionalSelect32:
        case IR::Opcode::SignExtendByteToWord:
        case IR::Opcode::SignExtendHalfToWord:
        case IR::Opcode::ZeroExtendByteToWord:
        case IR::Opcode::ZeroExtendHalfToWord:
            return true;
        case IR::Opcode::LogicalShiftLeft32:
        case IR::Opcode::LogicalShiftRight32:
        case IR::Opcode::ArithmeticShiftRight32:
        case IR::Opcode::BitRotateRight32:
        case IR::Opcode::ExtractRegister32:
        case IR::Opcode::LogicalShiftLeftMasked32:
        case IR::Opcode::LogicalShiftRightMasked32:
        case IR::Opcode::ArithmeticShiftRightMasked32:
        case IR::Opcode::RotateRightMasked32:
            return WritesZeroExtendedWord(&value);
        default:
            return false;
        }
    }
    switch (opcode) {
    case IR::Opcode::A64GetX:
    case IR::Opcode::Add64:
    case IR::Opcode::Sub64:
    case IR::Opcode::Mul64:
    case IR::Opcode::And64:
    case IR::Opcode::AndNot64:
    case IR::Opcode::Or64:
    case IR::Opcode::Eor64:
    case IR::Opcode::Not64:
    case IR::Opcode::LogicalShiftLeft64:
    case IR::Opcode::LogicalShiftRight64:
    case IR::Opcode::ArithmeticShiftRight64:
    case IR::Opcode::LogicalShiftLeftMasked64:
    case IR::Opcode::LogicalShiftRightMasked64:
    case IR::Opcode::ArithmeticShiftRightMasked64:
    case IR::Opcode::RotateRightMasked64:
    case IR::Opcode::ExtractRegister64:
    case IR::Opcode::ConditionalSelect64:
    case IR::Opcode::SignExtendByteToLong:
    case IR::Opcode::SignExtendHalfToLong:
    case IR::Opcode::SignExtendWordToLong:
    case IR::Opcode::ZeroExtendByteToLong:
    case IR::Opcode::ZeroExtendHalfToLong:
    case IR::Opcode::ZeroExtendWordToLong:
        return true;
    default:
        return false;
    }
}

static std::optional<IR::LocationDescriptor> LinkTarget(const IR::Term::LeafTerminal& leaf) {
    if (const auto* link = std::get_if<IR::Term::LinkBlock>(&leaf))
        return link->next;
    if (const auto* fast = std::get_if<IR::Term::LinkBlockFast>(&leaf))
        return fast->next;
    return std::nullopt;
}

static bool HasLoopEdge(const IR::Block& block) {
    const auto loops = [&](const auto& branch) {
        return LinkTarget(branch.then_) == block.Location() || LinkTarget(branch.else_) == block.Location();
    };
    if (const auto* branch = std::get_if<IR::Term::If>(&block.terminal))
        return loops(*branch);
    if (const auto* check = std::get_if<IR::Term::CheckBit>(&block.terminal))
        return loops(*check);
    return false;
}

enum class NZCVUse { None, Overwrite, Other };

// An A64 instruction's effect on a later NZCV read: None (no flag access, falls
// through), Overwrite (writes N, Z, C and V without reading them) or Other
// (reads flags, transfers control, or is a system or unrecognised encoding).
NZCVUse ClassifyNZCV(u32 i) {
    const bool sf = (i >> 31) & 1;
    const bool sets_flags = (i >> 29) & 1;
    if ((i & 0x1F800000) == 0x11000000) {  // add/subtract (immediate)
        return sets_flags ? NZCVUse::Overwrite : NZCVUse::None;
    }
    if ((i & 0x1F200000) == 0x0B000000) {  // add/subtract (shifted register)
        if (((i >> 22) & 3) == 3 || (!sf && (i & 0x8000)))
            return NZCVUse::Other;
        return sets_flags ? NZCVUse::Overwrite : NZCVUse::None;
    }
    if ((i & 0x1F200000) == 0x0B200000) {  // add/subtract (extended register)
        if (((i >> 22) & 3) != 0 || ((i >> 10) & 7) > 4)
            return NZCVUse::Other;
        return sets_flags ? NZCVUse::Overwrite : NZCVUse::None;
    }
    if ((i & 0x1F000000) == 0x0A000000) {  // logical (shifted register): ANDS, BICS set flags
        if (!sf && (i & 0x8000))
            return NZCVUse::Other;
        return ((i >> 29) & 3) == 3 ? NZCVUse::Overwrite : NZCVUse::None;
    }
    if ((i & 0x1F800000) == 0x12000000) {  // logical (immediate): ANDS sets flags
        const u32 n = (i >> 22) & 1;
        const u32 imms = (i >> 10) & 0x3F;
        const u32 combined = n << 6 | (~imms & 0x3F);
        if ((!sf && n) || combined < 2)
            return NZCVUse::Other;
        const u32 levels = (u32(1) << (31 - std::countl_zero(combined))) - 1;
        if ((imms & levels) == levels)
            return NZCVUse::Other;
        return ((i >> 29) & 3) == 3 ? NZCVUse::Overwrite : NZCVUse::None;
    }
    if ((i & 0x1F800000) == 0x12800000) {  // move wide
        return ((i >> 29) & 3) == 1 || (!sf && (i & 0x400000)) ? NZCVUse::Other : NZCVUse::None;
    }
    if ((i & 0x1F000000) == 0x10000000) {  // ADR, ADRP
        return NZCVUse::None;
    }
    if ((i & 0x1F800000) == 0x13000000) {  // bitfield
        const bool n = (i >> 22) & 1;
        return ((i >> 29) & 3) == 3 || n != sf || (!sf && (i & 0x208000)) ? NZCVUse::Other : NZCVUse::None;
    }
    if ((i & 0x1F800000) == 0x13800000) {  // extract
        const bool n = (i >> 22) & 1;
        return (i & 0x60200000) || n != sf || (!sf && (i & 0x8000)) ? NZCVUse::Other : NZCVUse::None;
    }
    if ((i & 0x7FE00000) == 0x1AC00000) {  // data processing (2 source): divides, variable shifts
        const u32 opcode = (i >> 10) & 0x3F;
        return opcode == 2 || opcode == 3 || (opcode >= 8 && opcode <= 11) ? NZCVUse::None : NZCVUse::Other;
    }
    if ((i & 0x7FE00000) == 0x5AC00000) {  // data processing (1 source): RBIT, REV*, CLZ, CLS
        const u32 opcode = (i >> 10) & 0x3F;
        return ((i >> 16) & 0x1F) == 0 && opcode <= 5 && (sf || opcode != 3) ? NZCVUse::None : NZCVUse::Other;
    }
    if ((i & 0x1F000000) == 0x1B000000) {  // data processing (3 source): multiplies
        const u32 op31 = (i >> 21) & 7;
        const bool o0 = (i >> 15) & 1;
        if (((i >> 29) & 3) != 0)
            return NZCVUse::Other;
        if (op31 == 0)
            return NZCVUse::None;
        if (sf && (op31 == 1 || op31 == 5 || ((op31 == 2 || op31 == 6) && !o0)))
            return NZCVUse::None;
        return NZCVUse::Other;
    }
    if ((i & 0x3B200C00) == 0x19000400) {  // memory copy and set (FEAT_MOPS) pass state in NZCV
        return NZCVUse::Other;
    }
    if ((i & 0x0A000000) == 0x08000000) {  // loads and stores
        return NZCVUse::None;
    }
    if ((i & 0x0E000000) == 0x0E000000) {  // SIMD and floating point
        if ((i & 0xFF20FC07) == 0x1E202000)  // FCMP, FCMPE
            return ((i >> 22) & 3) == 2 ? NZCVUse::Other : NZCVUse::Overwrite;
        if ((i & 0xFF200C00) == 0x1E200400 || (i & 0xFF200C00) == 0x1E200C00)  // FCCMP(E), FCSEL
            return NZCVUse::Other;
        return NZCVUse::None;
    }
    if ((i & 0xFFFFF01F) == 0xD503201F) {  // hints
        return NZCVUse::None;
    }
    if ((i & 0xFFFFF01F) == 0xD503301F) {  // CLREX, DSB, DMB, ISB, SB
        const u32 op2 = (i >> 5) & 7;
        return op2 == 2 || op2 >= 4 ? NZCVUse::None : NZCVUse::Other;
    }
    return NZCVUse::Other;
}

// Scalar searches with one ordinary load, a constant pointer step, and
// a conditional jump to the load. Match the complete block, including
// which result feeds the branch. The fallback keeps the original IR.
struct ScalarScan {
    A64EmitX64::DoNotFastmemMarker marker;
    size_t address;
    size_t output;
    s32 stride;
    bool pre;
    unsigned bits;
    IR::Cond repeat;
    std::optional<size_t> key;
    bool reversed = false;
    std::optional<u8> bit;
};

static std::optional<ScalarScan> MatchScalarScan(A64EmitX64& e, A64EmitContext& ctx) {
    const auto& conf = e.conf;
    auto& block = ctx.block;
    if (!conf.unroll_scan_loops || block.CycleCount() < 2 || block.CycleCount() > 4 ||
        !conf.enable_bounded_halt_polling || conf.enable_cycle_counting || ctx.IsSingleStep() ||
        conf.fastmem_pointer != 0 || conf.fastmem_address_space_bits != 64 || conf.page_table ||
        !e.CompactBlockLinks() || !conf.HasOptimization(OptimizationFlag::BlockLinking) ||
        conf.diagnostic_entry.record || conf.enable_block_frame_chain || conf.very_verbose_debugging_output ||
        conf.fast_dispatch_census || conf.profile_cookie || conf.profile_function_links || conf.profile_entry_counter ||
        conf.profile_direct_call_counter || conf.profile_call_edge.record)
        return {};
    const auto terminal = block.GetTerminal();
    const auto* branch = std::get_if<IR::Term::If>(&terminal);
    const auto* check = std::get_if<IR::Term::CheckBit>(&terminal);
    if ((!branch && !check) || (branch && branch->if_ >= IR::Cond::AL))
        return {};
    const auto* yes = std::get_if<IR::Term::LinkBlock>(branch ? &branch->then_ : &check->then_);
    const auto* no = std::get_if<IR::Term::LinkBlock>(branch ? &branch->else_ : &check->else_);
    if (!yes || !no)
        return {};
    const bool taken = yes->next == block.Location();
    if ((taken ? no : yes)->next != block.EndLocation() || (taken ? yes : no)->next != block.Location() || (branch && !taken))
        return {};

    using Op = IR::Opcode;
    auto it = block.instructions.begin();
    const auto end = block.instructions.end();
    const auto take = [&](Op op) -> IR::Inst* {
        return it != end && it->GetOpcode() == op ? &*it++ : nullptr;
    };
    const auto uses = [](IR::Value v, IR::Inst* def) { return !v.IsImmediate() && v.GetInst() == def; };
    const auto reg = [](IR::Inst* inst) { return static_cast<size_t>(inst->GetArg(0).GetA64RegRef()); };
    auto* base = take(Op::A64GetX);
    auto* step = take(Op::Add64);
    const bool pre = step != nullptr;
    auto* load = take(Op::A64ReadMemory64);
    const bool wide = load != nullptr;
    if (!wide)
        load = take(Op::A64ReadMemory32);
    const bool byte = !load;
    if (byte)
        load = take(Op::A64ReadMemory8);
    auto* value = byte ? take(Op::ZeroExtendByteToWord) : load;
    auto* save = take(wide ? Op::A64SetX : Op::A64SetW);
    if (!pre)
        step = take(Op::Add64);
    auto* writeback = take(Op::A64SetX);
    if (!base || !load || !value || !save || !step || !writeback ||
        load->GetArg(2).GetAccType() != IR::AccType::NORMAL ||
        !uses(load->GetArg(1), pre ? step : base) || (byte && !uses(value->GetArg(0), load)) ||
        !uses(save->GetArg(1), value) || !uses(step->GetArg(0), base) || !step->GetArg(1).IsImmediate() ||
        !step->GetArg(2).IsImmediate() || step->GetArg(2).GetU1() || !uses(writeback->GetArg(1), step))
        return {};
    const auto stride = static_cast<s64>(step->GetArg(1).GetU64());
    if (!stride || stride < -256 || stride > 255 || reg(base) != reg(writeback) ||
        reg(base) == reg(save) || reg(base) >= 31 || reg(save) >= 31)
        return {};
    const auto marker = e.ShouldFastmem(ctx, load);
    if (!marker)
        return {};
    ScalarScan scan{*marker, reg(base), reg(save), static_cast<s32>(stride), pre, wide ? 64u : byte ? 8u : 32u,
                    IR::Cond::EQ, {}, false, {}};
    if (branch) {
        auto* key = take(wide ? Op::A64GetX : Op::A64GetW);
        auto* cmp = take(wide ? Op::Sub64 : Op::Sub32);
        auto* flags = take(Op::GetNZCVFromOp);
        auto* set = take(Op::A64SetNZCV);
        if (!key || !cmp || !flags || !set || reg(key) == scan.address || reg(key) == scan.output || reg(key) >= 31 ||
            !cmp->GetArg(2).IsImmediate() || !cmp->GetArg(2).GetU1() ||
            !uses(flags->GetArg(0), cmp) || !uses(set->GetArg(0), flags))
            return {};
        scan.reversed = uses(cmp->GetArg(0), key);
        if (!uses(cmp->GetArg(0), scan.reversed ? key : value) || !uses(cmp->GetArg(1), scan.reversed ? value : key))
            return {};
        scan.key = reg(key);
        scan.repeat = branch->if_;
    } else {
        auto* test = take(wide ? Op::IsZero64 : Op::IsZero32);
        if (test) {
            scan.repeat = taken ? IR::Cond::EQ : IR::Cond::NE;
        } else {
            if (!wide) {
                auto* extend = take(Op::ZeroExtendWordToLong);
                if (!extend || !uses(extend->GetArg(0), value))
                    return {};
                value = extend;
            }
            test = take(Op::TestBit);
            if (!test || !test->GetArg(1).IsImmediate() || test->GetArg(1).GetU8() >= 32)
                return {};
            scan.bit = test->GetArg(1).GetU8();
            scan.repeat = taken ? IR::Cond::NE : IR::Cond::EQ;
        }
        auto* set = take(Op::A64SetCheckBit);
        if (!set || !uses(test->GetArg(0), value) || !uses(set->GetArg(0), test))
            return {};
    }
    if (it != end)
        return {};
    return scan;
}

// The ordinary block has completed at least one iteration. Its load and
// stopping element are unchanged. R8 is the guest base before the next
// instruction. A faulting load leaves RDX holding the previous element,
// enough to reconstruct the exact comparison and both guest registers.
static void EmitScalarScan(A64EmitX64& e, A64EmitContext& ctx, const ScalarScan& scan, CodePtr entrypoint) {
    auto& code = e.code;
    const auto slot = [&](size_t i) { return qword[code.ABI_JIT_PTR + offsetof(A64JitState, reg) + i * sizeof(u64)]; };
    const auto read = [&](Xbyak::Reg64 reg, size_t i) {
        if (const auto cached = code.A64CachedRegister(i))
            code.mov(reg, *cached);
        else
            code.mov(reg, slot(i));
    };
    const auto write = [&](size_t i, Xbyak::Reg64 reg) {
        if (const auto cached = code.A64CachedRegister(i))
            code.mov(*cached, reg);
        else
            code.mov(slot(i), reg);
    };
    const auto pc = [&] { return reinterpret_cast<u64>(code.getCurr()); };
    const auto test = [&] {
        if (scan.key) {
            const auto lhs = scan.reversed ? rcx : rdx;
            const auto rhs = scan.reversed ? rdx : rcx;
            if (scan.bits == 64)
                code.cmp(lhs, rhs);
            else
                code.cmp(lhs.cvt32(), rhs.cvt32());
        } else if (scan.bit) {
            if (*scan.bit < 8)
                code.test(dl, u8(1u << *scan.bit));
            else
                code.test(edx, u32{1} << *scan.bit);
        } else if (scan.bits == 64) {
            code.test(rdx, rdx);
        } else {
            code.test(edx, edx);
        }
    };
    const IR::Cond stop = static_cast<IR::Cond>(static_cast<unsigned>(scan.repeat) ^ 1);
    constexpr size_t count = 4;
    std::array<u64, count> sites;
    std::array<Xbyak::Label, count> stopped;
    Xbyak::Label loop, pending;
    code.lea(r9, ptr[code.ABI_JIT_PTR + offsetof(A64JitState, halt_reason)]);
    const auto halt = dword[r9];
    read(r8, scan.address);
    read(rdx, scan.output);
    if (scan.key)
        read(rcx, *scan.key);
    code.cmp(halt, 0);
    code.jnz(pending);
    code.L(loop);
    for (size_t i = 0; i < count; ++i) {
        sites[i] = pc();
        const auto source = ptr[r8 + (scan.pre ? scan.stride : 0)];
        if (scan.bits == 64)
            code.mov(rdx, source);
        else if (scan.bits == 32)
            code.mov(edx, source);
        else
            code.movzx(edx, byte[r8 + (scan.pre ? scan.stride : 0)]);
        code.lea(r8, ptr[r8 + scan.stride]);
        test();
        stopped[i] = e.EmitCond(stop, true, true);
        if (i + 1 < count) {
            code.cmp(halt, 0);
            code.jnz(pending);
        }
    }
    code.cmp(halt, 0);
    code.jz(loop);
    code.L(pending);

    // Normal exit, pending halt, or a fault after at least one iteration.
    // The halt test clobbered FLAGS. Recreate them from the last load.
    const u64 resume = pc();
    for (auto& out : stopped)
        code.L(out);
    write(scan.address, r8);
    write(scan.output, rdx);
    test();
    if (scan.key) {
        const bool inverted = e.terminal_carry_inverted;
        e.terminal_carry_inverted = true;
        e.EmitExitNZCV();  // CF is now ARM C.
        e.terminal_carry_inverted = inverted;
    }
    auto interrupted = e.EmitCond(scan.repeat, true);
    e.EmitLeafTerminal(IR::Term::LinkBlock{ctx.block.EndLocation()}, ctx.block.Location(), false);

    // Retry the faulting load via the scalar entry. Its ordinary callback
    // handles the precise guest PC, abort status and invalidation.
    const u64 stub = pc();
    code.ret();
    code.L(interrupted);
    code.cmp(halt, 0);
    code.jne(e.PrepareLink(ctx.block.Location()).exit);
    code.jmp(entrypoint, Xbyak::CodeGenerator::T_NEAR);
    for (const u64 site : sites)
        e.EmplaceFastmemPatch(site, {resume, stub, scan.marker, false});
}

}  // namespace

A64EmitContext::A64EmitContext(const A64::UserConfig& conf, RegAlloc& reg_alloc, IR::Block& block, boost::container::stable_vector<Xbyak::Label>& shared_labels)
    : EmitContext(reg_alloc, block, shared_labels)
    , conf(conf)
{}

A64::LocationDescriptor A64EmitContext::Location() const {
    return A64::LocationDescriptor{block.Location()};
}

bool A64EmitContext::IsSingleStep() const {
    return Location().SingleStepping();
}

FP::FPCR A64EmitContext::FPCR(bool fpcr_controlled) const {
    return fpcr_controlled ? Location().FPCR() : Location().FPCR().ASIMDStandardValue();
}

A64EmitX64::A64EmitX64(BlockOfCode& code, A64::UserConfig conf, A64::Jit* jit_interface)
        : EmitX64(code), conf(conf)
        , fast_dispatch_table_mask{u32(((u64(1) << std::clamp<unsigned>(conf.fast_dispatch_table_bits, 10, 24)) - 1) << 4)}
        , fast_dispatch_table{size_t(fast_dispatch_table_mask) + sizeof(FastDispatchEntry), conf.fast_dispatch_table_pages}
        , jit_interface{jit_interface} {
    if (conf.fast_dispatch_census)
        census_shadow.emplace((size_t(1) << 18) * sizeof(u64) + (size_t(1) << 16) * sizeof(u64), true);
    if (conf.dispatch_site_cache && conf.HasOptimization(OptimizationFlag::FastDispatch) && !conf.fast_dispatch_census)
        dispatch_sites.emplace(DispatchSiteBytes(), true);
    host_return_stack = UsesHostReturnStack(conf);
    GenMemory128Accessors();
#ifdef _WIN32
    GenFastmemFallbacks();
#else
    // On demand (FastmemFallback); the full set is 2,378,138 bytes.
    xmm_read_fallbacks = true;
    code.ReserveThunkArena(2560 * 1024);
#endif
    GenTerminalHandlers();
    ResetDispatchSites();
    exception_handler.Register(code);
    code.PreludeComplete();
    InitPortableBlocks();
    if (conf.HasOptimization(OptimizationFlag::FastDispatch) && conf.fast_dispatch_table_pages)
        SeedFastDispatchTable();

    if (conf.fastmem_pointer.has_value()) {
        exception_handler.SetFastmemCallback([this](u64 rip_) {
            return FastmemCallback(rip_);
        });
    }
}

A64EmitX64::~A64EmitX64() = default;

// Venture: `select` is a ConditionalSelectFlags32/64 and the only user of
// `compare`, an FPCompare32/64 with a non-immediate operand.
static bool IsFPFlagsSelect(const IR::Inst& select, const IR::Inst& compare) {
    const auto op = select.GetOpcode();
    return (op == IR::Opcode::ConditionalSelectFlags32 || op == IR::Opcode::ConditionalSelectFlags64) &&
        !select.GetArg(3).IsImmediate() && select.GetArg(3).GetInst() == &compare && compare.UseCount() == 1 &&
        (compare.GetOpcode() == IR::Opcode::FPCompare32 || compare.GetOpcode() == IR::Opcode::FPCompare64) &&
        !(compare.GetArg(0).IsImmediate() && compare.GetArg(1).IsImmediate());
}

// FCMP/FCMPE followed by B.cond. Keep the compare FLAGS live through the NZCV
// store. The usual conditional terminal can then branch on them directly.
static void EmitFPBranch(A64EmitX64& e, A64EmitContext& ctx, IR::Inst* compare, const IR::Term::If& branch) {
    auto& code = e.code;
    auto args = ctx.reg_alloc.GetArgumentInfo(compare);
    const bool swap = FPFlagsSelectSwapsOperands(branch.if_);
    const auto lhs = ctx.reg_alloc.UseXmm(code, args[swap ? 1 : 0]);
    const auto rhs = ctx.reg_alloc.UseXmm(code, args[swap ? 0 : 1]);
    const bool signal = args[2].GetImmediateU1();
    if (compare->GetOpcode() == IR::Opcode::FPCompare32)
        signal ? code.comiss(lhs, rhs) : code.ucomiss(lhs, rhs);
    else
        signal ? code.comisd(lhs, rhs) : code.ucomisd(lhs, rhs);
    ctx.reg_alloc.EndOfAllocScope();

    // ZF:PF:CF from (U)COMIS is 000, 001, 100 or 111 for greater,
    // less, equal or unordered. Build the two ZF cases independently
    // before choosing between them. No guest temporaries remain live.
    code.mov(eax, NZCV::ToX64(swap ? 0x80000000u : 0x20000000u));
    code.mov(ecx, NZCV::ToX64(swap ? 0x20000000u : 0x80000000u));
    code.cmovb(eax, ecx);
    code.mov(ecx, NZCV::ToX64(0x60000000u));
    code.mov(edx, NZCV::ToX64(0x30000000u));
    code.cmovp(ecx, edx);
    code.cmovz(eax, ecx);
    code.mov(dword[code.ABI_JIT_PTR + offsetof(A64JitState, cpsr_nzcv)], eax);

    // Express the host comparison as unsigned conditions in borrow sense.
    // Tests of equality or unordered need ARM Z or V from the result.
    IR::Cond cond;
    switch (branch.if_) {
    case IR::Cond::EQ:
    case IR::Cond::NE:
    case IR::Cond::VS:
    case IR::Cond::VC:
        cond = branch.if_;
        code.LoadRequiredFlagsForCondFromRax(cond);
        break;
    case IR::Cond::GT:
    case IR::Cond::MI:
    case IR::Cond::CC: cond = IR::Cond::HI; break;
    case IR::Cond::GE:
    case IR::Cond::LS: cond = IR::Cond::CS; break;
    case IR::Cond::LT:
    case IR::Cond::HI: cond = IR::Cond::CC; break;
    case IR::Cond::LE:
    case IR::Cond::PL:
    case IR::Cond::CS: cond = IR::Cond::LS; break;
    default: UNREACHABLE();
    }
    e.terminal_host_flags = true;
    e.terminal_carry_inverted = true;
    e.exit_nzcv_live = {false, false}; // Already committed on both paths.
    e.EmitTerminal(IR::Term::If{cond, branch.then_, branch.else_}, ctx.Location().SetSingleStepping(false), false);
}

// Venture: an FPCompare may move later past `inst`: no memory access or exit,
// no FPCR write and no FPSR access other than accumulating cumulative
// exception flags (which commutes with the compare's own); guest register
// writes are the only other side effects allowed.
static bool FPCompareMayMovePast(const IR::Inst& inst) {
    const auto op = inst.GetOpcode();
    switch (op) {
    case IR::Opcode::A64SetW:
    case IR::Opcode::A64SetX:
    case IR::Opcode::A64SetS:
    case IR::Opcode::A64SetD:
    case IR::Opcode::A64SetQ:
    case IR::Opcode::A64SetSP:
        return true;
    default:
        break;
    }
    if (IR::IsMemoryReadOrWrite(op) || (IR::ReadsFromFPSR(op) && !IR::ReadsFromFPSRCumulativeExceptionBits(op)))
        return false;
    // FP arithmetic's only side effect is OR-ing cumulative exception flags.
    return !IR::MayHaveSideEffects(op) || IR::WritesToFPSRCumulativeExceptionBits(op);
}

/// Venture: the scaled operand (0 or 1) of an Add32/Add64 that one LEA can
/// emit as [x + y*scale]: y is a LogicalShiftLeft of the same width by 1-3 with
/// no other user, and the Add has no carry in and no flag outputs.
static std::optional<size_t> ScaledAddOperand(IR::Inst& add, const IR::Inst* host_flags_inst) {
    const bool is64 = add.GetOpcode() == IR::Opcode::Add64;
    if ((!is64 && add.GetOpcode() != IR::Opcode::Add32) || &add == host_flags_inst ||
        !add.GetArg(2).IsImmediate() || add.GetArg(2).GetU1() ||
        add.GetAssociatedPseudoOperation(IR::Opcode::GetCarryFromOp) ||
        add.GetAssociatedPseudoOperation(IR::Opcode::GetOverflowFromOp) ||
        add.GetAssociatedPseudoOperation(IR::Opcode::GetNZCVFromOp)) {
        return std::nullopt;
    }
    for (const size_t k : {size_t(1), size_t(0)}) {
        const IR::Value scaled = add.GetArg(k), other = add.GetArg(1 - k);
        if (scaled.IsImmediate() || other.IsImmediate())
            continue;
        IR::Inst* const shift = scaled.GetInst();
        if (shift->GetOpcode() != (is64 ? IR::Opcode::LogicalShiftLeft64 : IR::Opcode::LogicalShiftLeft32) ||
            shift->UseCount() != 1 || !shift->GetArg(1).IsImmediate() || shift->GetArg(1).GetU8() < 1 || shift->GetArg(1).GetU8() > 3 ||
            shift->GetAssociatedPseudoOperation(IR::Opcode::GetCarryFromOp)) {
            continue;
        }
        return k;
    }
    return std::nullopt;
}

void A64EmitX64::MarkScaledIndex(IR::Inst* inst) {
    inst->fold_index = static_cast<u32>(scaled_indices.size());
    scaled_indices.push_back(inst);
}

void A64EmitX64::FoldScaledIndices(A64EmitContext& ctx) {
    for (auto& inst : ctx.block.instructions) {
        if (ctx.IsIndexedAddress(&inst))
            continue;
        if (const auto k = ScaledAddOperand(inst, ctx.host_flags_inst))
            MarkScaledIndex(inst.GetArg(*k).GetInst());
    }
}

// A plain CMP whose subtraction and NZCV projection have no other users.
// In particular there is no architectural NZCV store, even on an abort path.
static IR::Inst* SelectCompare(IR::Inst& select) {
    const auto op = select.GetOpcode();
    if ((op != IR::Opcode::ConditionalSelectFlagsNZCV && op != IR::Opcode::ConditionalSelectFlags32 &&
         op != IR::Opcode::ConditionalSelectFlags64) || select.GetArg(3).IsImmediate())
        return nullptr;
    IR::Inst* const flags = select.GetArg(3).GetInst();
    if (flags->GetOpcode() != IR::Opcode::GetNZCVFromOp || flags->UseCount() != 1 || flags->GetArg(0).IsImmediate())
        return nullptr;
    IR::Inst* const sub = flags->GetArg(0).GetInst();
    if ((sub->GetOpcode() != IR::Opcode::Sub32 && sub->GetOpcode() != IR::Opcode::Sub64) ||
        sub->UseCount() != 1 || !sub->GetArg(2).IsUnsignedImmediate(1))
        return nullptr;
    return sub;
}

// In CMP + CCMP/CCMN the second arithmetic operation would clobber FLAGS.
// Place the first comparison just before the select, across at most eight
// pure operations. Do this before next-use analysis to keep both inputs live.
static void MoveCompareToSelect(IR::Block& block, IR::Inst& select) {
    IR::Inst* const sub = SelectCompare(select);
    if (!sub)
        return;
    IR::Inst* const flags = select.GetArg(3).GetInst();
    const IR::Block::iterator user{select};
    const IR::Block::iterator projection{*flags};
    if (std::next(IR::Block::iterator{*sub}) != projection || std::next(projection) == user)
        return;
    size_t distance = 0;
    for (auto it = std::next(projection); it != user; ++it) {
        if (it == block.instructions.end() || ++distance > 8 ||
            IR::IsMemoryReadOrWrite(it->GetOpcode()) || IR::MayHaveSideEffects(it->GetOpcode()))
            return;
    }
    block.instructions.remove(*sub);
    block.instructions.remove(*flags);
    block.instructions.insert(user, sub);
    block.instructions.insert(user, flags);
}

// A single-use CMP or FPCompare can leave host FLAGS for a following select.
static void MoveComparesToSelects(IR::Block& block) {
    for (auto iter = block.instructions.begin(); iter != block.instructions.end();) {
        IR::Inst& inst = *iter++;
        const auto op = inst.GetOpcode();
        if (op == IR::Opcode::ConditionalSelectFlagsNZCV || op == IR::Opcode::ConditionalSelectFlags32 ||
            op == IR::Opcode::ConditionalSelectFlags64) {
            MoveCompareToSelect(block, inst);
            continue;
        }
        IR::Inst& compare = inst;
        if ((op != IR::Opcode::FPCompare32 && op != IR::Opcode::FPCompare64) || compare.UseCount() != 1)
            continue;
        size_t distance = 0;
        for (auto user = iter; user != block.instructions.end() && distance < 32; ++user, ++distance) {
            if (IsFPFlagsSelect(*user, compare)) {
                if (user != iter) {
                    block.instructions.remove(compare);
                    block.instructions.insert(user, &compare);
                }
                break;
            }
            if (!FPCompareMayMovePast(*user))
                break;
        }
    }
}

/// Venture: the widest bit of a GetQ value that `user` reads through argument `index`.
static size_t QuadBitsRead(const IR::Inst& user, size_t index) {
    size_t element = 0;
    switch (user.GetOpcode()) {
    case IR::Opcode::VectorGetElement8: element = 8; break;
    case IR::Opcode::VectorGetElement16: element = 16; break;
    case IR::Opcode::VectorGetElement32: element = 32; break;
    case IR::Opcode::VectorGetElement64: element = 64; break;
    case IR::Opcode::VectorZeroUpper: return 64;
    default: return 128;
    }
    return index == 0 && user.GetArg(1).IsImmediate() ? (user.GetArg(1).GetU8() + 1) * element : 128;
}

/// Venture: a GetQ whose users read only its low 32 or 64 bits loads as GetS
/// or GetD (MOVD/MOVQ), the same bits with zeros above. Scalar S/D reads come
/// from the frontend as lane 0 of GetQ; this keeps the Q register's other lanes
/// out of scalar results, which then need no INSERTPS when they are written back
/// (IsZeroAboveScalar). After get/set elimination, so only real loads change.
static void NarrowQuadGets(IR::Block& block) {
    struct QuadGet { IR::Inst* get; size_t bits; size_t uses; };
    boost::container::small_vector<QuadGet, 16> gets;
    for (auto& inst : block.instructions) {
        if (inst.GetOpcode() == IR::Opcode::A64GetQ) {
            // This pass precedes NextUseTable::Build, which assigns fresh
            // positions to all instructions before allocation.
            inst.SetEmitPosition(static_cast<u32>(gets.size()));
            gets.push_back({&inst, 0, 0});
            continue;
        }
        if (gets.empty())
            continue;
        for (size_t index = 0; index < inst.NumArgs(); ++index) {
            const auto* producer = inst.GetArg(index).GetInstIfPresent();
            if (!producer || producer->GetOpcode() != IR::Opcode::A64GetQ)
                continue;
            const auto position = producer->GetEmitPosition();
            if (position < gets.size() && gets[position].get == producer) {
                auto& get = gets[position];
                get.bits = std::max(get.bits, QuadBitsRead(inst, index));
                ++get.uses;
            }
        }
    }
    for (const QuadGet& get : gets) {
        if (get.uses == get.get->UseCount() && get.uses != 0 && get.bits <= 64)
            get.get->ReplaceOpcode(get.bits <= 32 ? IR::Opcode::A64GetS : IR::Opcode::A64GetD);
    }
}

// Only link a conditional jump directly when this edge already needs no
// poll. Keep the same test here and in the ordinary two-jump path.
static bool SkipForwardPoll(const A64EmitX64& e, IR::LocationDescriptor source, IR::LocationDescriptor target) {
    const u64 from = A64::LocationDescriptor{source}.PC();
    const u64 to = A64::LocationDescriptor{target}.PC();
    return e.elide_forward_halt_polls && to > from &&
           to / A64::halt_polling_window_size == from / A64::halt_polling_window_size;
}

static bool CanLinkCondition(const A64EmitX64& e, IR::LocationDescriptor source, IR::LocationDescriptor target) {
    return e.conf.direct_conditional_links && e.CompactBlockLinks() &&
           e.conf.HasOptimization(OptimizationFlag::BlockLinking) && !e.conf.profile_function_links &&
           !e.conf.very_verbose_debugging_output && !e.conf.diagnostic_entry.record &&
           SkipForwardPoll(e, source, target);
}

// With scattered compilation there is no natural fallthrough. If the
// taken block is absent, give the sequential path the single
// branch. Leave nearby runs in PC order so the trailing JMP can disappear.
// Apply this only to the live copy, after capture, so disk records stay
// independent of the order the guest visits these blocks.
void A64EmitX64::OrientForwardLink(IR::LocationDescriptor source, IR::LocationDescriptor taken,
                                   IR::LocationDescriptor sequential, CodePtr entry, size_t size) {
    if (block_ranges_dirty || block_ranges_by_addr.empty() || size < 14 || taken == sequential)
        return;
    // A backward step or a gap larger than one guest instruction-cache
    // line suggests precompilation is visiting a scattered set of blocks.
    const auto previous = IR::LocationDescriptor{block_ranges_by_addr.back().location};
    const u64 from = A64::LocationDescriptor{source}.PC();
    const u64 prior = A64::LocationDescriptor{previous}.PC();
    if ((from >= prior && from - prior <= 64) || GetBasicBlock(taken))
        return;

    // Only a plain Jcc/JMP pair followed by three separators has no
    // intervening NZCV store, poll or deferred handler. Require both patch
    // records to name these precise slots in this block.
    const auto* end = static_cast<const u8*>(entry) + size;
    const auto* disp = end - 12;
    if (disp[-2] != 0x0f || (disp[-1] & 0xf0) != 0x80 || disp[4] != 0xe9 ||
        disp[9] != 0xcc || disp[10] != 0xcc || disp[11] != 0xcc)
        return;
    auto target_it = patch_information.find(taken);
    auto next_it = patch_information.find(sequential);
    if (target_it == patch_information.end() || next_it == patch_information.end() ||
        !target_it->second.unlinked_exit || !next_it->second.unlinked_exit)
        return;
    auto& target_sites = target_it->second.sites;
    auto& next_sites = next_it->second.sites;
    if (target_sites.empty() || next_sites.empty() ||
        target_sites.back().type != PortableLink::Type::JccRel32 || code.getCode() + target_sites.back().offset != disp ||
        next_sites.back().type != PortableLink::Type::Jmp || code.getCode() + next_sites.back().offset != disp + 4)
        return;

    // Invert the x64 condition, then exchange both destinations and their
    // ownership so later patching and invalidation use the new link types.
    const auto next = GetBasicBlock(sequential);
    const auto* save = code.getCurr();
    code.SetCodePtr(disp - 1);
    code.db(disp[-1] ^ 1);
    EmitPatch(PortableLink::Type::JccRel32, sequential, next ? next->entrypoint : nullptr);
    EmitPatchJmp(taken);
    code.SetCodePtr(save);
    std::swap(target_sites.back(), next_sites.back());
}

static void LinkCondition(A64EmitX64& e, IR::Cond cond, IR::LocationDescriptor target,
                          bool flags_available, bool carry_inverted = false) {
    const auto link = e.PrepareLink(target);
    const auto block = e.GetBasicBlock(target);
    e.EmitCond(cond, flags_available, carry_inverted, block ? block->entrypoint : link.exit);
    // Xbyak emits the absolute destination as a near Jcc. Only its rel32
    // operand is replaced by a later installation, patch or invalidation.
    e.RecordLinkSite(PortableLink::Type::JccRel32, target, e.code.getSize() - 4, link.info);
    e.forward_condition = target;
}

static bool EmitDirectCheckBit(A64EmitX64& e, A64EmitContext& ctx, IR::Inst* inst, const IR::Term::CheckBit& check) {
    const auto* pass = std::get_if<IR::Term::LinkBlock>(&check.then_);
    const auto* fail = std::get_if<IR::Term::LinkBlock>(&check.else_);
    if (!pass || !fail)
        return false;

    // Keep the sequential edge last, so the next compiled block can be
    // reached by fallthrough. CBZ/CBNZ and TBZ/TBNZ swap the two leaves.
    const bool reverse = pass->next == ctx.block.EndLocation();
    const auto target = reverse ? fail->next : pass->next;
    if (!CanLinkCondition(e, ctx.Location(), target))
        return false;

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto operand = ctx.reg_alloc.UseGpr(e.code, args[0]);
    if (inst->GetOpcode() == IR::Opcode::TestBit) {
        ASSERT(args[1].IsImmediate());
        e.code.bt(operand, args[1].GetImmediateU8());
        LinkCondition(e, reverse ? IR::Cond::CC : IR::Cond::CS, target, true);
    } else {
        const auto value = operand.changeBit(inst->GetOpcode() == IR::Opcode::IsZero32 ? 32 : 64);
        e.code.test(value, value);
        LinkCondition(e, reverse ? IR::Cond::NE : IR::Cond::EQ, target, true);
    }
    ctx.reg_alloc.EndOfAllocScope();
    e.EmitLeafTerminal(reverse ? check.then_ : check.else_, ctx.Location(), false);
    // Keep the footprint of the old short Jcc plus two jumps. Removing
    // one byte per block slowed scattered layouts in the replay.
    e.code.int3();
    return true;
}

// Venture: LD[A]XR / update / ST[L]XR / CBNZ status, retry. Only match
// a complete retry block without other memory, control or flag effects.
// Like ExclusivePairIsLocal this needs no generation claim. A successful
// locked operation linearizes the whole loop. The original instructions
// remain available for faults, misalignment and failed compare-exchange.
static void EmitExclusiveLoop(A64EmitX64& e, A64EmitContext& ctx) {
    const auto& conf = e.conf;
    auto& block = ctx.block;
    if (block.CycleCount() != 4 || !conf.fastmem_exclusive_access || !conf.plain_exclusive_loads ||
        conf.fastmem_pointer != 0 || conf.fastmem_address_space_bits != 64 || conf.page_table || !conf.global_monitor ||
        !conf.HasOptimization(OptimizationFlag::Unsafe_IgnoreGlobalMonitor) ||
        conf.enable_cycle_counting || ctx.IsSingleStep() || conf.very_verbose_debugging_output ||
        conf.diagnostic_entry.record || conf.enable_block_frame_chain)
        return;
    const auto& terminal = block.GetTerminal();
    const auto* check = std::get_if<IR::Term::CheckBit>(&terminal);
    if (!check)
        return;
    const auto* retry = std::get_if<IR::Term::LinkBlock>(&check->else_);
    const auto* success = std::get_if<IR::Term::LinkBlock>(&check->then_);
    if (!retry || retry->next != block.Location() || !success || success->next != block.EndLocation())
        return;

    using Op = IR::Opcode;
    auto it = block.instructions.begin();
    const auto end = block.instructions.end();
    const auto take = [&](Op op) -> IR::Inst* {
        return it != end && it->GetOpcode() == op ? &*it++ : nullptr;
    };
    auto* addr = take(Op::A64GetX);
    const bool wide = it != end && it->GetOpcode() == Op::A64ExclusiveReadMemory64;
    auto* load = take(wide ? Op::A64ExclusiveReadMemory64 : Op::A64ExclusiveReadMemory32);
    if (!addr || !load)
        return;

    // The optimizer can drop the old-value write when the arithmetic
    // overwrites the load's register. The second input may be immediate.
    const auto set = wide ? Op::A64SetX : Op::A64SetW;
    auto* old_value = take(set);
    auto* operand = take(wide ? Op::A64GetX : Op::A64GetW);
    auto* inverted = take(wide ? Op::Not64 : Op::Not32);
    if (it == end)
        return;
    auto* op = &*it++;
    const auto kind = op->GetOpcode();
    const bool add = kind == (wide ? Op::Add64 : Op::Add32);
    const bool sub = kind == (wide ? Op::Sub64 : Op::Sub32);
    const bool bic = kind == (wide ? Op::AndNot64 : Op::AndNot32);
    const bool and_op = kind == (wide ? Op::And64 : Op::And32) || bic;
    const bool or_op = kind == (wide ? Op::Or64 : Op::Or32);
    const bool eor = kind == (wide ? Op::Eor64 : Op::Eor32);
    if (!(add || sub || and_op || or_op || eor) || (inverted && !or_op && !eor))
        return;
    if ((add || sub) && (!op->GetArg(2).IsImmediate() || op->GetArg(2).GetU1() != sub))
        return;
    auto* new_value = take(set);
    auto* store = take(wide ? Op::A64ExclusiveWriteMemory64 : Op::A64ExclusiveWriteMemory32);
    auto* status = take(Op::A64SetW);
    auto* zero = take(Op::IsZero32);
    auto* cond = take(Op::A64SetCheckBit);
    const auto uses = [](IR::Value arg, const IR::Inst* inst) {
        return !arg.IsImmediate() && arg.GetInst() == inst;
    };
    if (!new_value || !store || !status || !zero || !cond || it != end ||
        !uses(load->GetArg(1), addr) || (old_value && !uses(old_value->GetArg(1), load)) ||
        !uses(op->GetArg(0), load) || !uses(new_value->GetArg(1), op) ||
        !uses(store->GetArg(1), addr) || !uses(store->GetArg(2), op) ||
        !uses(status->GetArg(1), store) || !uses(zero->GetArg(0), store) || !uses(cond->GetArg(0), zero))
        return;
    const auto rhs = op->GetArg(1);
    if (inverted && (!operand || !uses(inverted->GetArg(0), operand)))
        return;
    if (operand ? !uses(rhs, inverted ? inverted : operand) : !rhs.IsImmediate())
        return;

    // LEA sign-extends its 32-bit displacement.
    if ((add || sub) && !operand && rhs.GetImmediateAsU64() > 0x7fffffff)
        return;

    // Neither the address nor the input may change on a failed iteration.
    const auto reg = [](IR::Inst* inst) { return static_cast<size_t>(inst->GetArg(0).GetA64RegRef()); };
    const size_t base = reg(addr), after = reg(new_value), result = reg(status);
    const auto overwritten = [&](size_t index) {
        return index == after || index == result || (old_value && index == reg(old_value));
    };
    if (overwritten(base) || result == after || (operand && overwritten(reg(operand))))
        return;
    const auto load_marker = e.ShouldFastmem(ctx, load);
    const auto store_marker = e.ShouldFastmem(ctx, store);
    if (!load_marker || !store_marker)
        return;

    // RAX, RCX, RDX, R8 are scratch on block entry with or without the
    // register cache on both ABIs. Do not change guest state until success.
    auto& code = e.code;
    const auto slot = [&](size_t i) { return qword[code.ABI_JIT_PTR + offsetof(A64JitState, reg) + i * sizeof(u64)]; };
    const auto write = [&](size_t i, Xbyak::Reg64 src) {
        if (const auto cached = code.A64CachedRegister(i))
            code.mov(*cached, src);
        else
            code.mov(slot(i), src);
    };
    const auto sized = [wide](Xbyak::Reg64 r) -> Xbyak::Reg {
        if (wide)
            return r;
        return r.cvt32();
    };
    const auto cached = code.A64CachedRegister(base);
    if (!cached)
        code.mov(r8, slot(base));
    const auto address = cached.value_or(r8);
    const auto memory = wide ? qword[address] : dword[address];
    Xbyak::Label fallback;
    code.test(address.cvt8(), wide ? 7 : 3);
    code.jnz(fallback, code.T_NEAR);

    if (operand) {
        if (auto r = code.A64CachedRegister(reg(operand)))
            code.mov(rdx, *r);
        else
            code.mov(rdx, slot(reg(operand)));
        if (inverted || bic)
            code.not_(rdx);
    }
    const auto pc = [&] { return std::bit_cast<u64>(code.getCurr()); };
    u64 read_site = 0, write_site;
    const auto output = code.A64CachedRegister(after);
    if (add || sub) {
        const u64 amount = operand ? 0 : rhs.GetImmediateAsU64();
        if (operand) {
            if (sub)
                code.neg(rdx);
            code.mov(rax, rdx);
        } else {
            code.mov(rax, sub ? u64(0) - amount : amount);
        }
        write_site = pc();
        code.lock();
        code.xadd(memory, sized(rax));
        // RAX now holds the old value. Compute the stored value only
        // after success, directly in its cached host register if possible.
        const auto dst = sized(output.value_or(rcx));
        if (operand)
            code.lea(dst, ptr[rax + rdx]);
        else
            code.lea(dst, ptr[rax + (sub ? -s32(amount) : s32(amount))]);
    } else {
        if (!operand)
            code.mov(rdx, bic ? ~rhs.GetImmediateAsU64() : rhs.GetImmediateAsU64());
        read_site = pc();
        code.mov(sized(rax), memory);
        code.mov(rcx, rax);
        if (and_op)
            code.and_(sized(rcx), sized(rdx));
        else if (or_op)
            code.or_(sized(rcx), sized(rdx));
        else
            code.xor_(sized(rcx), sized(rdx));
        Xbyak::Label done;
        if (conf.elide_unchanged_exclusive_stores && store->GetArg(3).GetAccType() == IR::AccType::ATOMIC) {
            code.cmp(rcx, rax);
            code.je(done);
        }
        write_site = pc();
        code.lock();
        code.cmpxchg(memory, sized(rcx));
        // On contention use the original retry path, including its halt poll.
        code.jnz(fallback, code.T_NEAR);
        code.L(done);
    }
    code.mov(code.byte[code.ABI_JIT_PTR + offsetof(A64JitState, exclusive_state)], u8(0));
    if (old_value && reg(old_value) != result && reg(old_value) != after)
        write(reg(old_value), rax);
    if (!(add || sub) || !output)
        write(after, rcx);
    if (const auto r = code.A64CachedRegister(result))
        code.xor_(r->cvt32(), r->cvt32());
    else
        code.mov(slot(result), 0);
    e.EmitLeafTerminal(check->then_, block.Location(), false);

    // The fault handler redirects through a synthetic call. Return immediately
    // to the unfused block, preserving fault PC, register and abort semantics.
    const u64 stub = pc();
    code.ret();
    code.L(fallback);
    if (read_site)
        e.EmplaceFastmemPatch(read_site, {pc(), stub, *load_marker, false});
    e.EmplaceFastmemPatch(write_site, {pc(), stub, *store_marker, false});
}

// A portable installer can replace this straight-line prefix with a CALL.
// The stack then has an extra return address. Admit only operations that use
// host registers and the calling CPU's JitState, without stack slots, guest
// memory accesses, callbacks, or exits. New instructions default to private.
static bool IsRegisterLeafOp(const IR::Inst& inst) {
    using enum IR::Opcode;
    switch (inst.GetOpcode()) {
    case Void:
    case Identity:
    case A64GetW:
    case A64GetX:
    case A64GetSP:
    case A64SetW:
    case A64SetX:
    case A64SetSP:
    case A64SetPC:  // RET stores the guest PC in JitState. Its return prediction stays in the private tail.
    // Integer NEON. Even on SSE2 these emit only register operations
    // and JitState moves. The block-level check below still rejects any
    // spill. Keep vector fallbacks that can use the stack or call out,
    // memory operations and FP status updates private.
    case A64GetD:
    case A64GetQ:
    case A64SetD:
    case A64SetQ:
    case VectorZeroUpper:
    case ZeroVector:
    case VectorAdd8:
    case VectorAdd16:
    case VectorAdd32:
    case VectorAdd64:
    case VectorSub8:
    case VectorSub16:
    case VectorSub32:
    case VectorSub64:
    case VectorMultiply16:
    case VectorMultiply32:
    case VectorAnd:
    case VectorAndNot:
    case VectorEor:
    case VectorOr:
    case VectorNot:
    case VectorEqual8:
    case VectorEqual16:
    case VectorEqual32:
    case VectorEqual64:
    case A64GetCFlag:
    case A64SetNZCV:
    case GetNZCVFromOp:
    case GetNZFromOp:
    case GetCarryFromOp:
    case GetOverflowFromOp:
    case Add32:
    case Add64:
    case Sub32:
    case Sub64:
    case Mul32:
    case Mul64:
    case And32:
    case And64:
    case AndNot32:
    case AndNot64:
    case Eor32:
    case Eor64:
    case Or32:
    case Or64:
    case Not32:
    case Not64:
    case LogicalShiftLeft32:
    case LogicalShiftLeft64:
    case LogicalShiftRight32:
    case LogicalShiftRight64:
    case ArithmeticShiftRight32:
    case ArithmeticShiftRight64:
    case BitRotateRight32:
    case BitRotateRight64:
    case LeastSignificantWord:
    case MostSignificantWord:
    case SignExtendWordToLong:
    case ZeroExtendWordToLong:
        return true;
    default:
        return false;
    }
}

A64EmitX64::BlockDescriptor A64EmitX64::Emit(IR::Block& block) {
    SetCompilePhase(CompilePhase::Emit);
    // Supervisor-call regions below may change FPCR; their terminals use the
    // shared handlers even after an emission that ended early.
    static_fpcr_terminal = false;
    known_return.reset();
    inline_svc_ret = false;
    terminal_pc.reset();
    host_call_return.reset();
    if (conf.very_verbose_debugging_output) [[unlikely]] {
        std::puts(IR::DumpBlock(block).c_str());
    }

    code.EnableWriting();
    new (&this->reg_alloc) RegAlloc{[this] {
        std::bitset<32> gprs = any_gpr;
        if (conf.fastmem_pointer)
            gprs.reset(size_t(HostLoc::R13));
        if (conf.page_table)
            gprs.reset(size_t(HostLoc::R14));
        if (conf.enable_register_cache)
            for (const size_t index : BlockOfCode::a64_cached_indices)
                if (const auto reg = code.A64CachedRegister(index))
                    gprs.reset(size_t(reg->getIdx()));  // HostLoc GPRs follow x64 encoding order.
        return gprs;
    }(), any_xmm};

    A64EmitContext ctx{conf, reg_alloc, block, shared_labels};
    folded_addresses.clear();
    indexed_addresses.clear();
    scaled_indices.clear();
    FoldMemoryAddresses(ctx);
    ctx.folded_addresses = {folded_addresses.data(), folded_addresses.size()};
    ctx.indexed_addresses = {indexed_addresses.data(), indexed_addresses.size()};
    if (!conf.very_verbose_debugging_output) {
        MoveComparesToSelects(block);
        NarrowQuadGets(block);
    }
    const auto scan = MatchScalarScan(*this, ctx);
    // Before next-use analysis: it drops the final NZCV store and its pseudo-op.
    terminal_host_flags = false;
    exit_nzcv_ranges.clear();
    IR::Inst* const host_flags_producer = !conf.diagnostic_entry.record && conf.nzcv_exit_liveness && !conf.enable_cycle_counting &&
        !conf.very_verbose_debugging_output && !ctx.IsSingleStep() ? PrepareHostFlagsExit(ctx) : nullptr;
    ctx.host_flags_inst = host_flags_producer;
    if (!conf.very_verbose_debugging_output)
        FoldScaledIndices(ctx);
    ctx.scaled_indices = {scaled_indices.data(), scaled_indices.size()};
    bool host_flags_live = false;
    next_uses.Build(block);
    // Venture: a folded index is read by its access, not by the add.
    for (const auto& indexed : ctx.indexed_addresses)
        next_uses.AddUse(indexed.add->GetArg(indexed.index_arg).GetInst(), indexed.access);
    if (!conf.very_verbose_debugging_output)
        MarkRematerializableGets(block);
    reg_alloc.SetNextUses(&next_uses);
    // Raw LinkBlock terminals (mode changes, callbacks and translation caps)
    // remain checkpoints. Only ordinary conditional edges can skip a poll.
    elide_forward_halt_polls = conf.enable_bounded_halt_polling &&
        !conf.enable_cycle_counting && !ctx.IsSingleStep() &&
        (std::holds_alternative<IR::Term::If>(block.GetTerminal()) ||
         std::holds_alternative<IR::Term::CheckBit>(block.GetTerminal()));

    forward_condition.reset();
    // Start emitting.
    code.align(conf.block_alignment);
    const auto* const entrypoint = code.getCurr();
    const bool capturing = portable_enabled && conf.portable_block_sink;
    const size_t capture_cold_begin = code.ColdInsertionOffset();
    if (capturing)
        BeginCapture();
    loop_entry.reset();
    if (elide_forward_halt_polls && conf.compact_loop_links && CompactBlockLinks() &&
        conf.HasOptimization(OptimizationFlag::BlockLinking) && !conf.profile_cookie && !conf.profile_function_links &&
        !conf.profile_entry_counter && !conf.profile_direct_call_counter && !conf.profile_call_edge.record &&
        !conf.diagnostic_entry.record && !conf.fast_dispatch_census && !conf.very_verbose_debugging_output && HasLoopEdge(block))
        code.L(loop_entry.emplace());
    if (conf.profile_cookie && (!conf.profile_cookie_site || conf.profile_cookie_site(ctx.Location().PC())))
        code.mov(code.dword[code.ABI_JIT_PTR + offsetof(A64JitState, profile_cookie)], conf.profile_cookie(ctx.Location().PC()));
    if (conf.profile_function_links) {
        ASSERT(conf.profile_cookie && !conf.profile_cookie_site);
        // Keep the internal body aligned like an uninstrumented block.
        code.align(conf.block_alignment);
        profile_prefix_size = size_t(code.getCurr() - entrypoint);
    }
    if (conf.profile_entry_counter) {
        // Entry scratch GPRs and host flags are dead; cached X19/X20/X30
        // occupy R12/R14/RBP. Counter is owner-only and read after Run stops.
        if (const auto counter = conf.profile_entry_counter(ctx.Location().PC())) {
            code.mov(rax, reinterpret_cast<std::uintptr_t>(counter));
            code.inc(code.qword[rax]);
        }
    }
    if (conf.diagnostic_entry.record && conf.diagnostic_entry.selected &&
        conf.diagnostic_entry.selected(ctx.Location().PC())) {
        // Entry has no allocated IR temporaries. CallFunction synchronizes all
        // cached guest registers; MXCSR returns to the unchanged guest mode.
        code.SwitchMxcsrOnExit();
        code.mov(code.ABI_PARAM1, reinterpret_cast<u64>(conf.diagnostic_entry.user));
        code.mov(code.ABI_PARAM2, ctx.Location().PC());
        code.LoadJitStatePointer(code.ABI_PARAM3);
        code.CallFunction(conf.diagnostic_entry.record);
        code.SwitchMxcsrOnEntry();
    }
    // Cached X30 occupies RBP, as in Venture's original cache patch. The
    // dispatcher still saves the host RBP; emitted Windows unwind records use
    // RSP and its recorded stack slots rather than this optional frame chain.
    const bool frame_chain = !conf.enable_register_cache &&
        (conf.enable_block_frame_chain || conf.very_verbose_debugging_output);
    if (frame_chain) {
        code.mov(code.qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, abi_base_pointer)], rbp);
        code.lea(rbp, code.ptr[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, abi_base_pointer) - 8]);
    }

    DEBUG_ASSERT(block.GetCondition() == IR::Cond::AL);
    typedef void (EmitX64::*EmitHandlerFn)(EmitContext& context, IR::Inst* inst);
    constexpr EmitHandlerFn opcode_handlers[] = {
#define OPCODE(name, type, ...) &EmitX64::Emit##name,
#define A32OPC(name, type, ...)
#define A64OPC(name, type, ...)
#include "dynarmic/ir/opcodes.inc"
#undef OPCODE
#undef A32OPC
#undef A64OPC
    };
    typedef void (A64EmitX64::*A64EmitHandlerFn)(A64EmitContext& context, IR::Inst* inst);
    constexpr A64EmitHandlerFn a64_handlers[] = {
#define OPCODE(...)
#define A32OPC(...)
#define A64OPC(name, type, ...) &A64EmitX64::EmitA64##name,
#include "dynarmic/ir/opcodes.inc"
#undef OPCODE
#undef A32OPC
#undef A64OPC
    };

    bool terminal_emitted = false;
    IR::Inst* flags_inst = nullptr;
    // When the platform prefers a shared return, keep its call shared too.
    // Inlining only the call slows rotating targets. Leave the zero-mode
    // PC slots and an explicit inline dispatch request alone.
    const bool shared_calls = !conf.inline_fast_dispatch && (!conf.inline_rsb_pop || UsesCompactPopRSB() || host_return_stack) &&
                              ctx.Location().FPCR().Value() != 0;
    static_fpcr_terminal = (conf.inline_fast_dispatch || conf.inline_rsb_pop || dispatch_sites) && !conf.fast_dispatch_census &&
        std::none_of(block.instructions.begin(), block.instructions.end(), [shared_calls](const IR::Inst& inst) {
            const auto op = inst.GetOpcode();
            return op == IR::Opcode::A64SetFPCR || op == IR::Opcode::A64CallSupervisor ||
                   (shared_calls && op == IR::Opcode::PushRSB);
        });
    if ((conf.svc_return_link || host_return_stack) && conf.HasOptimization(OptimizationFlag::ReturnStackBuffer) &&
        conf.HasOptimization(OptimizationFlag::BlockLinking) && !ctx.IsSingleStep()) {
        const auto terminal = block.GetTerminal();
        const auto halt = std::get_if<IR::Term::CheckHalt>(&terminal);
        const auto leaf = halt ? &halt->else_ : std::get_if<IR::Term::LeafTerminal>(&terminal);
        if (leaf && std::holds_alternative<IR::Term::PopRSBHint>(*leaf)) {
            size_t pushes = 0;
            for (const auto& inst : block.instructions) {
                if (inst.GetOpcode() == IR::Opcode::PushRSB) {
                    ++pushes;
                    known_return = IR::LocationDescriptor{inst.GetArg(0).GetU64()};
                }
            }
            if (pushes != 1)
                known_return.reset();
        }
    }
    scan_repeat.reset();
    if (scan)
        scan_repeat.emplace();
    EmitExclusiveLoop(*this, ctx);
    bool flags_stored = false;

    // Venture: a value whose only user is the next A64SetX/SetSP of a cached
    // register (after its pseudo-operations and their NZCV store) is computed
    // in that register; the set then emits nothing.
    const auto result_hint = [this, &block](auto at) -> std::optional<HostLoc> {
        IR::Inst& value = *at;
        const bool word = value.GetType() == IR::Type::U32;
        if (!IsResultHintable(value, word))
            return std::nullopt;
        size_t pseudo_uses = 0;
        auto user = std::next(at);
        for (; user != block.instructions.end(); ++user) {
            const auto op = user->GetOpcode();
            if (op == IR::Opcode::Void || op == IR::Opcode::A64SetNZCV)
                continue;
            if (IR::IsAPseudoOperation(op) && !user->GetArg(0).IsImmediate() && user->GetArg(0).GetInst() == &value) {
                ++pseudo_uses;
                continue;
            }
            break;
        }
        if (user == block.instructions.end())
            return std::nullopt;
        const auto set_op = user->GetOpcode();
        const bool is_reg = set_op == (word ? IR::Opcode::A64SetW : IR::Opcode::A64SetX);
        if (!is_reg && (word || set_op != IR::Opcode::A64SetSP))
            return std::nullopt;
        const IR::Value set = user->GetArg(is_reg ? 1 : 0);
        if (set.IsImmediate() || set.GetInst() != &value || value.UseCount() != 1 + pseudo_uses)
            return std::nullopt;
        const auto cached = code.A64CachedRegister(is_reg ? static_cast<size_t>(user->GetArg(0).GetA64RegRef()) : 31);
        if (!cached)
            return std::nullopt;
        return static_cast<HostLoc>(cached->getIdx() + static_cast<size_t>(HostLoc::RAX));
    };

    for (auto iter = block.instructions.begin(); iter != block.instructions.end(); ++iter) {
        code.EnsureMemoryCommitted();
        auto& inst = *iter;
        reg_alloc.SetCurrentInstruction(&inst);
        auto* instruction = &inst;
        // Fuse a final FPCompare + SetNZCV with B.cond, or a final boolean
        // producer with CheckBit. Earlier stores and fault exits stay intact.
        const auto next = std::next(iter);
        const auto terminal = block.GetTerminal();
        const auto check = std::get_if<IR::Term::CheckBit>(&terminal);
        const auto opcode = instruction->GetOpcode();
        if ((opcode == IR::Opcode::FPCompare32 || opcode == IR::Opcode::FPCompare64) &&
            !conf.enable_cycle_counting && !frame_chain && !conf.very_verbose_debugging_output &&
            !conf.diagnostic_entry.record && !ctx.IsSingleStep() && !host_call_return &&
            next != block.instructions.end() && std::next(next) == block.instructions.end() &&
            next->GetOpcode() == IR::Opcode::A64SetNZCV && !next->GetArg(0).IsImmediate() &&
            next->GetArg(0).GetInst() == instruction && instruction->UseCount() == 1) {
            const auto* branch = std::get_if<IR::Term::If>(&terminal);
            if (branch && branch->if_ != IR::Cond::AL && branch->if_ != IR::Cond::NV) {
                next->Invalidate();
                EmitFPBranch(*this, ctx, instruction, *branch);
                terminal_emitted = true;
                ++iter;
                continue;
            }
        }
        if (!conf.enable_cycle_counting && !conf.very_verbose_debugging_output && check &&
            next != block.instructions.end() && std::next(next) == block.instructions.end() &&
            next->GetOpcode() == IR::Opcode::A64SetCheckBit &&
            !next->GetArg(0).IsImmediate() && next->GetArg(0).GetInst() == instruction &&
            instruction->UseCount() == 1 &&
            (opcode == IR::Opcode::IsZero32 || opcode == IR::Opcode::IsZero64 ||
             opcode == IR::Opcode::TestBit)) {
            next->Invalidate();
            if (!frame_chain && EmitDirectCheckBit(*this, ctx, instruction, *check)) {
                terminal_emitted = true;
                ++iter;
                continue;
            }
            auto args = reg_alloc.GetArgumentInfo(instruction);
            const auto operand = reg_alloc.UseGpr(code, args[0]);
            // Fall through to the poll on a continuing iteration.
            const bool reverse = loop_entry && LinkTarget(check->else_) == block.Location();
            Xbyak::Label fail;
            if (opcode == IR::Opcode::TestBit) {
                ASSERT(args[1].IsImmediate());
                code.bt(operand, args[1].GetImmediateU8());
                reverse ? code.jc(fail) : code.jnc(fail);
            } else {
                const auto value = operand.changeBit(opcode == IR::Opcode::IsZero32 ? 32 : 64);
                code.test(value, value);
                reverse ? code.jz(fail) : code.jnz(fail);
            }
            reg_alloc.EndOfAllocScope();
            if (frame_chain)
                code.mov(rbp, code.qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, abi_base_pointer)]);
            EmitLeafTerminal(reverse ? check->else_ : check->then_, ctx.Location().SetSingleStepping(false), ctx.IsSingleStep());
            code.L(fail);
            if (frame_chain)
                code.mov(rbp, code.qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, abi_base_pointer)]);
            EmitLeafTerminal(reverse ? check->then_ : check->else_, ctx.Location().SetSingleStepping(false), ctx.IsSingleStep());
            terminal_emitted = true;
            ++iter;
            continue;
        }

        // Match the immediate LEA paths in EmitAdd/EmitSub. The terminal's
        // host-FLAGS producer is never emitted as LEA.
        const bool preserves_flags_with_lea = instruction != host_flags_producer && PreservesFlagsWithLea(*instruction);

        // Memory operations, calls and unrelated arithmetic invalidate FLAGS.
        // GetW/GetX, SetW/SetX and the proven LEA paths only emit MOV/LEA,
        // including register-allocation moves. Architectural NZCV stores remain.
        ctx.select_flags_in_host = false;
        // An FPCompare right before its only user, a ConditionalSelectFlags32/64,
        // leaves its FLAGS for the select (MoveComparesToSelects).
        if (ctx.fp_flags_select != instruction)
            ctx.fp_flags_select = nullptr;
        if ((opcode == IR::Opcode::FPCompare32 || opcode == IR::Opcode::FPCompare64) && !conf.very_verbose_debugging_output &&
            next != block.instructions.end() && IsFPFlagsSelect(*next, *instruction))
            ctx.fp_flags_select = &*next;
        switch (opcode) {
        case IR::Opcode::ConditionalSelectFlags32:
        case IR::Opcode::ConditionalSelectFlags64:
        case IR::Opcode::ConditionalSelectFlagsNZCV:
            // Selecting on the FLAGS-resident NZCV emits only MOV/CMOV/CMC
            // pairs and keeps FLAGS; any other select reloads them.
            ctx.select_flags_in_host = flags_inst && !conf.very_verbose_debugging_output &&
                !instruction->GetArg(3).IsImmediate() && instruction->GetArg(3).GetInst() == flags_inst;
            if (!ctx.select_flags_in_host) {
                flags_inst = nullptr;
                flags_stored = false;
                host_flags_live = false;
            }
            break;
        case IR::Opcode::Add32:
        case IR::Opcode::Add64:
        case IR::Opcode::Sub32:
        case IR::Opcode::Sub64:
        case IR::Opcode::And32:
        case IR::Opcode::And64:
        case IR::Opcode::AndNot32:
        case IR::Opcode::AndNot64:
            if (preserves_flags_with_lea) break;
            flags_inst = instruction->GetAssociatedPseudoOperation(IR::Opcode::GetNZCVFromOp);
            flags_stored = false;
            host_flags_live = instruction == host_flags_producer;
            if (flags_inst && flags_inst->UseCount() == 1 && instruction->UseCount() == 1 &&
                !conf.very_verbose_debugging_output && next != block.instructions.end() && &*next == flags_inst) {
                const auto user = std::next(next);
                if (user != block.instructions.end() && SelectCompare(*user) == instruction)
                    ctx.select_compare = instruction;
            }
            break;
        case IR::Opcode::GetNZCVFromOp:
            if (instruction != flags_inst) {
                flags_inst = nullptr;
                flags_stored = false;
                host_flags_live = false;
            }
            break;
        case IR::Opcode::Void:  // invalidated: emits nothing
        case IR::Opcode::A64SetX:
        case IR::Opcode::A64SetW:
        case IR::Opcode::A64GetX:
        case IR::Opcode::A64GetW:
            break;
        case IR::Opcode::A64SetNZCV:
            flags_stored = !instruction->GetArg(0).IsImmediate() && instruction->GetArg(0).GetInst() == flags_inst;
            if (!flags_stored) flags_inst = nullptr;
            host_flags_live = false;
            break;
        default:
            flags_inst = nullptr;
            flags_stored = false;
            host_flags_live = false;
            break;
        }
        if ((opcode == IR::Opcode::LogicalShiftLeft32 || opcode == IR::Opcode::LogicalShiftLeft64) && ctx.IsScaledIndex(instruction)) {
            // Its only user, an Add, applies the shift as the LEA scale.
            auto args = reg_alloc.GetArgumentInfo(instruction);
            reg_alloc.DefineValue(code, instruction, args[0]);
            goto finish_this_inst;
        }
        if (const auto* indexed = opcode == IR::Opcode::Add64 ? ctx.FindIndexedAddress(instruction) : nullptr) {
            // Its only user addresses memory as [base + index*scale] and references the index itself.
            auto base = reg_alloc.GetArgument(instruction->GetArg(1 - indexed->index_arg));
            reg_alloc.DefineValue(code, instruction, base);
            goto finish_this_inst;
        }
        if (opcode == IR::Opcode::Add64 && ctx.IsFoldedAddress(instruction)) {
            // Its only user addresses memory as [base + imm32]; the value stays in base's location.
            auto args = reg_alloc.GetArgumentInfo(instruction);
            reg_alloc.DefineValue(code, instruction, args[0]);
            goto finish_this_inst;
        }
        // Both the word alias and result hints require a pinned register.
        if (conf.enable_register_cache) {
            if (opcode == IR::Opcode::A64GetW) {
                const auto cached = code.A64CachedRegister(size_t(inst.GetArg(0).GetA64RegRef()));
                if (cached && CanUseCachedWord(inst, next, block.instructions.end(), next_uses)) {
                    reg_alloc.DefineValue(code, instruction, *cached);
                    goto finish_this_inst;
                }
            }
            reg_alloc.SetResultHint(result_hint(iter));
        }
        // Call the relevant Emit* member function.
        switch (opcode) {
#define OPCODE(name, type, ...) case IR::Opcode::name: goto opcode_branch;
#define A32OPC(name, type, ...)
#define A64OPC(name, type, ...) case IR::Opcode::A64##name: goto a64_branch;
#include "dynarmic/ir/opcodes.inc"
#undef OPCODE
#undef A32OPC
#undef A64OPC
        default:
            UNREACHABLE();
        }
opcode_branch:
        if (opcode == IR::Opcode::PushRSB && (conf.profile_call_edge.record || conf.profile_direct_call_counter || known_return || host_return_stack))
            EmitPushRSB(ctx, &inst);
        else
            (this->*opcode_handlers[size_t(opcode)])(ctx, &inst);
        goto finish_this_inst;
a64_branch:
        (this->*a64_handlers[size_t(opcode) - std::size(opcode_handlers)])(ctx, &inst);
finish_this_inst:
        ctx.reg_alloc.EndOfAllocScope();
        ctx.reg_alloc.SetResultHint(std::nullopt);
#ifndef NDEBUG
        if (conf.very_verbose_debugging_output)
            EmitVerboseDebuggingOutput(reg_alloc);
#endif
    }

    reg_alloc.AssertNoMoreUses();
    if (capturing && !frame_chain && !ctx.IsSingleStep() && !terminal_emitted && !host_call_return &&
        !reg_alloc.HasSpilled() && ctx.deferred_emits.empty() && ctx.framed_deferred_emits.empty() &&
        capture.events.empty() && capture.links.empty() && capture.svcs.empty() && capture.fastmem.empty() && capture.unwind.empty()) {
        const size_t length = size_t(code.getCurr() - entrypoint);
        if (length >= SharedCode::min_body && length <= SharedCode::max_body &&
            std::all_of(block.instructions.begin(), block.instructions.end(), IsRegisterLeafOp))
            capture.leaf_size = static_cast<u32>(length);
    }
    code.EnsureMemoryCommitted();
    if (conf.enable_cycle_counting)
        EmitAddCycles(block.CycleCount());
    if (frame_chain)
        code.mov(rbp, code.qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, abi_base_pointer)]);
    terminal_nzcv_in_flags = flags_inst && flags_stored &&
        !conf.enable_cycle_counting && !conf.very_verbose_debugging_output &&
        std::holds_alternative<IR::Term::If>(block.terminal);
    if (host_flags_producer) {
        // PrepareHostFlagsExit admitted only FLAGS-preserving instructions after it.
        ASSERT(host_flags_live && !terminal_emitted);
        terminal_host_flags = true;
        terminal_carry_inverted = ctx.host_flags_carry_inverted;
    }
    if (!terminal_emitted) {
        if (host_call_return)
            EmitHostCall(*host_call_return, ctx.Location().SetSingleStepping(false), ctx.IsSingleStep(), block.terminal);
        else
            EmitTerminal(block.terminal, ctx.Location().SetSingleStepping(false), ctx.IsSingleStep());
    }
    loop_entry.reset();
    terminal_nzcv_in_flags = false;
    terminal_host_flags = false;
    if (scan) {
        code.L(*scan_repeat);
        scan_repeat.reset();
        EmitScalarScan(*this, ctx, *scan, entrypoint);
    }
    static_fpcr_terminal = false;
    code.int3();
    ctx.emitting_deferred = true;
    // Handlers that register unwind frames stay in the hot region: unwind
    // entries are appended in address order and the cold region lies beyond them.
    ctx.framed_deferred_emits.Emit([&] { code.EnsureMemoryCommitted(); });
    // Venture: deferred handlers go to the cold region when there is one.
    const bool cold = code.HasColdRegion() && !ctx.deferred_emits.empty();
    if (cold)
        code.SwitchToColdCode();
    ctx.deferred_emits.Emit([&] { code.EnsureMemoryCommitted(); });
    code.EnsureMemoryCommitted();
    code.int3();
    if (cold)
        code.SwitchToHotCode();

    const size_t size = size_t(code.getCurr() - entrypoint);

    const A64::LocationDescriptor descriptor{block.Location()};
    const A64::LocationDescriptor end_location{block.EndLocation()};

    SetCompilePhase(CompilePhase::CacheInsert);
    const u64 last_pc = end_location.PC() - 1;
    if (!capture_only) {
        block_ranges.AddRange(boost::icl::discrete_interval<u64>::closed(descriptor.PC(), last_pc), descriptor);
        // An exit without its NZCV store depends on the successor code that overwrites it.
        for (const auto& successor : exit_nzcv_ranges)
            block_ranges.AddRange(successor, descriptor);
        for (const auto& [begin, end] : inlined_code)
            block_ranges.AddRange(boost::icl::discrete_interval<u64>::closed(begin, end - 1), descriptor);
    }

    if (capturing)
        FinishCapture(descriptor, last_pc, entrypoint, size, capture_cold_begin);
    // Background workers only need the serialized copy, including
    // its invalidation ranges, outgoing links and recovery sites.
    BlockDescriptor bdesc{entrypoint, size};
    if (!capture_only) {
        if (forward_condition && !cold)
            OrientForwardLink(descriptor, *forward_condition, end_location, entrypoint, size);
        bdesc = RegisterBlock(descriptor, entrypoint, size);
    }
    SetCompilePhase(CompilePhase::Finalize);
    code.DisableWriting();
    shared_labels.clear();
    return bdesc;
}

void A64EmitX64::ReserveBlocks(size_t count) {
    // Side tables grow with the blocks at the ratio seen so far (one entry a block until there is one).
    const size_t blocks = block_descriptors.size();
    const auto grow = [&](auto& table) {
        const size_t per_block = blocks >= 1024 ? (table.size() + blocks - 1) / blocks : 1;
        table.reserve(table.size() + count * per_block);
    };
    grow(patch_information);
    grow(fastmem_patch_info);
    block_descriptors.reserve(blocks + count);
}

void A64EmitX64::ClearCache() {
    EndCapture();  // A failed emission can leave observers attached.
    EmitX64::ClearCache();
    shared_labels.clear();  // Venture: left over only by an emission that threw
    profile_internal_links.clear();
    block_ranges.ClearCache();
    ClearFastDispatchTable();
    next_dispatch_site = 0;
    if (dispatch_sites && initialized_dispatch_sites) {
        dispatch_sites->Reset();
        initialized_dispatch_sites = 0;
    }
    fastmem_patch_info.clear();
    capture_exits.clear();
}

void A64EmitX64::InvalidateCacheRanges(const boost::icl::interval_set<u64>& ranges) {
    const auto invalidated = block_ranges.InvalidateRanges(ranges);
    InvalidateBasicBlocks(invalidated);
    // Slots may hold an invalidated block's code.
    if (!invalidated.empty())
        ResetDispatchSites();
}

void A64EmitX64::MarkRematerializableGets(IR::Block& block) {
    // Venture: an uncached register's JitState slot holds the value read from it
    // until an A64SetW/SetX stores (EndRematerialization), so its reads spill for free.
    // Registers an abort exit may store are left out, as are blocks with callbacks
    // that may change guest registers.
    using Op = IR::Opcode;
    std::bitset<32> written;
    for (const auto& inst : block.instructions) {
        switch (inst.GetOpcode()) {
        case Op::A64ColdSetW:
        case Op::A64ColdSetX:
            written.set(size_t(inst.GetArg(1).GetA64RegRef()));
            break;
        case Op::A64CallSupervisor:
        case Op::A64ExceptionRaised:
        case Op::A64DataCacheOperationRaised:
        case Op::A64InstructionCacheOperationRaised:
        case Op::A64InstructionSynchronizationBarrier:
            return;
        default:
            break;
        }
    }
    for (const auto& inst : block.instructions) {
        const auto opcode = inst.GetOpcode();
        if (opcode != Op::A64GetW && opcode != Op::A64GetX)
            continue;
        const size_t index = size_t(inst.GetArg(0).GetA64RegRef());
        if (index >= 31 || written.test(index) || code.A64CachedRegister(index))
            continue;
        next_uses.SetRematerializable(&inst, {u32(offsetof(A64JitState, reg) + sizeof(u64) * index), opcode == Op::A64GetW});
    }
}

bool A64EmitX64::NZCVDeadAt(u64 pc, size_t& budget, size_t depth, std::vector<boost::icl::discrete_interval<u64>>& ranges) const {
    // Whether every path from pc overwrites NZCV before any flag read or unrecognised
    // encoding, within `budget` instructions in all. Venture: B, CBZ/CBNZ and TBZ/TBNZ
    // read no flags; the scan follows them (both ways) up to `depth` branches deep.
    // Every instruction it relies on is added to `ranges`.
    if (pc & 3)
        return false;
    for (const u64 begin = pc; budget; --budget, pc += 4) {
        const auto word = conf.callbacks->MemoryReadCode(pc);
        if (!word)
            return false;
        if (portable_enabled && conf.portable_block_sink)
            code_reads.emplace_back(pc, *word);
        const u32 i = *word;
        switch (ClassifyNZCV(i)) {
        case NZCVUse::Overwrite:
            ranges.push_back(boost::icl::discrete_interval<u64>::closed(begin, pc + 3));
            return true;
        case NZCVUse::None:
            continue;
        case NZCVUse::Other:
            break;
        }
        std::optional<u64> target;
        bool falls_through = false;
        if ((i & 0xFC000000) == 0x14000000) {  // B
            target = pc + u64(s64(s32(i << 6) >> 6) * 4);
        } else if ((i & 0x7E000000) == 0x34000000) {  // CBZ, CBNZ
            target = pc + u64(s64(s32(i << 8) >> 13) * 4);
            falls_through = true;
        } else if ((i & 0x7E000000) == 0x36000000) {  // TBZ, TBNZ
            target = pc + u64(s64(s32(i << 13) >> 18) * 4);
            falls_through = true;
        }
        if (!target || depth == 0)
            return false;
        ranges.push_back(boost::icl::discrete_interval<u64>::closed(begin, pc + 3));
        --budget;
        return NZCVDeadAt(*target, budget, depth - 1, ranges) && (!falls_through || NZCVDeadAt(pc + 4, budget, depth - 1, ranges));
    }
    return false;
}

IR::Inst* A64EmitX64::PrepareHostFlagsExit(A64EmitContext& ctx) {
    // An If terminal after a plain ADDS/SUBS whose NZCV only the final SetNZCV
    // stores: the terminal can branch on the operation's own FLAGS and store
    // NZCV just on the exits that may read it.
    exit_nzcv_live = {true, true};
    auto& block = ctx.block;
    const auto block_terminal = block.GetTerminal();
    const auto* const terminal = std::get_if<IR::Term::If>(&block_terminal);
    if (!terminal || terminal->if_ == IR::Cond::AL || terminal->if_ == IR::Cond::NV)
        return nullptr;

    // Everything after the final SetNZCV, and between its producer and it, must keep FLAGS.
    auto iter = block.instructions.end();
    IR::Inst* set_nzcv = nullptr;
    while (iter != block.instructions.begin()) {
        auto& inst = *--iter;
        if (inst.GetOpcode() == IR::Opcode::A64SetNZCV) {
            set_nzcv = &inst;
            break;
        }
        if (!PreservesHostFlags(inst))
            return nullptr;
    }
    if (!set_nzcv || set_nzcv->GetArg(0).IsImmediate())
        return nullptr;
    IR::Inst* const nzcv = set_nzcv->GetArg(0).GetInst();
    if (nzcv->GetOpcode() != IR::Opcode::GetNZCVFromOp || nzcv->UseCount() != 1)
        return nullptr;
    IR::Inst* const producer = nzcv->GetArg(0).GetInst();
    // Plain ADDS (carry in 0) or SUBS (carry in 1): emitted as ADD or CMP/SUB.
    bool carry_in_set;
    switch (producer->GetOpcode()) {
    case IR::Opcode::Add32:
    case IR::Opcode::Add64:
        carry_in_set = false;
        break;
    case IR::Opcode::Sub32:
    case IR::Opcode::Sub64:
        carry_in_set = true;
        break;
    default:
        return nullptr;
    }
    if (!producer->GetArg(2).IsImmediate() || producer->GetArg(2).GetU1() != carry_in_set)
        return nullptr;
    if (producer->GetAssociatedPseudoOperation(IR::Opcode::GetCarryFromOp) ||
        producer->GetAssociatedPseudoOperation(IR::Opcode::GetOverflowFromOp))
        return nullptr;
    while (true) {
        if (iter == block.instructions.begin())
            return nullptr;
        auto& inst = *--iter;
        if (&inst == producer)
            break;
        if (&inst != nzcv && !PreservesHostFlags(inst))
            return nullptr;
    }

    const std::array<const IR::Term::LeafTerminal*, 2> exits{&terminal->else_, &terminal->then_};
    bool any_dead = false;
    for (size_t i = 0; i < exits.size(); ++i) {
        const auto next = LinkTarget(*exits[i]);
        if (!next)
            continue;
        const u64 pc = A64::LocationDescriptor{*next}.PC();
        std::vector<boost::icl::discrete_interval<u64>> ranges;
        size_t budget = 24;
        if (NZCVDeadAt(pc, budget, 3, ranges)) {
            exit_nzcv_live[i] = false;
            exit_nzcv_ranges.insert(exit_nzcv_ranges.end(), ranges.begin(), ranges.end());
            any_dead = true;
        }
    }
    if (!any_dead) {
        exit_nzcv_ranges.clear();
        return nullptr;
    }
    set_nzcv->Invalidate();
    nzcv->Invalidate();
    return producer;
}

void A64EmitX64::EmitExitNZCV() {
    // FLAGS still hold the final Add/Sub result. Store NZCV as the flag-setting
    // emitters do: AH from LAHF with CF as ARM C, AL = OF, upper bits zero.
    code.mov(eax, 0);  // MOV, not XOR: FLAGS must survive
    if (terminal_carry_inverted)
        code.cmc();
    code.lahf();
    code.seto(code.al);
    code.mov(dword[code.ABI_JIT_PTR + offsetof(A64JitState, cpsr_nzcv)], eax);
}

size_t A64EmitX64::AllocDispatchSite() {
    const size_t ways = DispatchSiteWays();
    const size_t index = (next_dispatch_site++ & (dispatch_site_count - 1)) * ways;
    if (index >= initialized_dispatch_sites) {
        std::fill_n(dispatch_sites->data() + index, ways, FastDispatchEntry{~u64(0), terminal_handler_site_miss});
        initialized_dispatch_sites = index + ways;
    }
    return index;
}

void A64EmitX64::ResetDispatchSites() {
    // An empty slot's ~0 tag matches only a branch to PC ~0, which its handler
    // dispatches without caching. Only touch slots already allocated so unused
    // OS pages stay uncommitted.
    if (dispatch_sites && initialized_dispatch_sites)
        std::fill_n(dispatch_sites->data(), initialized_dispatch_sites,
                    FastDispatchEntry{~u64(0), terminal_handler_site_miss});
}

void A64EmitX64::ClearFastDispatchTable() {
    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        fast_dispatch_table.Reset();
        if (conf.fast_dispatch_table_pages)
            SeedFastDispatchTable();
    }
}

void A64EmitX64::SeedFastDispatchTable() {
    // Location 0 would match a zero (empty) tag. Its one possible entry gets the
    // ~0 empty tag, which no A64 location matches (the PC would be unaligned).
    // Both EmitDispatchHash paths map a zero descriptor to slot zero.
    fast_dispatch_table.data()[0] = {};
}

// CRC32 consumes only the low 32 bits of its seed. Hash the full location
// as data so high PC bits and FPCR contribute to the table index. Use the
// same zero seed for shared, per-site and inline dispatch and invalidation.
static void EmitDispatchHash(BlockOfCode& code, Xbyak::Reg64 result, Xbyak::Reg64 location, bool already_zero = false) {
    if (code.HasHostFeature(HostFeature::SSE42)) {
        if (!already_zero)
            code.xor_(result.cvt32(), result.cvt32());
        code.crc32(result, location);
    } else {
        code.mov(result, location);
    }
}

void A64EmitX64::GenTerminalHandlers() {
    // PC ends up in rcx, location_descriptor ends up in r9
    //static_assert(ABI_ALL_CALLEE_SAVE.test(size_t(HostLoc::R12)));
    const auto calculate_location_descriptor = [this] {
        // This calculation has to match up with A64::LocationDescriptor::UniqueHash
        // TODO: Optimization is available here based on known state of fpcr.
        code.mov(rdx, qword[code.ABI_JIT_PTR + offsetof(A64JitState, pc)]);
        code.mov(rcx, A64::LocationDescriptor::pc_mask);
        code.and_(rcx, rdx);
        code.mov(r9d, dword[code.ABI_JIT_PTR + offsetof(A64JitState, fpcr)]);
        code.and_(r9d, A64::LocationDescriptor::fpcr_mask);
        code.shl(r9, A64::LocationDescriptor::fpcr_shift);
        code.or_(r9, rcx);
    };

    // A cold lookup can throw or clear the cache. Keep the previous tag and
    // pointer paired until lookup succeeds. No IR spills are live at a terminal.
    // Share the low spill slots between the cold handlers. All three
    // words are beyond ABI shadow space and have short displacements.
    constexpr auto scratch = ABI_SHADOW_SPACE + offsetof(StackLayout, spill);
    const auto lookup_and_fill = [&] {
        const auto tag = qword[rsp + scratch];
        const auto entry = qword[rsp + scratch + sizeof(u64)];
        code.mov(tag, r9);
        code.mov(entry, rdx);
        code.LookupBlock();
        // Check for a stop during translation before either cache is filled.
        // RDX is free until we reload the entry. Keeping the load separate
        // also preserves the start of translated code in the common layout.
        code.mov(edx, dword[code.ABI_JIT_PTR + offsetof(A64JitState, halt_reason)]);
        code.test(edx, edx);
        code.jne(code.GetForceReturnFromRunCodeAddress());
        code.mov(rdx, entry);
        code.mov(r9, tag);
        code.mov(ptr[rdx + offsetof(FastDispatchEntry, code_ptr)], rax);
        code.mov(qword[rdx + offsetof(FastDispatchEntry, location_descriptor)], r9);
    };

    Xbyak::Label fast_dispatch_cache_miss;
    Xbyak::Label rsb_cache_miss;
    Xbyak::Label census_rsb_miss;
    // Diagnostic census: RCX and RAX are free after the location calculation
    // (RAX holds only the RSB index); host flags are dead in these handlers.
    u64* const census = conf.fast_dispatch_census;
    const auto count = [&](size_t index) {
        code.mov(rcx, u64(census));
        code.inc(qword[rcx + index * sizeof(u64)]);
    };

    code.align();
    terminal_handler_pop_rsb_hint = code.getCurr<const void*>();
    if (conf.enable_bounded_halt_polling && !conf.enable_cycle_counting) {
        code.cmp(dword[code.ABI_JIT_PTR + offsetof(A64JitState, halt_reason)], 0);
        code.jne(code.GetForceReturnFromRunCodeAddress());
    }
    calculate_location_descriptor();
    if (host_return_stack) {
        // The top entry's location matches: pop it and RET to its caller's
        // landing, which the CPU predicts from the CALL there. Otherwise empty
        // the stack, since its entries are out of step with the guest's calls.
        Xbyak::Label mismatch;
        code.mov(rax, qword[code.ABI_JIT_PTR + offsetof(A64JitState, hrs_sp)]);
        code.cmp(r9, qword[rax + 8]);
        code.jne(mismatch, code.T_NEAR);
        code.lea(rcx, ptr[rax + 16]);
        code.mov(qword[code.ABI_JIT_PTR + offsetof(A64JitState, hrs_sp)], rcx);
        code.push(qword[rax]);
        code.ret();
        code.L(mismatch);
        code.mov(rax, qword[code.ABI_JIT_PTR + offsetof(A64JitState, hrs_base)]);
        code.mov(qword[code.ABI_JIT_PTR + offsetof(A64JitState, hrs_sp)], rax);
        code.jmp(rsb_cache_miss, code.T_NEAR);
        PerfMapRegister(terminal_handler_pop_rsb_hint, code.getCurr(), "a64_terminal_handler_pop_host_return");
    } else {
    if (census)
        count(0);
    code.mov(eax, dword[code.ABI_JIT_PTR + offsetof(A64JitState, rsb_ptr)]);
    code.sub(eax, 1);
    code.and_(eax, u32(A64JitState::RSB_PTR_MASK));
    code.mov(dword[code.ABI_JIT_PTR + offsetof(A64JitState, rsb_ptr)], eax);
    code.cmp(r9, qword[code.ABI_JIT_PTR + offsetof(A64JitState, rsb_location_descriptors) + rax * sizeof(u64)]);
    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.jne(census ? census_rsb_miss : rsb_cache_miss, code.T_NEAR);
    } else {
        code.jne(code.GetReturnFromRunCodeAddress());
    }
    code.mov(rax, qword[code.ABI_JIT_PTR + offsetof(A64JitState, rsb_codeptrs) + rax * sizeof(u64)]);
    code.jmp(rax);
    if (census && conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.L(census_rsb_miss);
        count(1);
        code.jmp(rsb_cache_miss, code.T_NEAR);
    }
    PerfMapRegister(terminal_handler_pop_rsb_hint, code.getCurr(), "a64_terminal_handler_pop_rsb_hint");
    }

    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.align();
        terminal_handler_fast_dispatch_hint = code.getCurr<const void*>();
        if (conf.enable_bounded_halt_polling && !conf.enable_cycle_counting) {
            code.cmp(dword[code.ABI_JIT_PTR + offsetof(A64JitState, halt_reason)], 0);
            code.jne(code.GetForceReturnFromRunCodeAddress());
        }
        calculate_location_descriptor();
        if (census)
            count(2);
        code.L(rsb_cache_miss);
        terminal_handler_rsb_miss = code.getCurr<const void*>();
        code.mov(r8, u64(fast_dispatch_table.data()));
        EmitDispatchHash(code, rdx, r9);
        if (census) {
            // Same hash, smaller masks: what 2^18- and 2^16-entry tables would see.
            u64* const shadow = reinterpret_cast<u64*>(census_shadow->data());
            const std::pair<u64*, unsigned> sizes[] = {{shadow, 18}, {shadow + (size_t(1) << 18), 16}};
            for (size_t i = 0; i < 2; ++i) {
                Xbyak::Label hit;
                code.mov(eax, edx);
                code.and_(eax, u32(((u64(1) << sizes[i].second) - 1) << 4));
                code.shr(eax, 1);
                code.mov(rcx, u64(sizes[i].first));
                code.cmp(r9, qword[rcx + rax]);
                code.je(hit);
                code.mov(qword[rcx + rax], r9);
                count(4 + i);
                code.L(hit);
            }
        }
        code.and_(edx, fast_dispatch_table_mask);
        code.lea(rdx, ptr[r8 + rdx]);
        code.cmp(r9, qword[rdx + offsetof(FastDispatchEntry, location_descriptor)]);
        code.jne(fast_dispatch_cache_miss, code.T_NEAR);
        code.jmp(ptr[rdx + offsetof(FastDispatchEntry, code_ptr)]);
        code.L(fast_dispatch_cache_miss);
        terminal_handler_fast_dispatch_miss = code.getCurr<const void*>();
        if (census)
            count(3);
        lookup_and_fill();
        code.jmp(rax);
        PerfMapRegister(terminal_handler_fast_dispatch_hint, code.getCurr(), "a64_terminal_handler_fast_dispatch_hint");

        code.align();
        fast_dispatch_table_lookup = code.getCurr<FastDispatchEntry& (*)(u64)>();
        code.mov(code.ABI_PARAM2, u64(fast_dispatch_table.data()));
        EmitDispatchHash(code, code.ABI_RETURN, code.ABI_PARAM1);
        code.and_(code.ABI_RETURN.cvt32(), fast_dispatch_table_mask);
        code.add(code.ABI_RETURN, code.ABI_PARAM2);
        code.ret();
        PerfMapRegister(fast_dispatch_table_lookup, code.getCurr(), "a64_fast_dispatch_table_lookup");

        if (conf.dispatch_site_cache) {
            // A site's slot missed (RAX guest PC, R8 slot): the fast-dispatch
            // lookup, then the slot takes the PC and code. A PC with bits above
            // the location's 56 is never cached, so every slot tag is a plain
            // location of the sites' zero FPCR.
            constexpr size_t second_tag = sizeof(FastDispatchEntry) + offsetof(FastDispatchEntry, location_descriptor);
            constexpr size_t second_code = sizeof(FastDispatchEntry) + offsetof(FastDispatchEntry, code_ptr);
            const auto slot = qword[rsp + scratch + 2 * sizeof(u64)];
            Xbyak::Label table_miss, fill;
            code.align();
            terminal_handler_site_miss = code.getCurr<const void*>();
            // EmitSiteDispatch only runs with a static zero FPCR. An untagged
            // PC in RAX is already the location descriptor. Keep tagged PCs
            // on the full path, including a match on the empty tag (~0).
            code.mov(r9, rax);
            code.shr(rax, A64::LocationDescriptor::pc_bit_count);
            code.jnz(terminal_handler_fast_dispatch_hint);
            if (conf.dispatch_site_second_target) {
                Xbyak::Label primary_miss;
                code.cmp(r9, qword[r8 + second_tag]);
                code.jne(primary_miss);
                code.jmp(qword[r8 + second_code]);
                code.L(primary_miss);
            }
            code.mov(rcx, u64(fast_dispatch_table.data()));
            // RAX is already zero after the tag check.
            EmitDispatchHash(code, rax, r9, true);
            code.and_(eax, fast_dispatch_table_mask);
            code.cmp(r9, qword[rcx + rax + offsetof(FastDispatchEntry, location_descriptor)]);
            code.jne(table_miss, code.T_NEAR);
            // On a table hit, fall through to refill the site and jump.
            code.mov(rax, qword[rcx + rax + offsetof(FastDispatchEntry, code_ptr)]);
            code.L(fill);
            if (conf.dispatch_site_second_target) {
                // Only rotate on a successful refill. The first target may
                // become cold when the site switches to a different pair.
                code.mov(rcx, qword[r8 + offsetof(FastDispatchEntry, location_descriptor)]);
                code.mov(rdx, qword[r8 + offsetof(FastDispatchEntry, code_ptr)]);
                code.mov(qword[r8 + second_tag], rcx);
                code.mov(qword[r8 + second_code], rdx);
            }
            code.mov(qword[r8 + offsetof(FastDispatchEntry, location_descriptor)], r9);
            code.mov(qword[r8 + offsetof(FastDispatchEntry, code_ptr)], rax);
            code.jmp(rax);
            // Only a lookup through C++ clobbers the slot and descriptor.
            code.L(table_miss);
            code.lea(rdx, ptr[rcx + rax]);
            code.mov(slot, r8);
            lookup_and_fill();
            code.mov(r8, slot);
            code.jmp(fill, code.T_NEAR);
            PerfMapRegister(terminal_handler_site_miss, code.getCurr(), "a64_terminal_handler_site_miss");
        }
    }

    if (conf.compact_rsb_pop && conf.HasOptimization(OptimizationFlag::ReturnStackBuffer) && !host_return_stack && !census) {
        // Compact return sites: `call rsb_pop_lookup; jmp rax`. The lookup is the
        // shared pop handler ending in RET with the target in RAX, so each site
        // keeps its own indirect jump while CALL and RET stay paired. A miss
        // returns the shared miss path with R9 set, as the pop handler leaves it.
        Xbyak::Label miss, halt;
        code.align();
        rsb_pop_lookup = code.getCurr<const void*>();
        if (conf.enable_bounded_halt_polling && !conf.enable_cycle_counting) {
            code.cmp(dword[code.ABI_JIT_PTR + offsetof(A64JitState, halt_reason)], 0);
            code.jne(halt, code.T_NEAR);
        }
        calculate_location_descriptor();
        code.mov(eax, dword[code.ABI_JIT_PTR + offsetof(A64JitState, rsb_ptr)]);
        code.sub(eax, 1);
        code.and_(eax, u32(A64JitState::RSB_PTR_MASK));
        code.mov(dword[code.ABI_JIT_PTR + offsetof(A64JitState, rsb_ptr)], eax);
        code.cmp(r9, qword[code.ABI_JIT_PTR + offsetof(A64JitState, rsb_location_descriptors) + rax * sizeof(u64)]);
        code.jne(miss, code.T_NEAR);
        code.mov(rax, qword[code.ABI_JIT_PTR + offsetof(A64JitState, rsb_codeptrs) + rax * sizeof(u64)]);
        code.ret();
        code.L(miss);
        code.mov(rax, u64(conf.HasOptimization(OptimizationFlag::FastDispatch) ? terminal_handler_rsb_miss : code.GetReturnFromRunCodeAddress()));
        code.ret();
        code.L(halt);
        code.mov(rax, u64(code.GetForceReturnFromRunCodeAddress()));
        code.ret();
        PerfMapRegister(rsb_pop_lookup, code.getCurr(), "a64_rsb_pop_lookup");
    }
}

void A64EmitX64::EmitStaticLocationDescriptor(IR::LocationDescriptor initial_location) {
    // A folded RET comes straight from CheckHalt with its PC already in R9.
    if (!inline_svc_ret && conf.enable_bounded_halt_polling && !conf.enable_cycle_counting) {
        code.cmp(dword[code.ABI_JIT_PTR + offsetof(A64JitState, halt_reason)], 0);
        code.jne(code.GetForceReturnFromRunCodeAddress());
    }
    if (terminal_pc && *terminal_pc != r9) {
        code.mov(r9, A64::LocationDescriptor::pc_mask);
        code.and_(r9, *terminal_pc);
    } else {
        if (!terminal_pc)
            code.mov(r9, qword[code.ABI_JIT_PTR + offsetof(A64JitState, pc)]);
        code.shl(r9, 64 - A64::LocationDescriptor::pc_bit_count);
        code.shr(r9, 64 - A64::LocationDescriptor::pc_bit_count);
    }
    const u64 fpcr = u64(A64::LocationDescriptor{initial_location}.FPCR().Value() & A64::LocationDescriptor::fpcr_mask)
                     << A64::LocationDescriptor::fpcr_shift;
    if (std::has_single_bit(fpcr)) {
        code.bts(r9, u8(std::countr_zero(fpcr)));
    } else if (fpcr) {
        code.mov(rcx, fpcr);
        code.or_(r9, rcx);
    }
}

bool A64EmitX64::UsesCompactPopRSB() const {
    return rsb_pop_lookup != nullptr;
}

void A64EmitX64::EmitInlinePopRSB(IR::LocationDescriptor initial_location) {
    // The shared pop handler at this return site, so each site has its own host
    // indirect jump. A mismatch joins the fast-dispatch lookup with R9 set.
    EmitStaticLocationDescriptor(initial_location);
    code.mov(eax, dword[code.ABI_JIT_PTR + offsetof(A64JitState, rsb_ptr)]);
    code.sub(eax, 1);
    code.and_(eax, u32(A64JitState::RSB_PTR_MASK));
    code.mov(dword[code.ABI_JIT_PTR + offsetof(A64JitState, rsb_ptr)], eax);
    code.cmp(r9, qword[code.ABI_JIT_PTR + offsetof(A64JitState, rsb_location_descriptors) + rax * sizeof(u64)]);
    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.jne(terminal_handler_rsb_miss);
    } else {
        code.jne(code.GetReturnFromRunCodeAddress());
    }
    code.jmp(qword[code.ABI_JIT_PTR + offsetof(A64JitState, rsb_codeptrs) + rax * sizeof(u64)]);
}

void A64EmitX64::EmitKnownReturn(IR::LocationDescriptor initial_location, bool is_single_step) {
    // The shared pop handler's location calculation (R9). FPCR is loaded, not
    // assumed: the supervisor call may have changed it, or PC.
    code.mov(rdx, qword[code.ABI_JIT_PTR + offsetof(A64JitState, pc)]);
    code.mov(rcx, A64::LocationDescriptor::pc_mask);
    code.and_(rcx, rdx);
    code.mov(r9d, dword[code.ABI_JIT_PTR + offsetof(A64JitState, fpcr)]);
    code.and_(r9d, A64::LocationDescriptor::fpcr_mask);
    code.shl(r9, A64::LocationDescriptor::fpcr_shift);
    code.or_(r9, rcx);
    code.mov(rcx, known_return->Value());
    code.cmp(r9, rcx);
    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.jne(terminal_handler_rsb_miss);
    } else {
        code.jne(code.GetReturnFromRunCodeAddress());
    }
    EmitLeafTerminal(IR::Term::LinkBlockFast{*known_return}, initial_location, is_single_step);
}

void A64EmitX64::EmitHostCall(IR::LocationDescriptor return_location, IR::LocationDescriptor initial_location,
                              bool is_single_step, const IR::Term::Terminal& terminal) {
    // A CALL gives the CPU's return predictor this site's landing; the callee
    // POPs it back off the frame (the predictor keeps it) and records
    // {landing, return location} on the host return stack before leaving
    // through the block's own exit. A full stack restarts from its sentinel;
    // the dropped entries only stop predicting.
    Xbyak::Label room, enter;
    code.call(enter);
    // Landing: the pop handler's RET arrives here with the entry's location
    // matched and popped, and PC set.
    EmitLeafTerminal(IR::Term::LinkBlockFast{return_location}, initial_location, is_single_step);
    code.L(enter);
    code.pop(rcx);
    code.mov(rax, qword[code.ABI_JIT_PTR + offsetof(A64JitState, hrs_sp)]);
    code.sub(rax, 16);
    code.cmp(rax, qword[code.ABI_JIT_PTR + offsetof(A64JitState, hrs_limit)]);
    code.jae(room);
    code.mov(rax, qword[code.ABI_JIT_PTR + offsetof(A64JitState, hrs_base)]);
    code.sub(rax, 16);
    code.L(room);
    code.mov(qword[rax], rcx);
    code.mov(rcx, return_location.Value());
    code.mov(qword[rax + 8], rcx);
    code.mov(qword[code.ABI_JIT_PTR + offsetof(A64JitState, hrs_sp)], rax);
    EmitTerminal(terminal, initial_location, is_single_step);
}

void A64EmitX64::EmitInlineFastDispatch(IR::LocationDescriptor initial_location) {
    // The shared handler's lookup with this block's FPCR as a constant; misses
    // join the handler with the same registers (R9 location, RDX entry).
    EmitStaticLocationDescriptor(initial_location);
    code.mov(r8, u64(fast_dispatch_table.data()));
    EmitDispatchHash(code, rdx, r9);
    code.and_(edx, fast_dispatch_table_mask);
    code.add(rdx, r8);
    code.cmp(r9, qword[rdx + offsetof(FastDispatchEntry, location_descriptor)]);
    code.jne(terminal_handler_fast_dispatch_miss);
    code.jmp(ptr[rdx + offsetof(FastDispatchEntry, code_ptr)]);
}

void A64EmitX64::EmitSiteDispatch() {
    // The shared handlers' halt poll, then this site's slot: a matching PC jumps
    // to its cached code, a mismatch refills the slot (RAX PC, R8 slot).
    if (conf.enable_bounded_halt_polling && !conf.enable_cycle_counting) {
        code.cmp(dword[code.ABI_JIT_PTR + offsetof(A64JitState, halt_reason)], 0);
        code.jne(code.GetForceReturnFromRunCodeAddress());
    }
    FastDispatchEntry* const slot = dispatch_sites->data() + AllocDispatchSite();
    if (!terminal_pc)
        code.mov(rax, qword[code.ABI_JIT_PTR + offsetof(A64JitState, pc)]);
    else if (*terminal_pc != rax)
        code.mov(rax, *terminal_pc);
    code.mov(r8, u64(slot));
    code.cmp(rax, qword[r8 + offsetof(FastDispatchEntry, location_descriptor)]);
    code.jne(terminal_handler_site_miss);
    code.jmp(qword[r8 + offsetof(FastDispatchEntry, code_ptr)]);
}

void A64EmitX64::EmitCallEdge(A64EmitContext& ctx, u64 target, u32 kind, bool dynamic) {
    if (!conf.profile_call_edge.record) return;
    // Full normal ABI/cache/FP synchronization. Diagnostics cannot change the
    // guest's rounding mode or clobber cached state, including BLR X30.
    // Target is already committed; release its temporary register locks.
    ctx.reg_alloc.EndOfAllocScope();
    code.SwitchMxcsrOnExit();
    ctx.reg_alloc.HostCall(code, nullptr);
    code.mov(code.ABI_PARAM1, reinterpret_cast<u64>(conf.profile_call_edge.user));
    code.mov(code.ABI_PARAM2, A64::LocationDescriptor{ctx.block.EndLocation()}.PC() - 4);
    if (dynamic) code.mov(code.ABI_PARAM3, code.qword[code.ABI_JIT_PTR + offsetof(A64JitState, pc)]);
    else code.mov(code.ABI_PARAM3, target);
    code.mov(code.ABI_PARAM4.cvt32(), kind);
    code.CallFunction(conf.profile_call_edge.record);
    code.SwitchMxcsrOnEntry();
    ctx.reg_alloc.EndOfAllocScope();
}

void A64EmitX64::EmitPushRSB(EmitContext& ctx, IR::Inst* inst) {
    if (conf.profile_direct_call_counter) {
        const auto terminal = ctx.block.GetTerminal();
        const auto direct = std::get_if<IR::Term::LeafTerminal>(&terminal);
        const auto halt = std::get_if<IR::Term::CheckHalt>(&terminal);
        const auto leaf = direct ? direct : halt ? &halt->else_ : nullptr;
        std::optional<u64> target;
        if (const auto link = leaf ? std::get_if<IR::Term::LinkBlockFast>(leaf) : nullptr)
            target = A64::LocationDescriptor{link->next}.PC();
        else if (const auto link = leaf ? std::get_if<IR::Term::LinkBlock>(leaf) : nullptr)
            target = A64::LocationDescriptor{link->next}.PC();
        if (target) {
            const auto from = A64::LocationDescriptor{ctx.block.EndLocation()}.PC() - 4;
            if (const auto counter = conf.profile_direct_call_counter(from, *target)) {
                code.pushfq();
                code.push(rax);
                code.mov(rax, reinterpret_cast<std::uintptr_t>(counter));
                code.inc(code.qword[rax]);
                code.pop(rax);
                code.popfq();
            }
        }
    }
    if (conf.profile_call_edge.record) {
        const auto terminal = ctx.block.GetTerminal();
        const auto direct = std::get_if<IR::Term::LeafTerminal>(&terminal);
        const auto halt = std::get_if<IR::Term::CheckHalt>(&terminal);
        const auto leaf = direct ? direct : halt ? &halt->else_ : nullptr;
        if (const auto link = leaf ? std::get_if<IR::Term::LinkBlockFast>(leaf) : nullptr)
            EmitCallEdge(static_cast<A64EmitContext&>(ctx), A64::LocationDescriptor{link->next}.PC(), 1);
        else if (const auto link = leaf ? std::get_if<IR::Term::LinkBlock>(leaf) : nullptr)
            EmitCallEdge(static_cast<A64EmitContext&>(ctx), A64::LocationDescriptor{link->next}.PC(), 1);
    }
    // A known return is popped by this block's own exit: no entry to push.
    // With the host return stack the block's exit pushes it (EmitHostCall).
    if (known_return)
        return;
    if (host_return_stack) {
        if (!static_cast<A64EmitContext&>(ctx).IsSingleStep())
            host_call_return = IR::LocationDescriptor{inst->GetArg(0).GetU64()};
        return;
    }
    if (conf.HasOptimization(OptimizationFlag::ReturnStackBuffer))
        EmitX64::EmitPushRSB(ctx, inst);
}

void A64EmitX64::EmitA64SetCheckBit(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg8 to_store = ctx.reg_alloc.UseGpr(code, args[0]).cvt8();
    code.mov(code.byte[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, check_bit)], to_store);
}

void A64EmitX64::EmitA64GetCFlag(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.mov(result, dword[code.ABI_JIT_PTR + offsetof(A64JitState, cpsr_nzcv)]);
    code.shr(result, NZCV::x64_c_flag_bit);
    code.and_(result, 1);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A64EmitX64::EmitA64GetNZCVRaw(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 nzcv_raw = ctx.reg_alloc.ScratchGpr(code).cvt32();

    code.mov(nzcv_raw, dword[code.ABI_JIT_PTR + offsetof(A64JitState, cpsr_nzcv)]);

    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();
        code.mov(tmp, NZCV::x64_mask);
        code.pext(nzcv_raw, nzcv_raw, tmp);
        code.shl(nzcv_raw, 28);
    } else {
        code.and_(nzcv_raw, NZCV::x64_mask);
        code.imul(nzcv_raw, nzcv_raw, NZCV::from_x64_multiplier);
        code.and_(nzcv_raw, NZCV::arm_mask);
    }

    ctx.reg_alloc.DefineValue(code, inst, nzcv_raw);
}

void A64EmitX64::EmitA64SetNZCVRaw(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg32 nzcv_raw = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();

    code.shr(nzcv_raw, 28);
    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();
        code.mov(tmp, NZCV::x64_mask);
        code.pdep(nzcv_raw, nzcv_raw, tmp);
    } else {
        code.imul(nzcv_raw, nzcv_raw, NZCV::to_x64_multiplier);
        code.and_(nzcv_raw, NZCV::x64_mask);
    }
    code.mov(dword[code.ABI_JIT_PTR + offsetof(A64JitState, cpsr_nzcv)], nzcv_raw);
}

void A64EmitX64::EmitA64SetNZCV(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    // A plain store: no scratch copy of a value that selects or the terminal still use.
    const Xbyak::Reg32 to_store = ctx.reg_alloc.UseGpr(code, args[0]).cvt32();
    code.mov(dword[code.ABI_JIT_PTR + offsetof(A64JitState, cpsr_nzcv)], to_store);
}

void A64EmitX64::EmitA64GetW(A64EmitContext& ctx, IR::Inst* inst) {
    const A64::Reg reg = inst->GetArg(0).GetA64RegRef();
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr(code).cvt32();

    if (const auto cached = code.A64CachedRegister(static_cast<size_t>(reg)))
        code.mov(result, cached->cvt32());
    else
        code.mov(result, dword[code.ABI_JIT_PTR + offsetof(A64JitState, reg) + sizeof(u64) * static_cast<size_t>(reg)]);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A64EmitX64::EmitA64GetX(A64EmitContext& ctx, IR::Inst* inst) {
    const A64::Reg reg = inst->GetArg(0).GetA64RegRef();
    if (const auto cached = code.A64CachedRegister(static_cast<size_t>(reg))) {
        // Venture: the value aliases its cache register, read in place; writes
        // to the register and host calls move live aliases out first.
        ctx.reg_alloc.DefineValue(code, inst, *cached);
        return;
    }
    const Xbyak::Reg64 result = ctx.reg_alloc.ScratchGpr(code);
    code.mov(result, qword[code.ABI_JIT_PTR + offsetof(A64JitState, reg) + sizeof(u64) * static_cast<size_t>(reg)]);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A64EmitX64::EmitA64GetS(A64EmitContext& ctx, IR::Inst* inst) {
    const A64::Vec vec = inst->GetArg(0).GetA64VecRef();
    const auto addr = qword[code.ABI_JIT_PTR + offsetof(A64JitState, vec) + sizeof(u64) * 2 * static_cast<size_t>(vec)];

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    code.movd(result, addr);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A64EmitX64::EmitA64GetD(A64EmitContext& ctx, IR::Inst* inst) {
    const A64::Vec vec = inst->GetArg(0).GetA64VecRef();
    const auto addr = qword[code.ABI_JIT_PTR + offsetof(A64JitState, vec) + sizeof(u64) * 2 * static_cast<size_t>(vec)];

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    code.movq(result, addr);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A64EmitX64::EmitA64GetQ(A64EmitContext& ctx, IR::Inst* inst) {
    const A64::Vec vec = inst->GetArg(0).GetA64VecRef();
    const auto addr = xword[code.ABI_JIT_PTR + offsetof(A64JitState, vec) + sizeof(u64) * 2 * static_cast<size_t>(vec)];

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    code.movaps(result, addr);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

// The register cache addresses SP as GPR index 31.
static_assert(offsetof(A64JitState, sp) == offsetof(A64JitState, reg) + sizeof(u64) * 31);

void A64EmitX64::EmitA64GetSP(A64EmitContext& ctx, IR::Inst* inst) {
    if (const auto cached = code.A64CachedRegister(31)) {
        ctx.reg_alloc.DefineValue(code, inst, *cached);  // as GetX
        return;
    }
    const Xbyak::Reg64 result = ctx.reg_alloc.ScratchGpr(code);
    code.mov(result, qword[code.ABI_JIT_PTR + offsetof(A64JitState, sp)]);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A64EmitX64::EmitA64GetFPCR(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.mov(result, dword[code.ABI_JIT_PTR + offsetof(A64JitState, fpcr)]);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

static u32 GetFPSRImpl(A64JitState* jit_state) {
    return jit_state->GetFpsr();
}

void A64EmitX64::EmitA64GetFPSR(A64EmitContext& ctx, IR::Inst* inst) {
    if (EmitMaskedFPSR(ctx, inst, next_uses))
        return;

    ctx.reg_alloc.HostCall(code, inst);
    code.LoadJitStatePointer(code.ABI_PARAM1);
    code.stmxcsr(code.dword[code.ABI_JIT_PTR + offsetof(A64JitState, guest_MXCSR)]);
    code.CallFunction(GetFPSRImpl);
}

void A64EmitX64::EmitA64SetW(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A64::Reg reg = inst->GetArg(0).GetA64RegRef();
    if (const auto cached = code.A64CachedRegister(static_cast<size_t>(reg))) {
        // A word producer's value is only ever here when computed in place (result hint).
        if (ctx.reg_alloc.IsInRegister(args[1], *cached) && IsResultHintable(*inst->GetArg(1).GetInst(), true))
            return;
        ctx.reg_alloc.MovePinnedValuesOut(code, *cached);
        if (args[1].IsImmediate()) {
            code.mov(cached->cvt32(), args[1].GetImmediateU32());
        } else if (args[1].IsInXmm(ctx.reg_alloc)) {
            const auto value = ctx.reg_alloc.UseXmm(code, args[1]);
            code.movd(cached->cvt32(), value);
        } else {
            const auto value = ctx.reg_alloc.UseGpr(code, args[1]);
            code.mov(cached->cvt32(), value.cvt32());
        }
        return;
    }
    ctx.reg_alloc.EndRematerialization(code, u32(offsetof(A64JitState, reg) + sizeof(u64) * static_cast<size_t>(reg)));
    const auto addr = qword[code.ABI_JIT_PTR + offsetof(A64JitState, reg) + sizeof(u64) * static_cast<size_t>(reg)];
    if (args[1].FitsInImmediateS32()) {
        code.mov(addr, args[1].GetImmediateS32());
    } else if (args[1].IsInXmm(ctx.reg_alloc)) {
        // Venture: MOVD zero-extends into the register that is stored.
        const Xbyak::Xmm value = ctx.reg_alloc.UseXmm(code, args[1]);
        const Xbyak::Reg64 to_store = ctx.reg_alloc.ScratchGpr(code);
        code.movd(to_store.cvt32(), value);
        code.mov(addr, to_store);
    } else if (!args[1].IsImmediate() && WritesZeroExtendedWord(inst->GetArg(1).GetInst())) {
        // Venture: the producer wrote a 32-bit register; bits 32-63 are clear.
        code.mov(addr, ctx.reg_alloc.UseGpr(code, args[1]));
    } else {
        // The zero-extending MOV into a fresh register is also the copy, so a
        // value with later uses costs one MOV rather than a copy plus a MOV.
        const Xbyak::Reg32 value = ctx.reg_alloc.UseGpr(code, args[1]).cvt32();
        const Xbyak::Reg64 to_store = ctx.reg_alloc.ScratchGpr(code);
        code.mov(to_store.cvt32(), value);
        code.mov(addr, to_store);
    }
}

void A64EmitX64::EmitA64SetX(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A64::Reg reg = inst->GetArg(0).GetA64RegRef();
    if (const auto cached = code.A64CachedRegister(static_cast<size_t>(reg))) {
        if (ctx.reg_alloc.IsInRegister(args[1], *cached))
            return;  // computed in place (result hint), or a no-op move
        ctx.reg_alloc.MovePinnedValuesOut(code, *cached);
        if (args[1].IsImmediate()) {
            code.mov(*cached, args[1].GetImmediateU64());
        } else if (args[1].IsInXmm(ctx.reg_alloc)) {
            const auto value = ctx.reg_alloc.UseXmm(code, args[1]);
            code.movq(*cached, value);
        } else {
            const auto value = ctx.reg_alloc.UseGpr(code, args[1]);
            code.mov(*cached, value);
        }
        return;
    }
    ctx.reg_alloc.EndRematerialization(code, u32(offsetof(A64JitState, reg) + sizeof(u64) * static_cast<size_t>(reg)));
    const auto addr = qword[code.ABI_JIT_PTR + offsetof(A64JitState, reg) + sizeof(u64) * static_cast<size_t>(reg)];
    if (args[1].FitsInImmediateS32()) {
        code.mov(addr, args[1].GetImmediateS32());
    } else if (args[1].IsInXmm(ctx.reg_alloc)) {
        const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(code, args[1]);
        code.movq(addr, to_store);
    } else {
        const Xbyak::Reg64 to_store = ctx.reg_alloc.UseGpr(code, args[1]);
        code.mov(addr, to_store);
    }
}

void A64EmitX64::EmitA64SetS(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A64::Vec vec = inst->GetArg(0).GetA64VecRef();
    const auto addr = xword[code.ABI_JIT_PTR + offsetof(A64JitState, vec) + sizeof(u64) * 2 * static_cast<size_t>(vec)];

    if (conf.HasOptimization(OptimizationFlag::LowLaneAliasing)) {
        // ZeroExtendLongToQuad(ZeroExtendWordToLong(x)) already has zero lanes 1-3.
        const IR::Value value = inst->GetArg(1);
        const IR::Inst* const quad = value.IsImmediate() ? nullptr : value.GetInstRecursive();
        if (quad && quad->GetOpcode() == IR::Opcode::ZeroExtendLongToQuad && !quad->GetArg(0).IsImmediate() &&
            quad->GetArg(0).GetInstRecursive()->GetOpcode() == IR::Opcode::ZeroExtendWordToLong) {
            code.movaps(addr, ctx.reg_alloc.UseXmm(code, args[1]));
            return;
        }
    }
    const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(code, args[1]);
    const Xbyak::Xmm tmp = ctx.reg_alloc.ScratchXmm(code);
    // TODO: Optimize
    code.pxor(tmp, tmp);
    code.movss(tmp, to_store);
    code.movaps(addr, tmp);
}

void A64EmitX64::EmitA64SetD(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A64::Vec vec = inst->GetArg(0).GetA64VecRef();
    const auto addr = xword[code.ABI_JIT_PTR + offsetof(A64JitState, vec) + sizeof(u64) * 2 * static_cast<size_t>(vec)];

    if (IsUpperZeroVector(code, ctx, inst->GetArg(1))) {
        code.movaps(addr, ctx.reg_alloc.UseXmm(code, args[1]));
        return;
    }
    const Xbyak::Xmm to_store = ctx.reg_alloc.UseScratchXmm(code, args[1]);
    code.movq(to_store, to_store);  // TODO: Remove when able
    code.movaps(addr, to_store);
}

void A64EmitX64::EmitA64SetQ(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A64::Vec vec = inst->GetArg(0).GetA64VecRef();
    const auto addr = xword[code.ABI_JIT_PTR + offsetof(A64JitState, vec) + sizeof(u64) * 2 * static_cast<size_t>(vec)];

    const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(code, args[1]);
    code.movaps(addr, to_store);
}

void A64EmitX64::EmitA64SetSP(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (const auto cached = code.A64CachedRegister(31)) {
        if (ctx.reg_alloc.IsInRegister(args[0], *cached))
            return;  // as SetX
        ctx.reg_alloc.MovePinnedValuesOut(code, *cached);
        if (args[0].IsImmediate()) {
            code.mov(*cached, args[0].GetImmediateU64());
        } else if (args[0].IsInXmm(ctx.reg_alloc)) {
            const auto value = ctx.reg_alloc.UseXmm(code, args[0]);
            code.movq(*cached, value);
        } else {
            const auto value = ctx.reg_alloc.UseGpr(code, args[0]);
            code.mov(*cached, value);
        }
        return;
    }
    const auto addr = qword[code.ABI_JIT_PTR + offsetof(A64JitState, sp)];
    if (args[0].FitsInImmediateS32()) {
        code.mov(addr, args[0].GetImmediateS32());
    } else if (args[0].IsInXmm(ctx.reg_alloc)) {
        const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(code, args[0]);
        code.movq(addr, to_store);
    } else {
        const Xbyak::Reg64 to_store = ctx.reg_alloc.UseGpr(code, args[0]);
        code.mov(addr, to_store);
    }
}

void A64EmitX64::EmitA64SetFPCR(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto guest = dword[code.ABI_JIT_PTR + offsetof(A64JitState, guest_MXCSR)];
    const auto asimd = dword[code.ABI_JIT_PTR + offsetof(A64JitState, asimd_MXCSR)];
    const auto fpcr = dword[code.ABI_JIT_PTR + offsetof(A64JitState, fpcr)];
    const auto current = (ctx.Location().FPCR().Value() >> 22) & 7;
    code.and_(asimd, 0x3D);
    code.or_(asimd, 0x1F80);

    // MSR FPCR ends the block. Only FZ and RMode affect the host mode.
    // Save *live* exceptions before reloading MXCSR on a mode change.
    if (args[0].IsImmediate()) {
        const u32 value = args[0].GetImmediateU32() & A64JitState::FPCR_MASK;
        code.mov(fpcr, value);
        if (((value >> 22) & 7) != current) {
            code.stmxcsr(guest);
            code.and_(guest, 0x3D);
            code.or_(guest, A64JitState::MxcsrControl(value));
            code.ldmxcsr(guest);
        }
        return;
    }

    const auto value = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();
    const auto table = ctx.reg_alloc.ScratchGpr(code);
    code.and_(value, A64JitState::FPCR_MASK);
    code.mov(fpcr, value);
    code.shr(value, 22);
    code.and_(value, 7);
    Xbyak::Label done;
    code.cmp(value, current);
    code.je(done);

    // One 16-byte constant holds the eight MXCSR control words.
    constexpr auto pack = [](u32 base) {
        u64 packed = 0;
        for (u32 i = 0; i < 4; ++i)
            packed |= u64(A64JitState::MxcsrControl((base + i) << 22)) << (16 * i);
        return packed;
    };
    code.stmxcsr(guest);
    code.lea(table, code.Const(xword, pack(0), pack(4)));
    code.movzx(value, word[table + value.cvt64() * 2]);
    code.and_(guest, 0x3D);
    code.or_(guest, value);
    code.ldmxcsr(guest);
    code.L(done);
}

void A64EmitX64::EmitA64SetFPSR(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto guest = dword[code.ABI_JIT_PTR + offsetof(A64JitState, guest_MXCSR)];
    const auto asimd = dword[code.ABI_JIT_PTR + offsetof(A64JitState, asimd_MXCSR)];
    const auto exc = dword[code.ABI_JIT_PTR + offsetof(A64JitState, fpsr_exc)];
    const auto qc = dword[code.ABI_JIT_PTR + offsetof(A64JitState, fpsr_qc)];

    // Match A64JitState::SetFpsr. Keep the FP control mode and replace
    // cumulative flags, including exceptions left by Advanced SIMD.
    code.and_(guest, ~0x3Du);
    code.and_(asimd, ~0x3Du);
    if (args[0].IsImmediate()) {
        const u32 value = args[0].GetImmediateU32();
        code.mov(exc, value & 0x9F);
        code.mov(qc, (value >> 27) & 1);
    } else {
        const auto value = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();
        const auto flags = ctx.reg_alloc.ScratchGpr(code).cvt32();
        code.mov(flags, value);
        code.and_(flags, 0x9F);
        code.mov(exc, flags);
        code.shr(value, 27);
        code.and_(value, 1);
        code.mov(qc, value);
    }
    code.ldmxcsr(guest);
}

void A64EmitX64::EmitA64SetPC(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto addr = qword[code.ABI_JIT_PTR + offsetof(A64JitState, pc)];
    if (args[0].FitsInImmediateS32()) {
        code.mov(addr, args[0].GetImmediateS32());
    } else if (args[0].IsInXmm(ctx.reg_alloc)) {
        const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(code, args[0]);
        code.movq(addr, to_store);
    } else {
        const Xbyak::Reg64 to_store = ctx.reg_alloc.UseGpr(code, args[0]);
        code.mov(addr, to_store);
        // The halt check still sees the published PC. Bypass the reload
        // only when nothing between this store and dispatch may reuse its
        // register (host calls, frame restoration, profiling or more IR).
        if (inst == &*ctx.block.instructions.rbegin() && !host_call_return && !conf.enable_cycle_counting &&
            !conf.enable_block_frame_chain && !conf.very_verbose_debugging_output && !conf.profile_call_edge.record)
            terminal_pc = to_store;
    }
    const auto terminal = ctx.block.GetTerminal();
    const auto leaf = std::get_if<IR::Term::LeafTerminal>(&terminal);
    const auto halt = std::get_if<IR::Term::CheckHalt>(&terminal);
    const auto target_terminal = leaf ? leaf : halt ? &halt->else_ : nullptr;
    if (conf.profile_call_edge.record && target_terminal && std::holds_alternative<IR::Term::FastDispatchHint>(*target_terminal)) {
        bool call = false;
        for (const auto& instruction : ctx.block.instructions)
            call |= instruction.GetOpcode() == IR::Opcode::PushRSB;
        EmitCallEdge(ctx, 0, call ? 2 : 3, true);
    }
    if (conf.profile_call_edge.record && conf.profile_call_edge.record_returns && target_terminal &&
        std::holds_alternative<IR::Term::PopRSBHint>(*target_terminal))
        EmitCallEdge(ctx, 0, 4, true);
}

void A64EmitX64::EmitA64CallSupervisor(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.HostCall(code, nullptr);
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[0].IsImmediate());
    const u32 imm = args[0].GetImmediateU32();
    const bool transfer_fp = conf.svc_fp_transfer && imm == *conf.svc_fp_transfer;
    const bool guest_fp = conf.svc_fp_guest && imm == *conf.svc_fp_guest;
    const bool fast_svc = transfer_fp || guest_fp || (conf.svc_fast && imm == *conf.svc_fast);
    if (transfer_fp) code.SwitchMxcsrOnExit();
    const auto known = fast_svc && conf.svc_lookup ? conf.svc_lookup(ctx.Location().PC(), imm) : nullptr;
    if (known) {
        // A registered import usually ends in SVC; RET X30. Include the RET
        // in both invalidation and portable validation, even though it lies
        // just past this block's SVC. Never speculate into a different page.
        if (known_return && std::holds_alternative<IR::Term::CheckHalt>(ctx.block.GetTerminal()) &&
            conf.enable_bounded_halt_polling && !conf.enable_cycle_counting &&
            !conf.diagnostic_entry.record && !conf.very_verbose_debugging_output && !conf.fast_dispatch_census &&
            !conf.profile_cookie && !conf.profile_function_links && !conf.profile_entry_counter &&
            !conf.profile_direct_call_counter && !conf.profile_call_edge.record) {
            const auto pc = A64::LocationDescriptor{*known_return}.PC();
            if ((pc & 4095) && conf.callbacks->MemoryReadCode(pc) == 0xd65f03c0u) {
                inline_svc_ret = true;
                inlined_code.emplace_back(pc, pc + 4);
                if (active_capture)
                    code_reads.emplace_back(pc, 0xd65f03c0u);
            }
        }
        Devirtualize<&A64::UserCallbacks::CallSVCFastKnown>(conf.callbacks).EmitCall(code, [&](RegList param) {
            code.mov(param[0], imm);
            if (active_capture) {
                // Venture: a fixed imm64 the installing JIT replaces with its own lookup.
                const int idx = param[1].getIdx();
                code.db(0x48 | (idx >> 3));
                code.db(0xB8 | (idx & 7));
                active_capture->svcs.push_back({size_t(code.getCurr<const u8*>() - code.getCode()), ctx.Location().PC(), imm});
                code.dq(reinterpret_cast<u64>(known));
            } else {
                code.mov(param[1], reinterpret_cast<u64>(known));
            }
            code.LoadJitStatePointer(param[2]);
        });
    } else if (fast_svc) {
        Devirtualize<&A64::UserCallbacks::CallSVCFast>(conf.callbacks).EmitCall(code, [&](RegList param) {
            code.mov(param[0], imm);
        });
    } else {
        Devirtualize<&A64::UserCallbacks::CallSVC>(conf.callbacks).EmitCall(code, [&](RegList param) {
            code.mov(param[0], imm);
        });
    }
    if (transfer_fp) code.SwitchMxcsrOnEntry();
    // The kernel would have to execute ERET to get here, which would clear exclusive state.
    code.mov(code.byte[code.ABI_JIT_PTR + offsetof(A64JitState, exclusive_state)], u8(0));
}

void A64EmitX64::EmitA64ExceptionRaised(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.HostCall(code, nullptr);
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[0].IsImmediate() && args[1].IsImmediate());
    const u64 pc = args[0].GetImmediateU64();
    const u64 exception = args[1].GetImmediateU64();
    Devirtualize<&A64::UserCallbacks::ExceptionRaised>(conf.callbacks).EmitCall(code, [&](RegList param) {
        code.mov(param[0], pc);
        code.mov(param[1], exception);
    });
}

void A64EmitX64::EmitA64DataCacheOperationRaised(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(code, nullptr, {}, args[1], args[2]);
    Devirtualize<&A64::UserCallbacks::DataCacheOperationRaised>(conf.callbacks).EmitCall(code);
}

void A64EmitX64::EmitA64InstructionCacheOperationRaised(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(code, nullptr, {}, args[0], args[1]);
    Devirtualize<&A64::UserCallbacks::InstructionCacheOperationRaised>(conf.callbacks).EmitCall(code);
}

void A64EmitX64::EmitA64DataSynchronizationBarrier(A64EmitContext&, IR::Inst*) {
    code.mfence();
    code.lfence();
}

void A64EmitX64::EmitA64DataMemoryBarrier(A64EmitContext&, IR::Inst* inst) {
    // x86-TSO already orders load-load, load-store and store-store, so DMB LD
    // and DMB ST (option types 0b01 and 0b10) need no instruction. Ordering
    // stores before later loads takes a locked operation on the private JIT
    // stack: a full barrier for write-back memory, cheaper than MFENCE.
    if ((inst->GetArg(0).GetU8() & 0b11) != 0b11) {
        return;
    }
    code.lock();
    code.or_(code.dword[code.rsp], 0);
}

void A64EmitX64::EmitA64InstructionSynchronizationBarrier(A64EmitContext& ctx, IR::Inst*) {
    if (!conf.hook_isb) {
        return;
    }

    ctx.reg_alloc.HostCall(code, nullptr);
    Devirtualize<&A64::UserCallbacks::InstructionSynchronizationBarrierRaised>(conf.callbacks).EmitCall(code);
}

void A64EmitX64::EmitA64GetCNTFRQ(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.mov(result, conf.cntfrq_el0);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A64EmitX64::EmitA64GetCNTPCT(A64EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.HostCall(code, inst);
    if (!conf.wall_clock_cntpct) {
        code.UpdateTicks();
    }
    Devirtualize<&A64::UserCallbacks::GetCNTPCT>(conf.callbacks).EmitCall(code);
}

void A64EmitX64::EmitA64GetCTR(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.mov(result, conf.ctr_el0);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A64EmitX64::EmitA64GetDCZID(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.mov(result, conf.dczid_el0);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A64EmitX64::EmitA64GetTPIDR(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg64 result = ctx.reg_alloc.ScratchGpr(code);
    if (conf.tpidr_el0) {
        code.mov(result, u64(conf.tpidr_el0));
        code.mov(result, qword[result]);
    } else {
        code.xor_(result.cvt32(), result.cvt32());
    }
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A64EmitX64::EmitA64GetTPIDRRO(A64EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg64 result = ctx.reg_alloc.ScratchGpr(code);
    if (conf.tpidrro_el0) {
        code.mov(result, u64(conf.tpidrro_el0));
        code.mov(result, qword[result]);
    } else {
        code.xor_(result.cvt32(), result.cvt32());
    }
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A64EmitX64::EmitA64SetTPIDR(A64EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg64 value = ctx.reg_alloc.UseGpr(code, args[0]);
    const Xbyak::Reg64 addr = ctx.reg_alloc.ScratchGpr(code);
    if (conf.tpidr_el0) {
        code.mov(addr, u64(conf.tpidr_el0));
        code.mov(qword[addr], value);
    }
}

std::string A64EmitX64::LocationDescriptorToFriendlyName(const IR::LocationDescriptor& ir_descriptor) const {
    const A64::LocationDescriptor descriptor{ir_descriptor};
    return fmt::format("a64_{:016X}_fpcr{:08X}",
                       descriptor.PC(),
                       descriptor.FPCR().Value());
}

namespace {
bool EmitTerminalImpl(A64EmitX64& e, IR::Term::ReturnToDispatch, IR::LocationDescriptor, bool) {
    e.code.ReturnFromRunCode();
    return true;
}

bool EmitTerminalImpl(A64EmitX64& e, IR::Term::LinkBlockFast terminal, IR::LocationDescriptor initial_location, bool is_single_step);

template<PortableLink::Type type>
void LinkTerminal(A64EmitX64& e, IR::LocationDescriptor source, IR::LocationDescriptor target, A64EmitX64::PendingLink link) {
    e.MarkProfileLink(source, target);
    e.RecordLinkSite(type, target, e.code.getSize(), link.info);
    const auto next = e.GetBasicBlock(target);
    if (next || !link.exit) {
        e.EmitPatch(type, target, next ? next->entrypoint : nullptr);
        return;
    }
    // New compact link to an absent target. Its prepared exit is the
    // exact rel32 destination, including for profile-internal sites.
    if constexpr (type == PortableLink::Type::Jmp)
        e.code.jmp(link.exit, Xbyak::CodeGenerator::T_NEAR);
    else if constexpr (type == PortableLink::Type::Jz)
        e.code.jz(link.exit);
    else {
        static_assert(type == PortableLink::Type::Jg);
        e.code.jg(link.exit);
    }
}

bool EmitTerminalImpl(A64EmitX64& e, IR::Term::LinkBlock terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    if (SkipForwardPoll(e, initial_location, terminal.next))
        return EmitTerminalImpl(e, IR::Term::LinkBlockFast{terminal.next}, initial_location, is_single_step);
    // Used for patches and linking
    if (e.conf.HasOptimization(OptimizationFlag::BlockLinking) && !is_single_step) {
        const auto link = e.PrepareLink(terminal.next);
        if (e.scan_repeat && terminal.next == initial_location) {
            e.code.jmp(*e.scan_repeat, Xbyak::CodeGenerator::T_NEAR);
            return true;
        }
        if (e.conf.enable_cycle_counting) {
            e.code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], 0);
            LinkTerminal<PortableLink::Type::Jg>(e, initial_location, terminal.next, link);
        } else {
            e.code.cmp(dword[e.code.ABI_JIT_PTR + offsetof(A64JitState, halt_reason)], 0);
            if (e.loop_entry && terminal.next == initial_location) {
                // The source and destination are invalidated together. This
                // intra-block jump needs no link patch or portable relocation.
                e.code.jz(*e.loop_entry);
                e.code.jmp(link.exit, Xbyak::CodeGenerator::T_NEAR);
                return true;
            }
            LinkTerminal<PortableLink::Type::Jz>(e, initial_location, terminal.next, link);
        }
        if (link.exit) {
            // Halted or out of cycles: the dispatcher entry re-checks both.
            e.code.jmp(link.exit, Xbyak::CodeGenerator::T_NEAR);
            return true;
        }
        e.code.mov(rax, A64::LocationDescriptor{terminal.next}.PC());
        e.code.mov(qword[e.code.ABI_JIT_PTR + offsetof(A64JitState, pc)], rax);
        e.code.ForceReturnFromRunCode();
    } else {
        e.code.mov(rax, A64::LocationDescriptor{terminal.next}.PC());
        e.code.mov(qword[e.code.ABI_JIT_PTR + offsetof(A64JitState, pc)], rax);
        e.code.ReturnFromRunCode();
    }
    return true;
}

bool EmitTerminalImpl(A64EmitX64& e, IR::Term::LinkBlockFast terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    // Every cycle of linked blocks has a backward edge. Preserve fast forward
    // links while making backward and self links observe halt/invalidation.
    if (A64::LocationDescriptor{terminal.next}.PC() <= A64::LocationDescriptor{initial_location}.PC() ||
        (e.conf.enable_bounded_halt_polling && !e.conf.enable_cycle_counting &&
         A64::LocationDescriptor{terminal.next}.PC() / A64::halt_polling_window_size !=
         A64::LocationDescriptor{initial_location}.PC() / A64::halt_polling_window_size))
        return EmitTerminalImpl(e, IR::Term::LinkBlock{terminal.next}, initial_location, is_single_step);
    if (e.conf.HasOptimization(OptimizationFlag::BlockLinking) && !is_single_step) {
        const auto link = e.PrepareLink(terminal.next);
        LinkTerminal<PortableLink::Type::Jmp>(e, initial_location, terminal.next, link);
    } else {
        e.code.mov(rax, A64::LocationDescriptor{terminal.next}.PC());
        e.code.mov(qword[e.code.ABI_JIT_PTR + offsetof(A64JitState, pc)], rax);
        e.code.ReturnFromRunCode();
    }
    return true;
}

bool EmitTerminalImpl(A64EmitX64& e, IR::Term::PopRSBHint, IR::LocationDescriptor initial_location, bool is_single_step) {
    if (e.known_return && !is_single_step) {
        if (!e.inline_svc_ret) {
            e.EmitKnownReturn(initial_location, is_single_step);
            return true;
        }
        // CheckHalt already returned to the run loop on a declined call,
        // exception or interrupt. Respect redirects before executing RET.
        const auto pc = qword[e.code.ABI_JIT_PTR + offsetof(A64JitState, pc)];
        const auto dispatch = e.conf.HasOptimization(OptimizationFlag::FastDispatch)
                            ? e.terminal_handler_fast_dispatch_hint : e.code.GetReturnFromRunCodeAddress();
        e.code.mov(rax, A64::LocationDescriptor{*e.known_return}.PC());
        e.code.cmp(pc, rax);
        e.code.jne(dispatch);
        // Shared pops read FPCR themselves. An inline pop uses the entry
        // mode, so prove it still matches before using that specialization.
        if (e.conf.inline_rsb_pop && !e.host_return_stack && !e.UsesCompactPopRSB()) {
            const auto mode = A64::LocationDescriptor{initial_location}.FPCR().Value();
            const auto fpcr = dword[e.code.ABI_JIT_PTR + offsetof(A64JitState, fpcr)];
            if (mode) {
                e.code.mov(eax, fpcr);
                e.code.and_(eax, A64::LocationDescriptor::fpcr_mask);
                e.code.cmp(eax, mode);
            } else {
                e.code.test(fpcr, A64::LocationDescriptor::fpcr_mask);
            }
            e.code.jne(dispatch);
            e.static_fpcr_terminal = true;
        }
        // Feed the inline lookup directly while still publishing PC for halts.
        if (const auto lr = e.code.A64CachedRegister(30))
            e.code.mov(r9, *lr);
        else
            e.code.mov(r9, qword[e.code.ABI_JIT_PTR + offsetof(A64JitState, reg) + 30 * sizeof(u64)]);
        e.code.mov(pc, r9);
        e.terminal_pc = r9;
    }
    if (e.UsesCompactPopRSB() && !is_single_step) {
        e.code.call(e.rsb_pop_lookup);
        e.code.jmp(rax);
    } else if (e.conf.HasOptimization(OptimizationFlag::ReturnStackBuffer) && !is_single_step && e.static_fpcr_terminal && e.conf.inline_rsb_pop && !e.host_return_stack) {
        e.EmitInlinePopRSB(initial_location);
    } else if (e.conf.HasOptimization(OptimizationFlag::ReturnStackBuffer) && !is_single_step) {
        e.code.jmp(e.terminal_handler_pop_rsb_hint);
    } else {
        e.code.ReturnFromRunCode();
    }
    return true;
}

bool EmitTerminalImpl(A64EmitX64& e, IR::Term::FastDispatchHint, IR::LocationDescriptor initial_location, bool is_single_step) {
    if (!e.conf.HasOptimization(OptimizationFlag::FastDispatch) || is_single_step) {
        e.code.ReturnFromRunCode();
    } else if (e.static_fpcr_terminal && e.dispatch_sites && A64::LocationDescriptor{initial_location}.FPCR().Value() == 0) {
        e.EmitSiteDispatch();
    } else if (e.static_fpcr_terminal && (e.dispatch_sites || e.conf.inline_fast_dispatch)) {
        // A static nonzero mode needs the full descriptor. Compute it from
        // the known FPCR and the live target instead of rereading both.
        e.EmitInlineFastDispatch(initial_location);
    } else {
        e.code.jmp(e.terminal_handler_fast_dispatch_hint);
    }
    return true;
}

bool EmitTerminalImpl(A64EmitX64& e, IR::Term::If terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    // A direct taken edge cannot contain a deferred NZCV store. When only
    // the sequential edge needs the flags it can still store them below.
    const auto* taken = std::get_if<IR::Term::LinkBlock>(&terminal.then_);
    if (taken && terminal.if_ < IR::Cond::AL && !is_single_step &&
        (!e.terminal_host_flags || !e.exit_nzcv_live[1]) &&
        CanLinkCondition(e, initial_location, taken->next)) {
        const bool raw = e.terminal_host_flags;
        LinkCondition(e, terminal.if_, taken->next, raw || e.terminal_nzcv_in_flags, raw && e.terminal_carry_inverted);
        e.terminal_host_flags = false;
        e.terminal_nzcv_in_flags = false;
        if (raw && e.exit_nzcv_live[0]) {
            // EmitCond puts CF in borrow sense for HI/LS.
            if (terminal.if_ == IR::Cond::HI || terminal.if_ == IR::Cond::LS)
                e.terminal_carry_inverted = true;
            e.EmitExitNZCV();
        }
        e.EmitLeafTerminal(terminal.else_, initial_location, false);
        e.code.int3();  // Same layout as EmitDirectCheckBit.
        return true;
    }
    switch (terminal.if_) {
    case IR::Cond::AL:
    case IR::Cond::NV:
        e.EmitLeafTerminal(terminal.then_, initial_location, is_single_step);
        break;
    default:
        if (e.loop_entry && LinkTarget(terminal.then_) == initial_location) {
            // ARM conditions EQ through LE come in complementary pairs.
            // Keep each successor's NZCV liveness with its original edge.
            terminal.if_ = static_cast<IR::Cond>(static_cast<unsigned>(terminal.if_) ^ 1);
            std::swap(terminal.then_, terminal.else_);
            std::swap(e.exit_nzcv_live[0], e.exit_nzcv_live[1]);
        }
        if (e.terminal_host_flags) {
            // Raw FLAGS of the final Add/Sub; NZCV is stored only where a successor may read it.
            e.terminal_host_flags = false;
            Xbyak::Label pass = e.EmitCond(terminal.if_, true, e.terminal_carry_inverted);
            // For ARM-sense CF, EmitCond complements CF (CMC) before testing HI/LS.
            if (!e.terminal_carry_inverted && (terminal.if_ == IR::Cond::HI || terminal.if_ == IR::Cond::LS))
                e.terminal_carry_inverted = true;
            if (e.exit_nzcv_live[0])
                e.EmitExitNZCV();
            e.EmitLeafTerminal(terminal.else_, initial_location, is_single_step);
            e.code.L(pass);
            if (e.exit_nzcv_live[1])
                e.EmitExitNZCV();
            e.EmitLeafTerminal(terminal.then_, initial_location, is_single_step);
            break;
        }
        const bool flags_available = e.terminal_nzcv_in_flags;
        e.terminal_nzcv_in_flags = false;
        Xbyak::Label pass = e.EmitCond(terminal.if_, flags_available);
        e.EmitLeafTerminal(terminal.else_, initial_location, is_single_step);
        e.code.L(pass);
        e.EmitLeafTerminal(terminal.then_, initial_location, is_single_step);
        break;
    }
    return true;
}

bool EmitTerminalImpl(A64EmitX64& e, IR::Term::CheckBit terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    Xbyak::Label fail;
    e.code.cmp(e.code.byte[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, check_bit)], u8(0));
    const bool reverse = e.loop_entry && LinkTarget(terminal.else_) == initial_location;
    reverse ? e.code.jnz(fail) : e.code.jz(fail);
    e.EmitLeafTerminal(reverse ? terminal.else_ : terminal.then_, initial_location, is_single_step);
    e.code.L(fail);
    e.EmitLeafTerminal(reverse ? terminal.then_ : terminal.else_, initial_location, is_single_step);
    return true;
}

bool EmitTerminalImpl(A64EmitX64& e, IR::Term::CheckHalt terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    e.code.cmp(dword[e.code.ABI_JIT_PTR + offsetof(A64JitState, halt_reason)], 0);
    e.code.jne(e.code.GetForceReturnFromRunCodeAddress());
    e.EmitLeafTerminal(terminal.else_, initial_location, is_single_step);
    return true;
}

}

bool A64EmitX64::EmitLeafTerminal(IR::Term::LeafTerminal const& terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    if (auto const x = std::get_if<IR::Term::ReturnToDispatch>(&terminal))
        return EmitTerminalImpl(*this, *x, initial_location, is_single_step);
    if (auto const x = std::get_if<IR::Term::LinkBlock>(&terminal))
        return EmitTerminalImpl(*this, *x, initial_location, is_single_step);
    if (auto const x = std::get_if<IR::Term::LinkBlockFast>(&terminal))
        return EmitTerminalImpl(*this, *x, initial_location, is_single_step);
    if (auto const x = std::get_if<IR::Term::PopRSBHint>(&terminal))
        return EmitTerminalImpl(*this, *x, initial_location, is_single_step);
    if (auto const x = std::get_if<IR::Term::FastDispatchHint>(&terminal))
        return EmitTerminalImpl(*this, *x, initial_location, is_single_step);
    UNREACHABLE();
}

bool A64EmitX64::EmitTerminal(IR::Term::Terminal const& terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    if (auto const x = std::get_if<IR::Term::LeafTerminal>(&terminal))
        return EmitLeafTerminal(*x, initial_location, is_single_step);
    if (auto const x = std::get_if<IR::Term::If>(&terminal))
        return EmitTerminalImpl(*this, *x, initial_location, is_single_step);
    if (auto const x = std::get_if<IR::Term::CheckBit>(&terminal))
        return EmitTerminalImpl(*this, *x, initial_location, is_single_step);
    if (auto const x = std::get_if<IR::Term::CheckHalt>(&terminal))
        return EmitTerminalImpl(*this, *x, initial_location, is_single_step);
    UNREACHABLE();
}

void A64EmitX64::MarkProfileLink(IR::LocationDescriptor source, IR::LocationDescriptor target) {
    if (!conf.profile_function_links) return;
    const auto from = conf.profile_cookie(A64::LocationDescriptor{source}.PC());
    const auto to = conf.profile_cookie(A64::LocationDescriptor{target}.PC());
    if (from && from == to) profile_internal_links.insert(code.getCurr());
    else profile_internal_links.erase(code.getCurr());
}

A64EmitX64::PendingLink A64EmitX64::PrepareLink(const IR::LocationDescriptor& target_desc) {
    // A disk-only block never receives a live patch. Its local exits
    // still give relocation classification a distinct address per target.
    if (capture_only && active_capture) [[unlikely]] {
        for (const auto& [address, target] : capture_exits)
            if (target == target_desc)
                return {nullptr, reinterpret_cast<CodePtr>(address)};
        CodePtr local = nullptr;
        return {nullptr, EnsureUnlinkedExit(target_desc, local)};
    }
    auto& info = patch_information[target_desc];
    return {&info, CompactBlockLinks() ? EnsureUnlinkedExit(target_desc, info.unlinked_exit) : nullptr};
}

CodePtr A64EmitX64::EnsureUnlinkedExit(const IR::LocationDescriptor& target_desc, CodePtr& exit) {
    if (!exit) {
        code.SwitchToColdCode();
        code.EnsureMemoryCommitted();
        exit = code.getCurr();
        code.mov(rax, A64::LocationDescriptor{target_desc}.PC());
        code.mov(qword[code.ABI_JIT_PTR + offsetof(A64JitState, pc)], rax);
        code.jmp(code.GetReturnFromRunCodeAddress(), Xbyak::CodeGenerator::T_NEAR);
        // Every installer makes its own exit on demand via UnlinkedExit
        // references and compact links. Omit a contiguous prefix of these
        // stubs so that offsets within the rest of the cold code stay valid.
        if (active_capture && exit == code.getCode() + capture_cold_body)
            capture_cold_body = code.ColdInsertionOffset();
        code.SwitchToHotCode();
    }
    // Relocations can reference a stub created by an earlier block or an
    // install. Record each use during capture, even for an existing stub.
    if (active_capture)
        capture_exits.emplace_back(reinterpret_cast<u64>(exit), target_desc);
    return exit;
}

CodePtr A64EmitX64::CompactLinkTarget(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr, CodePtr patch_location) {
    if (!target_code_ptr)
        return patch_information[target_desc].unlinked_exit;
    if (profile_internal_links.contains(patch_location))
        return static_cast<const u8*>(target_code_ptr) + profile_prefix_size;
    return target_code_ptr;
}

void A64EmitX64::EmitPatchJg(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr) {
    const CodePtr patch_location = code.getCurr();
    if (CompactBlockLinks()) {
        code.jg(CompactLinkTarget(target_desc, target_code_ptr, patch_location));
        code.EnsurePatchLocationSize(patch_location, 6);
        return;
    }
    if (target_code_ptr) {
        if (profile_internal_links.contains(patch_location)) target_code_ptr = static_cast<const u8*>(target_code_ptr) + profile_prefix_size;
        code.jg(target_code_ptr);
    } else {
        code.mov(rax, A64::LocationDescriptor{target_desc}.PC());
        code.mov(qword[code.ABI_JIT_PTR + offsetof(A64JitState, pc)], rax);
        code.jg(code.GetReturnFromRunCodeAddress());
    }
    code.EnsurePatchLocationSize(patch_location, 23);
}

void A64EmitX64::EmitPatchJz(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr) {
    const CodePtr patch_location = code.getCurr();
    if (CompactBlockLinks()) {
        code.jz(CompactLinkTarget(target_desc, target_code_ptr, patch_location));
        code.EnsurePatchLocationSize(patch_location, 6);
        return;
    }
    if (target_code_ptr) {
        if (profile_internal_links.contains(patch_location)) target_code_ptr = static_cast<const u8*>(target_code_ptr) + profile_prefix_size;
        code.jz(target_code_ptr);
    } else {
        code.mov(rax, A64::LocationDescriptor{target_desc}.PC());
        code.mov(qword[code.ABI_JIT_PTR + offsetof(A64JitState, pc)], rax);
        code.jz(code.GetReturnFromRunCodeAddress());
    }
    code.EnsurePatchLocationSize(patch_location, 23);
}

void A64EmitX64::EmitPatchJmp(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr) {
    const CodePtr patch_location = code.getCurr();
    if (CompactBlockLinks()) {
        const CodePtr target = CompactLinkTarget(target_desc, target_code_ptr, patch_location);
        // A hot block can end in a five-byte jump followed by one to three
        // INT3 separators. Use those unchanged bytes as the displacement of
        // a single multi-byte NOP. Only the five-byte slot is ever written,
        // so invalidation restores the original jump and both guards survive.
        const auto* site = code.getCurr();
        if (conf.adjacent_block_links && target_code_ptr && target == target_code_ptr &&
            target == site + 8 && site[5] == 0xcc && site[6] == 0xcc && site[7] == 0xcc) {
            // 0f 1f 84 00 00 cc cc cc   nop dword ptr [rax + rax + disp32]
            code.db(0x0f); code.db(0x1f); code.db(0x84); code.dw(0);
        } else if (conf.adjacent_block_links && target_code_ptr && target == target_code_ptr &&
                   target == site + 7 && site[5] == 0xcc && site[6] == 0xcc) {
            // 0f 1f 80 00 00 cc cc   nop dword ptr [rax + disp32]
            code.db(0x0f); code.db(0x1f); code.db(0x80); code.dw(0);
        } else if (conf.adjacent_block_links && target_code_ptr && target == target_code_ptr &&
                   target == site + 6 && site[5] == 0xcc) {
            // 66 0f 1f 44 00 cc      nop word ptr [rax + rax + disp8]
            code.db(0x66); code.db(0x0f); code.db(0x1f); code.db(0x44); code.db(0);
        } else {
            code.jmp(target, Xbyak::CodeGenerator::T_NEAR);
        }
        code.EnsurePatchLocationSize(patch_location, 5);
        return;
    }
    if (target_code_ptr) {
        if (profile_internal_links.contains(patch_location)) target_code_ptr = static_cast<const u8*>(target_code_ptr) + profile_prefix_size;
        code.jmp(target_code_ptr);
    } else {
        code.mov(rax, A64::LocationDescriptor{target_desc}.PC());
        code.mov(qword[code.ABI_JIT_PTR + offsetof(A64JitState, pc)], rax);
        code.jmp(code.GetReturnFromRunCodeAddress());
    }
    code.EnsurePatchLocationSize(patch_location, 22);
}

void A64EmitX64::EmitPatchMovRcx(CodePtr target_code_ptr) {
    if (!target_code_ptr) {
        target_code_ptr = code.GetReturnFromRunCodeAddress();
    }
    const CodePtr patch_location = code.getCurr();
    code.mov(code.rcx, u64(target_code_ptr));
    code.EnsurePatchLocationSize(patch_location, 10);
}

void A64EmitX64::Unpatch(const IR::LocationDescriptor& location) {
    EmitX64::Unpatch(location);
    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.DisableWriting();
        (*fast_dispatch_table_lookup)(location.Value()) = {};
        code.EnableWriting();
    }
}

}  // namespace Dynarmic::Backend::X64
