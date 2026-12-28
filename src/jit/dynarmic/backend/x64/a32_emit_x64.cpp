// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/x64/a32_emit_x64.h"

#include <algorithm>
#include <bit>
#include <optional>
#include <utility>

#include <fmt/format.h>
#include <fmt/ostream.h>
#include "common/assert.h"
#include "dynarmic/mcl/bit.hpp"
#include "common/common_types.h"
#include <boost/container/static_vector.hpp>

#include "dynarmic/backend/x64/a32_jitstate.h"
#include "dynarmic/backend/x64/abi.h"
#include "dynarmic/backend/x64/block_of_code.h"
#include "dynarmic/backend/x64/devirtualize.h"
#include "dynarmic/backend/x64/emit_x64.h"
#include "dynarmic/backend/x64/nzcv_util.h"
#include "dynarmic/backend/x64/perf_map.h"
#include "dynarmic/backend/code_stats.h"
#include "dynarmic/interface/profiling.h"
#include "dynarmic/backend/x64/stack_layout.h"
#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/frontend/A32/a32_types.h"
#include "dynarmic/interface/A32/coprocessor.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/microinstruction.h"
#include "dynarmic/ir/opcodes.h"

// TODO: Have ARM flags in host flags and not have them use up GPR registers unless necessary.
// TODO: Actually implement that proper instruction selector you've always wanted to sweetheart.

namespace Dynarmic::Backend::X64 {

using namespace Xbyak::util;

static Xbyak::Address MJitStateReg(A32::Reg reg) {
    return dword[BlockOfCode::ABI_JIT_REG + offsetof(A32JitState, Reg) + sizeof(u32) * static_cast<size_t>(reg)];
}

static Xbyak::Address MJitStateExtReg(A32::ExtReg reg) {
    if (A32::IsSingleExtReg(reg)) {
        const size_t index = size_t(reg) - size_t(A32::ExtReg::S0);
        return dword[BlockOfCode::ABI_JIT_REG + offsetof(A32JitState, ExtReg) + sizeof(u32) * index];
    } else if (A32::IsDoubleExtReg(reg)) {
        const size_t index = size_t(reg) - size_t(A32::ExtReg::D0);
        return qword[BlockOfCode::ABI_JIT_REG + offsetof(A32JitState, ExtReg) + sizeof(u64) * index];
    } else if (A32::IsQuadExtReg(reg)) {
        const size_t index = size_t(reg) - size_t(A32::ExtReg::Q0);
        return xword[BlockOfCode::ABI_JIT_REG + offsetof(A32JitState, ExtReg) + 2 * sizeof(u64) * index];
    }
    UNREACHABLE();
}

A32EmitContext::A32EmitContext(const A32::UserConfig& conf, RegAlloc& reg_alloc, IR::Block& block, boost::container::stable_vector<Xbyak::Label>& shared_labels)
    : EmitContext(reg_alloc, block, shared_labels)
    , conf(conf)
{}

A32::LocationDescriptor A32EmitContext::Location() const {
    return A32::LocationDescriptor{block.Location()};
}

A32::LocationDescriptor A32EmitContext::EndLocation() const {
    return A32::LocationDescriptor{block.EndLocation()};
}

bool A32EmitContext::IsSingleStep() const {
    return Location().SingleStepping();
}

FP::FPCR A32EmitContext::FPCR(bool fpcr_controlled) const {
    const FP::FPCR fpcr = FP::FPCR{Location().FPSCR().Value()};
    return fpcr_controlled ? fpcr : fpcr.ASIMDStandardValue();
}

A32EmitX64::A32EmitX64(BlockOfCode& code, A32::UserConfig conf, A32::Jit* jit_interface)
        : EmitX64(code), conf(std::move(conf)), jit_interface(jit_interface) {
#ifdef _WIN32
    GenFastmemFallbacks();
#else
    // On demand (FastmemFallback); the full set is 1,505,235 bytes.
    code.ReserveThunkArena(1792 * 1024);
#endif
    if (this->conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        fast_dispatch_table.emplace(fast_dispatch_table_size * sizeof(FastDispatchEntry), true);
        fast_dispatch_table->data()[0] = {};  // Location zero must miss an untouched table.
    }
    GenTerminalHandlers();
    exception_handler.Register(code);
    code.PreludeComplete();

    if (conf.fastmem_pointer.has_value()) {
        exception_handler.SetFastmemCallback([this](u64 rip_) {
            return FastmemCallback(rip_);
        });
    }
}

A32EmitX64::~A32EmitX64() = default;

// The add/sub emitter normalizes CF before saving guest NZCV with LAHF
// and SETO. The terminal can use those same flags if all later instructions
// are moves, including the store of that exact NZCV projection.
static bool TerminalUsesLiveFlags(IR::Block& block) {
    const IR::Inst* flags = nullptr;
    for (auto it = block.instructions.end(); it != block.instructions.begin();) {
        auto& inst = *--it;
        switch (inst.GetOpcode()) {
        case IR::Opcode::Void:
        case IR::Opcode::A32GetRegister:
        case IR::Opcode::A32SetRegister:
            break;
        case IR::Opcode::A32SetCpsrNZCV:
            if (flags || inst.GetArg(0).IsImmediate())
                return false;
            flags = inst.GetArg(0).GetInst();
            break;
        case IR::Opcode::GetNZCVFromOp:
            if (flags != &inst)
                return false;
            break;
        case IR::Opcode::Add32:
        case IR::Opcode::Sub32:
            return flags && inst.GetAssociatedPseudoOperation(IR::Opcode::GetNZCVFromOp) == flags;
        default:
            return false;
        }
    }
    return false;
}

static bool EmitIf(A32EmitX64& e, const IR::Term::If& terminal, IR::LocationDescriptor initial_location,
                   bool is_single_step, bool live_flags) {
    Xbyak::Label pass = e.EmitCond(terminal.if_, live_flags);
    e.EmitLeafTerminal(terminal.else_, initial_location, is_single_step);
    e.code.L(pass);
    e.EmitLeafTerminal(terminal.then_, initial_location, is_single_step);
    return true;
}

static bool FastSupervisor(const A32::UserConfig& conf, u32 imm) {
    return (conf.svc_fast && imm == *conf.svc_fast) ||
           (conf.svc_fp_transfer && imm == *conf.svc_fp_transfer);
}

// Recognize the registered ARM sequence MOVW, MOVT, SVC, BX LR. The
// resolver verifies the import. Check the successor independently before
// eliding the SVC's own return stack slot and the separate BX block.
static bool InlineSupervisorReturn(A32EmitContext& ctx) {
    const auto* halt = std::get_if<IR::Term::CheckHalt>(&ctx.block.terminal);
    const auto& conf = ctx.conf;
    if (!halt || !std::holds_alternative<IR::Term::PopRSBHint>(halt->else_) ||
        !conf.svc_inline_bx || !conf.svc_lookup || ctx.IsSingleStep() || ctx.Location().TFlag() ||
        conf.enable_cycle_counting || conf.very_verbose_debugging_output || conf.profile_cookie ||
        conf.profile_function_links || !conf.HasOptimization(OptimizationFlag::ReturnStackBuffer) ||
        ctx.block.GetCondition() != IR::Cond::AL || ctx.Location().AdvancePC(12) != ctx.EndLocation() ||
        (ctx.Location().PC() & 15) != 0)
        return false;

    const IR::Inst* call = nullptr;
    bool pushed = false;
    for (const auto& inst : ctx.block.instructions) {
        if (inst.GetOpcode() == IR::Opcode::PushRSB) {
            if (pushed || inst.GetArg(0).GetU64() != ctx.EndLocation().UniqueHash())
                return false;
            pushed = true;
        } else if (inst.GetOpcode() == IR::Opcode::A32CallSupervisor) {
            if (!pushed || call)
                return false;
            call = &inst;
        }
    }
    if (!call || !FastSupervisor(conf, call->GetArg(0).GetU32()))
        return false;
    ctx.resolved_svc = conf.svc_lookup(ctx.Location().PC(), call->GetArg(0).GetU32());
    return *ctx.resolved_svc && conf.callbacks->MemoryReadCode(ctx.EndLocation().PC()) == 0xe12fff1eu;
}

static void BranchExchange(BlockOfCode& code, Xbyak::Reg32 pc, Xbyak::Reg32 mask, Xbyak::Reg32 upper, u32 base) {
    code.mov(mask, pc);
    code.and_(mask, 1);
    code.lea(upper, ptr[mask.cvt64() + base]);
    code.lea(mask, ptr[mask.cvt64() + mask.cvt64() * 1 - 4]);  // Thumb clears bit 0, ARM clears both.
    code.and_(pc, mask);
    code.mov(MJitStateReg(A32::Reg::PC), pc);
    code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, upper_location_descriptor)], upper);
}

