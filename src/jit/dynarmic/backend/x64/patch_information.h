// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>

#include <boost/container/small_vector.hpp>

#include "dynarmic/backend/x64/portable_block.h"

namespace Dynarmic::Backend::X64 {

// Keep the common incoming edges inline in the target's map node. All
// patch sites belong to this emitter's code cache. Both front ends limit
// the cache size to a u32, so a byte offset and jump kind fit in eight bytes.
struct PatchInformation {
    struct Site {
        u32 offset;
        PortableLink::Type type;
    };
    static_assert(sizeof(Site) == 8);

    boost::container::small_vector<Site, 2> sites;
    // The cold-region stub is also the target of unlinked compact jumps.
    const void* unlinked_exit = nullptr;

    void Add(std::size_t offset, PortableLink::Type type) {
        sites.push_back({static_cast<u32>(offset), type});
    }
};

}  // namespace Dynarmic::Backend::X64
