// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <array>
#include <initializer_list>

#include "dynarmic/mcl/intrusive_list.hpp"
#include "common/common_types.h"

#include "dynarmic/ir/value.h"
#include "dynarmic/ir/opcodes.h"

namespace Dynarmic::IR {

enum class Opcode;
enum class Type : u16;

constexpr size_t max_arg_count = 4;

/// A representation of a microinstruction. A single ARM/Thumb instruction may be
/// converted into zero or more microinstructions.
//class Inst final {
class Inst final : public mcl::intrusive_list_node<Inst> {
public:
    explicit Inst(Opcode op) : op(op) {}

    // A new instruction has no previous arguments to release.
    Inst(Opcode opcode, std::initializer_list<Value> values) : Inst(opcode) {
        DEBUG_ASSERT(values.size() == NumArgs());
        size_t index = 0;
        for (const auto& value : values) {
            DEBUG_ASSERT(AreTypesCompatible(value.GetType(), GetArgTypeOf(op, index)));
            if (value.GetInstIfPresent())
                Use(value);
            args[index++] = value;
        }
    }

    /// @brief Determines if all arguments of this instruction are immediates.
    bool AreAllArgsImmediates() const;

    size_t UseCount() const { return use_count; }
    bool HasUses() const { return use_count > 0; }

    /// Determines if there is a pseudo-operation associated with this instruction.
    inline bool HasAssociatedPseudoOperation() const noexcept {
        return next_pseudoop && !IsAPseudoOperation(op);
    }
    /// Gets a pseudo-operation associated with this instruction.
    Inst* GetAssociatedPseudoOperation(Opcode opcode);

    /// Get the microop this microinstruction represents.
    Opcode GetOpcode() const { return op; }
    /// Get the type this instruction returns.
    Type GetType() const;
    /// Get the number of arguments this instruction has.
    inline size_t NumArgs() const noexcept {
        return GetNumArgsOf(op);
    }

    inline Value GetArg(size_t index) const noexcept {
        DEBUG_ASSERT(index < GetNumArgsOf(op));
        DEBUG_ASSERT(!args[index].IsEmpty() || GetArgTypeOf(op, index) == IR::Type::Opaque);
        //DEBUG_ASSERT(index < GetNumArgsOf(op) && "Inst::GetArg: index {} >= number of arguments of {} ({})", index, op, GetNumArgsOf(op));
        //DEBUG_ASSERT(!args[index].IsEmpty() || GetArgTypeOf(op, index) == IR::Type::Opaque && "Inst::GetArg: index {} is empty", index, args[index].GetType());
        return args[index];
    }
    void SetArg(size_t index, Value value) noexcept;

    inline void Invalidate() noexcept {
        ClearArgs();
        op = Opcode::Void;
    }
    void ClearArgs();

    void ReplaceUsesWith(Value replacement);
    /// Venture: changes the opcode in place; the replacement takes the same arguments.
    void ReplaceOpcode(Opcode replacement);

    // IR name (i.e. instruction number in block). This is set in the naming pass. Treat 0 as an invalid name.
    // This is used for debugging and fastmem instruction identification.
    void SetName(unsigned value) { name = value; }
    unsigned GetName() const { return name; }

    /// Venture: the instruction's index in its block, set by the x64 backend's NextUseTable::Build. Only meaningful to
    /// that table, which checks it against its own list.
    void SetEmitPosition(u32 value) noexcept { emit_position = value; }
    u32 GetEmitPosition() const noexcept { return emit_position; }

    void Use(const Value& value);
    void UndoUse(const Value& value);

    // TODO: so much padding wasted with mcl::intrusive_node
    // 16 + 1, 24
    Opcode op; //2 (6)
    u32 emit_position = 0; // in op's padding: sizeof(Inst) is unchanged
    // Linked list of pseudooperations associated with this instruction.
    Inst* next_pseudoop = nullptr; //8 (14)
    unsigned use_count = 0; //4 (0)
    unsigned name = 0; //4 (4)
    // x64 allocation hint in the padding before args. A location may move
    // or expire, so always check the slot before using it.
    u32 host_location = 0;
    // x64 add or shift fold. Only a hint, checked against the active
    // table before use. An Add and a LogicalShiftLeft take distinct roles.
    u32 fold_index = ~u32{0};
    // x64 register aliases, linked only while emitting this block.
    // AddValue always starts a new tail and overwrites the previous link.
    Inst* next_alias = nullptr;
    alignas(64) std::array<Value, max_arg_count> args; //16 * 4 = 64 (1 cache line)
};
// Venture: Inst::emit_position lives in the padding after op; keep the layout from growing.
static_assert(sizeof(Inst) == 128);

}  // namespace Dynarmic::IR
