#pragma once
#include <array>
#include <bit>
#include <cstdint>
#include <utility>

namespace venture::hle::libc {
// One bit per descriptor and one summary bit per nonempty word. The limit
// is the size of the descriptor table. Callers serialize updates.
class DescriptorSet {
 public:
  static constexpr int limit = 32768;

  static DescriptorSet full() {
    DescriptorSet set;
    set.words_.fill(UINT64_MAX);
    set.groups_.fill(UINT64_MAX);
    return set;
  }

  // The table stores one page per word. A set bit in the free set means
  // that the corresponding entry can be reused.
  std::uint64_t word(unsigned row) const { return words_[row]; }
  bool test(unsigned fd) const { return words_[fd / 64] & bit(fd); }
  void set(unsigned fd) {
    words_[fd / 64] |= bit(fd);
    groups_[fd / 4096] |= bit(fd / 64);
  }
  void reset(unsigned fd) {
    auto& word = words_[fd / 64];
    word &= ~bit(fd);
    if (!word) groups_[fd / 4096] &= ~bit(fd / 64);
  }

  // First member at or above fd, or limit if there is none.
  int next(unsigned fd) const {
    if (fd >= limit) return limit;
    unsigned row = fd / 64;
    if (auto rest = words_[row] & at_least(fd)) return row * 64 + std::countr_zero(rest);
    ++row;
    for (unsigned group = row / 64; group < groups_.size(); ++group) {
      if (auto rows = groups_[group] & at_least(row)) {
        unsigned at = group * 64 + std::countr_zero(rows);
        return at * 64 + std::countr_zero(words_[at]);
      }
      row = 0;
    }
    return limit;
  }

  // Transfer only the nonempty words and clear the source.
  void merge(DescriptorSet& from) {
    for (unsigned i = 0; i < groups_.size(); ++i) {
      auto rows = std::exchange(from.groups_[i], 0);
      groups_[i] |= rows;
      while (rows) {
        unsigned row = i * 64 + std::countr_zero(rows);
        words_[row] |= std::exchange(from.words_[row], 0);
        rows &= rows - 1;
      }
    }
  }

 private:
  static_assert(limit % 4096 == 0);
  static constexpr std::uint64_t bit(unsigned n) { return std::uint64_t{1} << (n % 64); }
  static constexpr std::uint64_t at_least(unsigned n) { return ~(bit(n) - 1); }
  std::array<std::uint64_t, limit / 64> words_{};
  std::array<std::uint64_t, limit / 4096> groups_{};
};
}  // namespace venture::hle::libc
