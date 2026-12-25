#include "jit/dynarmic/frontend/decoder/index_table.h"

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
#undef INST

template <std::size_t Count>
void check_index(const std::string_view (&patterns)[Count], unsigned low, unsigned high) {
  const auto index = [=](std::uint32_t word) {
    return ((word >> low) & 0x00f) | ((word >> high) & 0xff0);
  };
  Rule rules[Count]{};
  for (std::size_t row = 0; row < Count; ++row) {
    std::uint32_t mask = 0, expect = 0;
    for (char c : patterns[row]) {
      mask = (mask << 1) | (c == '0' || c == '1');
      expect = (expect << 1) | (c == '1');
    }
    rules[row] = {row, mask, expect};
  }
  const auto actual = BuildIndexTable<4096>(rules, index);
  for (std::size_t i = 0; i < actual.size(); ++i) {
    // Original builder checked every rule in declaration order for each bucket.
    std::vector<Rule> reference;
    for (const auto& rule : rules)
      if ((i & index(rule.mask)) == index(rule.expect))
        reference.push_back(rule);
    CAPTURE(i);
    REQUIRE(actual[i] == reference);
  }
}

TEST_CASE("Decoder index preserves all A64 and ARM candidates in declaration order") {
  SUBCASE("A64") { check_index(a64_rules, 10, 18); }
  SUBCASE("ARM") { check_index(arm_rules, 4, 16); }
}

TEST_CASE("Index expansion handles wildcard, exact and impossible rules") {
  constexpr Rule rules[] = {{1, 0, 0}, {2, 7, 5}, {3, 1, 2}, {4, 8, 8}};
  const auto table = BuildIndexTable<8>(rules, [](auto value) { return value; });
  for (std::size_t i = 0; i < table.size(); ++i) {
    std::vector<Rule> expected{rules[0]};
    if (i == 5) expected.push_back(rules[1]);
    CHECK(table[i] == expected);
  }
}
}  // namespace
