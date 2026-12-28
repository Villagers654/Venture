#include <mimalloc.h>

#include <atomic>
#include <bit>
#include <cstdint>
#include <format>
#include <limits>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "common/log.h"
#include "core/address_space.h"
#include "core/guest_heap.h"
#include "core/hle_runtime.h"
#include "core/os_quit.h"
#include "core/process.h"
#include "core/signals.h"
#include "core/thread.h"
#include "hle/libc/libc_a.h"
namespace venture::hle::libc {
namespace {
// Per-thread byte deltas keep malloc/free off a shared atomic cache line while
// keeping mallinfo() exact across threads.
struct alignas(64) ThreadAllocatedBytes {
  std::atomic<std::int64_t> delta{0};
};
struct AllocatedBytesRegistry {
  std::mutex mutex;
  std::atomic<std::int64_t> retired{0};
  std::vector<ThreadAllocatedBytes*> live;
};
AllocatedBytesRegistry& allocated_bytes_registry() {
  static auto* registry = new AllocatedBytesRegistry;
  return *registry;
}
inline ThreadAllocatedBytes* const kRetiredBytesSlot =
    reinterpret_cast<ThreadAllocatedBytes*>(static_cast<std::uintptr_t>(1));
constinit thread_local ThreadAllocatedBytes* thread_allocated_bytes = nullptr;
struct ThreadAllocatedBytesOwner {
  ThreadAllocatedBytes* slot;
  ThreadAllocatedBytesOwner() noexcept : slot(new (std::nothrow) ThreadAllocatedBytes{}) {
    if (!slot) return;
    try {
      auto& r = allocated_bytes_registry();
      std::lock_guard lock(r.mutex);
      r.live.push_back(slot);
      thread_allocated_bytes = slot;
    } catch (...) {
      delete slot;
      slot = nullptr;
    }
  }
  ~ThreadAllocatedBytesOwner() {
    thread_allocated_bytes = kRetiredBytesSlot;
    if (!slot || os_quit::requested()) return;
    auto& r = allocated_bytes_registry();
    std::lock_guard lock(r.mutex);
    r.retired.fetch_add(slot->delta.load(std::memory_order_relaxed), std::memory_order_relaxed);
    std::erase(r.live, slot);
    delete slot;
  }
};
void adjust_allocated_bytes(std::int64_t delta) noexcept {
  auto* slot = thread_allocated_bytes;
  if (!slot) [[unlikely]] {
    thread_local ThreadAllocatedBytesOwner owner;
    slot = owner.slot;
  }
  if (!slot || slot == kRetiredBytesSlot) [[unlikely]] {
    allocated_bytes_registry().retired.fetch_add(delta, std::memory_order_relaxed);
    return;
  }
  slot->delta.store(slot->delta.load(std::memory_order_relaxed) + delta, std::memory_order_relaxed);
}
std::uint64_t total_allocated_bytes() {
  auto& r = allocated_bytes_registry();
  std::lock_guard lock(r.mutex);
  std::int64_t total = r.retired.load(std::memory_order_relaxed);
  for (const auto* slot : r.live) total += slot->delta.load(std::memory_order_relaxed);
  return total > 0 ? static_cast<std::uint64_t>(total) : 0;
}
void* record(void* p) {
  if (p)
    adjust_allocated_bytes(static_cast<std::int64_t>(mi_usable_size(p)));
  else
    set_error(err::kENOMEM);
  return p;
}
// A pointer no guest heap allocation owns never reaches mimalloc, which would
// read a segment header from the pointer's segment-aligned base and fault in
// the host (North Star on Linux: Unity freed 0x20000000000, the guest arena's
// first page). The call is reported with its guest caller and skipped, as for
// a double free.
bool owned(const char* call, const void* p) {
  if (guest_heap::owns(p)) return true;
  static std::atomic<std::uint32_t> rejected{0};
  const auto count = rejected.fetch_add(1, std::memory_order_relaxed) + 1;
  if (count <= 8 || std::has_single_bit(count)) {
    std::string region = "unmapped";
    if (MemoryRegion r; AddressSpace::get().find(h2g(p), &r))
      region = std::format("in {} {:#x}+{:#x}", r.name.empty() ? "[anon]" : r.name, r.start, h2g(p) - r.start);
    signals::log_rejected_guest_call(
        GuestThread::current(),
        std::format("{}({:#x}) of memory no guest heap allocation owns ({}); ignored, {} so far", call, h2g(p), region,
                    count),
        h2g(p));
  }
  return false;
}
// Bionic's allocators (scudo, jemalloc) keep their bookkeeping outside a
// freed small block, so its bytes stay as the guest left them until the block
// is allocated again. mimalloc links a freed block into its page's free list
// through the block's first word at once. Guests that read a block just after
// freeing it work on a device and break here: Aim XR's IL2CPP metadata loader
// (OPS.Obfuscator) frees the std::string holding its metadata file's name and
// then opens that name, which began with mimalloc's free-list link, so the
// metadata was never loaded and every assembly lookup failed. The guest's last
// few small frees on each thread reach mimalloc only when later frees push them
// out, or when the thread exits. The ring is constant-initialized thread data,
// so a steady-state free is a TLS load, a swap and an index step: no guard,
// lock or call. The exit flush registers once, from the frees that fill the ring.
struct RecentFrees {
  static constexpr std::uint32_t count = 16;
  static constexpr std::uint64_t max_bytes = 1024;
  void* blocks[count];
  std::uint32_t next;
};
constinit thread_local RecentFrees recent_frees{};
struct RecentFreesFlush {
  ~RecentFreesFlush() {
    if (os_quit::requested()) return;
    for (auto*& p : recent_frees.blocks)
      if (auto* block = std::exchange(p, nullptr)) guest_heap::allocator.free(block);
  }
};
}  // namespace
void* allocate(std::uint64_t size) { return record(guest_heap::allocator.aligned(size, 16)); }
void deallocate(void* p) {
  if (!p || !owned("free", p)) return;
  const auto size = mi_usable_size(p);
  adjust_allocated_bytes(-static_cast<std::int64_t>(size));
  if (size > RecentFrees::max_bytes) return guest_heap::allocator.free(p);
  auto& recent = recent_frees;
  auto* oldest = std::exchange(recent.blocks[recent.next], p);
  recent.next = (recent.next + 1) % RecentFrees::count;
  if (oldest) return guest_heap::allocator.free(oldest);
  thread_local RecentFreesFlush flush;
  (void)flush;
}
std::uint64_t usable_size(const void* p) { return p && owned("malloc_usable_size", p) ? mi_usable_size(p) : 0; }
void* allocate_aligned(std::uint64_t alignment, std::uint64_t size) {
  if (!alignment || (alignment & (alignment - 1))) {
    set_error(err::kEINVAL);
    return nullptr;
  }
  return record(guest_heap::allocator.aligned(size, std::max<std::uint64_t>(16, alignment)));
}
void* reallocate(void* p, std::uint64_t size) {
  if (!p) return allocate(size);
  if (!size) {
    deallocate(p);
    return nullptr;
  }
  if (!owned("realloc", p)) {
    set_error(err::kENOMEM);
    return nullptr;
  }
  auto old = mi_usable_size(p);
  auto out = guest_heap::allocator.realloc_aligned(p, size, 16);
  if (!out) {
    set_error(err::kENOMEM);
    return nullptr;
  }
  adjust_allocated_bytes(-static_cast<std::int64_t>(old));
  return record(out);
}
namespace {
void* zero_allocate(std::uint64_t count, std::uint64_t size) {
  if (size && count > UINT64_MAX / size) {
    set_error(err::kENOMEM);
    return nullptr;
  }
  return record(guest_heap::allocator.zero_aligned(count, size, 16));
}
int posix_allocate(void** out, std::uint64_t alignment, std::uint64_t size) {
  if (alignment < sizeof(void*) || (alignment & (alignment - 1))) return err::kEINVAL;
  auto saved = *error_location();
  auto p = allocate_aligned(alignment, size);
  set_error(saved);
  if (!p) return err::kENOMEM;
  *out = p;
  return 0;
}
int posix_allocate32(void** out, std::uint64_t alignment, std::uint64_t size) {
  if (alignment < 4 || (alignment & (alignment - 1))) return err::kEINVAL;
  auto saved = *error_location();
  auto p = allocate_aligned(alignment, size);
  set_error(saved);
  if (!p) return err::kENOMEM;
  *out = p;
  return 0;  // descriptor Out<Ptr> owns the four-byte guest write
}
void* page_allocate(std::uint64_t n) { return allocate_aligned(4096, n); }
void* rounded_page_allocate(std::uint64_t n) {
  if (n > UINT64_MAX - 4095) {
    set_error(err::kENOMEM);
    return nullptr;
  }
  return page_allocate(n ? align_up(n, 4096) : 4096);
}
// Bionic LP64 mallinfo uses ten size_t fields (bionic/libc/include/malloc.h).
void mallinfo_handler(CallContext& c) {
  auto out = g2h<std::uint64_t>(c.x(8));
  std::fill_n(out, 10, 0);
  out[0] = out[7] = total_allocated_bytes();
}
// Cold A32 allocation can change the guest address space, and the optional
// heap checker takes a registry lock. Decline before consuming any arguments.
// Foreign pointers need the run loop too: reporting one looks up its mapping.
template<bool takes_pointer>
bool try_heap32(CallContext& ctx) {
  if (!guest_heap::thread_ready()) return false;
  if constexpr (takes_pointer) {
    if (const auto p = ctx.x(0); p && !guest_heap::contains(p)) return false;
  }
  invoke_prepared(ctx);
  return true;
}
template<auto F, bool takes_pointer = false>
void bind_heap(HleLibrary& lib, const char* name) {
  const auto fast = process_config().isa() == GuestIsa::a32 ? try_heap32<takes_pointer> : nullptr;
  lib.add_function(name, make_thunk(lib.soname(), name, wrap<F>(), nullptr, Execution::InJit, fast));
}
int mallopt_impl(int, int) {
  log::warn("libc", "mallopt: unsupported allocator tuning");
  return 0;
}
}  // namespace
void register_memory(HleLibrary& lib) {
  bind_heap<&allocate>(lib, "malloc");
  bind_heap<&deallocate, true>(lib, "free");
  bind_heap<&zero_allocate>(lib, "calloc");
  bind_heap<&reallocate, true>(lib, "realloc");
  bind_heap<&allocate_aligned>(lib, "memalign");
  // Retain run-loop handling for A32 output cells and unaudited extensions.
  const auto execution = process_config().isa() == GuestIsa::a64 ? Execution::InJit : Execution::RunLoop;
  bind<&allocate_aligned>(lib, "aligned_alloc", execution);
  if (process_config().isa() == GuestIsa::a32)
    bind<&posix_allocate32>(lib, "posix_memalign");
  else
    bind<&posix_allocate>(lib, "posix_memalign", execution);
  bind<&page_allocate>(lib, "valloc", execution);
  bind<&rounded_page_allocate>(lib, "pvalloc", execution);
  bind_heap<&usable_size, true>(lib, "malloc_usable_size");
  bind(lib, "mallinfo", mallinfo_handler);
  bind(lib, "mallinfo2", mallinfo_handler);
  bind<&mallopt_impl>(lib, "mallopt");
}
}  // namespace venture::hle::libc