// BX has published both 32-bit words. Assemble their dispatch key before
// reusing either scratch register, including when PC happened to use RBX.
static void ForwardTarget(BlockOfCode& code, Xbyak::Reg32 pc, Xbyak::Reg32 upper, const u8* thumb_return = nullptr, bool checked_return = false) {
    code.shl(upper.cvt64(), 32);
    code.or_(upper.cvt64(), pc.cvt64());
    if (upper != ebx)
        code.mov(rbx, upper.cvt64());
    // RSB hits need only RBX. Misses reload the published destination.
    // Omit the index copy on checked returns to offset part of the poll.
    // Keep the spacing of unchecked ARM exits and short Thumb stubs.
    if (!checked_return && pc != r12d && (!thumb_return || code.getCurr() - thumb_return < 64))
        code.mov(r12d, ebx);
}

A32EmitX64::BlockDescriptor A32EmitX64::Emit(IR::Block& block, const A32::InlineCall& call) {
    SetCompilePhase(CompilePhase::Emit);
    if (conf.very_verbose_debugging_output) {
        std::puts(IR::DumpBlock(block).c_str());
    }

    code.EnableWriting();
    new (&this->reg_alloc) RegAlloc([this] {
        std::bitset<32> gprs{any_gpr};
        if (conf.fastmem_pointer)
            gprs.reset(size_t(HostLoc::R13));
        if (conf.page_table)
            gprs.reset(size_t(HostLoc::R14));
        return gprs;
    }(), any_xmm);

    A32EmitContext ctx{conf, reg_alloc, block, shared_labels};
    const bool inline_bx = InlineSupervisorReturn(ctx);
    next_uses.Build(block);
    reg_alloc.SetNextUses(&next_uses);

    // Start emitting.
    code.align(conf.block_alignment);
    const u8* const entrypoint = code.getCurr();
    const auto* branch = std::get_if<IR::Term::If>(&block.terminal);
    const bool fast_branch = branch && !ctx.IsSingleStep() && !conf.enable_cycle_counting && !conf.very_verbose_debugging_output;
    const bool live_flags = fast_branch && TerminalUsesLiveFlags(block);
    const auto* taken = fast_branch ? std::get_if<IR::Term::LinkBlock>(&branch->then_) : nullptr;
    const bool self = taken && taken->next == block.Location() && branch->if_ < IR::Cond::AL &&
                      CompactBlockLinks() && conf.HasOptimization(OptimizationFlag::BlockLinking) &&
                      !conf.profile_cookie && !conf.profile_function_links;
    Xbyak::Label loop;
    if (self)
        code.L(loop);
    Backend::CodeStats::Recorder stats{false, A32::LocationDescriptor{block.Location()}.PC(), static_cast<u32>(block.CycleCount())};
    if (conf.profile_cookie)
        code.mov(code.dword[code.ABI_JIT_PTR + offsetof(A32JitState, profile_cookie)], conf.profile_cookie(ctx.Location().PC() | (ctx.Location().TFlag() ? 1u : 0u)));
    if (conf.profile_function_links) {
        ASSERT(conf.profile_cookie);
        // Keep the internal body aligned like an uninstrumented block.
        code.align(conf.block_alignment);
        profile_prefix_size = size_t(code.getCurr() - entrypoint);
    }
    // RBP remains reserved by the allocator. Windows unwind metadata uses RSP
    // and the run-code saved-register slots, not this optional diagnostic chain.
    const bool frame_chain = conf.enable_block_frame_chain || conf.very_verbose_debugging_output;
    if (frame_chain) {
        code.mov(code.qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, abi_base_pointer)], rbp);
        code.lea(rbp, code.ptr[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, abi_base_pointer) - 8]);
    }

    EmitCondPrelude(ctx);
    stats.Add(Backend::CodeStats::Chunk::Prologue, entrypoint, code.getCurr());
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
    typedef void (A32EmitX64::*A32EmitHandlerFn)(A32EmitContext& context, IR::Inst* inst);
    constexpr A32EmitHandlerFn a32_handlers[] = {
#define OPCODE(...)
#define A32OPC(name, type, ...) &A32EmitX64::EmitA32##name,
#define A64OPC(...)
#include "dynarmic/ir/opcodes.inc"
#undef OPCODE
#undef A32OPC
#undef A64OPC
    };

    for (auto& inst : block.instructions) {
        code.EnsureMemoryCommitted();
        reg_alloc.SetCurrentInstruction(&inst);
        auto const opcode = inst.GetOpcode();
        const u8* const op_start = code.getCurr();
        // Call the relevant Emit* member function.
        switch (opcode) {
#define OPCODE(name, type, ...) case IR::Opcode::name: goto opcode_branch;
#define A32OPC(name, type, ...) case IR::Opcode::A32##name: goto a32_branch;
#define A64OPC(name, type, ...)
#include "dynarmic/ir/opcodes.inc"
#undef OPCODE
#undef A32OPC
#undef A64OPC
        default:
            UNREACHABLE();
        }
opcode_branch:
        if (!inline_bx || opcode != IR::Opcode::PushRSB)
            (this->*opcode_handlers[size_t(opcode)])(ctx, &inst);
        goto finish_this_inst;
a32_branch:
        // Update with FIRST A32 instruction
        (this->*a32_handlers[size_t(opcode) - size_t(IR::Opcode::A32SetCheckBit)])(ctx, &inst);
finish_this_inst:
        ctx.reg_alloc.EndOfAllocScope();
        stats.Add(Backend::CodeStats::Chunk::Op, opcode, op_start, code.getCurr());
#ifndef NDEBUG
        if (conf.very_verbose_debugging_output)
            EmitVerboseDebuggingOutput(reg_alloc);
#endif
    }

    reg_alloc.AssertNoMoreUses();
    code.EnsureMemoryCommitted();
    const u8* const epilogue_start = code.getCurr();

    if (conf.enable_cycle_counting)
        EmitAddCycles(block.CycleCount());
    if (frame_chain)
        code.mov(rbp, code.qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, abi_base_pointer)]);
    // A memory callback can request invalidation or a normal stop without
    // raising MemoryAbort. Complete the instruction and publish the BX target
    // before following a cached indirect edge or a predicted return.
    const auto* leaf = std::get_if<IR::Term::LeafTerminal>(&block.terminal);
    const bool indirect = leaf && (std::holds_alternative<IR::Term::PopRSBHint>(*leaf) ||
                                   std::holds_alternative<IR::Term::FastDispatchHint>(*leaf));
    const bool check_indirect = indirect &&
        std::any_of(block.instructions.begin(), block.instructions.end(), [](const IR::Inst& inst) {
            return IR::IsMemoryReadOrWrite(inst.GetOpcode());
        });
    if (check_indirect) {
        code.cmp(dword[code.ABI_JIT_PTR + offsetof(A32JitState, halt_reason)], 0);
        code.jne(code.GetForceReturnFromRunCodeAddress());
    }
    if (self) {
        // Keep the halt check on every backedge. A local jump to this
        // translation shares its invalidation lifetime, so needs no patch.
        auto done = EmitCond(static_cast<IR::Cond>(static_cast<unsigned>(branch->if_) ^ 1), live_flags);
        EmitSetUpperLocationDescriptor(taken->next, block.Location());
        const auto stop = UnlinkedExit(taken->next);
        code.cmp(dword[code.ABI_JIT_PTR + offsetof(A32JitState, halt_reason)], 0);
        code.jz(loop);
        code.jmp(stop, Xbyak::CodeGenerator::T_NEAR);
        code.L(done);
        EmitLeafTerminal(branch->else_, block.Location(), false);
    } else if (inline_bx) {
        // A declined or interrupted import must resume at the BX. A callback
        // can also redirect PC or change the execution mode. Honor all three
        // before reading the post-callback LR and popping the caller's slot.
        const auto upper = u32(ctx.EndLocation().UniqueHash() >> 32);
        code.cmp(dword[code.ABI_JIT_PTR + offsetof(A32JitState, halt_reason)], 0);
        code.jne(code.GetForceReturnFromRunCodeAddress());
        code.cmp(MJitStateReg(A32::Reg::PC), ctx.EndLocation().PC());
        code.jne(code.GetReturnFromRunCodeAddress());
        code.cmp(dword[code.ABI_JIT_PTR + offsetof(A32JitState, upper_location_descriptor)], upper);
        code.jne(code.GetReturnFromRunCodeAddress());
        code.mov(eax, MJitStateReg(A32::Reg::LR));
        BranchExchange(code, eax, ecx, edx, upper);
        ForwardTarget(code, eax, edx);
        code.jmp(terminal_handler_pop_with_key);
    } else if (ctx.live_target) {
        const bool thumb_return = ctx.live_target->pop && ctx.Location().TFlag();
        ForwardTarget(code, ctx.live_target->pc, ctx.live_target->upper,
                      thumb_return ? entrypoint : nullptr, check_indirect && ctx.live_target->pop);
        if (ctx.live_target->pop)
            code.jmp(terminal_handler_pop_with_key);
        else
            EmitFastLookup(ctx.EndLocation().FPSCR().Value());
    } else if (live_flags) {
        EmitIf(*this, *branch, block.Location(), false, true);
    } else {
        EmitTerminal(block.terminal, ctx.Location().SetSingleStepping(false), ctx.IsSingleStep());
    }
    code.int3();
    stats.Add(Backend::CodeStats::Chunk::Epilogue, epilogue_start, code.getCurr());
    // Venture: deferred handlers go to the cold region when there is one.
    const bool cold = code.HasColdRegion() && !ctx.deferred_emits.empty();
    if (cold)
        code.SwitchToColdCode();
    const u8* const deferred_start = code.getCurr();
    ctx.deferred_emits.Emit([&] { code.EnsureMemoryCommitted(); });
    code.EnsureMemoryCommitted();
    code.int3();
    stats.Add(Backend::CodeStats::Chunk::Deferred, deferred_start, code.getCurr());
    if (cold)
        code.SwitchToHotCode();

    const size_t size = size_t(code.getCurr() - entrypoint);

    const A32::LocationDescriptor descriptor{block.Location()};
    const A32::LocationDescriptor end_location{block.EndLocation()};

    const auto last_byte = end_location.PC() + (inline_bx ? 4 : 0) - 1;
    const auto range = boost::icl::discrete_interval<u32>::closed(descriptor.PC(), last_byte);
    SetCompilePhase(CompilePhase::CacheInsert);
    block_ranges.AddRange(range, descriptor);
    if (call.length)
        block_ranges.AddRange(boost::icl::discrete_interval<u32>::closed(call.address, call.address + call.length - 1), descriptor);

    auto const bdesc = RegisterBlock(descriptor, entrypoint, size);
    SetCompilePhase(CompilePhase::Finalize);
    code.DisableWriting();
    shared_labels.clear();
    return bdesc;
}

