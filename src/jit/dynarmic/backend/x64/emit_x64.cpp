// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/x64/emit_x64.h"

#include <algorithm>
#include <iterator>
#include <numeric>
#include <vector>

#include "common/assert.h"
#include <boost/variant/detail/apply_visitor_binary.hpp>
#include "dynarmic/mcl/bit.hpp"
#include "common/common_types.h"
#include "common/container/unordered_map.h"
#include "common/container/unordered_set.h"

#include "dynarmic/backend/x64/block_of_code.h"
#include "dynarmic/backend/x64/nzcv_util.h"
#include "dynarmic/backend/x64/perf_map.h"
#include "dynarmic/interface/profiling.h"
#include "dynarmic/backend/x64/stack_layout.h"
#include "dynarmic/backend/x64/verbose_debugging_output.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/microinstruction.h"
#include "dynarmic/ir/opcodes.h"

// TODO: Have ARM flags in host flags and not have them use up GPR registers unless necessary.
// TODO: Actually implement that proper instruction selector you've always wanted to sweetheart.

namespace Dynarmic::Backend::X64 {

using namespace Xbyak::util;

EmitContext::EmitContext(RegAlloc& reg_alloc, IR::Block& block, boost::container::stable_vector<Xbyak::Label>& shared_labels)
    : reg_alloc(reg_alloc)
    , block(block)
    , shared_labels(shared_labels)
{}

EmitContext::~EmitContext() = default;

EmitX64::EmitX64(BlockOfCode& code)
        : code(code) {
}

EmitX64::~EmitX64() = default;

// Binary search the host-address range index for each sampled address: O(M log N)
// instead of scanning every compiled block on the guest thread.
void EmitX64::ResolveHostAddresses(const std::uintptr_t* addresses, std::uint64_t* locations, std::size_t count) const {
    std::fill(locations, locations + count, std::uint64_t{0});
    if (!count) {
        return;
    }
    if (block_ranges_dirty) {
        block_ranges_by_addr.clear();
        block_ranges_by_addr.reserve(block_descriptors.size());
        for (const auto& [location, block] : block_descriptors) {
            if (!block.size) continue;
            const auto begin = reinterpret_cast<std::uintptr_t>(block.entrypoint);
            block_ranges_by_addr.push_back({begin, begin + block.size, location.Value()});
        }
        std::sort(block_ranges_by_addr.begin(), block_ranges_by_addr.end(),
                  [](const BlockRange& a, const BlockRange& b) { return a.begin < b.begin; });
        block_ranges_dirty = false;
    }
    if (block_ranges_by_addr.empty()) {
        return;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto addr = addresses[i];
        auto it = std::upper_bound(block_ranges_by_addr.begin(), block_ranges_by_addr.end(), addr,
                                   [](std::uintptr_t value, const BlockRange& range) { return value < range.begin; });
        if (it == block_ranges_by_addr.begin()) continue;
        --it;
        if (addr < it->end) {
            locations[i] = it->location;
        }
    }
}

void EmitX64::EmitInvalid(EmitContext&, IR::Inst* inst) {
    UNREACHABLE();
}

void EmitX64::EmitVoid(EmitContext&, IR::Inst*) {
}

void EmitX64::EmitIdentity(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (!args[0].IsImmediate()) {
        ctx.reg_alloc.DefineValue(code, inst, args[0]);
    }
}

void EmitX64::EmitBreakpoint(EmitContext&, IR::Inst*) {
    code.int3();
}

void EmitX64::EmitCallHostFunction(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(code, nullptr, args[1], args[2], args[3]);
    code.CallFunction(std::bit_cast<void (*)()>(args[0].GetImmediateU64()));
}

void EmitX64::PushRSBHelper(Xbyak::Reg64 loc_desc_reg, Xbyak::Reg64 index_reg, IR::LocationDescriptor target) {
    using namespace Xbyak::util;

    const auto iter = block_descriptors.find(target);
    CodePtr target_code_ptr = iter != block_descriptors.end()
                                ? iter->second.entrypoint
                                : code.GetReturnFromRunCodeAddress();

    code.mov(index_reg.cvt32(), dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_rsb_ptr]);
    code.mov(loc_desc_reg, target.Value());
    RecordLinkSite(PortableLink::Type::MovRcx, target);
    EmitPatchMovRcx(target_code_ptr);
    code.mov(qword[code.ABI_JIT_PTR + index_reg * 8 + code.GetJitStateInfo().offsetof_rsb_location_descriptors], loc_desc_reg);
    code.mov(qword[code.ABI_JIT_PTR + index_reg * 8 + code.GetJitStateInfo().offsetof_rsb_codeptrs], rcx);
    // Byte size hack
    DEBUG_ASSERT(code.GetJitStateInfo().rsb_ptr_mask <= 0xFF);
    code.add(index_reg.cvt32(), 1); //flags trashed, 1 single byte, haswell doesn't care
    code.and_(index_reg.cvt32(), u32(code.GetJitStateInfo().rsb_ptr_mask)); //trashes flags
    // Results ready and sort by least needed: give OOO some break
    code.mov(dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_rsb_ptr], index_reg.cvt32());
}

