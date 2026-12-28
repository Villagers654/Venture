// SPDX-FileCopyrightText: Copyright 2026 Venture contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// Venture: blocks captured by one JIT install into another (portable_block.h).

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "dynarmic/interface/A64/a64.h"
#include "dynarmic/interface/A64/config.h"
#include "dynarmic/backend/x64/patch_information.h"
#include "dynarmic/backend/x64/portable_block.h"
#include <cstdio>

namespace {

class PortableEnv final : public Dynarmic::A64::UserCallbacks {
public:
    explicit PortableEnv(std::uint8_t* memory) : memory(memory) {}
    std::uint8_t* memory;
    Dynarmic::A64::Jit* jit = nullptr;
    template<typename T>
    T read(std::uint64_t vaddr) {
        T value;
        std::memcpy(&value, memory + vaddr, sizeof(T));
        return value;
    }
    std::optional<std::uint32_t> MemoryReadCode(std::uint64_t vaddr) override { return read<std::uint32_t>(vaddr); }
    std::uint64_t MemoryRead(std::uint64_t vaddr, std::size_t size) override {
        std::uint64_t value = 0;
        std::memcpy(&value, memory + vaddr, size);
        return value;
    }
    Dynarmic::A64::Vector MemoryRead128(std::uint64_t vaddr) override { return read<Dynarmic::A64::Vector>(vaddr); }
    void MemoryWrite(std::uint64_t vaddr, std::uint64_t value, std::size_t size) override { std::memcpy(memory + vaddr, &value, size); }
    void MemoryWrite128(std::uint64_t vaddr, Dynarmic::A64::Vector value) override { std::memcpy(memory + vaddr, &value, 16); }
    bool MemoryWriteExclusive8(std::uint64_t vaddr, std::uint8_t value, std::uint8_t) override { return MemoryWrite(vaddr, value, 1), true; }
    bool MemoryWriteExclusive16(std::uint64_t vaddr, std::uint16_t value, std::uint16_t) override { return MemoryWrite(vaddr, value, 2), true; }
    bool MemoryWriteExclusive32(std::uint64_t vaddr, std::uint32_t value, std::uint32_t) override { return MemoryWrite(vaddr, value, 4), true; }
    bool MemoryWriteExclusive64(std::uint64_t vaddr, std::uint64_t value, std::uint64_t) override { return MemoryWrite(vaddr, value, 8), true; }
    bool MemoryWriteExclusive128(std::uint64_t vaddr, Dynarmic::A64::Vector value, Dynarmic::A64::Vector) override { return MemoryWrite128(vaddr, value), true; }
    std::uint64_t MemoryAtomic(std::uint64_t addr, std::size_t size, Dynarmic::A64::AtomicOp op, std::uint64_t value, std::uint64_t) override {
        if (op != Dynarmic::A64::AtomicOp::Add || size != 8 || addr != 0x1001) std::abort();
        const auto old = MemoryRead(addr, size);
        MemoryWrite(addr, old + value, size);
        return old;
    }
    Dynarmic::A64::Vector MemoryAtomicCompareAndSwap128(std::uint64_t, Dynarmic::A64::Vector, Dynarmic::A64::Vector) override { std::abort(); }
    void CallSVC(std::uint32_t) override { jit->HaltExecution(); }
    void ExceptionRaised(std::uint64_t, Dynarmic::A64::Exception) override { std::abort(); }
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 1'000'000; }
    std::uint64_t GetCNTPCT() override { return 0; }
};

constexpr std::uint32_t kProgram[] = {
    0xd2800002,  // 00: MOV X2, #0
    0xd2800c83,  // 04: MOV X3, #100
    0xf8408404,  // 08: LDR X4, [X0], #8
    0x8b040042,  // 0c: ADD X2, X2, X4
    0x9400000c,  // 10: BL 0x40
    0xf1000463,  // 14: SUBS X3, X3, #1
    0x54ffff81,  // 18: B.NE 0x08
    0xf9000022,  // 1c: STR X2, [X1]
    0xd4000001,  // 20: SVC #0
    0x14000000,  // 24: B .
};
constexpr std::uint32_t kCallee[] = {
    0x910004a5,  // 40: ADD X5, X5, #1
    0xd65f03c0,  // 44: RET
};

