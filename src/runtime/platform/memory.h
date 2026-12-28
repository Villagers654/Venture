#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "core/guest.h"

namespace venture::platform {
std::uint64_t reservation_granularity();
GuestAddr reserve(GuestAddr address, std::uint64_t size, bool exact);
void release(GuestAddr address, std::uint64_t size);
bool commit(GuestAddr address, std::uint64_t size, std::uint32_t prot);
bool decommit(GuestAddr address, std::uint64_t size);
// Drops the pages of a committed private anonymous range; the next access reads zeros and keeps `prot`.
bool discard(GuestAddr address, std::uint64_t size, std::uint32_t prot);
bool protect(GuestAddr address, std::uint64_t size, std::uint32_t prot);
// Overcommit: the range's pages take `prot` but are committed on first touch,
// as Linux backs an anonymous mapping, for a mapping the host's commit limit
// refuses whole (Windows). commit/protect/decommit keep the range lazy;
// forget_lazy drops it when the range is unmapped. POSIX hosts overcommit
// already (reservations are MAP_NORESERVE): commit_lazy is commit and
// forget_lazy does nothing.
bool commit_lazy(GuestAddr address, std::uint64_t size, std::uint32_t prot);
void forget_lazy(GuestAddr address, std::uint64_t size);
// POSIX: guest PROT_EXEC maps to host PROT_EXEC from now on (an engine that runs
// guest code in place). Set before the first guest mapping; by default guest
// executable pages are only host readable.
void set_guest_code_executable(bool executable);
bool memory_accessible(GuestAddr address, std::size_t size, bool write);
// The end of the host's default user address space, a power of two: where the
// OS places stacks and mappings unless a program asks for wider addresses
// (Linux x86-64 2^47, Linux arm64 with 48-bit addresses 2^48, Windows 2^47).
// Addresses below it fault with their exact address.
std::uint64_t host_user_address_limit();
bool read_memory(GuestAddr address, void* out, std::size_t size);
bool write_memory(GuestAddr address, const void* data, std::size_t size);
using AtomicPair = std::array<std::uint64_t, 2>;
// False on a fault or misalignment, leaving old untouched. On success old
// receives one atomic snapshot, even if it differs from expected.
bool compare_exchange_pair(GuestAddr address, const AtomicPair& expected, const AtomicPair& desired,
                           AtomicPair& old);
// One locked host instruction on a naturally aligned 1/2/4/8-byte object, with
// no syscall. A fault (unmapped, read-only, or unmapped by a racing thread) is
// contained: the call returns false and memory is unchanged. `old` receives the
// prior value zero-extended. compare_exchange stores only when old == expected.
enum class AtomicRmw { add, exchange, compare_exchange };
bool atomic_rmw(GuestAddr address, unsigned size, AtomicRmw op, std::uint64_t value,
                std::uint64_t desired, std::uint64_t& old);
// True when a host instruction pointer lies in a fault-contained routine above;
// other fault handlers must leave those faults to the platform.
bool guarded_access_ip(std::uintptr_t ip);
// Fault-contained 32-bit load, e.g. re-reading a guest instruction.
bool guarded_load32(GuestAddr address, std::uint32_t& value);
// Read aligned instruction words from one page with a single guard.
// A fault may leave a prefix in out. Each source word uses one 32-bit load.
bool guarded_load_words(GuestAddr address, std::uint32_t* out, std::size_t count);
// Fault-contained copy to guest memory without overriding page protections.
// A fault may leave a prefix written, as with Linux copy_to_user.
bool guarded_store(GuestAddr address, const void* data, std::size_t size);
enum class NativeMemoryOp { copy, move, fill, compare, find };
struct NativeMemoryFault { GuestAddr address{}; bool write{}, bus{}; };
// Recover only accesses to the declared guest ranges in these leaf CRT calls.
// Exceptions elsewhere remain host exceptions. A fault may leave a prefix copied.
bool native_memory(NativeMemoryOp, GuestAddr destination, GuestAddr source, std::size_t size,
                   int value, std::uint64_t& result, NativeMemoryFault& fault, bool source_guest = true);
// Typed hot-path leaves avoid the generic operation/result argument packet.
bool native_copy(GuestAddr destination, GuestAddr source, std::size_t, NativeMemoryFault&);
bool native_move(GuestAddr destination, GuestAddr source, std::size_t, NativeMemoryFault&);
bool native_fill(GuestAddr destination, int value, std::size_t, NativeMemoryFault&);
bool native_compare(GuestAddr a, GuestAddr b, std::size_t, int& result, NativeMemoryFault&);
// Windows commit (private or mapped view) in a range; nullopt on hosts without this
// accounting concept, or when the range cannot be queried. Diagnostics/tests.
std::optional<std::uint64_t> committed_bytes(GuestAddr address, std::uint64_t size);
// The first host mapping in a range, for diagnostics; empty when the range is free.
std::string first_mapping(GuestAddr address, std::uint64_t size);
// The free ranges of [address, address + size), as [begin, end) in address
// order; empty when it cannot be queried.
std::vector<std::pair<GuestAddr, GuestAddr>> free_ranges(GuestAddr address, std::uint64_t size);
struct FileMapping { GuestAddr base = 0, address = 0; std::uint64_t size = 0; };
// The OS places the view, or with `at` the view replaces that reserved range
// (POSIX only; Windows views are never placed and fail with ENOMEM).
int map_shared_file(int host_fd, std::uint64_t offset, std::uint64_t size, std::uint32_t prot, FileMapping& out,
                    GuestAddr at = 0);
void unmap_shared_file(const FileMapping& mapping);
int sync_shared_file(GuestAddr address, std::uint64_t size, bool synchronous);
}