#ifndef NDEBUG
void EmitX64::EmitVerboseDebuggingOutput(RegAlloc& reg_alloc) {
    code.lea(rsp, ptr[rsp - sizeof(RegisterData)]);
    code.stmxcsr(dword[rsp + offsetof(RegisterData, mxcsr)]);
    for (int i = 0; i < 16; i++) {
        if (rsp.getIdx() == i) {
            continue;
        }
        code.mov(qword[rsp + offsetof(RegisterData, gprs) + sizeof(u64) * i], Xbyak::Reg64{i});
    }
    for (int i = 0; i < 16; i++) {
        code.movaps(xword[rsp + offsetof(RegisterData, xmms) + 2 * sizeof(u64) * i], Xbyak::Xmm{i});
    }
    code.lea(rax, ptr[rsp + sizeof(RegisterData) + offsetof(StackLayout, spill)]);
    code.mov(qword[rsp + offsetof(RegisterData, spill)], rax);

    reg_alloc.EmitVerboseDebuggingOutput(code);

    for (int i = 0; i < 16; i++) {
        if (rsp.getIdx() == i) {
            continue;
        }
        code.mov(Xbyak::Reg64{i}, qword[rsp + offsetof(RegisterData, gprs) + sizeof(u64) * i]);
    }
    for (int i = 0; i < 16; i++) {
        code.movaps(Xbyak::Xmm{i}, xword[rsp + offsetof(RegisterData, xmms) + 2 * sizeof(u64) * i]);
    }
    code.ldmxcsr(dword[rsp + offsetof(RegisterData, mxcsr)]);
    code.add(rsp, sizeof(RegisterData));
}
#endif

void EmitX64::EmitPushRSB(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[0].IsImmediate());
    const u64 unique_hash_of_target = args[0].GetImmediateU64();

    ctx.reg_alloc.ScratchGpr(code, HostLoc::RCX);
    const Xbyak::Reg64 loc_desc_reg = ctx.reg_alloc.ScratchGpr(code);
    const Xbyak::Reg64 index_reg = ctx.reg_alloc.ScratchGpr(code);

    PushRSBHelper(loc_desc_reg, index_reg, IR::LocationDescriptor{unique_hash_of_target});
}

void EmitX64::EmitGetCarryFromOp(EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.RegisterPseudoOperation(inst);
}

void EmitX64::EmitGetOverflowFromOp(EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.RegisterPseudoOperation(inst);
}

void EmitX64::EmitGetGEFromOp(EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.RegisterPseudoOperation(inst);
}

void EmitX64::EmitGetUpperFromOp(EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.RegisterPseudoOperation(inst);
}

void EmitX64::EmitGetLowerFromOp(EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.RegisterPseudoOperation(inst);
}

void EmitX64::EmitGetNZFromOp(EmitContext& ctx, IR::Inst* inst) {
    if (ctx.reg_alloc.IsValueLive(inst)) {
        ctx.reg_alloc.RegisterPseudoOperation(inst);
        return;
    }

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const int bitsize = [&] {
        switch (args[0].GetType()) {
        case IR::Type::U8:
            return 8;
        case IR::Type::U16:
            return 16;
        case IR::Type::U32:
            return 32;
        case IR::Type::U64:
            return 64;
        default:
            UNREACHABLE();
        }
    }();

    const Xbyak::Reg64 nz = ctx.reg_alloc.ScratchGpr(code, HostLoc::RAX);
    const Xbyak::Reg value = ctx.reg_alloc.UseGpr(code, args[0]).changeBit(bitsize);
    code.test(value, value);
    code.lahf();
    code.movzx(eax, ah);
    ctx.reg_alloc.DefineValue(code, inst, nz);
}

