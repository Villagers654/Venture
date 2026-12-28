// SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2018 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "dynarmic/interface/A64/config.h"
#include "dynarmic/interface/halt_reason.h"

namespace Dynarmic {
namespace A64 {

class Jit final {
public:
    explicit Jit(UserConfig conf);
    ~Jit();

    /**
     * Runs the emulated CPU.
     * Cannot be recursively called.
     */
    HaltReason Run();

    /**
     * Step the emulated CPU for one instruction.
     * Cannot be recursively called.
     */
    HaltReason Step();

    /**
     * Clears the code cache of all compiled code.
     * Can be called at any time. Halts execution if called within a callback.
     */
    void ClearCache();

    /**
     * Invalidate the code cache at a range of addresses.
     * @param start_address The starting address of the range to invalidate.
     * @param length The length (in bytes) of the range to invalidate.
     */
    void InvalidateCacheRange(std::uint64_t start_address, std::size_t length);

    /**
     * Reset CPU state to state at startup. Does not clear code cache.
     * Cannot be called from a callback.
     */
    void Reset();

    /**
     * Stops execution in Jit::Run.
     */
    void HaltExecution(HaltReason hr = HaltReason::UserDefined1);

    /**
     * Clears a halt reason from flags.
     * Warning: Only use this if you're sure this won't introduce races.
     */
    void ClearHalt(HaltReason hr = HaltReason::UserDefined1);

    /// Read Stack Pointer
    std::uint64_t GetSP() const;
    /// Modify Stack Pointer
    void SetSP(std::uint64_t value);

    /// Read Program Counter
    std::uint64_t GetPC() const;
    /// Modify Program Counter
    void SetPC(std::uint64_t value);

    /// Read general-purpose register.
    std::uint64_t GetRegister(std::size_t index) const;
    /// Modify general-purpose register.
    void SetRegister(size_t index, std::uint64_t value);

    // Venture: stable locations for a CPU's audited HLE callbacks. These
    // references live as long as the JIT. Use on its owner thread only,
    // when Run is stopped or a known SVC has flushed cached registers.
    struct RegisterView {
        const std::array<std::uint64_t, 31>& x;
        const std::uint64_t& sp;
        std::array<std::uint64_t, 64>& vectors;
    };
    RegisterView BorrowRegisters();

    /// Read all general-purpose registers.
    std::array<std::uint64_t, 31> GetRegisters() const;
    /// Modify all general-purpose registers.
    void SetRegisters(const std::array<std::uint64_t, 31>& value);

    /// Read floating point and SIMD register.
    Vector GetVector(std::size_t index) const;
    /// Modify floating point and SIMD register.
    void SetVector(std::size_t index, Vector value);

    /// Read all floating point and SIMD registers.
    std::array<Vector, 32> GetVectors() const;
    /// Modify all floating point and SIMD registers.
    void SetVectors(const std::array<Vector, 32>& value);

    /// View FPCR.
    std::uint32_t GetFpcr() const;
    /// Modify FPCR.
    void SetFpcr(std::uint32_t value);

    /// View FPSR.
    std::uint32_t GetFpsr() const;
    /// Modify FPSR.
    void SetFpsr(std::uint32_t value);

    /// View PSTATE
    std::uint32_t GetPstate() const;
    /// Modify PSTATE
    void SetPstate(std::uint32_t value);

    /// Clears exclusive state for this core.
    void ClearExclusiveState();

    /**
     * Returns true if Jit::Run was called but hasn't returned yet.
     * i.e.: We're in a callback.
     */
    bool IsExecuting() const;

    /// @brief Disassemble the instructions following the current pc and return
    /// the resulting instructions as a vector of their string representations.
    std::string Disassemble() const;
    const void* CodeCacheBegin() const;
    std::size_t CodeCacheSize() const;
#if defined(__x86_64__) || defined(_M_X64)
    /// Owner thread, outside Run. Hot and cold code allocation windows,
    /// excluding the independent shared pool. Not process resident memory.
    std::size_t CodeCacheCommitted() const;
    /// Precompile for a portable cache worker. Fresh captures need no
    /// executable lookup entry. Use Precompile to warm a running JIT.
    bool PrecompileForCache(std::uint64_t location_descriptor);
#endif
    // Owner-thread only, outside Run/Step. Compile without executing guest code.
    // Returns false while executing or when warming would pressure the cache.
    bool Precompile(std::uint64_t location_descriptor);
    // Owner-thread only, inside a host call made by guest code (the guest is waiting).
    // Never clears or invalidates the cache; false while a halt is pending, when the
    // cache is short of space. Installs only blocks the portable block source holds.
    bool PrecompileIdle(std::uint64_t location_descriptor);
    /// Owner-thread only: sizes the block tables for `count` more blocks, so that
    /// installing them later never rehashes the tables on a busy frame.
    void ReserveBlocks(std::size_t count);

    /// Venture: for each host address, the guest PC of the compiled block whose code holds it
    /// (0: none), for sampling profilers. Only on the thread that runs this JIT, outside Run.
    void ResolveHostAddresses(const std::uintptr_t* addresses, std::uint64_t* pcs, std::size_t count) const;
    /// Lock-free identity observation; never reads live architectural registers.
    std::uint32_t GetProfileCookie() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace A64
}  // namespace Dynarmic
