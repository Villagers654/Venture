// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/x64/fast_dispatch_table.h"

#include <algorithm>
#include <new>
#include "common/assert.h"

#ifdef _WIN32
#    include <windows.h>
#else
#    include <sys/mman.h>
#endif

namespace Dynarmic::Backend::X64 {

FastDispatchTable::FastDispatchTable(size_t bytes, bool pages) : bytes(bytes), pages(pages) {
    if (!pages) {
        entries = new FastDispatchEntry[bytes / sizeof(FastDispatchEntry)];
        return;
    }
#ifdef _WIN32
    entries = static_cast<FastDispatchEntry*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
#else
    void* const p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    entries = p == MAP_FAILED ? nullptr : static_cast<FastDispatchEntry*>(p);
#endif
    if (!entries)
        throw std::bad_alloc();
}

FastDispatchTable::~FastDispatchTable() {
    if (!pages) {
        delete[] entries;
        return;
    }
#ifdef _WIN32
    VirtualFree(entries, 0, MEM_RELEASE);
#else
    munmap(entries, bytes);
#endif
}

void FastDispatchTable::Reset() {
    if (!pages) {
        std::fill_n(entries, bytes / sizeof(FastDispatchEntry), FastDispatchEntry{});
        return;
    }
#ifdef _WIN32
    // A decommitted range recommits as zero pages at the same address.
    const bool ok = VirtualFree(entries, bytes, MEM_DECOMMIT) && VirtualAlloc(entries, bytes, MEM_COMMIT, PAGE_READWRITE);
#else
    const bool ok = mmap(entries, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED;
#endif
    ASSERT_MSG(ok, "fast dispatch table reset failed");
}

}  // namespace Dynarmic::Backend::X64