void EmitX64::EmitGetNZCVFromOp(EmitContext& ctx, IR::Inst* inst) {
    if (ctx.reg_alloc.IsValueLive(inst)) {
        ctx.reg_alloc.RegisterPseudoOperation(inst);
        return;
    }

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const int bitsize = [&] {
        switch (args[0].GetType()) {
        case IR::Type::U8:
            return 8;
        case IR::Type::U16:
            return 16;
        case IR::Type::U32:
            return 32;
        case IR::Type::U64:
            return 64;
        default:
            UNREACHABLE();
        }
    }();

    const Xbyak::Reg64 nzcv = ctx.reg_alloc.ScratchGpr(code, HostLoc::RAX);
    const Xbyak::Reg value = ctx.reg_alloc.UseGpr(code, args[0]).changeBit(bitsize);
    code.test(value, value);
    code.lahf();
    code.xor_(al, al);
    ctx.reg_alloc.DefineValue(code, inst, nzcv);
}

void EmitX64::EmitGetCFlagFromNZCV(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (args[0].IsImmediate()) {
        const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr(code).cvt32();
        const u32 value = (args[0].GetImmediateU32() >> 8) & 1;
        code.mov(result, value);
        ctx.reg_alloc.DefineValue(code, inst, result);
    } else {
        const Xbyak::Reg32 result = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();
        code.shr(result, 8);
        code.and_(result, 1);
        ctx.reg_alloc.DefineValue(code, inst, result);
    }
}

void EmitX64::EmitNZCVFromPackedFlags(EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (args[0].IsImmediate()) {
        const Xbyak::Reg32 nzcv = ctx.reg_alloc.ScratchGpr(code).cvt32();
        u32 value = 0;
        value |= mcl::bit::get_bit<31>(args[0].GetImmediateU32()) ? (1 << 15) : 0;
        value |= mcl::bit::get_bit<30>(args[0].GetImmediateU32()) ? (1 << 14) : 0;
        value |= mcl::bit::get_bit<29>(args[0].GetImmediateU32()) ? (1 << 8) : 0;
        value |= mcl::bit::get_bit<28>(args[0].GetImmediateU32()) ? (1 << 0) : 0;
        code.mov(nzcv, value);
        ctx.reg_alloc.DefineValue(code, inst, nzcv);
    } else if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 nzcv = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();
        const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr(code).cvt32();

        code.shr(nzcv, 28);
        code.mov(tmp, NZCV::x64_mask);
        code.pdep(nzcv, nzcv, tmp);

        ctx.reg_alloc.DefineValue(code, inst, nzcv);
    } else {
        const Xbyak::Reg32 nzcv = ctx.reg_alloc.UseScratchGpr(code, args[0]).cvt32();

        code.shr(nzcv, 28);
        code.imul(nzcv, nzcv, NZCV::to_x64_multiplier);
        code.and_(nzcv, NZCV::x64_mask);
        ctx.reg_alloc.DefineValue(code, inst, nzcv);
    }
}

void EmitX64::EmitAddCycles(size_t cycles) {
    ASSERT(cycles < (std::numeric_limits<s32>::max)());
    code.sub(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], static_cast<u32>(cycles));
}

// A local label can use rel8. An absolute target always uses rel32.
template<typename Target>
static void BranchOnCondition(BlockOfCode& code, IR::Cond cond, const Target& pass) {
    switch (cond) {
    case IR::Cond::EQ:
        code.jz(pass);
        break;
    case IR::Cond::NE:
        code.jnz(pass);
        break;
    case IR::Cond::CS:
        code.jc(pass);
        break;
    case IR::Cond::CC:
        code.jnc(pass);
        break;
    case IR::Cond::MI:
        code.js(pass);
        break;
    case IR::Cond::PL:
        code.jns(pass);
        break;
    case IR::Cond::VS:
        code.jo(pass);
        break;
    case IR::Cond::VC:
        code.jno(pass);
        break;
    case IR::Cond::HI:
        code.ja(pass);
        break;
    case IR::Cond::LS:
        code.jna(pass);
        break;
    case IR::Cond::GE:
        code.jge(pass);
        break;
    case IR::Cond::LT:
        code.jl(pass);
        break;
    case IR::Cond::GT:
        code.jg(pass);
        break;
    case IR::Cond::LE:
        code.jle(pass);
        break;
    default:
        UNREACHABLE();
    }
}