template<bool discard>
constexpr std::uint32_t kAtomic[] = {
    0x3dc00001,  // LDR Q1, [X0] (keep a vector live across the callback)
    0x91000400,  // ADD X0, X0, #1 (unaligned, so LDADD enters the callback)
    discard ? 0xf821001fu : 0xf8210002u,  // STADD X1, [X0] or LDADD X1, X2, [X0]
    0x3d800021,  // STR Q1, [X1]
    0xf9400025,  // LDR X5, [X1]
    0xf9400003,  // LDR X3, [X0]
    0xf9000023,  // STR X3, [X1]
    0xd4000001,  // SVC #0
    0x14000000,  // B .
};

struct Result {
    std::uint64_t sum, calls, stored;
};

Result RunProgram(std::map<std::uint64_t, std::vector<std::uint8_t>>& blocks, bool capture, bool install, std::size_t& stores,
                  std::size_t& lookups, bool patched = false, std::span<const std::uint32_t> program = kProgram,
                  bool adjacent = false) {
    constexpr std::size_t size = 1 << 20;
    auto backing = std::make_unique<std::uint8_t[]>(size + 4096);
    auto* memory = reinterpret_cast<std::uint8_t*>((reinterpret_cast<std::uintptr_t>(backing.get()) + 4095) & ~std::uintptr_t(4095));
    std::memset(memory, 0, size);
    std::memcpy(memory, program.data(), program.size_bytes());
    if (program.data() == kProgram)
        std::memcpy(memory + 0x40, kCallee, sizeof(kCallee));
    if (patched) {
        const std::uint32_t add2 = 0x910008a5;  // ADD X5, X5, #2
        std::memcpy(memory + 0x40, &add2, 4);
    }
    for (std::uint64_t i = 0; i < 100; ++i) {
        const std::uint64_t value = i * 3 + 1;
        std::memcpy(memory + 0x1000 + i * 8, &value, 8);
    }

    PortableEnv env{memory};
    Dynarmic::A64::UserConfig config{};
    config.callbacks = &env;
    config.fastmem_pointer = reinterpret_cast<std::uintptr_t>(memory);
    config.fastmem_address_space_bits = 20;
    config.silently_mirror_fastmem = true;
    config.recompile_on_fastmem_failure = false;
    config.enable_cycle_counting = false;
    if (program.data() == kAtomic<false> || program.data() == kAtomic<true>) {
        config.unsafe_optimizations = true;
        config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_IgnoreGlobalMonitor;
        config.check_halt_on_memory_access = true;
    }
    config.cold_code_region = true;
    config.compact_block_links = true;
    config.adjacent_block_links = adjacent;
    if (adjacent)
        config.block_alignment = 1;
    if (capture)
        config.portable_block_sink = [&](std::uint64_t descriptor, const std::uint8_t* data, std::size_t n) {
            ++stores;
            blocks[descriptor].assign(data, data + n);
        };
    if (install)
        config.portable_block_source = [&](std::uint64_t descriptor) -> std::pair<const std::uint8_t*, std::size_t> {
            const auto it = blocks.find(descriptor);
            if (it == blocks.end())
                return {nullptr, 0};
            ++lookups;
            return {it->second.data(), it->second.size()};
        };
    Dynarmic::A64::Jit jit{config};
    env.jit = &jit;
    jit.SetRegister(0, 0x1000);
    jit.SetRegister(1, 0x2000);
    jit.SetSP(0x8000);
    jit.SetPC(0);
    jit.Run();
    std::uint64_t stored;
    std::memcpy(&stored, memory + 0x2000, 8);
    return {jit.GetRegister(2), jit.GetRegister(5), stored};
}

}  // namespace

