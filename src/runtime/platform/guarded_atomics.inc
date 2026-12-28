#include "platform/guarded_strings.h"

// Fault-contained atomics shared by the Win32 and Linux platform layers: x86-64
// (include after defining VENTURE_A0..VENTURE_A3 as the first four integer
// argument registers of the host ABI, AT&T names, e.g. "%rcx") and AArch64
// (AAPCS64, below).
//
// Except for x86 CAS16, these are frameless leaves. Each x86 atomic accesses its target with
// one instruction. x86 faults are precise, so a failed atomic leaves memory and the
// caller's `old` untouched; the platform fault handler moves RIP from anywhere
// in [venture_guarded_begin, venture_guarded_fault) to venture_guarded_fault, which returns
// false through the return address still on top of the stack.
//
//   bool venture_guarded_add<N>(void* p, uint64_t value, uint64_t* old);     lock xadd
//   bool venture_guarded_xchg<N>(void* p, uint64_t value, uint64_t* old);    xchg (implicitly locked)
//   bool venture_guarded_cas<N>(void* p, uint64_t expected, uint64_t desired, uint64_t* old);
//   bool venture_guarded_load32(const void* p, uint32_t* out);
//   bool venture_guarded_read(void* dst, const void* src, size_t n);       one load for n = 1, 2, 4, 8
// LOCK CMPXCHG leaves memory unchanged when the comparison fails (Intel SDM
// Vol. 2A CMPXCHG); RAX then holds the current value, so `old` is correct in
// both cases. r11 is volatile in both the Microsoft x64 and System V ABIs.
// Keep the existing bool ABI and tail calls for guarded accesses. On Linux
// emit the same leaf a second time for libc, with a two-word fault result.
// Its separate PC range distinguishes callers without touching any argument.
// Keep both copies aligned to avoid splitting the hot path across cache lines.
#define VENTURE_GUARDED_READ_ENTRY ".globl venture_guarded_read\nventure_guarded_read:\n"
#if defined(__linux__)
#define VENTURE_GUARDED_READ_BEGIN ".macro venture_read_body\n"
#define VENTURE_GUARDED_READ_END \
  ".endm\n.p2align 6\n" VENTURE_GUARDED_READ_ENTRY "  venture_read_body\n" \
  ".p2align 6\n.globl venture_guarded_transfer\nventure_guarded_transfer:\n  venture_read_body\n" \
  ".purgem venture_read_body\n"
#else
#define VENTURE_GUARDED_READ_BEGIN VENTURE_GUARDED_READ_ENTRY
#define VENTURE_GUARDED_READ_END
#endif

#if defined(__aarch64__)
// AArch64: exclusive load/store loops (every ARMv8 core has them). Faults are
// precise: a faulting LDAXR or STLXR stores nothing, and `old` is written only
// after the store succeeded. A CAS whose comparison fails stores the value it
// read back, so it needs write access exactly as x86's LOCK CMPXCHG does.
// x9-x11 are temporaries in AAPCS64.
#define VENTURE_GUARDED_A64_RMW(name, ldx, stx, reg, op) \
  ".globl " name "\n" name ":\n1:\n  " ldx " " reg "9, [x0]\n  " op "\n  " stx " w11, " reg "10, [x0]\n" \
  "  cbnz w11, 1b\n  str x9, [x2]\n  mov w0, #1\n  ret\n"
#define VENTURE_GUARDED_A64_CAS(name, ldx, stx, reg, cmp) \
  ".globl " name "\n" name ":\n1:\n  " ldx " " reg "9, [x0]\n  " cmp "\n  csel x10, x2, x9, eq\n" \
  "  " stx " w11, " reg "10, [x0]\n  cbnz w11, 1b\n  str x9, [x3]\n  mov w0, #1\n  ret\n"
