#pragma once
// What the runtime's Dynarmic glue needs from the host architecture's backend:
// the JIT state layout handed to callbacks, and the portable block format of
// the persistent block cache (cpu/portable_cache.cpp). One build carries one
// backend, chosen by the host architecture (src/jit/CMakeLists.txt).
#include <array>
#include <cstdint>
#if defined(__linux__) && defined(__x86_64__)
#include <cpuid.h>
#endif

#if defined(__x86_64__) || defined(_M_X64)
#include <dynarmic/backend/x64/a32_jitstate.h>
#include <dynarmic/backend/x64/a64_jitstate.h>
#include <dynarmic/backend/x64/portable_block.h>
#define VENTURE_JIT_PORTABLE_BLOCKS 1
namespace venture::jit_backend {
using A64State = Dynarmic::Backend::X64::A64JitState;
using A32State = Dynarmic::Backend::X64::A32JitState;
namespace portable = Dynarmic::Backend::X64;
inline const std::array<std::uint64_t, 31>& registers(const A64State& state) { return state.reg; }
inline std::uint64_t* registers(A64State& state) { return state.reg.data(); }
inline std::uint32_t* registers(A32State& state) { return state.Reg.data(); }
inline std::uint32_t pstate(const A64State& state) { return state.GetPstate(); }
}  // namespace venture::jit_backend
#elif defined(__aarch64__) || defined(_M_ARM64)
#include <dynarmic/backend/arm64/a32_jitstate.h>
#include <dynarmic/backend/arm64/a64_jitstate.h>
// The arm64 backend has no portable block format yet: no persistent block cache
// and no background translation; blocks are translated when first reached.
#define VENTURE_JIT_PORTABLE_BLOCKS 0
namespace venture::jit_backend {
using A64State = Dynarmic::Backend::Arm64::A64JitState;
using A32State = Dynarmic::Backend::Arm64::A32JitState;
inline const std::array<std::uint64_t, 31>& registers(const A64State& state) { return state.reg; }
inline std::uint64_t* registers(A64State& state) { return state.reg.data(); }
inline std::uint32_t* registers(A32State& state) { return state.regs.data(); }
inline std::uint32_t pstate(const A64State& state) { return state.cpsr_nzcv; }
}  // namespace venture::jit_backend
#else
#error "Venture's JIT has no backend for this host architecture"
#endif

namespace venture::jit_backend {
#if defined(__linux__) && defined(__x86_64__)
// CPUID.0 vendor in EBX, EDX, ECX order and CPUID.1 EAX with only the
// stepping masked out. Family 19h also includes Zen 3 and Zen 4c.
constexpr bool inline_rsb_model(unsigned b, unsigned d, unsigned c, unsigned signature) {
  if (b != signature_AMD_ebx || d != signature_AMD_edx || c != signature_AMD_ecx) return false;
  switch (signature & ~0xfu) {
  case 0x00a10f10u:  // Family 19h, model 11h (Genoa)
  case 0x00a60f10u:  // Family 19h, model 61h (Raphael)
    return true;
  default:
    return false;
  }
}
#endif

inline bool prefer_inline_rsb_pop() {
#if defined(__linux__) && defined(__x86_64__)
  static const bool use_inline = [] {
    unsigned max_leaf, b, c, d, signature, ebx, ecx, edx;
    return __get_cpuid(0, &max_leaf, &b, &c, &d) && max_leaf >= 1 &&
           __get_cpuid(1, &signature, &ebx, &ecx, &edx) && inline_rsb_model(b, d, c, signature);
  }();
  return use_inline;
#else
  return false;
#endif
}
}  // namespace venture::jit_backend
