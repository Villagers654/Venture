// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <cstdint>
#include <cstring>
#include <memory>

#include "common/assert.h"

#include "dynarmic/backend/x64/block_of_code.h"
#include "dynarmic/backend/x64/constant_pool.h"

namespace Dynarmic::Backend::X64 {

ConstantPool::ConstantPool(BlockOfCode& code, size_t size)
    : insertion_point(0)
{
    code.EnsureMemoryCommitted(align_size);
    code.int3();
    code.align(align_size);
    pool = std::span<ConstantT>(reinterpret_cast<ConstantT*>(code.ReserveFromCodeSpace(size)), size / align_size);
}

Xbyak::Address ConstantPool::GetConstant(BlockOfCode& code, const Xbyak::AddressFrame& frame, u64 lower, u64 upper) {
    return frame[code.rip + GetConstantPointer(code, lower, upper)];
}

const void* ConstantPool::GetConstantPointer(BlockOfCode& code, u64 lower, u64 upper) {
    const auto constant = ConstantT(lower, upper);
    auto it = constant_info.find(constant);
    if (it == constant_info.end()) {
        ASSERT(insertion_point < pool.size());
        ConstantT& target_constant = pool[insertion_point];
        // The pool grows in order. CommitCodeSpace already covers the entire
        // x64 page containing a slot, including a partially filled first page.
        constexpr size_t page_size = 4096;
        static_assert(page_size % align_size == 0);
        const bool new_page = insertion_point == 0 || reinterpret_cast<std::uintptr_t>(&target_constant) % page_size == 0;
        if (new_page) {
            code.CommitCodeSpace(&target_constant, sizeof(target_constant));
        }
        std::construct_at(code.GetWritablePointer(&target_constant), constant);
#ifdef VENTURE_DUAL_MAPPED_CODE
        if (new_page) {
            // The writable and executable views have separate page tables.
            // A fully masked AVX-512 load can repeatedly take the slow path
            // without ever faulting in its source. Read the executable view
            // once so the first real NaN is not needed to populate that page.
            (void)*reinterpret_cast<const volatile u8*>(&target_constant);
        }
#endif
        it = constant_info.insert({constant, &target_constant}).first;
        ++insertion_point;
    }
    return it->second;
}

}  // namespace Dynarmic::Backend::X64