asm(".text\n.p2align 4\n.globl venture_guarded_begin\nventure_guarded_begin:\n"
    VENTURE_GUARDED_A64_RMW("venture_guarded_add1", "ldaxrb", "stlxrb", "w", "add w10, w9, w1")
    VENTURE_GUARDED_A64_RMW("venture_guarded_add2", "ldaxrh", "stlxrh", "w", "add w10, w9, w1")
    VENTURE_GUARDED_A64_RMW("venture_guarded_add4", "ldaxr", "stlxr", "w", "add w10, w9, w1")
    VENTURE_GUARDED_A64_RMW("venture_guarded_add8", "ldaxr", "stlxr", "x", "add x10, x9, x1")
    VENTURE_GUARDED_A64_RMW("venture_guarded_xchg1", "ldaxrb", "stlxrb", "w", "mov w10, w1")
    VENTURE_GUARDED_A64_RMW("venture_guarded_xchg2", "ldaxrh", "stlxrh", "w", "mov w10, w1")
    VENTURE_GUARDED_A64_RMW("venture_guarded_xchg4", "ldaxr", "stlxr", "w", "mov w10, w1")
    VENTURE_GUARDED_A64_RMW("venture_guarded_xchg8", "ldaxr", "stlxr", "x", "mov x10, x1")
    VENTURE_GUARDED_A64_CAS("venture_guarded_cas1", "ldaxrb", "stlxrb", "w", "cmp x9, x1")
    VENTURE_GUARDED_A64_CAS("venture_guarded_cas2", "ldaxrh", "stlxrh", "w", "cmp x9, x1")
    VENTURE_GUARDED_A64_CAS("venture_guarded_cas4", "ldaxr", "stlxr", "w", "cmp x9, x1")
    VENTURE_GUARDED_A64_CAS("venture_guarded_cas8", "ldaxr", "stlxr", "x", "cmp x9, x1")
    // A successful store-exclusive validates both halves of the load.
    // Even a mismatch writes back the observed pair before publishing it.
    ".globl venture_guarded_cas16\nventure_guarded_cas16:\n"
    "  ldp x4, x5, [x1]\n  ldp x6, x7, [x2]\n"
    "1:\n  ldaxp x8, x9, [x0]\n  cmp x8, x4\n  ccmp x9, x5, #0, eq\n"
    "  csel x10, x6, x8, eq\n  csel x11, x7, x9, eq\n"
    "  stlxp w12, x10, x11, [x0]\n  cbnz w12, 1b\n"
    "  stp x8, x9, [x3]\n  mov w0, #1\n  ret\n"
    ".globl venture_guarded_load32\nventure_guarded_load32:\n  ldr w9, [x0]\n  str w9, [x1]\n  mov w0, #1\n  ret\n"
    ".p2align 4\n.globl venture_guarded_load_words\nventure_guarded_load_words:\n"
    "1:\n  ldr w9, [x0], #4\n  str w9, [x1], #4\n  subs x2, x2, #1\n  b.ne 1b\n  mov w0, #1\n  ret\n"
    // One-based byte position, negative for a nonmatching NUL, n+1
    // for exhaustion and zero on a fault. Read each vector only once.
    ".p2align 4\n.globl venture_guarded_string\nventure_guarded_string:\n"
    "  mov x9, #0\n  and w2, w2, #255\n  cmp x1, #16\n  b.lo 3f\n  dup v0.16b, w2\n"
    "1:\n  ldr q1, [x0, x9]\n  cmeq v2.16b, v1.16b, v0.16b\n"
    "  cmeq v3.16b, v1.16b, #0\n  orr v3.16b, v3.16b, v2.16b\n"
    // Each comparison contributes four bits. Find the first set nibble.
    "  shrn v3.8b, v3.8h, #4\n  fmov x10, d3\n  cbnz x10, 2f\n"
    "  add x9, x9, #16\n  sub x1, x1, #16\n  cmp x1, #16\n  b.hs 1b\n  b 3f\n"
    "2:\n  rbit x10, x10\n  clz x10, x10\n  shrn v2.8b, v2.8h, #4\n  fmov x11, d2\n"
    "  lsr x11, x11, x10\n  add x9, x9, x10, lsr #2\n  add x9, x9, #1\n"
    "  tst x11, #1\n  cneg x0, x9, eq\n  ret\n"
    "3:\n  cbz x1, 5f\n"
    "4:\n  ldrb w10, [x0, x9]\n  add x9, x9, #1\n  cmp w10, w2\n  b.eq 6f\n"
    "  cbz w10, 7f\n  subs x1, x1, #1\n  b.ne 4b\n"
    "5:\n  add x9, x9, #1\n6:\n  mov x0, x9\n  ret\n7:\n  neg x0, x9\n  ret\n"
    // venture_guarded_read(dst, src, n): as on x86-64, eight-byte words, then
    // bytes; a 1, 2, 4 or 8-byte read is one load of that width.
    VENTURE_GUARDED_READ_BEGIN
    "  cmp x2, #4\n  b.eq 5f\n  cmp x2, #2\n  b.eq 6f\n  cmp x2, #8\n  b.lo 2f\n"
    "1:\n  ldr x9, [x1], #8\n  str x9, [x0], #8\n  sub x2, x2, #8\n  cmp x2, #8\n  b.hs 1b\n"
    "2:\n  cbz x2, 4f\n"
    "3:\n  ldrb w9, [x1], #1\n  strb w9, [x0], #1\n  subs x2, x2, #1\n  b.ne 3b\n"
    "4:\n  mov w0, #1\n  ret\n"
    "5:\n  ldr w9, [x1]\n  str w9, [x0]\n  b 4b\n"
    "6:\n  ldrh w9, [x1]\n  strh w9, [x0]\n  b 4b\n"
    VENTURE_GUARDED_READ_END
    ".globl venture_guarded_fault\nventure_guarded_fault:\n  mov w0, #0\n  ret\n");