TEST_CASE("A64: portable blocks captured by one JIT run in another", "[a64]") {
    std::map<std::uint64_t, std::vector<std::uint8_t>> blocks;
    std::size_t stores = 0, lookups = 0;
    const auto reference = RunProgram(blocks, true, false, stores, lookups);
    REQUIRE(reference.sum == 14950);
    REQUIRE(reference.calls == 100);
    REQUIRE(reference.stored == 14950);
    std::printf("portable: %s\n", Dynarmic::Backend::X64::PortableStatsReport().c_str());
    REQUIRE(stores >= 3);

    std::size_t second_stores = 0;
    const auto installed = RunProgram(blocks, true, true, second_stores, lookups);
    REQUIRE(installed.sum == reference.sum);
    REQUIRE(installed.calls == reference.calls);
    REQUIRE(installed.stored == reference.stored);
    // Every block came from the first JIT; none was translated again.
    REQUIRE(lookups == stores);
    REQUIRE(second_stores == 0);
}

TEST_CASE("A64: an installed LSE block retains its fallback and resume point", "[a64]") {
    for (bool discard : {false, true}) {
        const auto& program = discard ? kAtomic<true> : kAtomic<false>;
        std::map<std::uint64_t, std::vector<std::uint8_t>> blocks;
        std::size_t stores = 0, lookups = 0;
        const auto first = RunProgram(blocks, true, false, stores, lookups, false, program);
        // X5 holds the low half of Q1. Only LDADD writes X2, but both
        // operations add X1 to the unaligned word spanning 1 and 4.
        constexpr auto old = 0x0400000000000000ULL;
        REQUIRE(first.calls == 1);
        REQUIRE(first.sum == (discard ? 0 : old));
        REQUIRE(first.stored == old + 0x2000);
        REQUIRE(blocks.contains(0));
        const auto count = stores;
        const auto again = RunProgram(blocks, true, true, stores, lookups, false, program);
        CHECK(again.calls == first.calls);
        CHECK(again.sum == first.sum);
        CHECK(again.stored == first.stored);
        CHECK(lookups == 1);
        CHECK(stores == count);
    }
}

TEST_CASE("A64: a portable block does not install over changed guest code", "[a64]") {
    std::map<std::uint64_t, std::vector<std::uint8_t>> blocks;
    std::size_t stores = 0, lookups = 0;
    RunProgram(blocks, true, false, stores, lookups);
    std::size_t second_stores = 0;
    const auto patched = RunProgram(blocks, true, true, second_stores, lookups, true);
    REQUIRE(patched.calls == 200);
    REQUIRE(patched.sum == 14950);
    REQUIRE(second_stores >= 1);  // the callee was translated again
}

// Each block makes the first use of a fastmem fallback. Off Windows the JIT emits
// fallbacks on demand, in the middle of the block that needs one; that thunk is not
// part of the block, and the block must still be captured (it refers to the thunk by key).
TEST_CASE("A64: blocks that first need a fastmem fallback are captured", "[a64]") {
    constexpr std::uint32_t program[] = {
        0x39400006,  // 00: LDRB W6, [X0]
        0x14000001,  // 04: B 0x08
        0x79000027,  // 08: STRH W7, [X1]
        0x14000001,  // 0c: B 0x10
        0xb9400408,  // 10: LDR W8, [X0, #4]
        0x14000001,  // 14: B 0x18
        0xf9000428,  // 18: STR X8, [X1, #8]
        0xd4000001,  // 1c: SVC #0
        0x14000000,  // 20: B .
    };
    std::map<std::uint64_t, std::vector<std::uint8_t>> blocks;
    std::size_t stores = 0, lookups = 0;
    RunProgram(blocks, true, false, stores, lookups, false, program);
    // A64 descriptors are the PC with the default FPCR mode bits (zero).
    for (const std::uint64_t pc : {0x00, 0x08, 0x10, 0x18})
        CHECK(blocks.contains(pc));

    std::size_t second_stores = 0, second_lookups = 0;
    RunProgram(blocks, true, true, second_stores, second_lookups, false, program);
    CHECK(second_lookups == 4);
    CHECK(second_stores == 0);
}

