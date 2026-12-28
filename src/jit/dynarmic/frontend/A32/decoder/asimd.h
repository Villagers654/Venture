// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2020 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <algorithm>
#include <functional>
#include <optional>
#include <set>
#include <vector>
#include <iterator>

#include "dynarmic/mcl/bit.hpp"
#include "common/common_types.h"

#include "dynarmic/frontend/decoder/decoder_detail.h"
#include "dynarmic/frontend/decoder/index_table.h"
#include "dynarmic/frontend/decoder/matcher.h"

namespace Dynarmic::A32 {

template<typename Visitor>
using ASIMDMatcher = Decoder::Matcher<Visitor, u32>;

template<typename V, typename ReturnType>
static std::optional<ReturnType> DecodeASIMD(V& visitor, u32 instruction) noexcept {
    // Ordinary ARM instructions need no walk through the ASIMD rules.
    constexpr u32 common_mask = 0xf8000000u, common_value = 0xf0000000u;
    if ((instruction & common_mask) != common_value)
        return std::nullopt;

    constexpr auto index = [](u32 word) { return ((word >> 8) & 0xf) | ((word >> 19) & 0x70) | ((word << 3) & 0x80); };
    struct Handler {
        ReturnType (*fn)(V&, u32);
        u32 mask;
        u32 expect;
    };
    static constexpr Handler rules[] = {
#define INST(fn, name, bitstring) \
    [] { \
        constexpr auto rule = DYNARMIC_DECODER_GET_MATCHER(ASIMDMatcher, fn, name, Decoder::detail::StringToArray<32>(bitstring)); \
        static_assert((std::get<0>(rule) & common_mask) == common_mask && (std::get<1>(rule) & common_mask) == common_value); \
        return Handler{[](V& visitor, u32 instruction) -> ReturnType { \
            return DYNARMIC_DECODER_GET_MATCHER_FUNCTION(ASIMDMatcher, fn, name, Decoder::detail::StringToArray<32>(bitstring)); \
        }, std::get<0>(rule), std::get<1>(rule)}; \
    }(),
#include "./asimd.inc"
#undef INST
    };
    alignas(64) static constexpr auto table = Decoder::BuildIndexTable<256, rules, index>();
    for (auto row : table[index(instruction)]) {
        const auto& e = rules[row];
        if ((instruction & e.mask) == e.expect)
            return e.fn(visitor, instruction);
    }
    return std::nullopt;
}

template<typename V>
static std::optional<std::string_view> GetNameASIMD(u32 inst) noexcept {
    std::vector<std::pair<std::string_view, ASIMDMatcher<V>>> list = {
#define INST(fn, name, bitstring) { name, DYNARMIC_DECODER_GET_MATCHER(ASIMDMatcher, fn, name, Decoder::detail::StringToArray<32>(bitstring)) },
#include "./asimd.inc"
#undef INST
    };
    auto const iter = std::find_if(list.cbegin(), list.cend(), [inst](auto const& m) {
        return m.second.Matches(inst);
    });
    return iter != list.cend() ? std::optional{iter->first} : std::nullopt;
}

}  // namespace Dynarmic::A32