void A32EmitX64::ClearCache() {
    EmitX64::ClearCache();
    shared_labels.clear();  // Venture: left over only by an emission that threw
    profile_internal_links.clear();
    block_ranges.ClearCache();
    ClearFastDispatchTable();
    fastmem_patch_info.clear();
}

void A32EmitX64::InvalidateCacheRanges(const boost::icl::interval_set<u32>& ranges) {
    InvalidateBasicBlocks(block_ranges.InvalidateRanges(ranges));
}

void A32EmitX64::EmitCondPrelude(const A32EmitContext& ctx) {
    if (ctx.block.GetCondition() == IR::Cond::AL) {
        ASSERT(!ctx.block.HasConditionFailedLocation());
        return;
    }

    ASSERT(ctx.block.HasConditionFailedLocation());

    Xbyak::Label pass = EmitCond(ctx.block.GetCondition());
    if (conf.enable_cycle_counting) {
        EmitAddCycles(ctx.block.ConditionFailedCycleCount());
    }
    EmitLeafTerminal(IR::Term::LinkBlock{ctx.block.ConditionFailedLocation()}, ctx.Location().SetSingleStepping(false), ctx.IsSingleStep());
    code.L(pass);
}

void A32EmitX64::ClearFastDispatchTable() {
    if (fast_dispatch_table) {
        fast_dispatch_table->Reset();
        fast_dispatch_table->data()[0] = {};  // Location zero must miss an untouched table.
    }
}

void A32EmitX64::EmitLocationDescriptor() {
    // This calculation has to match up with IREmitter::PushRSB
    code.mov(ebx, dword[code.ABI_JIT_PTR + offsetof(A32JitState, upper_location_descriptor)]);
    code.shl(rbx, 32);
    code.mov(eax, MJitStateReg(A32::Reg::PC));
    code.or_(rbx, rax);
}

void A32EmitX64::EmitFastLookup(std::optional<u32> bx_mode) {
    code.mov(r8, reinterpret_cast<u64>(fast_dispatch_table->data()));
    // VMSR can alternate modes at the same destination. Index those
    // translations separately, keeping the complete descriptor in RBX.
    // BX knows the mode at translation time, including the common zero.
    // ForwardTarget supplies R12D. The shared handler uses EAX so the
    // shorter rotates and mask leave room for the dynamic mode load.
    const auto pc = bx_mode ? r12d : eax;
    const auto tmp = bx_mode ? eax : r12d;
    if (!bx_mode)
        code.xor_(ax, word[code.ABI_JIT_PTR + offsetof(A32JitState, upper_location_descriptor) + 2]);
    else if (*bx_mode)
        code.xor_(pc, *bx_mode >> 16);
    // Use the same slot as Unpatch. Folding with an offset groups nearby
    // targets without mapping all page-aligned functions to one slot.
    // The folded word repeats twice. ROL 2 and the mask give ROR 2
    // within the word, scaled by 16 bytes per entry.
    code.ror(pc.cvt16(), 3);
    code.mov(tmp, pc);
    code.ror(pc, 16);
    code.xor_(pc, tmp);
    code.rol(pc, 2);
    code.and_(pc, 0xffff0);
    code.lea(r12, ptr[r8 + pc.cvt64()]);
    code.cmp(rbx, qword[r12 + offsetof(FastDispatchEntry, location_descriptor)]);
    code.jne(terminal_handler_lookup_miss);
    code.jmp(ptr[r12 + offsetof(FastDispatchEntry, code_ptr)]);
}

void A32EmitX64::GenTerminalHandlers() {
    Xbyak::Label rsb_cache_miss;
    code.align();
    terminal_handler_pop_rsb_hint = code.getCurr<const void*>();
    EmitLocationDescriptor();
    terminal_handler_pop_with_key = code.getCurr<const void*>();
    code.mov(eax, dword[code.ABI_JIT_PTR + offsetof(A32JitState, rsb_ptr)]);
    code.sub(eax, 1);
    code.and_(eax, u32(A32JitState::RSB_PTR_MASK));
    code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, rsb_ptr)], eax);
    code.cmp(rbx, qword[code.ABI_JIT_PTR + offsetof(A32JitState, rsb_location_descriptors) + rax * sizeof(u64)]);
    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.jne(rsb_cache_miss, code.T_NEAR);
    } else {
        code.jne(code.GetReturnFromRunCodeAddress());
    }
    code.mov(rax, qword[code.ABI_JIT_PTR + offsetof(A32JitState, rsb_codeptrs) + rax * sizeof(u64)]);
    code.jmp(rax);
    PerfMapRegister(terminal_handler_pop_rsb_hint, code.getCurr(), "a32_terminal_handler_pop_rsb_hint");

    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.align();
        terminal_handler_lookup_miss = code.getCurr<const void*>();
        // R12 and RBX survive the call. Keep the old entry intact if translation throws.
        code.LookupBlock();
        // The code reader can request a stop while translating the target.
        code.cmp(dword[code.ABI_JIT_PTR + offsetof(A32JitState, halt_reason)], 0);
        code.jne(code.GetForceReturnFromRunCodeAddress());
        code.mov(ptr[r12 + offsetof(FastDispatchEntry, code_ptr)], rax);
        code.mov(qword[r12 + offsetof(FastDispatchEntry, location_descriptor)], rbx);
        code.jmp(rax);
        PerfMapRegister(terminal_handler_lookup_miss, code.getCurr(), "a32_terminal_handler_lookup_miss");

        code.align();
        terminal_handler_fast_dispatch_hint = code.getCurr<const void*>();
        // The pop path may omit R12. Reload the published destination on a miss.
        code.L(rsb_cache_miss);
        EmitLocationDescriptor();
        EmitFastLookup();
        PerfMapRegister(terminal_handler_fast_dispatch_hint, code.getCurr(), "a32_terminal_handler_fast_dispatch_hint");
    }
}

void A32EmitX64::EmitA32SetCheckBit(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg8 to_store = ctx.reg_alloc.UseGpr(code, args[0]).cvt8();
    code.mov(code.byte[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, check_bit)], to_store);
}

