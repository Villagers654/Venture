#include <dynarmic/interface/A64/a64.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr std::uint64_t entry = 0x100000;
constexpr std::uint64_t exit_pc = 0x200000;

struct Callbacks final : Dynarmic::A64::UserCallbacks {
    std::vector<std::uint32_t> words;
    Dynarmic::A64::Jit* jit{};
    std::optional<std::uint32_t> MemoryReadCode(std::uint64_t pc) override {
        if (pc >= entry && pc < entry + words.size() * 4) return words[(pc - entry) / 4];
        return 0xd4000001; // SVC marks the test boundary.
    }
    std::uint64_t MemoryRead(std::uint64_t, std::size_t) override { throw std::runtime_error("unexpected read"); }
    Dynarmic::A64::Vector MemoryRead128(std::uint64_t) override { throw std::runtime_error("unexpected read128"); }
    void MemoryWrite(std::uint64_t, std::uint64_t, std::size_t) override { throw std::runtime_error("unexpected write"); }
    void MemoryWrite128(std::uint64_t, Dynarmic::A64::Vector) override { throw std::runtime_error("unexpected write128"); }
    std::uint64_t MemoryAtomic(std::uint64_t, std::size_t, Dynarmic::A64::AtomicOp, std::uint64_t, std::uint64_t) override {
        throw std::runtime_error("unexpected atomic");
    }
    Dynarmic::A64::Vector MemoryAtomicCompareAndSwap128(std::uint64_t, Dynarmic::A64::Vector, Dynarmic::A64::Vector) override {
        throw std::runtime_error("unexpected atomic128");
    }
    void CallSVC(std::uint32_t) override { jit->HaltExecution(); }
    void ExceptionRaised(std::uint64_t, Dynarmic::A64::Exception) override { throw std::runtime_error("unexpected exception"); }
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return 10000000; }
    std::uint64_t GetCNTPCT() override { return 0; }
};

std::uint32_t subtract_flags(std::uint64_t a, std::uint64_t b, unsigned width) {
    const auto mask = width == 32 ? std::uint64_t{0xffffffff} : ~std::uint64_t{0};
    const auto sign = std::uint64_t{1} << (width - 1);
    a &= mask;
    b &= mask;
    const auto result = (a - b) & mask;
    const bool n = (result & sign) != 0;
    const bool z = result == 0;
    const bool c = a >= b;
    const bool v = ((a ^ b) & (a ^ result) & sign) != 0;
    return (std::uint32_t(n) << 31) | (std::uint32_t(z) << 30) |
           (std::uint32_t(c) << 29) | (std::uint32_t(v) << 28);
}

bool condition(unsigned cc, std::uint32_t flags) {
    const bool n = (flags >> 31) & 1;
    const bool z = (flags >> 30) & 1;
    const bool c = (flags >> 29) & 1;
    const bool v = (flags >> 28) & 1;
    switch (cc) {
    case 0: return z;
    case 1: return !z;
    case 2: return c;
    case 3: return !c;
    case 4: return n;
    case 5: return !n;
    case 6: return v;
    case 7: return !v;
    case 8: return c && !z;
    case 9: return !c || z;
    case 10: return n == v;
    case 11: return n != v;
    case 12: return !z && n == v;
    case 13: return z || n != v;
    default: return true; // A64 B.AL and B.NV are unconditional.
    }
}
std::uint32_t addition_flags(std::uint64_t a, std::uint64_t b, unsigned width) {
    const auto mask = width == 32 ? std::uint64_t{0xffffffff} : ~std::uint64_t{0};
    const auto sign = std::uint64_t{1} << (width - 1);
    a &= mask;
    b &= mask;
    const auto result = (a + b) & mask;
    const bool overflow = (~(a ^ b) & (a ^ result) & sign) != 0;
    return (std::uint32_t((result & sign) != 0) << 31) | (std::uint32_t(result == 0) << 30) |
           (std::uint32_t(result < a) << 29) | (std::uint32_t(overflow) << 28);
}