#undef VENTURE_GUARDED_A64_CAS
#undef VENTURE_GUARDED_A64_RMW
#else
// CMPXCHG16B needs RBX, a nonvolatile register in both ABIs. Only
// the locked instruction touches guest memory. Redirect that exact PC
// to an epilogue which restores RBX and leaves the host output alone.
asm(".text\n.p2align 4\n.globl venture_guarded_cas16\n"
#if defined(_WIN32)
    ".seh_proc venture_guarded_cas16\n"
    "venture_guarded_cas16:\n  pushq %rbx\n  .seh_pushreg %rbx\n  .seh_endprologue\n"
#else
    "venture_guarded_cas16:\n  .cfi_startproc\n  pushq %rbx\n"
    "  .cfi_adjust_cfa_offset 8\n  .cfi_offset %rbx, -16\n"
#endif
    "  movq " VENTURE_A0 ", %r10\n  movq " VENTURE_A3 ", %r11\n"
    "  movq (" VENTURE_A2 "), %rbx\n  movq 8(" VENTURE_A2 "), %rcx\n"
    "  movq (" VENTURE_A1 "), %rax\n  movq 8(" VENTURE_A1 "), %rdx\n"
    ".globl venture_cas16_access\nventure_cas16_access:\n  lock cmpxchg16b (%r10)\n"
    "  movq %rax, (%r11)\n  movq %rdx, 8(%r11)\n  movl $1, %eax\n  jmp 1f\n"
    ".globl venture_cas16_fault\nventure_cas16_fault:\n  xorl %eax, %eax\n"
    "1:\n  popq %rbx\n"
#if defined(_WIN32)
    "  ret\n  .seh_endproc\n"
#else
    "  .cfi_restore %rbx\n  .cfi_adjust_cfa_offset -8\n  ret\n  .cfi_endproc\n"
#endif
);
#define VENTURE_GUARDED_OP(name, body, widen, out) \
  ".globl " name "\n" name ":\n" body "\n" widen "\n  movq %rax, (" out ")\n  movl $1, %eax\n  ret\n"
#define VENTURE_GUARDED_RMW(name, insn, reg, widen) \
  VENTURE_GUARDED_OP(name, "  movq " VENTURE_A1 ", %rax\n  " insn " " reg ", (" VENTURE_A0 ")", widen, VENTURE_A2)
#define VENTURE_GUARDED_CAS(name, insn, reg, widen) \
  VENTURE_GUARDED_OP(name, "  movq " VENTURE_A2 ", %r11\n  movq " VENTURE_A1 ", %rax\n  lock " insn " " reg ", (" VENTURE_A0 ")", widen, VENTURE_A3)

