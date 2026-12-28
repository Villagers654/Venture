#pragma once
#include "core/address_space.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace venture {
// Immutable permission maps. Readers, including JIT fault callbacks, only
// need lock-free atomics. Writers hold their address-space mutex. A paused
// reader pins just the map it uses, even if the writer publishes repeatedly.
class RegionSnapshot {
  struct Range {
    GuestAddr begin, end;
    std::uint32_t prot;
  };
  using Ranges = std::vector<Range>;
  static constexpr GuestAddr page_mask = kGuestPageSize - 1;
  static constexpr std::size_t lane_count = 8;
  static constexpr std::size_t page_count = 4;
  static constexpr GuestAddr cached = 8;
  static constexpr std::uint32_t permissions = kProtRead | kProtWrite | kProtExec;
  static_assert((cached & permissions) == 0 && (cached | permissions) <= page_mask);
  static_assert(std::atomic<GuestAddr>::is_always_lock_free);
  struct alignas(64) Lane {
    std::atomic<unsigned> readers{};
    std::array<std::atomic<GuestAddr>, page_count> pages{};
  };
  struct Slot {
    Ranges ranges;
    mutable std::array<Lane, lane_count> lanes{};
    bool pinned() const {
      for (const auto& lane : lanes)
        if (lane.readers.load()) return true;
      return false;
    }
  };
  static_assert(std::atomic<const Slot*>::is_always_lock_free);
  static_assert(std::atomic<unsigned>::is_always_lock_free);
  std::atomic<const Slot*> current_{nullptr};
  // Slot addresses are permanent. Only the writer inspects the owning vector.
  std::vector<std::unique_ptr<Slot>> slots_;

  Slot* buffer() {
    const auto* current = current_.load();
    Slot* next = nullptr;
    for (auto& slot : slots_) {
      if (slot.get() == current || slot->pinned()) continue;
      if (!next) {
        next = slot.get();
        next->ranges.clear();
      } else if (slot->ranges.capacity()) {
        // Release any map-sized buffers left over from a burst of readers.
        Ranges{}.swap(slot->ranges);
      }
    }
    if (!next) next = slots_.emplace_back(std::make_unique<Slot>()).get();
    return next;
  }
  void install(Slot* slot) {
    // Invalidate all tags before publishing the reused buffer. Only readers
    // holding a pin can populate it, so no old fill can race this reset.
    for (auto& lane : slot->lanes)
      for (auto& entry : lane.pages) entry.store(0, std::memory_order_relaxed);
    current_.store(slot);
  }

  // A reader may be suspended between loading a slot and pinning it. After
  // incrementing, recheck publication before touching any range. If the writer
  // recycled that very slot, the second load observes a complete new map.
  // With sequential consistency, a writer reusing a verified slot must see
  // this reader's count until the range access has finished.
  struct ReadScope {
    const Slot* slot;
    std::size_t lane;
    ReadScope(const std::atomic<const Slot*>& current, const Slot* initial, std::size_t lane)
        : slot(initial), lane(lane) {
      for (;;) {
        slot->lanes[lane].readers.fetch_add(1);
        const auto* latest = current.load();
        if (latest == slot) return;
        slot->lanes[lane].readers.fetch_sub(1);
        slot = latest; // once published the current slot is never null
      }
    }
    ~ReadScope() { slot->lanes[lane].readers.fetch_sub(1); }
  };

