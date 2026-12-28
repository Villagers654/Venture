// SPDX-License-Identifier: GPL-3.0-or-later
#include <dynarmic/frontend/A32/a32_location_descriptor.h>
#include <dynarmic/frontend/A32/translate/a32_translate.h>
#include <dynarmic/frontend/A32/translate/translate_callbacks.h>
#include <dynarmic/frontend/A64/a64_location_descriptor.h>
#include <dynarmic/frontend/A64/translate/a64_translate.h>
#include <dynarmic/ir/basic_block.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <initializer_list>

namespace {
using namespace Dynarmic;
using Word = std::uint32_t;

struct Code final : A32::TranslateCallbacks {
  std::array<Word, 128> image{};
  unsigned halfwords = 0;
  void half(Word x) {
    image[halfwords / 2] |= (x & 65535) << (16 * (halfwords & 1));
    ++halfwords;
  }
  std::optional<Word> MemoryReadCode(Word pc) override {
    if ((pc & 3) || pc / 4 >= image.size()) std::abort();
    return image[pc / 4];
  }
  bool PreCodeReadHook(bool, Word, A32::IREmitter&) override { return true; }
  void PreCodeTranslationHook(bool, Word, A32::IREmitter&) override {}
  bool ReuseThumbHalfword() const override { return true; }
  std::uint64_t GetTicksForCode(bool, Word, Word) override { return 1; }
};

enum class Mode { arm, thumb, a64 };
void measure(const char* name, Mode mode, std::initializer_list<Word> instructions) {
  const bool thumb = mode == Mode::thumb;
  Code code;
  constexpr unsigned repetitions = 8;
  for (unsigned n = 0; n < repetitions; ++n) {
    for (auto word : instructions) {
      if (thumb) {
        if (word > 0xffffu) code.half(word >> 16);
        code.half(word);
      } else {
        code.half(word);
        code.half(word >> 16);
      }
    }
  }
  if (thumb) code.half(0x4770); // BX LR
  else if (mode == Mode::a64) {
    code.half(0x03c0);
    code.half(0xd65f); // RET
  } else {
    code.half(0xff1e);
    code.half(0xe12f);
  }
  const auto count = repetitions * instructions.size() + 1;
  const A32::LocationDescriptor pc{0, A32::PSR{thumb ? 0x20u : 0u}, A32::FPSCR{0}};
  const A64::LocationDescriptor pc64{0, FP::FPCR{0}};
  const IR::LocationDescriptor start = mode == Mode::a64 ? IR::LocationDescriptor{pc64} : IR::LocationDescriptor{pc};
  IR::Block block{start};
  const auto translate = [&] {
    block.Reset(start);
    if (mode == Mode::a64)
      A64::Translate(block, pc64, [&](auto p) { return code.MemoryReadCode(Word(p)); }, {});
    else
      A32::Translate(block, pc, &code, {A32::ArchVersion::v7, false, false, true});
    return block.Instructions().size();
  };
  const auto cold_start = std::chrono::steady_clock::now();
  const auto size = translate();
  const std::chrono::duration<double, std::nano> cold = std::chrono::steady_clock::now() - cold_start;
  std::printf("DECODE_FIRST %s %.0f\n", name, cold.count());
  const Word end = mode == Mode::a64 ? Word(A64::LocationDescriptor{block.EndLocation()}.PC()) :
                                      A32::LocationDescriptor{block.EndLocation()}.PC();
  if (!block.HasTerminal() || !size || end != 2 * code.halfwords || block.CycleCount() != count) {
    std::fprintf(stderr, "%s ended at %u of %u bytes, %zu of %zu instructions\n",
                 name, end, 2 * code.halfwords, block.CycleCount(), count);
    std::abort();
  }
  constexpr unsigned runs = 1500;
  for (unsigned repeat = 0; repeat < 5; ++repeat) {
    std::size_t total = 0;
    const auto begin = std::chrono::steady_clock::now();
    const auto cpu = std::clock();
    for (unsigned n = 0; n < runs; ++n) total += translate();
    const auto ticks = std::clock() - cpu;
    const std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - begin;
    if (total != size * runs) std::abort();
    std::printf("JITDECODE %s %u %zu %zu %.3f %.3f\n", name, repeat, count, size,
                elapsed.count() / (runs * count), 1e9 * ticks / CLOCKS_PER_SEC / (runs * count));
  }
}
} // namespace

int main() {
  measure("a64", Mode::a64, {0x91000400, 0x8b020021, 0x4a040084, 0x531e7442, 0x1b047c63, 0x2a0200a5});
  measure("a64load", Mode::a64, {0xb94004c0, 0xb90008e1, 0x910040c6, 0xb94018e2, 0xb90014c2, 0x910080e7});
  measure("a64fp", Mode::a64, {0x1e202820, 0x1e622821, 0x1e220800, 0x1e270000, 0x1e260001});
  measure("arm", Mode::arm, {0xe2800001, 0xe0811002, 0xe2244080, 0xe1a02282, 0xe0030394, 0xe3855001});
  measure("load", Mode::arm, {0xe5960004, 0xe5871008, 0xe2866010, 0xe5972018, 0xe5862014, 0xe2877020});
  measure("vfp", Mode::arm, {0xee300a20, 0xee310b02, 0xee200a81, 0xee000a10, 0xee100a10});
  measure("neon", Mode::arm, {0xf2200842, 0xf3000152, 0xf2200152, 0xf2200952});
  measure("mixed", Mode::arm, {0xe5960004, 0xe2800001, 0xee000a10, 0xee300a20, 0xee100a10, 0xf2200842, 0xe5870008});
  measure("thumb", Mode::thumb, {0x3001, 0x404a, 0x1c58, 0x68e3, 0x6021, 0x4301});
  measure("thumb32", Mode::thumb, {0xf1020101, 0xea800103, 0xf8d1200c, 0xf8c21000, 0xf2412334});
  measure("thumbfp", Mode::thumb, {0xee300a20, 0xee310b02, 0xee200a81, 0xee000a10, 0xee100a10});
}