asm(".text\n.p2align 4\n.globl venture_guarded_begin\nventure_guarded_begin:\n"
    VENTURE_GUARDED_RMW("venture_guarded_add1", "lock xaddb", "%al", "  movzbl %al, %eax")
    VENTURE_GUARDED_RMW("venture_guarded_add2", "lock xaddw", "%ax", "  movzwl %ax, %eax")
    VENTURE_GUARDED_RMW("venture_guarded_add4", "lock xaddl", "%eax", "  movl %eax, %eax")
    VENTURE_GUARDED_RMW("venture_guarded_add8", "lock xaddq", "%rax", "")
    VENTURE_GUARDED_RMW("venture_guarded_xchg1", "xchgb", "%al", "  movzbl %al, %eax")
    VENTURE_GUARDED_RMW("venture_guarded_xchg2", "xchgw", "%ax", "  movzwl %ax, %eax")
    VENTURE_GUARDED_RMW("venture_guarded_xchg4", "xchgl", "%eax", "  movl %eax, %eax")
    VENTURE_GUARDED_RMW("venture_guarded_xchg8", "xchgq", "%rax", "")
    VENTURE_GUARDED_CAS("venture_guarded_cas1", "cmpxchgb", "%r11b", "  movzbl %al, %eax")
    VENTURE_GUARDED_CAS("venture_guarded_cas2", "cmpxchgw", "%r11w", "  movzwl %ax, %eax")
    VENTURE_GUARDED_CAS("venture_guarded_cas4", "cmpxchgl", "%r11d", "  movl %eax, %eax")
    VENTURE_GUARDED_CAS("venture_guarded_cas8", "cmpxchgq", "%r11", "")
    ".globl venture_guarded_load32\nventure_guarded_load32:\n  movl (" VENTURE_A0 "), %eax\n  movl %eax, (" VENTURE_A1 ")\n"
    "  movl $1, %eax\n  ret\n"
    ".p2align 4\n.globl venture_guarded_load_words\nventure_guarded_load_words:\n"
    "  xorl %eax, %eax\n"
    "1:\n  movl (" VENTURE_A0 ",%rax,4), %r10d\n  movl %r10d, (" VENTURE_A1 ",%rax,4)\n"
    "  incq %rax\n  cmpq " VENTURE_A2 ", %rax\n  jb 1b\n  movl $1, %eax\n  ret\n"
    // Return a one-based offset. A negative value means NUL before a
    // match, n+1 means no stop and zero is the guarded fault return.
    // Only load whole vectors inside this page and handle its tail by byte.
    ".p2align 4\n.globl venture_guarded_string\nventure_guarded_string:\n"
    "  xorl %eax, %eax\n  movq " VENTURE_A2 ", %r9\n"
    "  cmpq $16, " VENTURE_A1 "\n  jb 3f\n"
    "  movq %r9, %xmm0\n  punpcklqdq %xmm0, %xmm0\n  pxor %xmm1, %xmm1\n"
    // For NUL-only scans, test four vectors as a group. A zero anywhere
    // survives the unsigned minima. Locate it in the saved inputs.
    "  testb %r9b, %r9b\n  jnz 1f\n  cmpq $64, " VENTURE_A1 "\n  jb 1f\n"
    "8:\n  movdqu (" VENTURE_A0 ",%rax), %xmm2\n  movdqu 16(" VENTURE_A0 ",%rax), %xmm3\n"
    "  movdqu 32(" VENTURE_A0 ",%rax), %xmm4\n  movdqu 48(" VENTURE_A0 ",%rax), %xmm5\n"
    "  movdqa %xmm2, %xmm0\n  pminub %xmm3, %xmm0\n  pminub %xmm4, %xmm0\n  pminub %xmm5, %xmm0\n"
    "  pcmpeqb %xmm1, %xmm0\n  pmovmskb %xmm0, %r10d\n  testl %r10d, %r10d\n  jnz 9f\n"
    "  addq $64, %rax\n  subq $64, " VENTURE_A1 "\n  cmpq $64, " VENTURE_A1 "\n  jae 8b\n"
    "  cmpq $16, " VENTURE_A1 "\n  jb 3f\n  jmp 1f\n"
    "9:\n  pcmpeqb %xmm1, %xmm2\n  pmovmskb %xmm2, %r10d\n  testl %r10d, %r10d\n  jnz 10f\n"
    "  addq $16, %rax\n  pcmpeqb %xmm1, %xmm3\n  pmovmskb %xmm3, %r10d\n  testl %r10d, %r10d\n  jnz 10f\n"
    "  addq $16, %rax\n  pcmpeqb %xmm1, %xmm4\n  pmovmskb %xmm4, %r10d\n  testl %r10d, %r10d\n  jnz 10f\n"
    "  addq $16, %rax\n  pcmpeqb %xmm1, %xmm5\n  pmovmskb %xmm5, %r10d\n"
    "10:\n  bsfl %r10d, %r10d\n  leaq 1(%rax,%r10), %rax\n  ret\n"
    "1:\n  movdqu (" VENTURE_A0 ",%rax), %xmm2\n  movdqa %xmm2, %xmm3\n"
    "  pcmpeqb %xmm0, %xmm2\n  pcmpeqb %xmm1, %xmm3\n  por %xmm2, %xmm3\n"
    "  pmovmskb %xmm3, %r10d\n  testl %r10d, %r10d\n  jnz 2f\n"
    "  addq $16, %rax\n  subq $16, " VENTURE_A1 "\n  cmpq $16, " VENTURE_A1 "\n  jae 1b\n  jmp 3f\n"
    // Test the match mask at the first stop so the byte is never read twice.
    "2:\n  bsfl %r10d, %r10d\n  pmovmskb %xmm2, %r11d\n  leaq 1(%rax,%r10), %rax\n"
    "  btl %r10d, %r11d\n  jc 6f\n  negq %rax\n  ret\n"
    "3:\n  testq " VENTURE_A1 ", " VENTURE_A1 "\n  jz 5f\n"
    "4:\n  movzbl (" VENTURE_A0 ",%rax), %r10d\n  incq %rax\n"
    "  cmpb %r9b, %r10b\n  je 6f\n  testl %r10d, %r10d\n  jz 7f\n"
    "  decq " VENTURE_A1 "\n  jnz 4b\n"
    "5:\n  incq %rax\n6:\n  ret\n7:\n  negq %rax\n  ret\n"
    // Frameless in both ABIs: SSE2 and only volatile registers. Copy whole
    // cache lines, then whole vectors, without touching a byte outside the
    // requested range. A later fault can leave an already copied prefix.
    ".p2align 4\n" VENTURE_GUARDED_READ_BEGIN
    "  cmpq $16, " VENTURE_A2 "\n  jb 4f\n  cmpq $64, " VENTURE_A2 "\n  jb 2f\n"
    "1:\n  movdqu (" VENTURE_A1 "), %xmm0\n  movdqu 16(" VENTURE_A1 "), %xmm1\n"
    "  movdqu 32(" VENTURE_A1 "), %xmm2\n  movdqu 48(" VENTURE_A1 "), %xmm3\n"
    "  movdqu %xmm0, (" VENTURE_A0 ")\n  movdqu %xmm1, 16(" VENTURE_A0 ")\n"
    "  movdqu %xmm2, 32(" VENTURE_A0 ")\n  movdqu %xmm3, 48(" VENTURE_A0 ")\n"
    "  addq $64, " VENTURE_A1 "\n  addq $64, " VENTURE_A0 "\n  subq $64, " VENTURE_A2 "\n  jz 8f\n"
    "  cmpq $64, " VENTURE_A2 "\n  jae 1b\n"
    "2:\n  cmpq $16, " VENTURE_A2 "\n  jb 4f\n"
    "3:\n  movdqu (" VENTURE_A1 "), %xmm0\n  movdqu %xmm0, (" VENTURE_A0 ")\n"
    "  addq $16, " VENTURE_A1 "\n  addq $16, " VENTURE_A0 "\n  subq $16, " VENTURE_A2 "\n  jz 8f\n"
    "  cmpq $16, " VENTURE_A2 "\n  jae 3b\n"
    // A 1, 2, 4 or 8-byte copy still uses one load and one store of that
    // width for naturally aligned guest atomics (ARMv8 B2.2.1).
    "4:\n  testq $8, " VENTURE_A2 "\n  jz 5f\n"
    "  movq (" VENTURE_A1 "), %rax\n  movq %rax, (" VENTURE_A0 ")\n"
    "  addq $8, " VENTURE_A1 "\n  addq $8, " VENTURE_A0 "\n"
    "5:\n  testq $4, " VENTURE_A2 "\n  jz 6f\n"
    "  movl (" VENTURE_A1 "), %eax\n  movl %eax, (" VENTURE_A0 ")\n"
    "  addq $4, " VENTURE_A1 "\n  addq $4, " VENTURE_A0 "\n"
    "6:\n  testq $2, " VENTURE_A2 "\n  jz 7f\n"
    "  movw (" VENTURE_A1 "), %ax\n  movw %ax, (" VENTURE_A0 ")\n"
    "  addq $2, " VENTURE_A1 "\n  addq $2, " VENTURE_A0 "\n"
    "7:\n  testq $1, " VENTURE_A2 "\n  jz 8f\n"
    "  movb (" VENTURE_A1 "), %al\n  movb %al, (" VENTURE_A0 ")\n"
    "8:\n  movl $1, %eax\n  ret\n"
    VENTURE_GUARDED_READ_END
    ".globl venture_guarded_fault\nventure_guarded_fault:\n  xorl %eax, %eax\n  ret\n");