void A32EmitX64::EmitA32GetRegister(A32EmitContext& ctx, IR::Inst* inst) {
    const A32::Reg reg = inst->GetArg(0).GetA32RegRef();
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr(code).cvt32();

    code.mov(result, MJitStateReg(reg));
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A32EmitX64::EmitA32GetExtendedRegister32(A32EmitContext& ctx, IR::Inst* inst) {
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsSingleExtReg(reg));

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    code.movss(result, MJitStateExtReg(reg));
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A32EmitX64::EmitA32GetExtendedRegister64(A32EmitContext& ctx, IR::Inst* inst) {
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsDoubleExtReg(reg));

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    code.movsd(result, MJitStateExtReg(reg));
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A32EmitX64::EmitA32GetVector(A32EmitContext& ctx, IR::Inst* inst) {
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsDoubleExtReg(reg) || A32::IsQuadExtReg(reg));

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    if (A32::IsDoubleExtReg(reg)) {
        code.movsd(result, MJitStateExtReg(reg));
    } else {
        code.movaps(result, MJitStateExtReg(reg));
    }
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A32EmitX64::EmitA32SetRegister(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A32::Reg reg = inst->GetArg(0).GetA32RegRef();

    if (args[1].IsImmediate()) {
        code.mov(MJitStateReg(reg), args[1].GetImmediateU32());
    } else if (args[1].IsInXmm(ctx.reg_alloc)) {
        const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(code, args[1]);
        code.movd(MJitStateReg(reg), to_store);
    } else {
        const Xbyak::Reg32 to_store = ctx.reg_alloc.UseGpr(code, args[1]).cvt32();
        code.mov(MJitStateReg(reg), to_store);
    }
}

void A32EmitX64::EmitA32SetExtendedRegister32(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsSingleExtReg(reg));

    if (args[1].IsInXmm(ctx.reg_alloc)) {
        Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(code, args[1]);
        code.movss(MJitStateExtReg(reg), to_store);
    } else {
        Xbyak::Reg32 to_store = ctx.reg_alloc.UseGpr(code, args[1]).cvt32();
        code.mov(MJitStateExtReg(reg), to_store);
    }
}

void A32EmitX64::EmitA32SetExtendedRegister64(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsDoubleExtReg(reg));

    if (args[1].IsInXmm(ctx.reg_alloc)) {
        const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(code, args[1]);
        code.movsd(MJitStateExtReg(reg), to_store);
    } else {
        const Xbyak::Reg64 to_store = ctx.reg_alloc.UseGpr(code, args[1]);
        code.mov(MJitStateExtReg(reg), to_store);
    }
}

void A32EmitX64::EmitA32SetVector(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsDoubleExtReg(reg) || A32::IsQuadExtReg(reg));

    const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(code, args[1]);
    if (A32::IsDoubleExtReg(reg)) {
        code.movsd(MJitStateExtReg(reg), to_store);
    } else {
        code.movaps(MJitStateExtReg(reg), to_store);
    }
}

void A32EmitX64::EmitA32GetCpsr(A32EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr(code).cvt32();
    const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();
    const Xbyak::Reg32 tmp2 = ctx.reg_alloc.ScratchGpr(code).cvt32();

    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        // Here we observe that cpsr_et and cpsr_ge are right next to each other in memory,
        // so we load them both at the same time with one 64-bit read. This allows us to
        // extract all of their bits together at once with one pext.
        static_assert(offsetof(A32JitState, upper_location_descriptor) + 4 == offsetof(A32JitState, cpsr_ge));
        code.mov(result.cvt64(), qword[code.ABI_JIT_PTR + offsetof(A32JitState, upper_location_descriptor)]);
        code.mov(tmp.cvt64(), 0x80808080'00000003ull);
        code.pext(result.cvt64(), result.cvt64(), tmp.cvt64());
        code.mov(tmp, 0x000f0220);
        code.pdep(result, result, tmp);
    } else {
        code.mov(result, dword[code.ABI_JIT_PTR + offsetof(A32JitState, upper_location_descriptor)]);
        code.imul(result, result, 0x120);
        code.and_(result, 0x00000220);

        code.mov(tmp, dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_ge)]);
        code.and_(tmp, 0x80808080);
        code.imul(tmp, tmp, 0x00204081);
        code.shr(tmp, 12);
        code.and_(tmp, 0x000f0000);
        code.or_(result, tmp);
    }

    code.mov(tmp, dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_q)]);
    code.shl(tmp, 27);
    code.or_(result, tmp);

    code.mov(tmp2, dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv)]);
    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        code.mov(tmp, NZCV::x64_mask);
        code.pext(tmp2, tmp2, tmp);
        code.shl(tmp2, 28);
    } else {
        code.and_(tmp2, NZCV::x64_mask);
        code.imul(tmp2, tmp2, NZCV::from_x64_multiplier);
        code.and_(tmp2, NZCV::arm_mask);
    }
    code.or_(result, tmp2);

    code.or_(result, dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_jaifm)]);

    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A32EmitX64::EmitA32SetCpsr(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg32 cpsr = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();
    const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();
    const Xbyak::Reg32 tmp2 = ctx.reg_alloc.ScratchGpr(code).cvt32();

    if (conf.always_little_endian) {
        code.and_(cpsr, 0xFFFFFDFF);
    }

    // cpsr_q
    code.bt(cpsr, 27);
    code.setc(code.byte[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_q)]);

    // cpsr_nzcv
    code.mov(tmp, cpsr);
    code.shr(tmp, 28);
    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        code.mov(tmp2, NZCV::x64_mask);
        code.pdep(tmp, tmp, tmp2);
    } else {
        code.imul(tmp, tmp, NZCV::to_x64_multiplier);
        code.and_(tmp, NZCV::x64_mask);
    }
    code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv)], tmp);

    // cpsr_jaifm
    code.mov(tmp, cpsr);
    code.and_(tmp, 0x010001DF);
    code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_jaifm)], tmp);

    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        // cpsr_et and cpsr_ge
        static_assert(offsetof(A32JitState, upper_location_descriptor) + 4 == offsetof(A32JitState, cpsr_ge));
        // This mask is 0x7FFF0000, because we do not want the MSB to be sign extended to the upper dword.
        static_assert((A32::LocationDescriptor::FPSCR_MODE_MASK & ~0x7FFF0000) == 0);

        code.and_(qword[code.ABI_JIT_PTR + offsetof(A32JitState, upper_location_descriptor)], u32(0x7FFF0000));
        code.mov(tmp, 0x000f0220);
        code.pext(cpsr, cpsr, tmp);
        code.mov(tmp.cvt64(), 0x01010101'00000003ull);
        code.pdep(cpsr.cvt64(), cpsr.cvt64(), tmp.cvt64());
        // We perform SWAR partitioned subtraction here, to negate the GE bytes.
        code.mov(tmp.cvt64(), 0x80808080'00000003ull);
        code.mov(tmp2.cvt64(), tmp.cvt64());
        code.sub(tmp.cvt64(), cpsr.cvt64());
        code.xor_(tmp.cvt64(), tmp2.cvt64());
        code.or_(qword[code.ABI_JIT_PTR + offsetof(A32JitState, upper_location_descriptor)], tmp.cvt64());
    } else {
        code.and_(dword[code.ABI_JIT_PTR + offsetof(A32JitState, upper_location_descriptor)], u32(0xFFFF0000));
        code.mov(tmp, cpsr);
        code.and_(tmp, 0x00000220);
        code.imul(tmp, tmp, 0x00900000);
        code.shr(tmp, 28);
        code.or_(dword[code.ABI_JIT_PTR + offsetof(A32JitState, upper_location_descriptor)], tmp);

        code.and_(cpsr, 0x000f0000);
        code.shr(cpsr, 16);
        code.imul(cpsr, cpsr, 0x00204081);
        code.and_(cpsr, 0x01010101);
        code.mov(tmp, 0x80808080);
        code.sub(tmp, cpsr);
        code.xor_(tmp, 0x80808080);
        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_ge)], tmp);
    }
}

void A32EmitX64::EmitA32SetCpsrNZCV(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg32 to_store = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();
    code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv)], to_store);
}

void A32EmitX64::EmitA32SetCpsrNZCVRaw(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (args[0].IsImmediate()) {
        const u32 imm = args[0].GetImmediateU32();

        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv)], NZCV::ToX64(imm));
    } else if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 a = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();
        const Xbyak::Reg32 b = ctx.reg_alloc.ScratchGpr(code).cvt32();

        code.shr(a, 28);
        code.mov(b, NZCV::x64_mask);
        code.pdep(a, a, b);
        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv)], a);
    } else {
        const Xbyak::Reg32 a = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();

        code.shr(a, 28);
        code.imul(a, a, NZCV::to_x64_multiplier);
        code.and_(a, NZCV::x64_mask);
        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv)], a);
    }
}

void A32EmitX64::EmitA32SetCpsrNZCVQ(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (args[0].IsImmediate()) {
        const u32 imm = args[0].GetImmediateU32();

        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv)], NZCV::ToX64(imm));
        code.mov(code.byte[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_q)], u8((imm & 0x08000000) != 0 ? 1 : 0));
    } else if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 a = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();
        const Xbyak::Reg32 b = ctx.reg_alloc.ScratchGpr(code).cvt32();

        code.shr(a, 28);
        code.setc(code.byte[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_q)]);
        code.mov(b, NZCV::x64_mask);
        code.pdep(a, a, b);
        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv)], a);
    } else {
        const Xbyak::Reg32 a = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();

        code.shr(a, 28);
        code.setc(code.byte[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_q)]);
        code.imul(a, a, NZCV::to_x64_multiplier);
        code.and_(a, NZCV::x64_mask);
        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv)], a);
    }
}

