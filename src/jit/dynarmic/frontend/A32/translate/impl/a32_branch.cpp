// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <array>
#include <optional>

#include "dynarmic/frontend/A32/translate/translate_callbacks.h"
#include "dynarmic/mcl/bit.hpp"

#include "dynarmic/frontend/A32/translate/impl/a32_translate_impl.h"

namespace Dynarmic::A32 {

namespace {
// Keep control flow, flags with register-dependent shifts, SP, LR, PC,
// writeback and privileged or unpredictable encodings out of the fold.
bool ArmLeafWord(u32 word) {
    const u32 d = (word >> 12) & 15;
    const u32 n = (word >> 16) & 15;
    if (d >= 13)
        return false;
    // MOVW / MOVT and ordinary immediate-offset word or byte loads and stores.
    if ((word & 0xffb00000) == 0xe3000000)
        return true;
    if (n >= 13)
        return false;
    if ((word & 0xff200000) == 0xe5000000)
        return true;
    // Unconditional data processing, S clear. Use an immediate operand
    // or an unshifted general register.
    if ((word & 0xfc100000) != 0xe0000000 ||
        (!(word & (1u << 25)) && ((word & 0xff0) || (word & 15) >= 13)))
        return false;
    switch ((word >> 21) & 15) {
    case 0:  // AND
    case 1:  // EOR
    case 2:  // SUB
    case 4:  // ADD
    case 12: // ORR
    case 14: // BIC
        return true;
    case 13: // MOV
    case 15: // MVN
        return n == 0;
    default:
        return false;
    }
}

bool ThumbLeafHalf(u16 half) {
    // Low-register immediate shifts, ADD/SUB, MOVS, and offset loads
    // and stores. The decoder retains the exact flag-setting semantics.
    if (half < 0x2800 || (half >= 0x3000 && half < 0x4000) ||
        (half >= 0x6000 && half < 0x9000))
        return true;
    // MOV (register) permits high registers.
    return (half & 0xff00) == 0x4600 && ((half >> 3) & 15) < 13 &&
           ((half & 7) | ((half >> 4) & 8)) < 13;
}

struct Leaf {
    std::array<u32, 3> words{};
    u32 count = 0;
};

std::optional<Leaf> ReadLeaf(InlineCall& call, LocationDescriptor site, LocationDescriptor target) {
    const bool thumb = target.TFlag();
    const u32 stride = thumb ? 2 : 4;
    Leaf leaf;
    u32 word = 0;
    // Avoid wrapping a range through the top of the address space.
    if (target.PC() > 0xfffffff0u)
        return std::nullopt;
    const u32 callee = target.PC() | u32(thumb);
    const u32 caller = site.PC() | u32(site.TFlag());
    auto& recent = call.history[((callee * 0x9e3779b1u) >> 24)];
    if (recent.target == callee + 1 && recent.caller != caller)
        return std::nullopt;
    for (u32 pc = target.PC();; pc += stride) {
        // Reuse the other half of an aligned Thumb fetch.
        if (!thumb || pc == target.PC() || !(pc & 2)) {
            const auto fetched = call.callbacks->MemoryReadCode(pc & ~3u);
            if (!fetched)
                return std::nullopt;
            word = *fetched;
        }
        const u32 instruction = thumb ? u16(word >> ((pc & 2) * 8)) : word;
        if (instruction == (thumb ? 0x4770u : 0xe12fff1eu)) { // BX LR
            recent = {callee + 1, caller};
            return leaf;
        }
        if (leaf.count == leaf.words.size() ||
            !(thumb ? ThumbLeafHalf(u16(instruction)) : ArmLeafWord(instruction)))
            return std::nullopt;
        leaf.words[leaf.count++] = instruction;
    }
}
} // namespace

bool TranslatorVisitor::BranchWithLink(LocationDescriptor target) {
    const auto site = ir.current_location;
    const auto next = site.TFlag() ? site.AdvancePC(4).AdvanceIT() : site.AdvancePC(4);
    const auto link = ir.Imm32(next.PC() | u32(site.TFlag()));
    // Retain the call's exit poll. Limit the entire block to 64 guest
    // instructions, including the call and its return, even in idle work.
    auto* call = options.inline_call;
    if (call && cond_state == ConditionalState::None && !site.IT().IsInITBlock() &&
        ir.block.CycleCount() <= 59 && ir.block.GetCondition() == IR::Cond::AL) {
        if (const auto leaf = ReadLeaf(*call, site, target)) {
            const u32 stride = target.TFlag() ? 2 : 4;
            call->address = target.PC();
            call->length = (leaf->count + 1) * stride;
            ir.SetRegister(Reg::LR, link);
            // A memory abort must report the callee's PC and ARM/Thumb
            // state, with LR already set by the original call.
            current_instruction_size = stride;
            for (u32 i = 0; i < leaf->count; ++i) {
                ir.current_location = target.AdvancePC(int(i * stride));
                const auto instruction = leaf->words[i];
                if (!(target.TFlag() ? DecodeThumbCore(u16(instruction)) : DecodeArmCore(instruction))) {
                    ir.current_location = site;
                    current_instruction_size = 4;
                    return false;
                }
            }
            ir.current_location = site;
            current_instruction_size = 4;
            ir.block.CycleCount() += leaf->count + 1;
            ir.SetTerm(IR::Term::LinkBlock{next});
            return false;
        }
    }
    ir.PushRSB(next);
    ir.SetRegister(Reg::LR, link);
    ir.SetTerm(IR::Term::LinkBlock{target});
    return false;
}

// B <label>
bool TranslatorVisitor::arm_B(Cond cond, Imm<24> imm24) {
    const u32 imm32 = mcl::bit::sign_extend<26, u32>(imm24.ZeroExtend() << 2) + 8;
    const auto new_location = ir.current_location.AdvancePC(imm32);

    // A Bcc after unconditional instructions only predicates its own exit.
    // Use the same terminal as Thumb Bcc instead of ending the block here
    // and compiling a second block just to check the condition on entry.
    if (!options.enable_cycle_counting && !ir.current_location.SingleStepping() &&
        cond_state == ConditionalState::None && cond != Cond::AL && cond != Cond::NV && !ir.block.instructions.empty()) {
        ir.SetTerm(IR::Term::If{cond, IR::Term::LinkBlock{new_location},
                                IR::Term::LinkBlock{ir.current_location.AdvancePC(4)}});
        return false;
    }

    if (!ArmConditionPassed(cond)) {
        return true;
    }
    ir.SetTerm(IR::Term::LinkBlock{new_location});
    return false;
}

// BL <label>
bool TranslatorVisitor::arm_BL(Cond cond, Imm<24> imm24) {
    if (!ArmConditionPassed(cond)) {
        return true;
    }

    const u32 imm32 = mcl::bit::sign_extend<26, u32>(imm24.ZeroExtend() << 2) + 8;
    const auto new_location = ir.current_location.AdvancePC(imm32);
    return BranchWithLink(new_location);
}

// BLX <label>
bool TranslatorVisitor::arm_BLX_imm(bool H, Imm<24> imm24) {
    const u32 imm32 = mcl::bit::sign_extend<26, u32>((imm24.ZeroExtend() << 2)) + (H ? 2 : 0) + 8;
    const auto new_location = ir.current_location.AdvancePC(imm32).SetTFlag(true);
    return BranchWithLink(new_location);
}

// BLX <Rm>
bool TranslatorVisitor::arm_BLX_reg(Cond cond, Reg m) {
    if (m == Reg::PC) {
        return UnpredictableInstruction();
    }

    if (!ArmConditionPassed(cond)) {
        return true;
    }

    ir.PushRSB(ir.current_location.AdvancePC(4));
    ir.BXWritePC(ir.GetRegister(m));
    ir.SetRegister(Reg::LR, ir.Imm32(ir.current_location.PC() + 4));
    ir.SetTerm(IR::Term::FastDispatchHint{});
    return false;
}

// BX <Rm>
bool TranslatorVisitor::arm_BX(Cond cond, Reg m) {
    if (!ArmConditionPassed(cond)) {
        return true;
    }

    ir.BXWritePC(ir.GetRegister(m));
    if (m == Reg::R14) {
        ir.SetTerm(IR::Term::PopRSBHint{});
    } else {
        ir.SetTerm(IR::Term::FastDispatchHint{});
    }

    return false;
}

bool TranslatorVisitor::arm_BXJ(Cond cond, Reg m) {
    // Jazelle not supported
    return arm_BX(cond, m);
}

}  // namespace Dynarmic::A32
