// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <tuple>
#include <utility>

#include "common/assert.h"
#include "dynarmic/mcl/bit.hpp"

#include "dynarmic/frontend/A32/a32_ir_emitter.h"
#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/frontend/A32/decoder/asimd.h"
#include "dynarmic/frontend/A32/decoder/thumb16.h"
#include "dynarmic/frontend/A32/decoder/thumb32.h"
#include "dynarmic/frontend/A32/decoder/vfp.h"
#include "dynarmic/frontend/A32/translate/a32_translate.h"
#include "dynarmic/frontend/A32/translate/conditional_state.h"
#include "dynarmic/frontend/A32/translate/impl/a32_translate_impl.h"
#include "dynarmic/frontend/A32/translate/translate_callbacks.h"
#include "dynarmic/frontend/imm.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/ir/basic_block.h"

namespace Dynarmic::A32 {
namespace {

enum class ThumbInstSize {
    Thumb16,
    Thumb32
};

bool IsThumb16(u16 first_part) {
    return first_part < 0xE800;
}

bool IsUnconditionalInstruction(bool is_thumb_16, u32 instruction) {
    if (!is_thumb_16)
        return false;
    if ((instruction & 0xFF00) == 0b10111110'00000000)  // BKPT
        return true;
    if ((instruction & 0xFFC0) == 0b10111010'10000000)  // HLT
        return true;
    return false;
}

std::optional<std::tuple<u32, ThumbInstSize>> ReadThumbInstruction(u32 arm_pc, TranslateCallbacks* tcb, std::optional<u16>& next_half, bool reuse) {
    // Only successive halfwords of the same aligned word can share a
    // fetch. An unaligned Thumb-32 can still fault on its second page.
    const auto read = [&](u32 pc) -> std::optional<u16> {
        if (next_half)
            return std::exchange(next_half, std::nullopt);
        const auto word = tcb->MemoryReadCode(pc & ~3u);
        if (!word)
            return std::nullopt;
        if (pc & 2)
            return static_cast<u16>(*word >> 16);
        if (reuse)
            next_half = static_cast<u16>(*word >> 16);
        return static_cast<u16>(*word);
    };
    const auto first = read(arm_pc);
    if (!first)
        return std::nullopt;
    if (IsThumb16(*first))
        return std::make_tuple(u32(*first), ThumbInstSize::Thumb16);

    const auto second = read(arm_pc + 2);
    if (!second)
        return std::nullopt;
    return std::make_tuple((u32(*first) << 16) | *second, ThumbInstSize::Thumb32);
}

// Convert from thumb ASIMD format to ARM ASIMD format.
u32 ConvertASIMDInstruction(u32 thumb_instruction) {
    if ((thumb_instruction & 0xEF000000) == 0xEF000000) {
        const bool U = mcl::bit::get_bit<28>(thumb_instruction);
        return 0xF2000000 | (U << 24) | (thumb_instruction & 0x00FFFFFF);
    }

    if ((thumb_instruction & 0xFF000000) == 0xF9000000) {
        return 0xF4000000 | (thumb_instruction & 0x00FFFFFF);
    }

    return 0xF7F0A000;  // UDF
}

inline bool MaybeVFPOrASIMDInstruction(u32 thumb_instruction) noexcept {
    return (thumb_instruction & 0xEC000000) == 0xEC000000 || (thumb_instruction & 0xFF100000) == 0xF9000000;
}

}  // namespace

bool TranslatorVisitor::DecodeThumbCore(u16 instruction) {
    if (const auto decoded = DecodeThumb16<TranslatorVisitor, bool>(*this, instruction))
        return *decoded;
    return thumb16_UDF();
}

void TranslateThumb(IR::Block& block, LocationDescriptor descriptor, TranslateCallbacks* tcb, const TranslationOptions& options) {
    const bool single_step = descriptor.SingleStepping();
    TranslatorVisitor visitor{block, descriptor, options};
    bool should_continue = true;
    const bool reuse = tcb->ReuseThumbHalfword();
    std::optional<u16> next_half;
    do {
        const u32 arm_pc = visitor.ir.current_location.PC();
        u64 ticks_for_instruction = 1;

        if (!tcb->PreCodeReadHook(true, arm_pc, visitor.ir)) {
            should_continue = false;
            break;
        }

        if (const auto maybe_instruction = ReadThumbInstruction(arm_pc, tcb, next_half, reuse)) {
            const auto [thumb_instruction, inst_size] = *maybe_instruction;
            const bool is_thumb_16 = inst_size == ThumbInstSize::Thumb16;
            visitor.current_instruction_size = is_thumb_16 ? 2 : 4;

            if (!tcb->PreDecodeHook(true, arm_pc, thumb_instruction, visitor.ir)) {
                should_continue = false;
                break;
            }
            ticks_for_instruction = tcb->GetTicksForCode(true, arm_pc, thumb_instruction);

            if (IsUnconditionalInstruction(is_thumb_16, thumb_instruction) || visitor.ThumbConditionPassed()) {
                if (is_thumb_16) {
                    should_continue = visitor.DecodeThumbCore(u16(thumb_instruction));
                } else {
                    if (MaybeVFPOrASIMDInstruction(thumb_instruction)) {
                        if (const auto vfp_decoder = DecodeVFP<TranslatorVisitor, bool>(visitor, thumb_instruction)) {
                            should_continue = *vfp_decoder;
                        } else if (const auto asimd_decoder = DecodeASIMD<TranslatorVisitor, bool>(visitor, ConvertASIMDInstruction(thumb_instruction))) {
                            should_continue = *asimd_decoder;
                        } else if (const auto decoder = DecodeThumb32<TranslatorVisitor, bool>(visitor, thumb_instruction)) {
                            should_continue = *decoder;
                        } else {
                            should_continue = visitor.thumb32_UDF();
                        }
                    } else if (const auto decoder = DecodeThumb32<TranslatorVisitor, bool>(visitor, thumb_instruction)) {
                        should_continue = *decoder;
                    } else {
                        should_continue = visitor.thumb32_UDF();
                    }
                }
            }
        } else {
            visitor.current_instruction_size = 2;

            should_continue = visitor.RaiseException(Exception::NoExecuteFault);
        }

        if (visitor.cond_state == ConditionalState::Break) {
            break;
        }

        if (should_continue) {
            should_continue = tcb->PostCodeTranslationHook(true, arm_pc, visitor.ir);
        }

        visitor.ir.current_location = visitor.ir.current_location.AdvancePC(static_cast<int>(visitor.current_instruction_size)).AdvanceIT();
        block.CycleCount() += ticks_for_instruction;
    } while (should_continue && CondCanContinue(visitor.cond_state, visitor.ir) && !single_step);

    if (visitor.cond_state == ConditionalState::Translating || visitor.cond_state == ConditionalState::Trailing || single_step) {
        if (should_continue) {
            if (single_step) {
                visitor.ir.SetTerm(IR::Term::LinkBlock{visitor.ir.current_location});
            } else {
                visitor.ir.SetTerm(IR::Term::LinkBlockFast{visitor.ir.current_location});
            }
        }
    }
    ASSERT(block.HasTerminal() && "Terminal has not been set");
    block.SetEndLocation(visitor.ir.current_location);
}

bool TranslateSingleThumbInstruction(IR::Block& block, LocationDescriptor descriptor, u32 thumb_instruction) {
    TranslatorVisitor visitor{block, descriptor, {}};

    bool should_continue = true;

    const bool is_thumb_16 = IsThumb16(static_cast<u16>(thumb_instruction));
    visitor.current_instruction_size = is_thumb_16 ? 2 : 4;

    const u64 ticks_for_instruction = 1;

    if (is_thumb_16) {
        should_continue = visitor.DecodeThumbCore(u16(thumb_instruction));
    } else {
        thumb_instruction = mcl::bit::swap_halves_32(thumb_instruction);
        if (MaybeVFPOrASIMDInstruction(thumb_instruction)) {
            if (const auto vfp_decoder = DecodeVFP<TranslatorVisitor, bool>(visitor, thumb_instruction)) {
                should_continue = *vfp_decoder;
            } else if (const auto asimd_decoder = DecodeASIMD<TranslatorVisitor, bool>(visitor, ConvertASIMDInstruction(thumb_instruction))) {
                should_continue = *asimd_decoder;
            } else if (const auto decoder = DecodeThumb32<TranslatorVisitor, bool>(visitor, thumb_instruction)) {
                should_continue = *decoder;
            } else {
                should_continue = visitor.thumb32_UDF();
            }
        } else if (const auto decoder = DecodeThumb32<TranslatorVisitor, bool>(visitor, thumb_instruction)) {
            should_continue = *decoder;
        } else {
            should_continue = visitor.thumb32_UDF();
        }
    }

    const s32 advance_pc = is_thumb_16 ? 2 : 4;
    visitor.ir.current_location = visitor.ir.current_location.AdvancePC(advance_pc);
    block.CycleCount() += ticks_for_instruction;

    block.SetEndLocation(visitor.ir.current_location);

    return should_continue;
}

}  // namespace Dynarmic::A32