void A32EmitX64::EmitA32SetCpsrNZ(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg32 nz = ctx.reg_alloc.UseGpr(code, args[0]).cvt32();
    const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();

    code.movzx(tmp, code.byte[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv) + 1]);
    code.and_(tmp, 1);
    code.or_(tmp, nz);
    code.mov(code.byte[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv) + 1], tmp.cvt8());
}

void A32EmitX64::EmitA32SetCpsrNZC(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (args[0].IsImmediate()) {
        if (args[1].IsImmediate()) {
            const bool c = args[1].GetImmediateU1();

            code.mov(code.byte[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv) + 1], c);
        } else {
            const Xbyak::Reg8 c = ctx.reg_alloc.UseGpr(code, args[1]).cvt8();

            code.mov(code.byte[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv) + 1], c);
        }
    } else {
        const Xbyak::Reg32 nz = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();

        if (args[1].IsImmediate()) {
            const bool c = args[1].GetImmediateU1();

            code.or_(nz, c);
            code.mov(code.byte[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv) + 1], nz.cvt8());
        } else {
            const Xbyak::Reg32 c = ctx.reg_alloc.UseGpr(code, args[1]).cvt32();

            code.or_(nz, c);
            code.mov(code.byte[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv) + 1], nz.cvt8());
        }
    }
}

static void EmitGetFlag(BlockOfCode& code, A32EmitContext& ctx, IR::Inst* inst, size_t flag_bit) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.mov(result, dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_nzcv)]);
    if (flag_bit != 0) {
        code.shr(result, static_cast<int>(flag_bit));
    }
    code.and_(result, 1);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A32EmitX64::EmitA32GetCFlag(A32EmitContext& ctx, IR::Inst* inst) {
    EmitGetFlag(code, ctx, inst, NZCV::x64_c_flag_bit);
}

void A32EmitX64::EmitA32OrQFlag(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (args[0].IsImmediate()) {
        if (args[0].GetImmediateU1()) {
            code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_q)], 1);
        }
    } else {
        const Xbyak::Reg8 to_store = ctx.reg_alloc.UseGpr(code, args[0]).cvt8();

        code.or_(code.byte[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_q)], to_store);
    }
}

void A32EmitX64::EmitA32GetGEFlags(A32EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm(code);
    code.movd(result, dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_ge)]);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A32EmitX64::EmitA32SetGEFlags(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(!args[0].IsImmediate());

    if (args[0].IsInXmm(ctx.reg_alloc)) {
        const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(code, args[0]);
        code.movd(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_ge)], to_store);
    } else {
        const Xbyak::Reg32 to_store = ctx.reg_alloc.UseGpr(code, args[0]).cvt32();
        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_ge)], to_store);
    }
}

void A32EmitX64::EmitA32SetGEFlagsCompressed(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (args[0].IsImmediate()) {
        const u32 imm = args[0].GetImmediateU32();
        u32 ge = 0;
        ge |= mcl::bit::get_bit<19>(imm) ? 0xFF000000 : 0;
        ge |= mcl::bit::get_bit<18>(imm) ? 0x00FF0000 : 0;
        ge |= mcl::bit::get_bit<17>(imm) ? 0x0000FF00 : 0;
        ge |= mcl::bit::get_bit<16>(imm) ? 0x000000FF : 0;

        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_ge)], ge);
    } else if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 a = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();
        const Xbyak::Reg32 b = ctx.reg_alloc.ScratchGpr(code).cvt32();

        code.mov(b, 0x01010101);
        code.shr(a, 16);
        code.pdep(a, a, b);
        code.imul(a, a, 0xFF);
        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_ge)], a);
    } else {
        const Xbyak::Reg32 a = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();

        code.shr(a, 16);
        code.and_(a, 0xF);
        code.imul(a, a, 0x00204081);
        code.and_(a, 0x01010101);
        code.imul(a, a, 0xFF);
        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, cpsr_ge)], a);
    }
}

void A32EmitX64::EmitA32DataSynchronizationBarrier(A32EmitContext&, IR::Inst*) {
    code.mfence();
    code.lfence();
}

void A32EmitX64::EmitA32DataMemoryBarrier(A32EmitContext&, IR::Inst*) {
    // A locked operation on the private JIT stack is a full x86 barrier.
    // Guest NZCV is represented by allocated values rather than live EFLAGS.
    code.lock();
    code.or_(code.dword[code.rsp], 0);
}

void A32EmitX64::EmitA32InstructionSynchronizationBarrier(A32EmitContext& ctx, IR::Inst*) {
    if (!conf.hook_isb) {
        return;
    }

    ctx.reg_alloc.HostCall(code, nullptr);
    Devirtualize<&A32::UserCallbacks::InstructionSynchronizationBarrierRaised>(conf.callbacks).EmitCall(code);
}

void A32EmitX64::EmitA32BXWritePC(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto& arg = args[0];

    const u64 upper_without_t = (ctx.EndLocation().SetSingleStepping(false).UniqueHash() >> 32) & 0xFFFFFFFE;

    // Pseudocode:
    // if (new_pc & 1) {
    //    new_pc &= 0xFFFFFFFE;
    //    cpsr.T = true;
    // } else {
    //    new_pc &= 0xFFFFFFFC;
    //    cpsr.T = false;
    // }
    // We rely on the fact we disallow EFlag from changing within a block.

    if (arg.IsImmediate()) {
        const u32 new_pc = arg.GetImmediateU32();
        const u32 mask = mcl::bit::get_bit<0>(new_pc) ? 0xFFFFFFFE : 0xFFFFFFFC;
        const u32 new_upper = upper_without_t | (mcl::bit::get_bit<0>(new_pc) ? 1 : 0);

        code.mov(MJitStateReg(A32::Reg::PC), new_pc & mask);
        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, upper_location_descriptor)], new_upper);
    } else {
        const Xbyak::Reg32 new_pc = ctx.reg_alloc.UseScratchGpr(code, arg).cvt32();
        const Xbyak::Reg32 mask = ctx.reg_alloc.ScratchGpr(code).cvt32();
        const Xbyak::Reg32 new_upper = ctx.reg_alloc.ScratchGpr(code).cvt32();

        BranchExchange(code, new_pc, mask, new_upper, u32(upper_without_t));

        // Only carry scratch registers to a direct terminal. BLX can
        // have a final immediate LR store. Updating the upper word emits
        // no code when the block already contains BXWritePC.
        const auto* leaf = std::get_if<IR::Term::LeafTerminal>(&ctx.block.terminal);
        if (!leaf || ctx.IsSingleStep() || conf.enable_cycle_counting || conf.enable_block_frame_chain ||
            conf.very_verbose_debugging_output || conf.profile_cookie || conf.profile_function_links)
            return;
        const bool pop = std::holds_alternative<IR::Term::PopRSBHint>(*leaf);
        if (pop) {
            if (!conf.HasOptimization(OptimizationFlag::ReturnStackBuffer))
                return;
        } else if (!std::holds_alternative<IR::Term::FastDispatchHint>(*leaf) || !fast_dispatch_table) {
            return;
        }
        for (auto it = ctx.block.instructions.rbegin(); &*it != inst; ++it) {
            if (it->GetOpcode() == IR::Opcode::Void || it->GetOpcode() == IR::Opcode::A32UpdateUpperLocationDescriptor)
                continue;
            if (it->GetOpcode() != IR::Opcode::A32SetRegister || it->GetArg(0).GetA32RegRef() != A32::Reg::LR ||
                !it->GetArg(1).IsImmediate())
                return;
        }
        ctx.live_target = A32EmitContext::BranchTarget{new_pc, new_upper, pop};
    }
}

void A32EmitX64::EmitA32UpdateUpperLocationDescriptor(A32EmitContext& ctx, IR::Inst*) {
    for (auto& inst : ctx.block.instructions)
        if (inst.GetOpcode() == IR::Opcode::A32BXWritePC)
            return;
    EmitSetUpperLocationDescriptor(ctx.EndLocation(), ctx.Location());
}