Xbyak::Label EmitX64::EmitCond(IR::Cond cond, bool flags_available, bool carry_inverted, CodePtr target) {
    if (!flags_available) {
        code.mov(eax, dword[code.ABI_JIT_PTR + code.GetJitStateInfo().offsetof_cpsr_nzcv]);
        code.LoadRequiredFlagsForCondFromRax(cond);
    } else if (carry_inverted) {
        // CF is the borrow: HI/LS map to JA/JBE directly, CS/CC swap.
        if (cond == IR::Cond::CS)
            cond = IR::Cond::CC;
        else if (cond == IR::Cond::CC)
            cond = IR::Cond::CS;
    } else if (cond == IR::Cond::HI || cond == IR::Cond::LS) {
        code.cmc();
    }

    Xbyak::Label pass;
    if (target)
        BranchOnCondition(code, cond, target);
    else
        BranchOnCondition(code, cond, pass);
    return pass;
}

EmitX64::BlockDescriptor EmitX64::RegisterBlock(const IR::LocationDescriptor& descriptor, CodePtr entrypoint, size_t size) {
    SetCompilePhase(CompilePhase::Registration);
    if (PerfMapActive())
        PerfMapRegister(entrypoint, code.getCurr(), LocationDescriptorToFriendlyName(descriptor));
    SetCompilePhase(CompilePhase::LinkPatch);
    Patch(descriptor, entrypoint);

    BlockDescriptor block_desc{entrypoint, size};
    SetCompilePhase(CompilePhase::CacheInsert);
    if (block_descriptors.insert({IR::LocationDescriptor{descriptor.Value()}, block_desc}).second && size && !block_ranges_dirty) {
        const auto begin = reinterpret_cast<std::uintptr_t>(entrypoint);
        if (!block_ranges_by_addr.empty() && begin < block_ranges_by_addr.back().end) {
            block_ranges_dirty = true;
        } else {
            block_ranges_by_addr.push_back({begin, begin + size, descriptor.Value()});
        }
    }
    return block_desc;
}

void EmitX64::EmitPatch(PortableLink::Type type, const IR::LocationDescriptor& target, CodePtr target_code) {
    switch (type) {
    case PortableLink::Type::Jg:     EmitPatchJg(target, target_code); break;
    case PortableLink::Type::Jz:     EmitPatchJz(target, target_code); break;
    case PortableLink::Type::Jmp:    EmitPatchJmp(target, target_code); break;
    case PortableLink::Type::MovRcx: EmitPatchMovRcx(target_code); break;
    case PortableLink::Type::JccRel32: {
        // Compact links only. Both the target and the unlinked exit live
        // in this code cache. Leave the original condition untouched.
        const auto dest = target_code ? target_code : patch_information.at(target).unlinked_exit;
        const auto displacement = static_cast<const u8*>(dest) - (code.getCurr() + 4);
        ASSERT(static_cast<s32>(displacement) == displacement);
        code.dd(static_cast<u32>(displacement));
        break;
    }
    }
}

void EmitX64::Patch(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr) {
    const auto found = patch_information.find(target_desc);
    if (found == patch_information.end())
        return;
    const CodePtr save_code_ptr = code.getCurr();
    for (const auto& site : found->second.sites) {
        code.SetCodePtr(code.getCode() + site.offset);
        EmitPatch(site.type, target_desc, target_code_ptr);
    }
    code.SetCodePtr(save_code_ptr);
}

void EmitX64::Unpatch(const IR::LocationDescriptor& target_desc) {
    Patch(target_desc, nullptr);
}

void EmitX64::ClearCache() {
    run_valid.reset();
    block_descriptors.clear();
    block_ranges_by_addr.clear();
    block_ranges_dirty = false;
    patch_information.clear();

    PerfMapClear();
}

void EmitX64::InvalidateBasicBlocks(const ::Common::unordered_set<IR::LocationDescriptor>& locations) {
    if (locations.empty()) return;
    bool erased = false;
    code.EnableWriting();
    for (const auto& descriptor : locations) {
        if (auto const it = block_descriptors.find(descriptor); it != block_descriptors.end()) {
            // Invalidate the same descriptor in both maps. A colliding
            // resume from a different mode or PC remains valid.
            const auto index = RunIndex(descriptor.Value());
            if (run_valid[index] && run_entries[index].location == descriptor.Value())
                run_valid[index] = false;
            Unpatch(descriptor);
            block_descriptors.erase(it);
            erased = true;
        }
    }
    if (erased) block_ranges_dirty = true;
    code.DisableWriting();
}

}  // namespace Dynarmic::Backend::X64