TEST_CASE("A64: portable jump slots relink with either adjacent link setting", "[a64]") {
    constexpr std::uint32_t program[] = {
        0xd2800002,  // MOV X2, #0
        0x14000001,  // B 0x08
        0x91000442,  // ADD X2, X2, #1
        0x14000001,  // B 0x10
        0x91000842,  // ADD X2, X2, #2
        0xd4000001,  // SVC #0
        0x14000000,  // B .
    };
    for (bool capture_adjacent : {false, true}) {
        std::map<std::uint64_t, std::vector<std::uint8_t>> blocks;
        std::size_t stores = 0, lookups = 0;
        REQUIRE(RunProgram(blocks, true, false, stores, lookups, false, program, capture_adjacent).sum == 3);
        REQUIRE(stores == 3);
        for (bool install_adjacent : {false, true}) {
            std::size_t fresh = 0, hits = 0;
            CHECK(RunProgram(blocks, true, true, fresh, hits, false, program, install_adjacent).sum == 3);
            CHECK(hits == 3);
            CHECK(fresh == 0);
        }
    }
}

static Dynarmic::A64::UserConfig LinkConfig(PortableEnv& env, bool cache = false) {
    Dynarmic::A64::UserConfig c{};
    c.callbacks = &env;
    c.enable_register_cache = cache;
    c.fastmem_pointer = cache ? 0 : reinterpret_cast<std::uintptr_t>(env.memory);
    c.fastmem_address_space_bits = cache ? 64 : 20;
    c.silently_mirror_fastmem = false;
    c.enable_cycle_counting = false;
    c.enable_bounded_halt_polling = true;
    c.cold_code_region = true;
    c.compact_block_links = true;
    c.adjacent_block_links = true;
    c.block_alignment = 1;
    c.fast_dispatch_table_bits = 12;
    return c;
}

// Keep the synthetic install replay out of the default Catch2 run. CTest
// selects it separately so timings are available with the benchmark label.
TEST_CASE("A64: link table footprint and portable installation", "[.][jit-link-tables]") {
    using namespace Dynarmic;
    using Clock = std::chrono::steady_clock;
    using Patch = Backend::X64::PatchInformation;
    REQUIRE(sizeof(Patch) <= 64);
    constexpr unsigned count = 32768;
    constexpr unsigned fan_in = 32;
    std::vector<std::uint32_t> words(1 << 18, 0xd4000001); // SVC #0
    for (unsigned i = 0; i < count; ++i) {
        // CBNZ X0, common destination or the block after next. The other
        // edge always falls through to the next block.
        words[i] = 0xb5000000u | ((i < fan_in ? count - i : 2) << 5);
    }
    words[count] = 0x91000442; // ADD X2, X2, #1
    PortableEnv env{reinterpret_cast<std::uint8_t*>(words.data())};
    auto c = LinkConfig(env);
    std::vector<std::vector<std::uint8_t>> records(count);
    unsigned fresh = 0;
    c.portable_block_sink = [&](auto pc, const auto* data, auto size) {
        if (pc / 4 < count) {
            records[pc / 4].assign(data, data + size);
            ++fresh;
        }
    };
    {
        A64::Jit seed(c);
        for (unsigned i = 0; i < count; ++i)
            if (!seed.Precompile(4 * i)) FAIL("precompile failed");
        REQUIRE(fresh == count);
    }
    c.portable_block_source = [&](auto pc) -> std::pair<const std::uint8_t*, size_t> {
        if (pc / 4 >= count) return {};
        const auto& record = records[pc / 4];
        return {record.data(), record.size()};
    };
    for (bool reserve : {false, true}) {
        A64::Jit jit(c);
        env.jit = &jit;
        if (reserve) jit.ReserveBlocks(count);
        fresh = 0;
        const auto start = Clock::now();
        auto batch = start;
        double peak_us = 0;
        for (unsigned i = 0; i < count; ++i) {
            if (!jit.Precompile(4 * i)) FAIL("installation failed");
            if (i % 256 == 255) {
                const auto now = Clock::now();
                peak_us = std::max(peak_us, std::chrono::duration<double, std::micro>(now - batch).count());
                batch = now;
            }
        }
        const auto us = std::chrono::duration<double, std::micro>(batch - start).count();
        REQUIRE(fresh == 0);
        std::printf("links targets=%u record=%zu reserve=%d us=%.2f peak256_us=%.2f\n",
                    count + 1, sizeof(Patch), reserve, us, peak_us);

        const auto run = [&](unsigned i, unsigned take, unsigned expected) {
            jit.ClearHalt();
            jit.SetPC(4 * i);
            jit.SetRegister(0, take);
            jit.SetRegister(2, 0);
            jit.Run();
            REQUIRE(jit.GetRegister(2) == expected);
            REQUIRE(jit.GetPC() == 4 * (count + 2));
        };
        run(0, 0, 1);
        // All incoming links, including overflow entries, must unpatch and
        // relink when the destination changes, in either compilation order.
        for (unsigned round : {2, 1}) {
            words[count] = round == 2 ? 0x91000842 : 0x91000442;
            jit.InvalidateCacheRange(4 * count, 4);
            for (unsigned i = 0; i < fan_in; ++i)
                run(i, 1, round);
        }
        jit.ClearCache();
        REQUIRE(jit.Precompile(4 * count));
        run(0, 1, 1);
    }
}