void conditional_checks(Dynarmic::A64::Jit& jit, Callbacks& callbacks, const std::array<std::uint64_t, 11>& edges) {
    using u32 = std::uint32_t;
    constexpr u32 svc = 0xd4000001;
    enum Form { Reg, CompareImm, ConditionalImm, Add, Overwrite, ReadFlags, Select, LiveResult };
    unsigned cases = 0;
    for (unsigned first : {32u, 64u}) for (unsigned second : {32u, 64u}) {
        for (auto form : {Reg, CompareImm, ConditionalImm, Add, Overwrite, ReadFlags, Select, LiveResult}) {
            for (unsigned cond = 0; cond < 16; ++cond) for (u32 fallback = 0; fallback < 16; ++fallback) {
                const auto pc = entry + callbacks.words.size() * 4;
                const auto test = (cond + fallback) % 14;
                // CMP or SUBS, optional operand overwrite or extra flag user,
                // CCMP or CCMN, CSET, MRS and B.cond consuming the final flags.
                const u32 cmp = form == CompareImm ? 0x71001d1f : form == LiveResult ? 0x6b010109 : 0x6b01011f;
                const u32 extra = form == Overwrite ? 0x91000508 : form == ReadFlags ? 0xd53b4206 :
                                  form == Select ? 0x9a9f07e6 : 0xd503201f;
                const u32 ccmp = form == ConditionalImm ? 0x7a470900 : form == Add ? 0x3a420100 : 0x7a420100;
                callbacks.words.insert(callbacks.words.end(), {
                    cmp | (first == 64 ? 0x80000000u : 0), extra,
                    ccmp | (second == 64 ? 0x80000000u : 0) | cond << 12 | fallback,
                    0x9a9f07e3 | (test ^ 1) << 12, 0xd53b4207, 0x54000060 | test,
                    0xd2800004, svc, 0xd2800024, svc});
                for (auto x : edges) for (auto y : edges) {
                    const auto z = edges[(x + y + cond + fallback) % edges.size()];
                    const auto initial = subtract_flags(x, form == CompareImm ? 7 : y, first);
                    const auto after = x + (form == Overwrite);
                    const auto evaluated = form == Add ? addition_flags(after, z, second)
                                                       : subtract_flags(after, form == ConditionalImm ? 7 : z, second);
                    const auto flags = condition(cond, initial) ? evaluated : fallback << 28;
                    const auto expected = condition(test, flags);
                    jit.SetPC(pc);
                    jit.SetRegister(8, x);
                    jit.SetRegister(1, y);
                    jit.SetRegister(2, z);
                    jit.SetPstate(0xf0000000);
                    jit.Run();
                    if (jit.GetPstate() != flags || jit.GetRegister(7) != flags || jit.GetRegister(3) != expected ||
                        jit.GetRegister(4) != expected || jit.GetRegister(8) != after ||
                        (form == ReadFlags && jit.GetRegister(6) != initial) ||
                        (form == Select && jit.GetRegister(6) != condition(1, initial)) ||
                        (form == LiveResult && jit.GetRegister(9) != (first == 32 ? u32(x - y) : x - y))) {
                        throw std::runtime_error("CCMP mismatch in case " + std::to_string(cases));
                    }
                    ++cases;
                }
            }
        }
    }
    // A second CMP overwrites the flags after the select. Include W/X, S/D,
    // input aliases and all integer select variants (CSINC with ZR is CSET).
    for (unsigned first : {32u, 64u}) for (unsigned width : {32u, 64u}) {
        for (u32 op : {0x1a810103u, 0x1a810503u, 0x5a810103u, 0x5a810503u, 0x1a9f07e3u, 0x1e210d03u}) {
            const bool fp = op == 0x1e210d03;
            for (unsigned cond = 0; cond < 16; ++cond) {
                const auto pc = entry + callbacks.words.size() * 4;
                callbacks.words.insert(callbacks.words.end(), {
                    first == 32 ? 0x6b01011fu : 0xeb01011fu,
                    op | cond << 12 | (width == 32 ? 0u : fp ? 0x400000u : 0x80000000u), 0xeb0700df, svc});
                for (auto x : edges) for (auto y : edges) {
                    const bool yes = condition(cond, subtract_flags(x, y, first));
                    auto result = yes ? x : y;
                    if (!yes && op == 0x1a810503) result = y + 1;
                    if (!yes && op == 0x5a810103) result = ~y;
                    if (!yes && op == 0x5a810503) result = 0 - y;
                    if (op == 0x1a9f07e3) result = !yes;
                    if (width == 32) result = u32(result);
                    jit.SetPC(pc);
                    jit.SetRegister(8, x);
                    jit.SetRegister(1, y);
                    jit.SetRegister(6, 0);
                    jit.SetRegister(7, 1);
                    jit.SetVector(8, {x, ~0ull});
                    jit.SetVector(1, {y, ~0ull});
                    jit.Run();
                    const bool ok = fp ? jit.GetVector(3) == Dynarmic::A64::Vector{result, 0} : jit.GetRegister(3) == result;
                    if (!ok || jit.GetPstate() != 0x80000000u)
                        throw std::runtime_error("select mismatch in case " + std::to_string(cases));
                    ++cases;
                }
            }
        }
    }
    std::printf("jit_conditional_compare: %u cases passed\n", cases);
}