void A32EmitX64::EmitA32CallSupervisor(A32EmitContext& ctx, IR::Inst* inst) {
    const auto imm = inst->GetArg(0).GetU32();
    const bool fast_svc = FastSupervisor(conf, imm);
    const bool transfer_fp = conf.enable_cycle_counting || !conf.svc_fp_transfer ||
        imm == *conf.svc_fp_transfer;
    if (transfer_fp) code.SwitchMxcsrOnExit();

    if (conf.enable_cycle_counting) {
        ctx.reg_alloc.HostCall(code, nullptr);
        code.mov(code.ABI_PARAM2, qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_to_run)]);
        code.sub(code.ABI_PARAM2, qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)]);
        Devirtualize<&A32::UserCallbacks::AddTicks>(conf.callbacks).EmitCall(code);
        ctx.reg_alloc.EndOfAllocScope();
    }

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(code, nullptr, {}, args[0]);
    if (!ctx.resolved_svc && fast_svc && conf.svc_lookup)
        ctx.resolved_svc = conf.svc_lookup(ctx.Location().PC(), imm);
    const auto known = ctx.resolved_svc.value_or(nullptr);
    if (known) {
        Devirtualize<&A32::UserCallbacks::CallSVCFastKnown>(conf.callbacks).EmitCall(code, [&](RegList param) {
            code.mov(param[0], imm);
            code.mov(param[1], reinterpret_cast<u64>(known));
            code.LoadJitStatePointer(param[2]);
        });
    } else if (fast_svc) Devirtualize<&A32::UserCallbacks::CallSVCFast>(conf.callbacks).EmitCall(code);
    else Devirtualize<&A32::UserCallbacks::CallSVC>(conf.callbacks).EmitCall(code);

    if (conf.enable_cycle_counting) {
        Devirtualize<&A32::UserCallbacks::GetTicksRemaining>(conf.callbacks).EmitCall(code);
        code.mov(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_to_run)], code.ABI_RETURN);
        code.mov(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], code.ABI_RETURN);
    }
    // Pair every switch to host MXCSR, including the conservative callback
    // path when no specialized SVC is configured and cycle counting is off.
    if (transfer_fp)
        code.SwitchMxcsrOnEntry();
}

void A32EmitX64::EmitA32ExceptionRaised(A32EmitContext& ctx, IR::Inst* inst) {
    code.SwitchMxcsrOnExit();

    ctx.reg_alloc.HostCall(code, nullptr);
    if (conf.enable_cycle_counting) {
        code.mov(code.ABI_PARAM2, qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_to_run)]);
        code.sub(code.ABI_PARAM2, qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)]);
        Devirtualize<&A32::UserCallbacks::AddTicks>(conf.callbacks).EmitCall(code);
    }
    ctx.reg_alloc.EndOfAllocScope();

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[0].IsImmediate() && args[1].IsImmediate());
    const u32 pc = args[0].GetImmediateU32();
    const u64 exception = args[1].GetImmediateU64();
    Devirtualize<&A32::UserCallbacks::ExceptionRaised>(conf.callbacks).EmitCall(code, [&](RegList param) {
        code.mov(param[0], pc);
        code.mov(param[1], exception);
    });

    if (conf.enable_cycle_counting) {
        Devirtualize<&A32::UserCallbacks::GetTicksRemaining>(conf.callbacks).EmitCall(code);
        code.mov(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_to_run)], code.ABI_RETURN);
        code.mov(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], code.ABI_RETURN);
        code.SwitchMxcsrOnEntry();
    }
}

static u32 GetFpscrImpl(A32JitState* jit_state) {
    return jit_state->Fpscr();
}

void A32EmitX64::EmitA32GetFpscr(A32EmitContext& ctx, IR::Inst* inst) {
    // VMSR ends the block, so its location fixes the mode bits.
    if (EmitMaskedFPSR(ctx, inst, next_uses, ctx.Location().FPSCR().Value()))
        return;

    ctx.reg_alloc.HostCall(code, inst);
    code.LoadJitStatePointer(code.ABI_PARAM1);

    code.stmxcsr(code.dword[code.ABI_JIT_PTR + offsetof(A32JitState, guest_MXCSR)]);
    code.CallFunction(&GetFpscrImpl);
}

static void SetFpscrImpl(u32 value, A32JitState* jit_state) {
    jit_state->SetFpscr(value);
}

void A32EmitX64::EmitA32SetFpscr(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(code, nullptr, args[0]);
    code.LoadJitStatePointer(code.ABI_PARAM2);

    code.CallFunction(&SetFpscrImpl);
    code.ldmxcsr(code.dword[code.ABI_JIT_PTR + offsetof(A32JitState, guest_MXCSR)]);
}

void A32EmitX64::EmitA32GetFpscrNZCV(A32EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr(code).cvt32();
    code.mov(result, dword[code.ABI_JIT_PTR + offsetof(A32JitState, fpsr_nzcv)]);
    ctx.reg_alloc.DefineValue(code, inst, result);
}

void A32EmitX64::EmitA32SetFpscrNZCV(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 value = ctx.reg_alloc.UseGpr(code, args[0]).cvt32();
        const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();

        code.mov(tmp, NZCV::x64_mask);
        code.pext(tmp, value, tmp);
        code.shl(tmp, 28);
        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, fpsr_nzcv)], tmp);

        return;
    }

    const Xbyak::Reg32 value = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();

    code.and_(value, NZCV::x64_mask);
    code.imul(value, value, NZCV::from_x64_multiplier);
    code.and_(value, NZCV::arm_mask);
    code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, fpsr_nzcv)], value);
}

static void EmitCoprocessorException() {
    UNREACHABLE();
}

static void CallCoprocCallback(BlockOfCode& code, RegAlloc& reg_alloc, A32::Coprocessor::Callback callback, IR::Inst* inst = nullptr, std::optional<Argument::copyable_reference> arg0 = {}, std::optional<Argument::copyable_reference> arg1 = {}) {
    reg_alloc.HostCall(code, inst, {}, arg0, arg1);

    if (callback.user_arg) {
        code.mov(code.ABI_PARAM1, reinterpret_cast<u64>(*callback.user_arg));
    }

    code.CallFunction(callback.function);
}

void A32EmitX64::EmitA32CoprocInternalOperation(A32EmitContext& ctx, IR::Inst* inst) {
    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();
    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const auto opc1 = static_cast<unsigned>(coproc_info[2]);
    const auto CRd = static_cast<A32::CoprocReg>(coproc_info[3]);
    const auto CRn = static_cast<A32::CoprocReg>(coproc_info[4]);
    const auto CRm = static_cast<A32::CoprocReg>(coproc_info[5]);
    const auto opc2 = static_cast<unsigned>(coproc_info[6]);

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    const auto action = coproc->CompileInternalOperation(two, opc1, CRd, CRn, CRm, opc2);
    if (!action) {
        EmitCoprocessorException();
        return;
    }

    CallCoprocCallback(code, ctx.reg_alloc, *action);
}

void A32EmitX64::EmitA32CoprocSendOneWord(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();
    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const auto opc1 = static_cast<unsigned>(coproc_info[2]);
    const auto CRn = static_cast<A32::CoprocReg>(coproc_info[3]);
    const auto CRm = static_cast<A32::CoprocReg>(coproc_info[4]);
    const auto opc2 = static_cast<unsigned>(coproc_info[5]);

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    const auto action = coproc->CompileSendOneWord(two, opc1, CRn, CRm, opc2);

    if (std::holds_alternative<std::monostate>(action)) {
        EmitCoprocessorException();
        return;
    }

    if (const auto cb = std::get_if<A32::Coprocessor::Callback>(&action)) {
        CallCoprocCallback(code, ctx.reg_alloc, *cb, nullptr, args[1]);
        return;
    }

    if (const auto destination_ptr = std::get_if<u32*>(&action)) {
        const Xbyak::Reg32 reg_word = ctx.reg_alloc.UseGpr(code, args[1]).cvt32();
        const Xbyak::Reg64 reg_destination_addr = ctx.reg_alloc.ScratchGpr(code);

        code.mov(reg_destination_addr, reinterpret_cast<u64>(*destination_ptr));
        code.mov(code.dword[reg_destination_addr], reg_word);

        return;
    }

    UNREACHABLE();
}

void A32EmitX64::EmitA32CoprocSendTwoWords(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();
    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const auto opc = static_cast<unsigned>(coproc_info[2]);
    const auto CRm = static_cast<A32::CoprocReg>(coproc_info[3]);

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    const auto action = coproc->CompileSendTwoWords(two, opc, CRm);

    if (std::holds_alternative<std::monostate>(action)) {
        EmitCoprocessorException();
        return;
    }

    if (const auto cb = std::get_if<A32::Coprocessor::Callback>(&action)) {
        CallCoprocCallback(code, ctx.reg_alloc, *cb, nullptr, args[1], args[2]);
        return;
    }

    if (const auto destination_ptrs = std::get_if<std::array<u32*, 2>>(&action)) {
        const Xbyak::Reg32 reg_word1 = ctx.reg_alloc.UseGpr(code, args[1]).cvt32();
        const Xbyak::Reg32 reg_word2 = ctx.reg_alloc.UseGpr(code, args[2]).cvt32();
        const Xbyak::Reg64 reg_destination_addr = ctx.reg_alloc.ScratchGpr(code);

        code.mov(reg_destination_addr, reinterpret_cast<u64>((*destination_ptrs)[0]));
        code.mov(code.dword[reg_destination_addr], reg_word1);
        code.mov(reg_destination_addr, reinterpret_cast<u64>((*destination_ptrs)[1]));
        code.mov(code.dword[reg_destination_addr], reg_word2);

        return;
    }

    UNREACHABLE();
}

