// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2018 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <array>

#include "dynarmic/frontend/A64/translate/impl/impl.h"

namespace Dynarmic::A64 {

bool TranslatorVisitor::B_cond(Imm<19> imm19, Cond cond) {
    const s64 offset = concatenate(imm19, Imm<2>{0}).SignExtend<s64>();
    const u64 target = ir.PC() + offset;

    const auto cond_pass = IR::Term::LinkBlock{ir.current_location->SetPC(target)};
    const auto cond_fail = IR::Term::LinkBlock{ir.current_location->AdvancePC(4)};
    ir.SetTerm(IR::Term::If{cond, cond_pass, cond_fail});
    return false;
}

bool TranslatorVisitor::B_uncond(Imm<26> imm26) {
    const s64 offset = concatenate(imm26, Imm<2>{0}).SignExtend<s64>();
    const u64 target = ir.PC() + offset;
    // Pattern to halt execution (B .)
    if (target == ir.PC()) {
        ir.SetTerm(IR::Term::LinkBlock{ir.current_location->SetPC(target)});
        return false;
    }
    ir.SetTerm(IR::Term::LinkBlockFast{ir.current_location->SetPC(target)});
    return false;
}

namespace {
// No FP control writes. Use only the single and double precision forms
// accepted by the translator, including full-width 4S/2D vector arithmetic.
bool LeafFPInstruction(u32 word) {
    if ((word & 0xffa0cc00) == 0x1e200800 ||  // FMUL, FDIV, FADD, FSUB
        (word & 0xffbe7c00) == 0x1e204000 ||  // FMOV, FABS, FNEG, FSQRT
        (word & 0xffa01fe0) == 0x1e201000 ||  // FMOV (immediate)
        (word & 0xff800000) == 0x1f000000)    // F[N]MADD, F[N]MSUB
        return true;
    const u32 move = word & 0xfffffc00;
    if (move == 0x1e270000 || move == 0x9e670000) // FMOV to S or D
        return true;
    if (move == 0x1e260000 || move == 0x9e660000) // FMOV to W or X
        return (word & 31) < 30;
    return (word & 0xff20fc00) == 0x4e20d400 ||  // FADD, FSUB
           (word & 0xff20fc00) == 0x4e20cc00 ||  // FMLA, FMLS
           (word & 0xffa0fc00) == 0x6e20dc00;    // FMUL
}

// Decode only instructions that cannot change control flow, write X30 or
// raise a decode exception. Validate the complete body and RET before
// emitting any IR. This excludes BLR, writeback and all system operations.
bool LeafInstruction(u32 word) {
    // Unsigned-offset LDR/STR: no writeback. Scalar/vector destinations
    // cannot change LR. For integer instructions exclude LR and SP/ZR.
    const u32 memory = word & 0xff800000;
    if (memory == 0xbd000000 || memory == 0xfd000000 || memory == 0x3d800000) // S, D, Q
        return true;
    if ((word & 0x3b800000) == 0x29000000) { // STP/LDP, signed offset without writeback
        const u32 first = word & 31, second = (word >> 10) & 31, opc = word >> 30;
        const bool load = word & (1u << 22);
        if (opc == 3 || (load && first == second))
            return false;  // unallocated or unpredictable
        if (word & (1u << 26)) // S, D, Q
            return true;
        return first < 30 && second < 30 && (opc != 1 || load); // W, X, LDPSW
    }
    if ((word & 0x0e000000) == 0x0e000000)
        return LeafFPInstruction(word);
    if ((word & 31) >= 30)
        return false;
    if ((word & 0x3f800000) == 0x39000000 || (word & 0xffc00000) == 0xb9800000) // B/H/W/X, LDRSW
        return true;
    if ((word & 0x1f000000) == 0x10000000 || (word & 0x3f800000) == 0x11000000) // ADR[P], ADD/SUB (immediate)
        return true;
    const bool wide = (word >> 31) != 0;
    if ((word & 0x3f200000) == 0x0b000000) // ADD/SUB (shifted register)
        return ((word >> 22) & 3) != 3 && (wide || !(word & (1u << 15)));
    if ((word & 0x1f000000) == 0x0a000000) // logical shifted register, including MOV
        return ((word >> 29) & 3) != 3 && (wide || !(word & (1u << 15)));
    if ((word & 0x7fe00000) == 0x1b000000) // MADD/MSUB, including MUL
        return true;
    const u32 opcode = word & 0x7f800000;
    if (opcode == 0x52800000 || opcode == 0x12800000 || opcode == 0x72800000) // MOVZ/N/K
        return wide || !(word & (1u << 22));
    const bool n = ((word >> 22) & 1) != 0;
    if (opcode == 0x53000000 || opcode == 0x13000000) // UBFM, SBFM
        return n == wide && (wide || !(word & 0x00208000));
    if (opcode == 0x12000000) // AND with a single, non-repeated bitmask
        return n == wide && ((word >> 10) & 63) < (wide ? 63u : 31u);
    return false;
}

struct Leaf {
    std::array<u32, 3> instructions{};
    size_t count = 0;
};

std::optional<Leaf> ReadLeaf(const MemoryReadCodeFuncType& read, u64 pc, u32 first) {
    Leaf leaf;
    std::optional<u32> word = first;
    while (word) {
        if (*word == 0xd65f03c0) // RET X30
            return leaf;
        if (leaf.count == leaf.instructions.size() || !LeafInstruction(*word))
            break;
        leaf.instructions[leaf.count++] = *word;
        word = read(pc + leaf.count * 4);
    }
    return std::nullopt;
}
}  // namespace

std::optional<std::pair<u64, u32>> TranslatorVisitor::OutlinedAtomic(u64 pc) const {
    // compiler-rt lse.S: [BTI c] ADRP x16; LDRB w16, [x16, #lo12]; CBZ w16, +12;
    // <LSE instruction>; RET; then the LL/SC fallback, which starts by copying
    // the first argument into x16/w16 (MOV or UXTB/UXTH). The fallback is an
    // equivalent implementation, so the LSE instruction is the helper.
    const auto read = [this](u64 vaddr) { return (*read_code)(vaddr); };
    const auto load = read(pc + 4);
    if (!load || (*load & 0xffc003ff) != 0x39400210 || read(pc + 8) != std::optional<u32>{0x34000070})
        return std::nullopt;
    const auto lse = read(pc + 12);
    const auto fallback = read(pc + 20);
    if (!lse || read(pc + 16) != std::optional<u32>{0xd65f03c0} || !fallback ||
        (*fallback != 0xaa0003f0 && *fallback != 0x2a0003f0 && *fallback != 0x53001c10 && *fallback != 0x53003c10))
        return std::nullopt;
    // CAS{,A,L,AL}{B,H,,} s0, s1, [x2]
    const bool cas = (*lse & 0x3fa07c00) == 0x08a07c00 && (*lse & 0x001f03ff) == 0x041;
    // LD{ADD,CLR,EOR,SET}{,A,L,AL}{B,H,,} and SWP{,A,L,AL}{B,H,,} s0, s0, [x1]
    const u32 op = (*lse >> 12) & 0xf;
    const bool rmw = (*lse & 0x3f200c00) == 0x38200000 && (*lse & 0x001f03ff) == 0x020 && (op <= 3 || op == 8);
    if (!cas && !rmw)
        return std::nullopt;
    return std::pair{pc + 12, *lse};
}

bool TranslatorVisitor::BL(Imm<26> imm26) {
    const s64 offset = concatenate(imm26, Imm<2>{0}).SignExtend<s64>();

    if ((options.inline_outlined_atomics || options.inline_leaf_calls) && read_code) {
        const auto target = ir.PC() + offset;
        auto pc = target;
        auto word = (*read_code)(pc);
        // BTI c, or the NOP the runtime presents for it.
        if (word && (*word == 0xd503245f || *word == 0xd503201f)) {
            pc += 4;
            word = (*read_code)(pc);
        }
        if (options.inline_outlined_atomics && word && (*word & 0x9f00001f) == 0x90000010) {
            if (const auto helper = OutlinedAtomic(pc)) {
                // Keep the LSE instruction at its own PC for an access fault.
                X(64, Reg::R30, ir.Imm64(ir.PC() + 4));
                const auto call_site = *ir.current_location;
                ir.current_location = call_site.SetPC(helper->first);
                const auto decoded = Decode<TranslatorVisitor, bool>(*this, helper->second);
                ir.current_location = call_site;
                // Through the fallback's first instruction, which recognition read.
                if (options.inlined_code)
                    options.inlined_code->emplace_back(target, helper->first + 12);
                return decoded && *decoded;
            }
        }

        // Limit code duplication and the extra work before the next poll.
        if (options.inline_leaf_calls && word && options.inlined_code && options.inlined_code->size() < 2) {
            if (const auto leaf = ReadLeaf(*read_code, pc, *word)) {
                const auto call_site = *ir.current_location;
                options.inlined_code->emplace_back(target, pc + 4 * (leaf->count + 1));
                X(64, Reg::R30, ir.Imm64(ir.PC() + 4));
                for (size_t i = 0; i < leaf->count; ++i) {
                    ir.current_location = call_site.SetPC(pc + i * 4);
                    const auto decoded = Decode<TranslatorVisitor, bool>(*this, leaf->instructions[i]);
                    if (!decoded || !*decoded) {
                        if (!decoded)
                            RaiseException(Exception::UnallocatedEncoding);
                        ir.current_location = call_site;
                        return false;
                    }
                }
                ir.current_location = call_site;
                return true;
            }
        }
    }

    X(64, Reg::R30, ir.Imm64(ir.PC() + 4));
    ir.PushRSB(ir.current_location->AdvancePC(4));

    const u64 target = ir.PC() + offset;
    ir.SetTerm(IR::Term::LinkBlockFast{ir.current_location->SetPC(target)});
    return false;
}

bool TranslatorVisitor::BLR(Reg Rn) {
    const auto target = X(64, Rn);

    X(64, Reg::R30, ir.Imm64(ir.PC() + 4));
    ir.PushRSB(ir.current_location->AdvancePC(4));

    ir.SetPC(target);
    ir.SetTerm(IR::Term::FastDispatchHint{});
    return false;
}

bool TranslatorVisitor::BR(Reg Rn) {
    const auto target = X(64, Rn);

    ir.SetPC(target);
    ir.SetTerm(IR::Term::FastDispatchHint{});
    return false;
}

bool TranslatorVisitor::RET(Reg Rn) {
    const auto target = X(64, Rn);

    ir.SetPC(target);
    ir.SetTerm(IR::Term::PopRSBHint{});
    return false;
}

bool TranslatorVisitor::CBZ(bool sf, Imm<19> imm19, Reg Rt) {
    const size_t datasize = sf ? 64 : 32;
    const s64 offset = concatenate(imm19, Imm<2>{0}).SignExtend<s64>();

    const IR::U32U64 operand1 = X(datasize, Rt);

    ir.SetCheckBit(ir.IsZero(operand1));

    const u64 target = ir.PC() + offset;
    const auto cond_pass = IR::Term::LinkBlock{ir.current_location->SetPC(target)};
    const auto cond_fail = IR::Term::LinkBlock{ir.current_location->AdvancePC(4)};
    ir.SetTerm(IR::Term::CheckBit{cond_pass, cond_fail});
    return false;
}

bool TranslatorVisitor::CBNZ(bool sf, Imm<19> imm19, Reg Rt) {
    const size_t datasize = sf ? 64 : 32;
    const s64 offset = concatenate(imm19, Imm<2>{0}).SignExtend<s64>();

    const IR::U32U64 operand1 = X(datasize, Rt);

    ir.SetCheckBit(ir.IsZero(operand1));

    const u64 target = ir.PC() + offset;
    const auto cond_pass = IR::Term::LinkBlock{ir.current_location->AdvancePC(4)};
    const auto cond_fail = IR::Term::LinkBlock{ir.current_location->SetPC(target)};
    ir.SetTerm(IR::Term::CheckBit{cond_pass, cond_fail});
    return false;
}

bool TranslatorVisitor::TBZ(Imm<1> b5, Imm<5> b40, Imm<14> imm14, Reg Rt) {
    const size_t datasize = b5 == 1 ? 64 : 32;
    const u8 bit_pos = concatenate(b5, b40).ZeroExtend<u8>();
    const s64 offset = concatenate(imm14, Imm<2>{0}).SignExtend<s64>();

    const auto operand = X(datasize, Rt);

    ir.SetCheckBit(ir.TestBit(operand, ir.Imm8(bit_pos)));

    const u64 target = ir.PC() + offset;
    const auto cond_1 = IR::Term::LinkBlock{ir.current_location->AdvancePC(4)};
    const auto cond_0 = IR::Term::LinkBlock{ir.current_location->SetPC(target)};
    ir.SetTerm(IR::Term::CheckBit{cond_1, cond_0});
    return false;
}

bool TranslatorVisitor::TBNZ(Imm<1> b5, Imm<5> b40, Imm<14> imm14, Reg Rt) {
    const size_t datasize = b5 == 1 ? 64 : 32;
    const u8 bit_pos = concatenate(b5, b40).ZeroExtend<u8>();
    const s64 offset = concatenate(imm14, Imm<2>{0}).SignExtend<s64>();

    const auto operand = X(datasize, Rt);

    ir.SetCheckBit(ir.TestBit(operand, ir.Imm8(bit_pos)));

    const u64 target = ir.PC() + offset;
    const auto cond_1 = IR::Term::LinkBlock{ir.current_location->SetPC(target)};
    const auto cond_0 = IR::Term::LinkBlock{ir.current_location->AdvancePC(4)};
    ir.SetTerm(IR::Term::CheckBit{cond_1, cond_0});
    return false;
}

}  // namespace Dynarmic::A64