#undef VENTURE_GUARDED_CAS
#undef VENTURE_GUARDED_RMW
#undef VENTURE_GUARDED_OP
#endif

#undef VENTURE_GUARDED_READ_BEGIN
#undef VENTURE_GUARDED_READ_END
#undef VENTURE_GUARDED_READ_ENTRY

extern "C" {
extern const char venture_guarded_begin[], venture_guarded_fault[];
#if defined(__x86_64__)
extern const char venture_cas16_access[], venture_cas16_fault[];
#endif
bool venture_guarded_cas16(void*, const std::uint64_t*, const std::uint64_t*, std::uint64_t*);
bool venture_guarded_add1(void*, std::uint64_t, std::uint64_t*);
bool venture_guarded_add2(void*, std::uint64_t, std::uint64_t*);
bool venture_guarded_add4(void*, std::uint64_t, std::uint64_t*);
bool venture_guarded_add8(void*, std::uint64_t, std::uint64_t*);
bool venture_guarded_xchg1(void*, std::uint64_t, std::uint64_t*);
bool venture_guarded_xchg2(void*, std::uint64_t, std::uint64_t*);
bool venture_guarded_xchg4(void*, std::uint64_t, std::uint64_t*);
bool venture_guarded_xchg8(void*, std::uint64_t, std::uint64_t*);
bool venture_guarded_cas1(void*, std::uint64_t, std::uint64_t, std::uint64_t*);
bool venture_guarded_cas2(void*, std::uint64_t, std::uint64_t, std::uint64_t*);
bool venture_guarded_cas4(void*, std::uint64_t, std::uint64_t, std::uint64_t*);
bool venture_guarded_cas8(void*, std::uint64_t, std::uint64_t, std::uint64_t*);
bool venture_guarded_load32(const void*, std::uint32_t*);
bool venture_guarded_load_words(const void*, std::uint32_t*, std::size_t);
bool venture_guarded_read(void*, const void*, std::size_t);
std::int64_t venture_guarded_string(const void*, std::size_t, std::uint64_t);
#if defined(__linux__)
// Success sets the first word to one. For faults the Linux signal handler
// sets both words (RAX/RDX or X0/X1) and resumes at the leaf's bare ret.
struct GuardedReadResult {
  std::uintptr_t status, address;
  static constexpr std::uintptr_t bus = 2;
  operator bool() const { return status == 1; }
};
asm(".text\n.p2align 2\n.globl venture_guarded_resume\nventure_guarded_resume:\n  ret\n");
extern const char venture_guarded_resume[];
GuardedReadResult venture_guarded_transfer(void*, const void*, std::size_t);
#endif
}