 public:
  template <class Map>
  void publish(const Map& regions) {
    auto next = buffer();
    next->ranges.reserve(regions.size());
    for (const auto& [p, r] : regions) next->ranges.push_back({p, p + r.size, r.prot});
    install(next);
  }
  // Republishes after changes confined to [lo, hi). Outside that span the
  // current snapshot already matches the map (boundaries may differ only by
  // splits), so it is copied and only the span is read from the map.
  template <class Map>
  void publish(const Map& regions, GuestAddr lo, GuestAddr hi) {
    const auto* owner = current_.load();
    if (!owner) return publish(regions);
    if (lo >= hi) return;
    const Ranges& old = owner->ranges;
    const auto by_begin = [](const Range& r, GuestAddr p) { return r.begin < p; };
    // Widen the span until no old range or map region crosses either end.
    const auto crosses = [&](GuestAddr p, GuestAddr& begin, GuestAddr& end) {
      bool found = false;
      begin = p, end = p;
      auto o = std::lower_bound(old.begin(), old.end(), p, by_begin);
      if (o != old.begin() && std::prev(o)->end > p) {
        begin = std::prev(o)->begin, end = std::prev(o)->end, found = true;
      }
      auto m = regions.lower_bound(p);
      if (m != regions.begin() && std::prev(m)->first + std::prev(m)->second.size > p) {
        begin = std::min(begin, std::prev(m)->first);
        end = std::max(end, std::prev(m)->first + std::prev(m)->second.size);
        found = true;
      }
      return found;
    };
    for (GuestAddr begin, end; crosses(lo, begin, end) && begin < lo;) lo = begin;
    for (GuestAddr begin, end; crosses(hi, begin, end) && end > hi;) hi = end;
    auto next = buffer();
    next->ranges.reserve(old.size() + 2);
    const auto head = std::lower_bound(old.begin(), old.end(), lo, by_begin);
    next->ranges.insert(next->ranges.end(), old.begin(), head);
    for (auto it = regions.lower_bound(lo); it != regions.end() && it->first < hi; ++it)
      next->ranges.push_back({it->first, it->first + it->second.size, it->second.prot});
    next->ranges.insert(next->ranges.end(), std::lower_bound(head, old.end(), hi, by_begin), old.end());
    install(next);
  }
  bool permitted(GuestAddr p, std::uint64_t n, std::uint32_t mask) const {
    if (!n || p + n < p) return false;
    // Most instruction reads revisit one page. The tag and permissions fit
    // in one atomic word. Slots outlive all readers, so a hit needs no pin.
    const GuestAddr base = p & ~page_mask;
    const bool one_page = n <= kGuestPageSize - (p & page_mask) && !(mask & ~permissions);
    // A stack page selects an independent counter without calling a thread
    // API from a fault handler. Colliding readers safely share the lane.
    const auto stack = reinterpret_cast<std::uintptr_t>(&p);
    const auto lane = ((stack >> 12) ^ (stack >> 21)) % lane_count;
    const auto index = (p / kGuestPageSize) % page_count;
    const auto* slot = current_.load();
    if (!slot) return false;
    if (one_page) {
      const GuestAddr word = slot->lanes[lane].pages[index].load(std::memory_order_acquire);
      if ((word & ~GuestAddr(permissions)) == (base | cached)) return (word & mask) != 0;
    }
    ReadScope scope(current_, slot, lane);
    const auto& ranges = scope.slot->ranges;
    auto it = std::upper_bound(ranges.begin(), ranges.end(), p,
                               [](auto p, const Range& r) { return p < r.begin; });
    if (it != ranges.begin()) --it;
    if (one_page && it != ranges.end() && it->begin <= base && it->end > (base | page_mask)) {
      scope.slot->lanes[lane].pages[index].store(base | cached | (it->prot & permissions), std::memory_order_release);
      return (it->prot & mask) != 0;
    }
    auto end = p + n;
    for (; it != ranges.end() && p < end; ++it) {
      if (it->end <= p) continue;
      if (it->begin > p || !(it->prot & mask)) break;
      p = std::min(end, it->end);
    }
    return p == end;
  }
  // Count every retained map buffer other than the current one, including
  // the reusable spare. Called by the writer only.
  std::size_t retired() const {
    const auto* current = current_.load();
    return std::count_if(slots_.begin(), slots_.end(), [current](const auto& slot) {
      return slot.get() != current && slot->ranges.capacity();
    });
  }
  bool accessible(GuestAddr p, std::uint64_t n, bool write) const {
    return permitted(p, n, write ? kProtWrite : kProtRead | kProtExec);
  }
};
}  // namespace venture