TEST_CASE("A64: direct forward conditions survive installation and target replacement", "[portable]") {
    using namespace Dynarmic;
    using namespace Backend::X64;
    constexpr std::uint32_t nop = 0xd503201f;
    constexpr std::uint32_t svc = 0xd4000001;
    constexpr std::uint32_t cmp = 0xeb01001f; // CMP X0, X1
    constexpr std::uint32_t cmn = 0xab01001f; // CMN X0, X1
    std::vector<std::uint32_t> words(1 << 18, svc);
    PortableEnv env{reinterpret_cast<std::uint8_t*>(words.data())};
    auto c = LinkConfig(env, true);
    c.nzcv_exit_liveness = true;
    c.direct_conditional_links = false;
    A64::Jit reference(c);
    c.direct_conditional_links = true;
    std::vector<std::uint8_t> record;
    c.portable_block_sink = [&](auto pc, const auto* data, auto size) {
        if (!pc) record.assign(data, data + size);
    };
    A64::Jit seed(c);
    c.portable_block_source = [&](auto pc) -> std::pair<const std::uint8_t*, size_t> {
        if (pc) return {};
        return {record.data(), record.size()};
    };
    unsigned misses = 0;
    c.portable_block_sink = [&](auto pc, auto, auto) { if (!pc) ++misses; };
    A64::Jit restored(c);
    const auto run = [&](A64::Jit& jit, unsigned i) {
        constexpr std::uint64_t inputs[]{0, 1, 0xffffffff, 1ull << 32, 1ull << 63, (1ull << 63) - 1, ~0ull};
        env.jit = &jit;
        jit.ClearHalt();
        jit.SetPC(0);
        jit.SetPstate(i << 28);
        jit.SetRegister(0, inputs[i % 7]);
        jit.SetRegister(1, inputs[(i / 7) % 7]);
        jit.SetRegister(2, 0);
        jit.Run();
        return std::array<std::uint64_t, 3>{jit.GetPC(), jit.GetRegister(2), jit.GetPstate()};
    };
    const auto exercise = [&](std::uint32_t flags, std::uint32_t branch, std::uint32_t taken_flags) {
        CAPTURE(flags, branch, taken_flags);
        // On the sequential path flags are live. On the taken path they
        // may be overwritten, exercising the deferred NZCV store.
        const std::uint32_t program[]{flags, branch, 0x91000442, svc, nop, 0x91000842, taken_flags, svc};
        std::vector<std::uint8_t> ordered_record;
        for (const bool scattered : {false, true}) {
            CAPTURE(scattered);
            std::copy_n(program, 8, words.begin());
            seed.ClearCache();
            reference.ClearCache();
            restored.ClearCache();
            record.clear();
            if (scattered) REQUIRE(seed.Precompile(4096));
            REQUIRE(seed.Precompile(0));
            auto block = DeserializePortableBlock(record);
            REQUIRE(block);
            const auto direct = std::find_if(block->links.begin(), block->links.end(),
                [](const auto& link) { return link.type == PortableLink::Type::JccRel32; });
            if (flags == nop || taken_flags != nop) {
                REQUIRE(direct != block->links.end());
                REQUIRE(direct->target == 20);
                auto bad = *block;
                bad.hot[direct->site - 2] = 0;
                REQUIRE_FALSE(DeserializePortableBlock(SerializePortableBlock(bad)));
            }
            if (!scattered) {
                ordered_record = record;
            } else {
                const auto difference = ComparePortableBlocks(ordered_record, record);
                INFO(difference);
                REQUIRE((difference.empty() || difference.starts_with('~')));
            }
            // Load the same record into a JIT with the opposite layout.
            if (!scattered) REQUIRE(restored.Precompile(4096));
            misses = 0;
            REQUIRE(restored.Precompile(0));
            REQUIRE(misses == 0);
            for (unsigned round : {1, 2, 3}) {
                if (round == 2) {
                    words[5] = 0x91001042; // ADD X2, X2, #4
                    for (auto* jit : {&reference, &seed, &restored})
                        jit->InvalidateCacheRange(20, 4);
                } else if (round == 3) {
                    words[2] = 0x91002042; // ADD X2, X2, #8
                    for (auto* jit : {&reference, &seed, &restored})
                        jit->InvalidateCacheRange(8, 4);
                }
                for (unsigned i = 0; i < 49; ++i) {
                    CAPTURE(i, round);
                    const auto expected = run(reference, i);
                    REQUIRE(run(seed, i) == expected);
                    REQUIRE(run(restored, i) == expected);
                }
            }
        }
    };
    for (unsigned cc = 0; cc < 14; ++cc) {
        const auto branch = 0x54000080u | cc; // B.cond +16
        exercise(nop, branch, nop);
        exercise(cmp, branch, nop);
        exercise(cmp, branch, cmn);
        exercise(cmn, branch, cmp);
    }
    // CBZ, CBNZ, TBZ, TBNZ for low and high bits.
    for (auto branch : {0x34000080u, 0xb4000080u, 0x35000080u, 0xb5000080u,
                        0x36000080u, 0x37000080u, 0xb6f80080u, 0xb7f80080u})
        exercise(nop, branch, nop);

    for (auto branch : {0xb5ffffe0u, 0xb507ffe0u}) { // CBNZ X0, PC 0 or PC 65536
        words[1] = branch;
        seed.ClearCache();
        record.clear();
        REQUIRE(seed.Precompile(0));
        const auto block = DeserializePortableBlock(record);
        REQUIRE(block);
        for (const auto& link : block->links)
            REQUIRE(link.type != PortableLink::Type::JccRel32);
    }
}

