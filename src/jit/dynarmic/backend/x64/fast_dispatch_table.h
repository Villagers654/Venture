// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <cstddef>

#include "common/common_types.h"

namespace Dynarmic::Backend::X64 {

struct FastDispatchEntry {
    u64 location_descriptor = 0xFFFF'FFFF'FFFF'FFFFull;
    const void* code_ptr = nullptr;
};
static_assert(sizeof(FastDispatchEntry) == 0x10);

/** Shared storage for emitted lookups. The OS-backed table starts and
 * resets with zeroed pages. Callers must seed the one slot that could
 * match a zero tag. Heap storage uses ~0 tags throughout. */
class FastDispatchTable {
public:
    FastDispatchTable(size_t bytes, bool pages);
    ~FastDispatchTable();
    FastDispatchTable(const FastDispatchTable&) = delete;
    FastDispatchTable& operator=(const FastDispatchTable&) = delete;
    /// Empties every entry at the same address.
    void Reset();
    FastDispatchEntry* data() const noexcept { return entries; }
private:
    FastDispatchEntry* entries = nullptr;
    size_t bytes = 0;
    bool pages = false;
};

}  // namespace Dynarmic::Backend::X64
