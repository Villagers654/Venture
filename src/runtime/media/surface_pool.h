#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

namespace venture::media {
// A decoder has one conversion worker. A window or GPU can hold each
// published picture until it has finished sampling it. Brief contention
// (e.g. a render thread acquiring the previous frame) is normal.
template<class Slot>
class SurfacePool {
  struct State {
    std::mutex mutex;
    std::condition_variable released;
    std::array<bool, 4> busy{};
    void release(std::size_t i) {
      {
        std::lock_guard lock(mutex);
        busy[i] = false;
      }
      released.notify_one();
    }
  };
  std::shared_ptr<State> state = std::make_shared<State>();
  std::array<std::shared_ptr<Slot>, 4> slots;

 public:
  template<class Create>
  std::shared_ptr<Slot> acquire(Create create, bool* timed_out = nullptr) {
    std::unique_lock lock(state->mutex);
    auto available = [&] { return std::ranges::find(state->busy, false); };
    if (!state->released.wait_for(lock, std::chrono::milliseconds(100),
                                  [&] { return available() != state->busy.end(); })) {
      if (timed_out) *timed_out = true;
      return {};
    }
    auto i = std::size_t(available() - state->busy.begin());
    state->busy[i] = true;
    lock.unlock();
    // A new shared texture can be hundreds of MiB. Don't block the
    // consumer retiring an unrelated image while the driver allocates it.
    auto& slot = slots[i];
    if (!slot) {
      try {
        slot = create();
      } catch (...) {
        state->release(i);
        throw;
      }
      if (!slot) {
        state->release(i);
        return {};
      }
      // Import caches track the allocation, independently of leases.
      slot->shared.allocation = slot;
    }
    // Keep just this allocation alive across a resize or codec teardown.
    return {slot.get(), [owner = state, slot, i](Slot*) {
      owner->release(i);
    }};
  }
};
}  // namespace venture::media
