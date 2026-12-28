#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/hle_runtime.h"
#include "core/process_image.h"
#include "hle/libc/libc_a.h"
#include "hle/libc/abi32.h"
#include "platform/libc_host.h"
#include "platform/low_memory.h"
namespace venture::hle::libc {
namespace {
// Environment belongs to the guest, never to the launcher or host process.
// Retain replaced storage: getenv pointers can be in use on another guest thread.
std::mutex env_mutex;
char* initial_environment[] = {nullptr};
char** environment = initial_environment;
std::vector<std::unique_ptr<char[]>> env_strings;
std::vector<std::unique_ptr<char*[]>> env_arrays;
bool env_match(const char* s, const char* name, std::size_t len) {
  return !std::strncmp(s, name, len) && s[len] == '=';
}
char* getenv_impl(const char* name) {
  if (!name || !*name || std::strchr(name, '=')) return nullptr;
  std::lock_guard lock(env_mutex);
  auto n = std::strlen(name);
  for (auto p = environment; p && *p; ++p)
    if (env_match(*p, name, n)) return *p + n + 1;
  return nullptr;
}
void publish_environment(std::vector<char*> entries) {
  auto p = std::make_unique<char*[]>(entries.size() + 1);
  std::copy(entries.begin(), entries.end(), p.get());
  p[entries.size()] = nullptr;
  auto raw = p.get();
  env_arrays.push_back(std::move(p));
  environment = raw;
}
int unsetenv_impl(const char* name) {
  if (!name || !*name || std::strchr(name, '=')) {
    set_error(err::kEINVAL);
    return -1;
  }
  std::lock_guard lock(env_mutex);
  std::vector<char*> entries;
  auto n = std::strlen(name);
  for (auto p = environment; p && *p; ++p)
    if (!env_match(*p, name, n)) entries.push_back(*p);
  publish_environment(std::move(entries));
  return 0;
}
int putenv_impl(char* text) {
  auto equal = std::strchr(text, '=');
  if (!equal) return unsetenv_impl(text);
  if (equal == text) {
    set_error(err::kEINVAL);
    return -1;
  }
  std::lock_guard lock(env_mutex);
  std::vector<char*> entries;
  auto n = equal - text;
  bool replaced = false;
  for (auto p = environment; p && *p; ++p) {
    if (env_match(*p, text, n)) {
      if (!replaced) entries.push_back(text);
      replaced = true;
    } else
      entries.push_back(*p);
  }
  if (!replaced) entries.push_back(text);
  publish_environment(std::move(entries));
  return 0;
}
int setenv_impl(const char* name, const char* value, int overwrite) {
  if (!name || !*name || std::strchr(name, '=') || !value) {
    set_error(err::kEINVAL);
    return -1;
  }
  std::lock_guard lock(env_mutex);
  auto n = std::strlen(name);
  std::vector<char*> entries;
  bool found = false;
  for (auto p = environment; p && *p; ++p)
    if (env_match(*p, name, n)) found = true;
  if (found && !overwrite) return 0;
  auto s = std::make_unique<char[]>(n + std::strlen(value) + 2);
  std::memcpy(s.get(), name, n);
  s[n] = '=';
  std::strcpy(s.get() + n + 1, value);
  auto raw = s.get();
  env_strings.push_back(std::move(s));
  bool inserted = false;
  for (auto p = environment; p && *p; ++p) {
    if (env_match(*p, name, n)) {
      if (!inserted) entries.push_back(raw);
      inserted = true;
    } else
      entries.push_back(*p);
  }
  if (!inserted) entries.push_back(raw);
  publish_environment(std::move(entries));
  return 0;
}
int clearenv_impl() {
  std::lock_guard lock(env_mutex);
  environment = initial_environment;
  return 0;
}
void arc4random_buf_impl(void* p, std::uint64_t n) {
  if (!platform::secure_random(p, n)) fatal("arc4random: host entropy source failed");
}
std::uint32_t arc4random_impl() {
  std::uint32_t n;
  arc4random_buf_impl(&n, 4);
  return n;
}
std::uint32_t arc4random_uniform_impl(std::uint32_t bound) {
  if (bound < 2) return 0;
  std::uint32_t n, threshold = (0u - bound) % bound;
  do {
    n = arc4random_impl();
  } while (n < threshold);
  return n % bound;
}
int getentropy_impl(void* p, std::uint64_t n) {
  if (n > 256) {
    set_error(err::kEIO);
    return -1;
  }
  if (!platform::secure_random(p, n)) {
    set_error(err::kEIO);
    return -1;
  }
  return 0;
}
// bionic/upstream-netbsd/lib/libc/stdlib/rand_r.c (API 32).
int rand_r_impl(std::uint32_t* state) {
  *state = *state * 1103515245u + 12345u;
  return static_cast<int>(*state & 0x7fffffffu);
}
std::mutex rand_mutex;
// BSD random() shares its state with rand(). The first word records the
// generator type and rear index when switching away from a state buffer.
// Callers supply char arrays, which need not be aligned for word accesses.
constexpr unsigned degrees[] = {1, 7, 15, 31, 63};
constexpr unsigned separations[] = {0, 3, 1, 3, 1};
char default_random_state[128]{};
char* random_state = default_random_state;
unsigned random_type = 3, random_rear = 0;
bool random_seeded = false;
std::uint32_t load_word(const char* p) {
  std::uint32_t v;
  std::memcpy(&v, p, sizeof(v));
  return v;
}
void store_word(char* p, std::uint32_t v) {
  std::memcpy(p, &v, sizeof(v));
}
char* random_word(unsigned i) { return random_state + 4 * (i + 1); }
std::uint32_t random_step() {
  if (!random_type) {
    auto v = (load_word(random_word(0)) * 1103515245u + 12345u) & 0x7fffffffu;
    store_word(random_word(0), v);
    return v;
  }
  auto degree = degrees[random_type];
  auto front = random_word((random_rear + separations[random_type]) % degree);
  auto v = load_word(front) + load_word(random_word(random_rear));
  store_word(front, v);
  random_rear = (random_rear + 1) % degree;
  return v >> 1;
}
void seed_random(std::uint32_t seed) {
  if (!seed) seed = 1;
  store_word(random_word(0), seed);
  std::int64_t word = static_cast<std::int32_t>(seed);
  for (unsigned i = 1; i < degrees[random_type]; ++i) {
    word = 16807 * (word % 127773) - 2836 * (word / 127773);
    if (word < 0) word += 2147483647;
    store_word(random_word(i), static_cast<std::uint32_t>(word));
  }
  random_rear = 0;
  if (random_type)
    for (unsigned i = 0; i < 10 * degrees[random_type]; ++i) random_step();
  random_seeded = true;
}
char* save_random_state() {
  if (!random_seeded) seed_random(1);
  store_word(random_state, 5 * random_rear + random_type);
  return random_state;
}
char* initstate_impl(std::uint32_t seed, char* state, std::uint64_t size) {
  if (!state || size < 8) {
    set_error(err::kEINVAL);
    return nullptr;
  }
  std::lock_guard lock(rand_mutex);
  auto previous = save_random_state();
  random_state = state;
  random_type = size >= 256 ? 4 : size >= 128 ? 3 : size >= 64 ? 2 : size >= 32 ? 1 : 0;
  seed_random(seed);
  store_word(state, random_type);
  return previous;
}
char* setstate_impl(char* state) {
  std::lock_guard lock(rand_mutex);
  auto previous = save_random_state();
  auto header = state ? load_word(state) : UINT32_MAX;
  if (header / 5 >= degrees[header % 5]) {
    set_error(err::kEINVAL);
    return nullptr;
  }
  random_state = state;
  random_type = header % 5;
  random_rear = header / 5;
  return previous;
}
void srand_impl(std::uint32_t seed) {
  std::lock_guard lock(rand_mutex);
  seed_random(seed);
}
int rand_impl() {
  std::lock_guard lock(rand_mutex);
  if (!random_seeded) seed_random(1);
  return static_cast<int>(random_step());
}
std::int64_t random_impl() { return rand_impl(); }
std::mutex rand48_mutex;
std::uint16_t rand48_state[3] = {0x330e, 0xabcd, 0x1234}, rand48_old[3]{};
std::uint64_t rand48_multiplier = 0x5deece66dull;
std::uint16_t rand48_addend = 11;
std::uint64_t step48(std::uint16_t* x) {
  auto n = std::uint64_t(x[0]) | (std::uint64_t(x[1]) << 16) | (std::uint64_t(x[2]) << 32);
  n = (n * rand48_multiplier + rand48_addend) & 0xffffffffffffull;
  x[0] = n;
  x[1] = n >> 16;
  x[2] = n >> 32;
  return n;
}
double erand48_impl(std::uint16_t* x) {
  std::lock_guard lock(rand48_mutex);
  return std::ldexp(static_cast<double>(step48(x)), -48);
}
std::int64_t nrand48_impl(std::uint16_t* x) {
  std::lock_guard lock(rand48_mutex);
  return static_cast<std::int64_t>(step48(x) >> 17);
}
std::int64_t jrand48_impl(std::uint16_t* x) {
  std::lock_guard lock(rand48_mutex);
  return static_cast<std::int32_t>(step48(x) >> 16);
}
double drand48_impl() { return erand48_impl(rand48_state); }
std::int64_t lrand48_impl() { return nrand48_impl(rand48_state); }
std::int64_t mrand48_impl() { return jrand48_impl(rand48_state); }
void srand48_impl(std::int64_t seed) {
  std::lock_guard lock(rand48_mutex);
  rand48_state[0] = 0x330e;
  rand48_state[1] = static_cast<std::uint16_t>(seed);
  rand48_state[2] = static_cast<std::uint16_t>(static_cast<std::uint64_t>(seed) >> 16);
  rand48_multiplier = 0x5deece66dull;
  rand48_addend = 11;
}
std::uint16_t* seed48_impl(const std::uint16_t* x) {
  std::lock_guard lock(rand48_mutex);
  std::copy_n(rand48_state, 3, rand48_old);
  std::copy_n(x, 3, rand48_state);
  rand48_multiplier = 0x5deece66dull;
  rand48_addend = 11;
  return rand48_old;
}
void lcong48_impl(const std::uint16_t* x) {
  std::lock_guard lock(rand48_mutex);
  std::copy_n(x, 3, rand48_state);
  rand48_multiplier = std::uint64_t(x[3]) | (std::uint64_t(x[4]) << 16) | (std::uint64_t(x[5]) << 32);
  rand48_addend = x[6];
}
void qsort_r_impl(CallContext& c, void* base, std::uint64_t count, std::uint64_t size, GuestAddr cmp,
                  GuestAddr user) {
  if (count < 2 || !size) return;
  if (count > UINT64_MAX / size) {
    set_error(err::kEINVAL);
    return;
  }
  auto p = static_cast<unsigned char*>(base);
  auto less = [&](std::uint64_t a, std::uint64_t b) {
    return static_cast<std::int32_t>(c.thread().call(cmp, {h2g(p + a * size), h2g(p + b * size), user})) < 0;
  };
  auto swap = [&](std::uint64_t a, std::uint64_t b) {
    for (std::uint64_t i = 0; i < size; ++i) std::swap(p[a * size + i], p[b * size + i]);
  };
  // In-place heapsort: callbacks always receive addresses of elements in base.
  auto sift = [&](std::uint64_t root, std::uint64_t n) {
    while (root < n / 2) {
      auto child = root * 2 + 1;
      if (child + 1 < n && less(child, child + 1)) ++child;
      if (!less(root, child)) return;
      swap(root, child);
      root = child;
    }
  };
  for (auto i = count / 2; i--;) sift(i, count);
  for (auto n = count; n > 1;) {
    swap(0, --n);
    sift(0, n);
  }
}
// Match qsort_r_impl's heap construction, comparator order and tie handling.
// Keep comparator calls in guest code for aligned records. With checked
// memory each word of each swap crosses the JIT boundary, so switch back
// to the host earlier. Also fall back if the end pointer would wrap.
void register_guest_qsort32(HleLibrary& lib) {
  const auto host = lib.find_symbol("qsort");
  if (!host) return;
  // r4-r7 hold base, heap length, stride and comparator. r10 is the root,
  // r8 the child, [sp] the build cursor. After extracting the maximum r8
  // equals the new heap length, so the shared swap resumes at root zero.
  // r2 is zero at both calls, as in qsort_impl. BLX supports Thumb too.
  const std::array code{
      0xe3510001u, 0x912fff1eu,  // cmp r1,#1 / bxls lr
      0xe3520000u, 0x012fff1eu,  // cmp r2,#0 / bxeq lr
      0xe3500000u, 0x13530000u,  // cmp r0,#0 / cmpne r3,#0
      0x0a00003eu,               // beq host
      0xe180c002u, 0xe31c0003u,  // orr ip,r0,r2 / tst ip,#3
      0x1a00003bu,               // bne host
      platform::a32_identity_fastmem_safe() ? 0xe3520c01u : 0xe3520020u,  // cmp r2,#256 or #32
      0x8a000039u,               // bhi host
      0xe92d4df0u, 0xe0854291u,  // push {r4-r8,r10,r11,lr} / umull r4,r5,r1,r2
      0xe0944000u, 0xe2b55000u,  // adds r4,r4,r0 / adcs r5,r5,#0
      0x1a000033u,               // bne restore
      0xe1a04000u, 0xe1a05001u,  // mov r4,r0 / mov r5,r1
      0xe1a06002u, 0xe1a07003u,  // mov r6,r2 / mov r7,r3
      0xe28db018u, 0xe24dd008u,  // add fp,sp,#24 / sub sp,sp,#8
      0xe1a000a5u,               // lsr r0,r5,#1
      0xe2400001u, 0xe58d0000u,  // build: sub r0,r0,#1 / str r0,[sp]
      0xe1a0a000u,               // mov r10,r0
      0xe15a00a5u, 0x2a00001cu,  // sift: cmp r10,r5,lsr #1 / bhs done
      0xe08a800au, 0xe2888001u,  // add r8,r10,r10 / add r8,r8,#1
      0xe2880001u, 0xe1500005u,  // add r0,r8,#1 / cmp r0,r5
      0x2a000005u,               // bhs parent
      0xe0204698u, 0xe0801006u,  // mla r0,r8,r6,r4 / add r1,r0,r6
      0xe3a02000u, 0xe12fff37u,  // mov r2,#0 / blx r7
      0xe3500000u, 0xb2888001u,  // cmp r0,#0 / addlt r8,r8,#1
      0xe020469au, 0xe0214698u,  // parent: mla r0,r10,r6,r4 / mla r1,r8,r6,r4
      0xe3a02000u, 0xe12fff37u,  // mov r2,#0 / blx r7
      0xe3500000u, 0xaa00000bu,  // cmp r0,#0 / bge done
      0xe020469au, 0xe0214698u,  // swap: mla r0,r10,r6,r4 / mla r1,r8,r6,r4
      0xe1a02006u,               // mov r2,r6
      0xe5903000u, 0xe591c000u,  // word: ldr r3,[r0] / ldr ip,[r1]
      0xe4813004u, 0xe480c004u,  // str r3,[r1],#4 / str ip,[r0],#4
      0xe2522004u, 0x1afffff9u,  // subs r2,r2,#4 / bne word
      0xe1580005u, 0x11a0a008u,  // cmp r8,r5 / movne r10,r8
      0xeaffffe0u,               // b sift
      0xe59d0000u, 0xe3500000u,  // done: ldr r0,[sp] / cmp r0,#0
      0x1affffdau,               // bne build
      0xe3550001u, 0x9a000003u,  // cmp r5,#1 / bls exit
      0xe2455001u, 0xe3a0a000u,  // sub r5,r5,#1 / mov r10,#0
      0xe1a08005u, 0xeaffffeau,  // mov r8,r5 / b swap
      0xe28dd008u, 0xe8bd8df0u,  // exit: add sp,sp,#8 / pop {r4-r8,r10,r11,pc}
      0xe8bd4df0u,               // restore: pop {r4-r8,r10,r11,lr}
      0xe51ff004u,               // host: ldr pc,[pc,#-4]
      static_cast<std::uint32_t>(host)};
  lib.add_function("qsort", code_stub(code, "guest qsort"));
}
void qsort_impl(CallContext& c, void* p, std::uint64_t n, std::uint64_t s, GuestAddr f) {
  qsort_r_impl(c, p, n, s, f, 0);
}
void* bsearch_impl(CallContext& c, const void* key, const void* base, std::uint64_t count, std::uint64_t size,
                   GuestAddr cmp) {
  auto p = static_cast<const char*>(base);
  while (count) {
    auto half = count / 2;
    auto mid = p + half * size;
    auto order = static_cast<std::int32_t>(c.thread().call(cmp, {h2g(key), h2g(mid)}));
    if (!order) return const_cast<char*>(mid);
    if (order < 0)
      count = half;
    else {
      p = mid + size;
      count -= half + 1;
    }
  }
  return nullptr;
}
std::uint64_t getauxval_impl(std::uint64_t type) {
  static auto random = [] {
    std::array<unsigned char, 16> b{};
    arc4random_buf_impl(b.data(), b.size());
    return b;
  }();
  if (std::uint64_t value; process_image::auxval(type, &value)) return value;
  switch (type) {
    case 6:
      return 4096;
    case 16:
      return cpu_backend().info().hwcap;
    case 26:
      return cpu_backend().info().hwcap2;
    case 17:
      return 100;
    case 23:
      return 0;
    case 25:
      return h2g(random.data());
    case 15:
      return h2g("aarch64");
    case 51:
      return 5120;
    case 11:
    case 12:
    case 13:
    case 14:
      return 10000;
    default:
      set_error(err::kENOENT);
      return 0;
  }
}
std::uint64_t getauxval32(std::uint64_t type) {
  // arm64 Linux arch/arm64/include/asm/elf.h: COMPAT_ELF_PLATFORM.
  if (type == 15) return h2g32(low_string("v8l"));
  auto result = getauxval_impl(type);
  if (type == 25) return low_data(std::span(g2h<const std::byte>(result), 16));
  return result;
}
}  // namespace
const char* guest_getenv(const char* name) { return getenv_impl(name); }
int set_environment(std::string_view name, std::string_view value, bool overwrite) {
  if (name.empty() || name.find_first_of("=\0", 0, 2) != name.npos ||
      value.find('\0') != value.npos) return err::kEINVAL;
  try {
    const std::string key(name), text(value);
    const int result = process_config().isa() == GuestIsa::a32
        ? setenv32(key.c_str(), text.c_str(), overwrite)
        : setenv_impl(key.c_str(), text.c_str(), overwrite);
    return result ? *error_location() : 0;
  } catch (const std::bad_alloc&) {
    return err::kENOMEM;
  }
}
void register_stdlib(HleLibrary& lib) {
  extern void register_numeric(HleLibrary&);
  register_numeric(lib);
#define B(n) bind<&n##_impl>(lib, #n)
  if (process_config().isa() == GuestIsa::a32) {
    // initstate returns the previous buffer, including the initial one.
    static GuestStorage initial_state32;
    random_state = g2h<char>(initial_state32.resize(sizeof(default_random_state)));
    // bionic stdlib.h: comparator arguments are two guest pointers and its
    // int result is returned in r0. call()
    // selects the ARM word-call path once when the guest thread attaches.
    abi32::adapt<&qsort_impl>("qsort");
    abi32::adapt<&bsearch_impl>("bsearch");
    extern void register_environment32(HleLibrary&);
    register_environment32(lib);
  } else {
    B(getenv);
    B(setenv);
    B(unsetenv);
    B(putenv);
    B(clearenv);
    lib.add_data("environ", h2g(&environment));
    bind<&getenv_impl>(lib, "secure_getenv");
  }
  B(arc4random_buf);
  B(arc4random);
  B(arc4random_uniform);
  B(getentropy);
  B(rand);
  B(rand_r);
  B(srand);
  B(random);
  B(initstate);
  B(setstate);
  bind<&srand_impl>(lib, "srandom");
  B(drand48);
  B(lrand48);
  B(mrand48);
  B(erand48);
  B(nrand48);
  B(jrand48);
  B(srand48);
  B(seed48);
  B(lcong48);
  B(qsort);
  B(qsort_r);
  B(bsearch);
  if (process_config().isa() == GuestIsa::a32)
    bind<&getauxval32>(lib, "getauxval");
  else
    B(getauxval);
#undef B
  extern void register_guest_search(HleLibrary&);
  register_guest_search(lib);
  if (process_config().isa() == GuestIsa::a32) register_guest_qsort32(lib);
}
}  // namespace venture::hle::libc
