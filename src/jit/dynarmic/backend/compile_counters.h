// SPDX-FileCopyrightText: Copyright 2026 Venture contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace Dynarmic::Backend {

// Keep independent JIT workers from contending for the same cache line on
// every block. Readers fold these counters only when collecting a report.
// Slots outlive the workers and remain atomic when a slot is reused.
struct alignas(64) CompileCounters {
    std::atomic<std::uint64_t> blocks{}, compile_ns{};
    std::atomic<std::uint64_t> captured{};
    std::atomic<long long> install_ns{}, install_count{}, translate_ns{}, translate_count{};
};

inline constinit std::array<CompileCounters, 64> compile_counters{};

inline CompileCounters& LocalCompileCounters() noexcept {
    static std::atomic<unsigned> next{};
    thread_local const auto slot = next.fetch_add(1, std::memory_order_relaxed) % compile_counters.size();
    return compile_counters[slot];
}

}  // namespace Dynarmic::Backend
