// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>

namespace Dynarmic::Decoder {

// Matching indices are exactly the expected bits plus any subset of the free bits.
template<std::size_t N, typename Visit>
constexpr void ForEachMatchingIndex(std::size_t mask, std::size_t expect, Visit visit) {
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

// Keep the whole dispatch index in read-only storage. Store a rule number
// instead of repeating the function pointer (and its relocation) per match.
template<std::size_t N, std::size_t Entries>
struct IndexTable {
    static_assert(Entries <= UINT16_MAX);
    std::array<std::uint16_t, N + 1> offsets{};
    std::array<std::uint16_t, Entries> rows{};

    constexpr std::span<const std::uint16_t> operator[](std::size_t i) const {
        return {rows.data() + offsets[i], std::size_t(offsets[i + 1] - offsets[i])};
    }
};

template<std::size_t N, const auto& Rules, auto index>
consteval auto BuildIndexTable() {
    static_assert(std::size(Rules) <= UINT16_MAX);
    constexpr auto count = [] {
        std::size_t total = 0;
        for (const auto& rule : Rules)
            ForEachMatchingIndex<N>(index(rule.mask), index(rule.expect), [&](std::size_t) { ++total; });
        return total;
    }();

    IndexTable<N, count> table;
    for (const auto& rule : Rules)
        ForEachMatchingIndex<N>(index(rule.mask), index(rule.expect), [&](std::size_t i) { ++table.offsets[i]; });
    // Each offset initially points one past the end of its bucket. Insert
    // backwards so overlapping encodings keep their declaration order.
    for (std::size_t i = 1; i <= N; ++i)
        table.offsets[i] += table.offsets[i - 1];
    for (std::size_t row = std::size(Rules); row--;) {
        const auto& rule = Rules[row];
        ForEachMatchingIndex<N>(index(rule.mask), index(rule.expect), [&](std::size_t i) {
            table.rows[--table.offsets[i]] = static_cast<std::uint16_t>(row);
        });
    }
    return table;
}

}  // namespace Dynarmic::Decoder