void A32EmitX64::EmitA32CoprocGetOneWord(A32EmitContext& ctx, IR::Inst* inst) {
    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();

    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const auto opc1 = static_cast<unsigned>(coproc_info[2]);
    const auto CRn = static_cast<A32::CoprocReg>(coproc_info[3]);
    const auto CRm = static_cast<A32::CoprocReg>(coproc_info[4]);
    const auto opc2 = static_cast<unsigned>(coproc_info[5]);

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    const auto action = coproc->CompileGetOneWord(two, opc1, CRn, CRm, opc2);

    if (std::holds_alternative<std::monostate>(action)) {
        EmitCoprocessorException();
        return;
    }

    if (const auto cb = std::get_if<A32::Coprocessor::Callback>(&action)) {
        CallCoprocCallback(code, ctx.reg_alloc, *cb, inst);
        return;
    }

    if (const auto source_ptr = std::get_if<u32*>(&action)) {
        const Xbyak::Reg32 reg_word = ctx.reg_alloc.ScratchGpr(code).cvt32();
        const Xbyak::Reg64 reg_source_addr = ctx.reg_alloc.ScratchGpr(code);

        code.mov(reg_source_addr, reinterpret_cast<u64>(*source_ptr));
        code.mov(reg_word, code.dword[reg_source_addr]);

        ctx.reg_alloc.DefineValue(code, inst, reg_word);

        return;
    }

    UNREACHABLE();
}

void A32EmitX64::EmitA32CoprocGetTwoWords(A32EmitContext& ctx, IR::Inst* inst) {
    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();
    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const unsigned opc = coproc_info[2];
    const auto CRm = static_cast<A32::CoprocReg>(coproc_info[3]);

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    auto action = coproc->CompileGetTwoWords(two, opc, CRm);

    if (std::holds_alternative<std::monostate>(action)) {
        EmitCoprocessorException();
        return;
    }

    if (const auto cb = std::get_if<A32::Coprocessor::Callback>(&action)) {
        CallCoprocCallback(code, ctx.reg_alloc, *cb, inst);
        return;
    }

    if (const auto source_ptrs = std::get_if<std::array<u32*, 2>>(&action)) {
        const Xbyak::Reg64 reg_result = ctx.reg_alloc.ScratchGpr(code);
        const Xbyak::Reg64 reg_destination_addr = ctx.reg_alloc.ScratchGpr(code);
        const Xbyak::Reg64 reg_tmp = ctx.reg_alloc.ScratchGpr(code);

        code.mov(reg_destination_addr, reinterpret_cast<u64>((*source_ptrs)[1]));
        code.mov(reg_result.cvt32(), code.dword[reg_destination_addr]);
        code.shl(reg_result, 32);
        code.mov(reg_destination_addr, reinterpret_cast<u64>((*source_ptrs)[0]));
        code.mov(reg_tmp.cvt32(), code.dword[reg_destination_addr]);
        code.or_(reg_result, reg_tmp);

        ctx.reg_alloc.DefineValue(code, inst, reg_result);

        return;
    }

    UNREACHABLE();
}

void A32EmitX64::EmitA32CoprocLoadWords(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();
    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const bool long_transfer = coproc_info[2] != 0;
    const auto CRd = static_cast<A32::CoprocReg>(coproc_info[3]);
    const bool has_option = coproc_info[4] != 0;

    std::optional<u8> option = std::nullopt;
    if (has_option) {
        option = coproc_info[5];
    }

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    const auto action = coproc->CompileLoadWords(two, long_transfer, CRd, option);
    if (!action) {
        EmitCoprocessorException();
        return;
    }

    CallCoprocCallback(code, ctx.reg_alloc, *action, nullptr, args[1]);
}

void A32EmitX64::EmitA32CoprocStoreWords(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();
    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const bool long_transfer = coproc_info[2] != 0;
    const auto CRd = static_cast<A32::CoprocReg>(coproc_info[3]);
    const bool has_option = coproc_info[4] != 0;

    std::optional<u8> option = std::nullopt;
    if (has_option) {
        option = coproc_info[5];
    }

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    const auto action = coproc->CompileStoreWords(two, long_transfer, CRd, option);
    if (!action) {
        EmitCoprocessorException();
        return;
    }

    CallCoprocCallback(code, ctx.reg_alloc, *action, nullptr, args[1]);
}

std::string A32EmitX64::LocationDescriptorToFriendlyName(const IR::LocationDescriptor& ir_descriptor) const {
    const A32::LocationDescriptor descriptor{ir_descriptor};
    return fmt::format("a32_{}{:08X}_{}_fpcr{:08X}",
                       descriptor.TFlag() ? "t" : "a",
                       descriptor.PC(),
                       descriptor.EFlag() ? "be" : "le",
                       descriptor.FPSCR().Value());
}

void A32EmitX64::EmitSetUpperLocationDescriptor(IR::LocationDescriptor new_location, IR::LocationDescriptor old_location) {
    auto get_upper = [](const IR::LocationDescriptor& desc) -> u32 {
        return u32(A32::LocationDescriptor{desc}.SetSingleStepping(false).UniqueHash() >> 32);
    };

    const u32 old_upper = get_upper(old_location);
    const u32 new_upper = [&] {
        const u32 mask = ~u32(conf.always_little_endian ? 0x2 : 0);
        return get_upper(new_location) & mask;
    }();

    if (old_upper != new_upper) {
        code.mov(dword[code.ABI_JIT_PTR + offsetof(A32JitState, upper_location_descriptor)], new_upper);
    }
}

namespace {
bool EmitTerminalImpl(A32EmitX64& e, IR::Term::ReturnToDispatch, IR::LocationDescriptor, bool) {
    e.code.ReturnFromRunCode();
    return true;
}

CodePtr EnsureUnlinkedExit(BlockOfCode& code, const IR::LocationDescriptor& target_desc, CodePtr& exit) {
    if (!exit) {
        code.SwitchToColdCode();
        code.EnsureMemoryCommitted();
        exit = code.getCurr();
        code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{target_desc}.PC());
        code.jmp(code.GetReturnFromRunCodeAddress(), Xbyak::CodeGenerator::T_NEAR);
        code.SwitchToHotCode();
    }
    return exit;
}

// Reuse the slot for both the cold exit and the patch site. An initial
// emission always follows previously compiled blocks, so only later
// patches can have an adjacent successor.
template<PortableLink::Type type>
void EmitLink(A32EmitX64& e, IR::LocationDescriptor source, IR::LocationDescriptor target) {
    auto& info = e.patch_information[target];
    const auto exit = e.CompactBlockLinks() ? EnsureUnlinkedExit(e.code, target, info.unlinked_exit) : nullptr;
    e.MarkProfileLink(source, target);
    e.RecordLinkSite(type, target, e.code.getSize(), &info);
    const auto next = e.GetBasicBlock(target);
    if (!exit) {
        e.EmitPatch(type, target, next ? next->entrypoint : nullptr);
        return;
    }
    const auto dest = next ? e.CompactLinkTarget(target, next->entrypoint, e.code.getCurr()) : exit;
    if constexpr (type == PortableLink::Type::Jmp) {
        e.code.jmp(dest, Xbyak::CodeGenerator::T_NEAR);
    } else {
        if constexpr (type == PortableLink::Type::Jg)
            e.code.jg(dest);
        else
            e.code.jz(dest);
        e.code.jmp(exit, Xbyak::CodeGenerator::T_NEAR);
    }
}

bool EmitTerminalImpl(A32EmitX64& e, IR::Term::LinkBlock terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    e.EmitSetUpperLocationDescriptor(terminal.next, initial_location);
    if (!e.conf.HasOptimization(OptimizationFlag::BlockLinking) || is_single_step) {
        e.code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{terminal.next}.PC());
        e.code.ReturnFromRunCode();
    } else {
        if (e.conf.enable_cycle_counting) {
            e.code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], 0);
            EmitLink<PortableLink::Type::Jg>(e, initial_location, terminal.next);
        } else {
            e.code.cmp(dword[e.code.ABI_JIT_PTR + offsetof(A32JitState, halt_reason)], 0);
            EmitLink<PortableLink::Type::Jz>(e, initial_location, terminal.next);
        }
        if (e.CompactBlockLinks())
            return true;
        e.code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{terminal.next}.PC());
        e.PushRSBHelper(rax, rbx, terminal.next);
        e.code.ForceReturnFromRunCode();
    }
    return true;
}