// Compile the same guest branches in PC order or a fixed permutation.
// Replay a constant decision, then count nonzero words in real memory.
TEST_CASE("A64: forward conditional throughput", "[.][jit-direct-conditions]") {
    using namespace Dynarmic;
    using Clock = std::chrono::steady_clock;
    std::vector<std::uint32_t> words(1 << 18, 0xd4000001);
    PortableEnv env{reinterpret_cast<std::uint8_t*>(words.data())};
    auto c = LinkConfig(env, true);
    c.nzcv_exit_liveness = true;
    for (unsigned scenario : {0, 1, 2, 3}) {
        const bool compare = scenario == 1;
        const bool loads = scenario >= 2;
        const unsigned count = scenario == 2 ? 128 : 1024;
        const unsigned width = (loads || compare) ? 3 : 2;
        const unsigned rounds = (loads ? 1048576 : 2097152) / count;
        std::vector<std::uint64_t> values(count);
        const auto addr = reinterpret_cast<std::uintptr_t>(values.data());
        for (unsigned i = 0; i < count; ++i) {
            auto* p = words.data() + i * width;
            if (loads) {
                p[0] = 0xf840840a; // LDR X10, [X0], #8
                p[1] = 0xb400004a; // CBZ X10, +8
                p[2] = 0x91000508; // ADD X8, X8, #1
            } else {
                p[0] = 0x91000508; // ADD X8, X8, #1
                if (compare) p[1] = 0xf100001f; // CMP X0, #0
                // CBNZ X0 or B.NE skips the next increment.
                const auto delta = i + 1 == count ? 1 : width + 1;
                p[width - 1] = (compare ? 0x54000001 : 0xb5000000) | (delta << 5);
            }
        }
        const unsigned end = count * width;
        unsigned exit = end;
        if (loads) words[exit++] = 0xaa0103e0; // MOV X0, X1
        words[exit++] = 0xd1000529; // SUB X9, X9, #1
        words[exit] = 0xb5000009u | ((-exit & 0x7ffff) << 5); // CBNZ X9, start
        words[++exit] = 0xd4000001;
        for (bool scattered : {false, true}) {
            std::size_t bytes[2]{};
            unsigned links[2]{};
            std::unique_ptr<A64::Jit> variants[2];
            for (unsigned direct : {0, 1}) {
                c.direct_conditional_links = direct != 0;
                c.portable_block_sink = [&, direct](auto pc, const auto* data, auto size) {
                    if (pc >= 4 * end) return;
                    const auto block = Backend::X64::DeserializePortableBlock({data, size});
                    REQUIRE(block);
                    bytes[direct] += block->hot.size();
                    for (const auto& link : block->links)
                        links[direct] += link.type == Backend::X64::PortableLink::Type::JccRel32;
                };
                variants[direct] = std::make_unique<A64::Jit>(c);
                auto& jit = *variants[direct];
                env.jit = &jit;
                const unsigned blocks = loads ? count * 2 : count;
                for (unsigned i = 0; i < blocks; ++i) {
                    const auto index = scattered ? i * 197 % blocks : i;
                    const auto at = loads ? index / 2 * width + (index % 2 ? 2 : 0) : index * width;
                    if (!jit.Precompile(4 * at)) FAIL("precompile failed");
                }
                REQUIRE(jit.Precompile(4 * end));
                REQUIRE(jit.Precompile(4 * exit));
            }
            REQUIRE(links[0] == 0);
            REQUIRE(links[1] >= count - 1);
            REQUIRE(bytes[1] == bytes[0]);
            for (unsigned input : {0, 1, 4, 8}) {
                if (!loads && input > 1) continue;
                unsigned expected = count / (input + 1);
                if (loads) {
                    expected = 0;
                    std::uint32_t state = 1234567;
                    for (auto& v : values) {
                        state = state * 1664525 + 1013904223;
                        v = (state >> 29) < input ? 0 : state;
                        expected += v != 0;
                    }
                }
                // Warm both JITs, then time both orders.
                for (unsigned sample = 0; sample < 3; ++sample) {
                    for (unsigned step : {0, 1}) {
                        const unsigned direct = step ^ (sample & 1);
                        auto& jit = *variants[direct];
                        env.jit = &jit;
                        jit.ClearHalt();
                        jit.SetPC(0);
                        jit.SetRegister(0, loads ? addr : input);
                        jit.SetRegister(1, addr);
                        jit.SetRegister(8, 0);
                        jit.SetRegister(9, rounds);
                        const auto start = Clock::now();
                        jit.Run();
                        const auto us = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
                        REQUIRE(jit.GetRegister(0) == (loads ? addr : input));
                        REQUIRE(jit.GetRegister(8) == rounds * expected);
                        REQUIRE(jit.GetRegister(9) == 0);
                        REQUIRE(jit.GetPC() == 4 * (exit + 1));
                        if (!sample) continue;
                        if (loads)
                            std::printf("guard count=%u scattered=%d zero=%u direct=%u bytes=%zu us=%.2f\n",
                                        count, scattered, input, direct, bytes[direct], us);
                        else
                            std::printf("cond cmp=%d scattered=%d take=%u direct=%u bytes=%zu us=%.2f\n",
                                        compare, scattered, input, direct, bytes[direct], us);
                    }
                }
            }
        }
    }
}
