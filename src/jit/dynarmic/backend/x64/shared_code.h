// SPDX-FileCopyrightText: Copyright 2026 Venture contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace Dynarmic::Backend::X64 {

// One append-only executable mapping per guest process. A JIT holds the
// pool for as long as any of its local links can reach it. Entry addresses
// never move, even across range invalidation or another CPU's cache clear.
class SharedCode final {
public:
    static constexpr size_t min_body = 192;
    static constexpr size_t max_body = 16 * 1024;
    static constexpr size_t capacity = 16 * 1024 * 1024;

    struct Stats {
        size_t bodies{}, reuses{}, used{}, committed{}, reused_bytes{};
    };

    SharedCode();
    ~SharedCode();
    SharedCode(const SharedCode&) = delete;
    SharedCode& operator=(const SharedCode&) = delete;

    // Count JITs, not shared_ptr owners (the process cache also owns us).
    // A concurrent join or exit only changes the profitability of sharing.
    void Join() noexcept { clients.fetch_add(1, std::memory_order_relaxed); }
    void Leave() noexcept { clients.fetch_sub(1, std::memory_order_relaxed); }
    bool HasPeer() const noexcept { return clients.load(std::memory_order_relaxed) > 1; }

    // Only for a validated, self-contained leaf from the A64 emitter.
    // Returns null on contention, unsupported platforms or allocation failure.
    const void* Intern(std::uint64_t descriptor, std::span<const std::uint8_t> body) noexcept;
    // Contains is used in a sampling signal handler. Resolve runs later,
    // outside the signal handler, and may skip a busy pool.
    bool Contains(std::uintptr_t address) const noexcept;
    std::uint64_t Resolve(std::uintptr_t address) const;
    Stats GetStats() const;

private:
    struct Storage;
    std::unique_ptr<Storage> storage;
    std::atomic<size_t> clients{0};
};

}  // namespace Dynarmic::Backend::X64
