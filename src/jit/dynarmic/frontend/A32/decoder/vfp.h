// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2032 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <algorithm>
#include <functional>
#include <optional>
#include <vector>

#include "common/common_types.h"

#include "dynarmic/frontend/decoder/decoder_detail.h"
#include "dynarmic/frontend/decoder/index_table.h"
#include "dynarmic/frontend/decoder/matcher.h"

namespace Dynarmic::A32 {

template<typename Visitor>
using VFPMatcher = Decoder::Matcher<Visitor, u32>;

template<typename V, typename ReturnType>
static std::optional<ReturnType> DecodeVFP(V& visitor, u32 instruction) {
    // Ordinary ARM instructions need no walk through the VFP rules.
    constexpr u32 common_mask = 0x0c000e00u, common_value = 0x0c000a00u;
    if ((instruction & common_mask) != common_value)
        return std::nullopt;

    bool const i_uncond = (instruction & 0xF0000000) == 0xF0000000;
    constexpr auto index = [](u32 word) { return ((word >> 20) & 0x3f) | ((word << 2) & 0x40); };
    struct Handler {
        ReturnType (*fn)(V&, u32);
        u32 mask;
        u32 expect;
    };
    static constexpr Handler rules[] = {
#define INST(fn, name, bitstring) \
    [] { \
        constexpr auto rule = DYNARMIC_DECODER_GET_MATCHER(VFPMatcher, fn, name, Decoder::detail::StringToArray<32>(bitstring)); \
        static_assert((std::get<0>(rule) & common_mask) == common_mask && (std::get<1>(rule) & common_mask) == common_value); \
        return Handler{[](V& visitor, u32 instruction) -> ReturnType { \
            return DYNARMIC_DECODER_GET_MATCHER_FUNCTION(VFPMatcher, fn, name, Decoder::detail::StringToArray<32>(bitstring)); \
        }, std::get<0>(rule), std::get<1>(rule)}; \
    }(),
#include "./vfp.inc"
#undef INST
    };
    alignas(64) static constexpr auto table = Decoder::BuildIndexTable<128, rules, index>();
    for (auto row : table[index(instruction)]) {
        const auto& e = rules[row];
        if ((instruction & e.mask) == e.expect && i_uncond == ((e.mask & 0xF0000000) == 0xF0000000))
            return e.fn(visitor, instruction);
    }
    return std::nullopt;
}

template<typename V>
static std::optional<std::string_view> GetNameVFP(u32 inst) noexcept {
    std::vector<std::pair<std::string_view, VFPMatcher<V>>> list = {
#define INST(fn, name, bitstring) { name, DYNARMIC_DECODER_GET_MATCHER(VFPMatcher, fn, name, Decoder::detail::StringToArray<32>(bitstring)) },
#include "./vfp.inc"
#undef INST
    };
    auto const iter = std::find_if(list.cbegin(), list.cend(), [inst](auto const& m) {
        return m.second.Matches(inst);
    });
    return iter != list.cend() ? std::optional{iter->first} : std::nullopt;
}

}  // namespace Dynarmic::A32
