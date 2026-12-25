// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Dynarmic::Decoder {

// Matching indices are exactly the expected bits plus any subset of the free bits.
template<std::size_t N, typename Visit>
void ForEachMatchingIndex(std::size_t mask, std::size_t expect, Visit visit) {
    static_assert(std::has_single_bit(N));
    if (expect >= N || (expect & mask) != expect)
        return;

    const std::size_t free_bits = (N - 1) & ~mask;
    for (auto subset = free_bits;; subset = (subset - 1) & free_bits) {
        visit(expect | subset);
        if (subset == 0)
            break;
    }
}

template<std::size_t N, typename Entry, std::size_t Count, typename Index>
auto BuildIndexTable(const Entry (&rules)[Count], Index index) {
    // Allocate buckets in index order to keep neighboring buckets together.
    static_assert(Count <= UINT16_MAX);
    std::array<std::uint16_t, N> sizes{};
    for (const auto& rule : rules)
        ForEachMatchingIndex<N>(index(rule.mask), index(rule.expect), [&](std::size_t i) { ++sizes[i]; });

    std::array<std::vector<Entry>, N> table;
    for (std::size_t i = 0; i < N; ++i)
        table[i].reserve(sizes[i]);

    // Declaration order determines which overlapping rule wins.
    for (const auto& rule : rules)
        ForEachMatchingIndex<N>(index(rule.mask), index(rule.expect), [&](std::size_t i) { table[i].push_back(rule); });
    return table;
}

}  // namespace Dynarmic::Decoder
