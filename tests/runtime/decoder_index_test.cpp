#include "jit/dynarmic/frontend/decoder/index_table.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include <doctest/doctest.h>

namespace {
using Dynarmic::Decoder::BuildIndexTable;

struct Rule {
  std::size_t position;
  std::uint32_t mask, expect;
  bool operator==(const Rule&) const = default;
};

// Use declaration positions as identities, including rules with identical masks.
#define INST(fn, name, bits) bits,
constexpr std::string_view a64_rules[] = {
#include "jit/dynarmic/frontend/A64/decoder/a64.inc"
};
constexpr std::string_view arm_rules[] = {
#include "jit/dynarmic/frontend/A32/decoder/arm.inc"
};
constexpr std::string_view thumb32_rules[] = {
#include "jit/dynarmic/frontend/A32/decoder/thumb32.inc"
};
constexpr std::string_view vfp_rules[] = {
#include "jit/dynarmic/frontend/A32/decoder/vfp.inc"
};
constexpr std::string_view asimd_rules[] = {
#include "jit/dynarmic/frontend/A32/decoder/asimd.inc"
};
#undef INST

template <std::size_t N, const auto& Patterns, auto index>
void check_index() {
  static constexpr auto rules = [] {
    std::array<Rule, std::size(Patterns)> result{};
    for (std::size_t row = 0; row < result.size(); ++row) {
      std::uint32_t mask = 0, expect = 0;
      for (char c : Patterns[row]) {
        mask = (mask << 1) | (c == '0' || c == '1');
        expect = (expect << 1) | (c == '1');
      }
      result[row] = {row, mask, expect};
    }
    return result;
  }();
  static constexpr auto actual = BuildIndexTable<N, rules, index>();
  for (std::size_t i = 0; i < N; ++i) {
    // The original builder checked every rule in declaration order.
    std::vector<std::uint16_t> reference;
    for (const auto& rule : rules)
      if ((i & index(rule.mask)) == index(rule.expect))
        reference.push_back(static_cast<std::uint16_t>(rule.position));
    CAPTURE(i);
    REQUIRE(std::ranges::equal(actual[i], reference));
  }
}

TEST_CASE("Decoder index preserves all candidates in declaration order") {
  SUBCASE("A64") {
    check_index<4096, a64_rules, [](auto word) { return ((word >> 10) & 0xf) | ((word >> 18) & 0xff0); }>();
  }
  SUBCASE("ARM") {
    check_index<4096, arm_rules, [](auto word) { return ((word >> 4) & 0xf) | ((word >> 16) & 0xff0); }>();
  }
  SUBCASE("VFP") {
    check_index<128, vfp_rules, [](auto word) { return ((word >> 20) & 0x3f) | ((word << 2) & 0x40); }>();
  }
  SUBCASE("ASIMD") {
    check_index<256, asimd_rules, [](auto word) {
      return ((word >> 8) & 0xf) | ((word >> 19) & 0x70) | ((word << 3) & 0x80);
    }>();
  }
  SUBCASE("Thumb32") {
    check_index<512, thumb32_rules, [](auto word) { return (word >> 20) & 0x1ff; }>();
  }
}

TEST_CASE("Index expansion handles wildcard, exact and impossible rules") {
  static constexpr Rule rules[] = {{1, 0, 0}, {2, 7, 5}, {3, 1, 2}, {4, 8, 8}};
  static constexpr auto table = BuildIndexTable<8, rules, [](auto value) { return value; }>();
  for (std::size_t i = 0; i < 8; ++i) {
    std::vector<Rule> expected{rules[0]};
    if (i == 5) expected.push_back(rules[1]);
    std::vector<Rule> rows;
    for (auto row : table[i]) rows.push_back(rules[row]);
    CHECK(rows == expected);
  }
}
}  // namespace
