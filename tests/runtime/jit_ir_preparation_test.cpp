// SPDX-License-Identifier: GPL-3.0-or-later
#include <dynarmic/interface/A32/config.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/ir/acc_type.h>
#include <dynarmic/ir/basic_block.h>
#include <dynarmic/ir/opt_passes.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace Dynarmic;
using Address = std::uint64_t;
constexpr Address base = 0x10000000;

void require(bool ok, const char* why) {
  if (!ok) throw std::runtime_error(why);
}

// Fastmem fault sites refer to the instruction number assigned after
// lowering. Both a widening multiply and a cache operation can insert
// instructions before the original node.
void check_instruction_numbers() {
  using IR::Opcode;
  using IR::Value;
  for (bool widen : {false, true}) for (bool hook : {false, true}) {
    for (bool cache_op : {false, true}) {
      IR::Block block{IR::LocationDescriptor{base}};
      auto read = [&] {
        return &*block.AppendNewInst(Opcode::A64ReadMemory64,
            {Value{base}, Value{base}, Value{IR::AccType::NORMAL}});
      };
      auto* first = read();
      const auto input = block.AppendNewInst(Opcode::ZeroVector, {});
      auto* multiply = &*block.AppendNewInst(Opcode::VectorMultiplySignedWiden8,
                                            {Value{&*input}, Value{&*input}});
      if (cache_op)
        block.AppendNewInst(Opcode::A64DataCacheOperationRaised,
            {Value{base}, Value{Address(A64::DataCacheOperation::ZeroByVA)}, Value{base}});
      auto* last = read();

      A64::UserConfig conf;
      conf.optimizations = no_optimizations;
      conf.hook_data_cache_operations = hook;
      conf.dczid_el0 = 4;
      Optimization::Optimize(block, conf, {.vector_multiply_widen = widen});

      unsigned previous = 0, stores = 0, callbacks = 0, originals = 0;
      for (auto& inst : block.Instructions()) {
        require(inst.GetName() > previous, "unordered instruction numbers");
        previous = inst.GetName();
        stores += inst.GetOpcode() == Opcode::A64WriteMemory128;
        callbacks += inst.GetOpcode() == Opcode::A64DataCacheOperationRaised;
        originals += &inst == multiply;
      }
      require(first->GetName() == 1 && last->GetName() == previous, "lost fault marker");
      require(stores == (cache_op && !hook ? 4u : 0u), "cache zero expansion");
      require(callbacks == unsigned(cache_op && hook), "cache hook");
      require(originals == unsigned(!widen), "widening expansion");
    }
  }
}

// Alternate empty, inline and pooled blocks. Discard nodes with live
// uses, including partially built lists, and exercise both directions
// of the new list after every reset.
void check_reset() {
  IR::Block block{IR::LocationDescriptor{base}};
  auto& list = block.Instructions();
  for (unsigned n : {1u, 30u, 31u, 0u, 62u, 63u, 4097u, 2u, 0u, 126u, 4097u}) {
    const auto end = list.end();
    for (unsigned i = 0; i < n; ++i) {
      if (i & 1) {
        auto* last = &list.back();
        block.AppendNewInst(IR::Opcode::VectorMultiplySignedWiden8,
                            {IR::Value{last}, IR::Value{last}});
      } else {
        block.AppendNewInst(IR::Opcode::ZeroVector, {});
      }
    }
    block.CycleCount() = n;
    if (n & 1) block.SetTerminal(IR::Term::ReturnToDispatch{});
    require(list.size() == n, "wrong list length");
    auto it = list.rbegin();
    for (unsigned i = n; i; --i, ++it) {
      require(it != list.rend(), "lost reverse link");
      require(reinterpret_cast<std::uintptr_t>(&*it) % alignof(IR::Inst) == 0, "IR alignment");
      require(it->UseCount() == (i < n && (i & 1) ? 2u : 0u), "stale use count");
    }
    require(it == list.rend(), "extra reverse link");
    const auto location = IR::LocationDescriptor{base + n * 4};
    block.Reset(location);
    require(list.empty() && list.end() == end && list.rbegin() == list.rend(), "sentinel reset");
    require(block.Location() == location && block.EndLocation() == location &&
            !block.HasTerminal() && block.CycleCount() == 0, "stale block state");
  }

  // A shared or moved-from sentinel can't be reused.
  const auto copy = list;
  block.Reset(IR::LocationDescriptor{base});
  require(copy.empty() && copy.end() != list.cend(), "shared sentinel");
  const auto previous = std::move(list);
  block.Reset(IR::LocationDescriptor{base});
  require(previous.empty() && list.empty() && previous.end() != list.cend(), "moved sentinel");
}

void benchmark() {
  using clock = std::chrono::steady_clock;
  for (unsigned width : {1u, 16u, 30u, 31u, 62u, 63u, 126u, 511u, 4097u}) {
    IR::Block block{IR::LocationDescriptor{base}};
    const unsigned count = 524288 / width;
    const auto build = [&] {
      block.Reset(IR::LocationDescriptor{base});
      for (unsigned i = 0; i < width; ++i) block.AppendNewInst(IR::Opcode::ZeroVector, {});
    };
    build();  // Warm the pool before measuring reuse.
    const auto start = clock::now();
    for (unsigned i = 0; i < count; ++i) build();
    const auto elapsed = std::chrono::duration<double, std::nano>(clock::now() - start).count();
    require(block.Instructions().size() == width, "benchmark length");
    std::printf("ir_storage width=%u n=%u ns=%.2f\n", width, count, elapsed / count);
  }
}

void check_arm32() {
  for (bool widen : {false, true}) {
    IR::Block block{IR::LocationDescriptor{base}};
    const auto input = block.AppendNewInst(IR::Opcode::ZeroVector, {});
    block.AppendNewInst(IR::Opcode::VectorMultiplySignedWiden8,
                        {IR::Value{&*input}, IR::Value{&*input}});
    const auto last = block.AppendNewInst(IR::Opcode::ZeroVector, {});
    A32::UserConfig conf;
    conf.optimizations = no_optimizations;
    Optimization::Optimize(block, conf, {.vector_multiply_widen = widen});

    unsigned previous = 0, originals = 0;
    for (auto& inst : block.Instructions()) {
      require(inst.GetName() > previous, "unordered A32 numbers");
      previous = inst.GetName();
      originals += inst.GetOpcode() == IR::Opcode::VectorMultiplySignedWiden8;
    }
    require(originals == unsigned(!widen) && last->GetName() == previous, "A32 lowering");
  }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc == 2 && std::string_view(argv[1]) == "--bench") {
      benchmark();
      return 0;
    }
    require(argc == 1, "unexpected argument");
    check_reset();
    check_instruction_numbers();
    check_arm32();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "JIT IR preparation failed (%s)\n", e.what());
    return 1;
  }
}