bool EmitTerminalImpl(A32EmitX64& e, IR::Term::LinkBlockFast terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    // Every cycle of linked blocks has a backward edge. Preserve fast forward
    // links while making backward and self links observe halt/invalidation.
    if (A32::LocationDescriptor{terminal.next}.PC() <= A32::LocationDescriptor{initial_location}.PC())
        return EmitTerminalImpl(e, IR::Term::LinkBlock{terminal.next}, initial_location, is_single_step);
    e.EmitSetUpperLocationDescriptor(terminal.next, initial_location);
    if (!e.conf.HasOptimization(OptimizationFlag::BlockLinking) || is_single_step) {
        e.code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{terminal.next}.PC());
        e.code.ReturnFromRunCode();
    } else {
        EmitLink<PortableLink::Type::Jmp>(e, initial_location, terminal.next);
    }
    return true;
}

bool EmitTerminalImpl(A32EmitX64& e, IR::Term::PopRSBHint, IR::LocationDescriptor, bool is_single_step) {
    if (!e.conf.HasOptimization(OptimizationFlag::ReturnStackBuffer) || is_single_step) {
        e.code.ReturnFromRunCode();
    } else {
        e.code.jmp(e.terminal_handler_pop_rsb_hint);
    }
    return true;
}

bool EmitTerminalImpl(A32EmitX64& e, IR::Term::FastDispatchHint, IR::LocationDescriptor, bool is_single_step) {
    if (!e.conf.HasOptimization(OptimizationFlag::FastDispatch) || is_single_step) {
        e.code.ReturnFromRunCode();
    } else {
        e.code.jmp(e.terminal_handler_fast_dispatch_hint);
    }
    return true;
}

bool EmitTerminalImpl(A32EmitX64& e, IR::Term::CheckBit terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    Xbyak::Label fail;
    e.code.cmp(e.code.byte[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, check_bit)], u8(0));
    e.code.jz(fail);
    e.EmitLeafTerminal(terminal.then_, initial_location, is_single_step);
    e.code.L(fail);
    e.EmitLeafTerminal(terminal.else_, initial_location, is_single_step);
    return true;
}

bool EmitTerminalImpl(A32EmitX64& e, IR::Term::CheckHalt terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    e.code.cmp(dword[e.code.ABI_JIT_PTR + offsetof(A32JitState, halt_reason)], 0);
    e.code.jne(e.code.GetForceReturnFromRunCodeAddress());
    e.EmitLeafTerminal(terminal.else_, initial_location, is_single_step);
    return true;
}

}

bool A32EmitX64::EmitLeafTerminal(IR::Term::LeafTerminal const& terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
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

bool A32EmitX64::EmitTerminal(IR::Term::Terminal const& terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    if (auto const e = std::get_if<IR::Term::LeafTerminal>(&terminal))
        return EmitLeafTerminal(*e, initial_location, is_single_step);
    if (auto const x = std::get_if<IR::Term::If>(&terminal))
        return EmitIf(*this, *x, initial_location, is_single_step, false);
    if (auto const x = std::get_if<IR::Term::CheckBit>(&terminal))
        return EmitTerminalImpl(*this, *x, initial_location, is_single_step);
    if (auto const x = std::get_if<IR::Term::CheckHalt>(&terminal))
        return EmitTerminalImpl(*this, *x, initial_location, is_single_step);
    UNREACHABLE();
}

void A32EmitX64::MarkProfileLink(IR::LocationDescriptor source, IR::LocationDescriptor target) {
    if (!conf.profile_function_links) return;
    const A32::LocationDescriptor a{source}, b{target};
    const auto from = conf.profile_cookie(a.PC() | (a.TFlag() ? 1u : 0u));
    const auto to = conf.profile_cookie(b.PC() | (b.TFlag() ? 1u : 0u));
    if (from && from == to) profile_internal_links.insert(code.getCurr());
    else profile_internal_links.erase(code.getCurr());
}

CodePtr A32EmitX64::UnlinkedExit(const IR::LocationDescriptor& target_desc) {
    return EnsureUnlinkedExit(code, target_desc, patch_information[target_desc].unlinked_exit);
}

CodePtr A32EmitX64::CompactLinkTarget(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr, CodePtr patch_location) {
    if (!target_code_ptr)
        return patch_information[target_desc].unlinked_exit;
    if (profile_internal_links.contains(patch_location))
        return static_cast<const u8*>(target_code_ptr) + profile_prefix_size;
    return target_code_ptr;
}

void A32EmitX64::EmitPatchJg(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr) {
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
        code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{target_desc}.PC());
        code.jg(code.GetReturnFromRunCodeAddress());
    }
    code.EnsurePatchLocationSize(patch_location, 14);
}

// Adjacent hot blocks can be separated by one or two INT3 guards.
// A single NOP uses these unchanged bytes for its displacement. This
// keeps the patch within its original slot, including during invalidation.
static unsigned AdjacentSpan(const u8* site, CodePtr target, CodePtr entry) {
    if (!entry || target != entry)
        return 0;
    if (target == site + 7 && site[5] == 0xcc && site[6] == 0xcc)
        return 7;
    if (target == site + 6 && site[5] == 0xcc)
        return 6;
    return 0;
}

static void EmitFallthrough(BlockOfCode& code, unsigned span) {
    if (span == 7) {
        // 0f 1f 80 00 00 cc cc
        code.db(0x0f); code.db(0x1f); code.db(0x80); code.dw(0);
    } else {
        // 66 0f 1f 44 00 cc
        code.db(0x66); code.db(0x0f); code.db(0x1f); code.db(0x44); code.db(0);
    }
}

void A32EmitX64::EmitPatchJz(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr) {
    const CodePtr patch_location = code.getCurr();
    if (CompactBlockLinks()) {
        const auto target = CompactLinkTarget(target_desc, target_code_ptr, patch_location);
        const auto stop = target_code_ptr ? patch_information.at(target_desc).unlinked_exit : target;
        if (const auto span = AdjacentSpan(code.getCurr() + 6, target, target_code_ptr)) {
            code.jne(stop);
            EmitFallthrough(code, span);
        } else {
            code.jz(target);
            code.jmp(stop, Xbyak::CodeGenerator::T_NEAR);
        }
        code.EnsurePatchLocationSize(patch_location, 11);
        return;
    }
    if (target_code_ptr) {
        if (profile_internal_links.contains(patch_location)) target_code_ptr = static_cast<const u8*>(target_code_ptr) + profile_prefix_size;
        code.jz(target_code_ptr);
    } else {
        code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{target_desc}.PC());
        code.jz(code.GetReturnFromRunCodeAddress());
    }
    code.EnsurePatchLocationSize(patch_location, 14);
}

void A32EmitX64::EmitPatchJmp(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr) {
    const CodePtr patch_location = code.getCurr();
    if (CompactBlockLinks()) {
        const auto target = CompactLinkTarget(target_desc, target_code_ptr, patch_location);
        if (const auto span = AdjacentSpan(code.getCurr(), target, target_code_ptr))
            EmitFallthrough(code, span);
        else
            code.jmp(target, Xbyak::CodeGenerator::T_NEAR);
        code.EnsurePatchLocationSize(patch_location, 5);
        return;
    }
    if (target_code_ptr) {
        if (profile_internal_links.contains(patch_location)) target_code_ptr = static_cast<const u8*>(target_code_ptr) + profile_prefix_size;
        code.jmp(target_code_ptr);
    } else {
        code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{target_desc}.PC());
        code.jmp(code.GetReturnFromRunCodeAddress());
    }
    code.EnsurePatchLocationSize(patch_location, 13);
}

void A32EmitX64::EmitPatchMovRcx(CodePtr target_code_ptr) {
    if (!target_code_ptr) {
        target_code_ptr = code.GetReturnFromRunCodeAddress();
    }
    const CodePtr patch_location = code.getCurr();
    code.mov(code.rcx, reinterpret_cast<u64>(target_code_ptr));
    code.EnsurePatchLocationSize(patch_location, 10);
}

void A32EmitX64::Unpatch(const IR::LocationDescriptor& location) {
    EmitX64::Unpatch(location);
    if (fast_dispatch_table) {
        // Keep this slot calculation in sync with EmitFastLookup.
        const u32 pc = u32(location.Value());
        const u16 mode = u16(location.Value() >> 48);
        const auto index = std::rotr(u16(pc ^ mode), 5) ^ std::rotr(u16(pc >> 16), 2);
        fast_dispatch_table->data()[index] = {};
    }
}

}  // namespace Dynarmic::Backend::X64