void range_benchmark(Dynarmic::A64::Jit& jit, Callbacks& callbacks) {
    constexpr unsigned count = 125000;
    std::vector<std::uint64_t> data(count);
    struct Case {
        const char* name;
        bool wide, immediate, branch, shuffled;
        bool control = false, overwrite = false;
    };
    for (Case s : {Case{"select32", false, false, false, true}, Case{"select64", true, false, false, true},
                   Case{"select_imm", true, true, false, true}, Case{"branch32", false, false, true, false},
                   Case{"branch64", true, false, true, false}, Case{"branch_imm", true, true, true, false},
                   Case{"mixed32", false, false, true, true}, Case{"mixed64", true, false, true, true},
                   Case{"mixed_imm", true, true, true, true}, Case{"control_select", true, false, false, true, true},
                   Case{"control_branch", true, false, true, false, true}, Case{"control_mixed", true, false, true, true, true},
                   Case{"overwrite32", false, false, false, true, true, true}, Case{"overwrite64", true, false, false, true, true, true}}) {
        std::uint32_t seed = 42;
        unsigned matches = 0;
        for (unsigned i = 0; i < count; ++i) {
            seed = 1664525u * seed + 1013904223u;
            data[i] = s.shuffled ? seed >> 28 : i % 16;
            matches += (s.control || data[i] >= 4) && data[i] < 12;
        }
        std::array<double, 24> samples{};
        for (auto& ns : samples) {
            const auto pc = entry + callbacks.words.size() * 4;
            const std::uint32_t width = s.wide ? 0x80000000u : 0;
            // Count values in [4, 12) with CMP, CCMP, then CSET LO or B.HS.
            // The controls omit the lower bound. In the overwrite cases
            // SUBS sets the next flags, so CSET alone consumes the CMP.
            callbacks.words.insert(callbacks.words.end(), {
                0xf8408408,  // LDR X8,[X0],#8
                s.control ? 0xd503201fu : width | 0x6b01011fu,  // CMP W8,W1
                s.control ? width | 0x6b02011fu : width | (s.immediate ? 0x7a4c2902u : 0x7a422102u),
                s.branch ? 0x54000042u : 0x9a9f27e3u,
                s.branch ? 0x91000484u : 0x8b030084u,  // ADD X4,X4,#1 or X3
                s.overwrite ? 0xf10004a5u : 0xd10004a5u,  // SUBS or SUB X5,X5,#1
                s.overwrite ? 0x54ffff41u : 0xb5ffff45u, 0xd4000001});  // B.NE or CBNZ X5,loop, then SVC
            const auto run = [&](unsigned n) {
                jit.SetRegister(0, reinterpret_cast<std::uintptr_t>(data.data()));
                jit.SetRegister(1, 4);
                jit.SetRegister(2, 12);
                jit.SetRegister(4, 0);
                jit.SetRegister(5, n);
                jit.SetPC(pc);
                jit.Run();
            };
            run(256);
            const auto start = std::chrono::steady_clock::now();
            run(count);
            ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / count;
            const auto flags = s.overwrite ? 0x60000000u : (s.control || data.back() >= 4)
                ? subtract_flags(data.back(), 12, s.wide ? 64 : 32) : 0x20000000u;
            if (jit.GetRegister(4) != matches || jit.GetRegister(5) != 0 || jit.GetPstate() != flags)
                throw std::runtime_error(std::string("range check ") + s.name);
        }
        std::sort(samples.begin(), samples.end());
        const auto median = (samples[samples.size() / 2] + samples[samples.size() / 2 - 1]) / 2;
        std::printf("ccmp case=%s iterations=%u layouts=%zu ns=%.3f\n", s.name, count, samples.size(), median);
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        const bool compare = argc == 2 && std::string(argv[1]) == "ccmp";
        if (!compare && argc != 1) throw std::runtime_error("usage: jit_nzcv_lea_test [ccmp]");
        Callbacks callbacks;
        Dynarmic::A64::UserConfig config;
        config.callbacks = &callbacks;
        config.enable_cycle_counting = false;
        config.enable_register_cache = true;
        config.fastmem_pointer = 0;
        config.fastmem_address_space_bits = 64;
        config.silently_mirror_fastmem = false;
        config.check_halt_on_memory_access = true;
        config.code_cache_size = 32 * 1024 * 1024;
        if (compare) {
            config.enable_bounded_halt_polling = config.nzcv_exit_liveness = true;
            config.cold_code_region = config.compact_block_links = config.adjacent_block_links = true;
            config.block_alignment = 1;
        }
        Dynarmic::A64::Jit jit(config);
        callbacks.jit = &jit;
        std::mt19937_64 random(0x4e5a43564c4541);
        constexpr std::array<std::uint64_t, 11> edges = {
            0, 1, 7, 8, 0x7fffffff, 0x80000000, 0xffffffff,
            0x7fffffffffffffff, 0x8000000000000000, 0xfffffffffffffff8, ~std::uint64_t{0}};
        if (compare) {
            conditional_checks(jit, callbacks, edges);
            range_benchmark(jit, callbacks);
            return 0;
        }
        std::uint64_t cases = 0;
        for (unsigned compare_width : {32u, 64u}) {
            for (unsigned cursor_width : {32u, 64u}) {
                for (bool sub : {false, true}) {
                    for (unsigned cursor : {7u, 8u}) { // uncached and cached guest registers
                        for (bool clobber : {false, true}) {
                            for (unsigned cc = 0; cc != 16; ++cc) {
                                callbacks.words = {
                                    compare_width == 32 ? 0x6b01001fu : 0xeb01001fu, // CMP w/x0, w/x1
                                    (cursor_width == 32 ? 0x11000000u : 0x91000000u) |
                                        (sub ? 0x40000000u : 0u) | (8u << 10) | (cursor << 5) | cursor};
                                if (clobber) callbacks.words.push_back(0x0a0a0129); // AND w9,w9,w10: changes host flags only
                                callbacks.words.insert(callbacks.words.end(), {
                                    0x54000060u | cc, // B.cond +12
                                    0xd2800002, 0xd65f03c0, // MOV x2,0; RET
                                    0xd2800022, 0xd65f03c0}); // MOV x2,1; RET
                                jit.ClearCache();
                                for (unsigned i = 0; i != edges.size() * edges.size() + 256; ++i) {
                                    std::array<std::uint64_t, 31> expected;
                                    for (auto& r : expected) r = random();
                                    if (i < edges.size() * edges.size()) {
                                        expected[0] = edges[i / edges.size()];
                                        expected[1] = edges[i % edges.size()];
                                        expected[cursor] = edges[(i + cc) % edges.size()];
                                    }
                                    expected[30] = exit_pc;
                                    for (unsigned r = 0; r != expected.size(); ++r) jit.SetRegister(r, expected[r]);
                                    jit.SetSP(0x400000);
                                    jit.SetPC(entry);
                                    jit.SetPstate((random() & 15) << 28);
                                    const std::uint32_t fpcr = (i & 3) << 22;
                                    jit.SetFpcr(fpcr);
                                    const auto flags = subtract_flags(expected[0], expected[1], compare_width);
                                    expected[2] = condition(cc, flags);
                                    expected[cursor] = sub ? expected[cursor] - 8 : expected[cursor] + 8;
                                    if (cursor_width == 32) expected[cursor] &= 0xffffffff;
                                    if (clobber) expected[9] = std::uint32_t(expected[9]) & std::uint32_t(expected[10]);
                                    jit.Run();
                                    for (unsigned r = 0; r != expected.size(); ++r) {
                                        if (jit.GetRegister(r) != expected[r]) {
                                            std::cerr << "cc=" << cc << " compare=" << compare_width << " cursor=" << cursor_width
                                                      << " sub=" << sub << " clobber=" << clobber << " r=" << r << " case=" << i << '\n';
                                            throw std::runtime_error("register differs from arithmetic oracle");
                                        }
                                    }
                                    if (jit.GetPstate() != flags || jit.GetSP() != 0x400000 ||
                                        jit.GetPC() != exit_pc + 4 || jit.GetFpcr() != fpcr)
                                        throw std::runtime_error("architectural state differs from arithmetic oracle");
                                    ++cases;
                                }
                            }
                        }
                    }
                }
            }
        }
        std::cout << cases << " cases match independent NZCV and condition oracles\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