namespace venture::platform {
namespace {
const char* guarded_recovery(std::uintptr_t ip) {
#if defined(__x86_64__)
  if (ip == reinterpret_cast<std::uintptr_t>(venture_cas16_access)) return venture_cas16_fault;
#endif
  if (ip >= reinterpret_cast<std::uintptr_t>(venture_guarded_begin) &&
      ip < reinterpret_cast<std::uintptr_t>(venture_guarded_fault)) return venture_guarded_fault;
  return nullptr;
}
bool guarded_access_ready();  // the platform fault handler is installed
}
bool compare_exchange_pair(GuestAddr address, const AtomicPair& expected, const AtomicPair& desired,
                           AtomicPair& old) {
  return !(address & 15) && guarded_access_ready() &&
         venture_guarded_cas16(g2h(address), expected.data(), desired.data(), old.data());
}
bool atomic_rmw(GuestAddr address, unsigned size, AtomicRmw op, std::uint64_t value,
                std::uint64_t desired, std::uint64_t& old) {
  if ((size != 1 && size != 2 && size != 4 && size != 8) || (address & (size - 1)) || !guarded_access_ready())
    return false;
  using Rmw = bool (*)(void*, std::uint64_t, std::uint64_t*);
  using Cas = bool (*)(void*, std::uint64_t, std::uint64_t, std::uint64_t*);
  static constexpr Rmw add[]{venture_guarded_add1, venture_guarded_add2, venture_guarded_add4, venture_guarded_add8};
  static constexpr Rmw exchange[]{venture_guarded_xchg1, venture_guarded_xchg2, venture_guarded_xchg4, venture_guarded_xchg8};
  static constexpr Cas cas[]{venture_guarded_cas1, venture_guarded_cas2, venture_guarded_cas4, venture_guarded_cas8};
  const auto index = size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3;
  const auto mask = size == 8 ? ~0ull : (1ull << (size * 8)) - 1;
  auto* target = g2h(address);
  switch (op) {
    case AtomicRmw::add: return add[index](target, value & mask, &old);
    case AtomicRmw::exchange: return exchange[index](target, value & mask, &old);
    case AtomicRmw::compare_exchange: return cas[index](target, value & mask, desired & mask, &old);
  }
  return false;
}
StringScan guarded_string(GuestAddr address, std::size_t count, unsigned char needle) {
  const auto left = kGuestPageSize - (address & (kGuestPageSize - 1));
  if (count > left || address + count < address || !guarded_access_ready()) return {};
  const auto result = venture_guarded_string(g2h(address), count, needle * 0x0101010101010101ull);
  if (!result) return {};
  const auto offset = std::uint32_t((result < 0 ? -result : result) - 1);
  return {offset, result > 0 && offset < count, true};
}
bool guarded_load32(GuestAddr address, std::uint32_t& value) {
  return !(address & 3) && guarded_access_ready() && venture_guarded_load32(g2h(address), &value);
}
bool guarded_load_words(GuestAddr address, std::uint32_t* out, std::size_t count) {
  if (!count) return true;
  const auto left = kGuestPageSize - (address & (kGuestPageSize - 1));
  return !(address & 3) && count <= left / 4 && guarded_access_ready() &&
         venture_guarded_load_words(g2h(address), out, count);
}
bool guarded_store(GuestAddr address, const void* data, std::size_t size) {
  return address + size >= address && guarded_access_ready() && venture_guarded_read(g2h(address), data, size);
}
namespace {
// A copy that reports a fault on any source byte as false, like the process
// memory system calls, without entering the kernel when it succeeds.
[[maybe_unused]] bool guarded_read(GuestAddr address, void* out, std::size_t size) {
  return address + size >= address && guarded_access_ready() && venture_guarded_read(out, g2h(address), size);
}
}
}  // namespace venture::platform
