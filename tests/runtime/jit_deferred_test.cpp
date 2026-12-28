// SPDX-License-Identifier: GPL-3.0-or-later
#include <dynarmic/backend/deferred_emits.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <new>
#include <stdexcept>

namespace {
using namespace Dynarmic::Backend;

void require(bool ok, const char* why) {
  if (!ok) throw std::runtime_error(why);
}

struct Counter final : std::pmr::memory_resource {
  std::pmr::memory_resource* previous;
  unsigned calls = 0, live = 0;
  bool reject = false;
  Counter() : previous(std::pmr::set_default_resource(this)) {}
  ~Counter() override { std::pmr::set_default_resource(previous); }
  void* do_allocate(std::size_t size, std::size_t alignment) override {
    if (reject) throw std::bad_alloc{};
    auto* p = previous->allocate(size, alignment);
    ++calls;
    ++live;
    return p;
  }
  void do_deallocate(void* p, std::size_t size, std::size_t alignment) override {
    previous->deallocate(p, size, alignment);
    --live;
  }
  bool do_is_equal(const memory_resource& other) const noexcept override { return this == &other; }
};

// A hot unwind handler may schedule a cold handler. ARM64 may append
// still more work while visiting that same cold queue.
void order_and_growth() {
  Counter counter;
  auto owner = std::make_shared<int>(0);
  unsigned visits = 0;
  {
    DeferredStorage arena;
    DeferredEmits hot{arena}, cold{arena};
    require(hot.empty() && cold.empty(), "nonempty queue");
    const auto before = [&] { ++visits; };
    cold.emplace_back([&, owner, unique = std::make_unique<int>(1)] {
      require(++*owner == 2 && visits == 2, "cold order");
      for (int i = 0; i < 128; ++i) {
        cold.emplace_back([owner, i, data = std::array<int, 40>{i}] {
          require(data[0] == i && ++*owner == i + 4, "appended handler order");
        });
      }
      require(*unique == 1, "moved active closure");
    });
    hot.emplace_back([&] {
      require(++*owner == 1 && visits == 1, "hot order");
      cold.emplace_back([&] { require(++*owner == 3, "lost existing tail"); });
    });
    hot.Emit(before);
    require(!counter.calls, "small handlers spilled");
    cold.Emit(before);
    require(*owner == 131 && visits == 131, "lost nested handlers");
    require(counter.calls > 0 && counter.calls < 32, "expected chunked growth");
  }
  require(!counter.live && owner.use_count() == 1, "leaked handlers or chunks");
}

void allocation_failure() {
  Counter counter;
  auto owner = std::make_shared<int>(0);
  bool failed = false;
  {
    DeferredStorage arena;
    DeferredEmits pending{arena};
    pending.emplace_back([owner] { ++*owner; });
    counter.reject = true;
    try {
      pending.emplace_back([owner, data = std::array<int, 1024>{}] { *owner += data[0] + 2; });
    } catch (const std::bad_alloc&) {
      failed = true;
    }
    require(failed && owner.use_count() == 2, "retained failed callback");
    counter.reject = false;
    pending.emplace_back([owner] { *owner *= 3; });
    pending.Emit([] {});
  }
  require(*owner == 3 && owner.use_count() == 1 && !counter.live, "bad tail after allocation failure");
}

// Thrown callbacks must release never-invoked closures in both queues.
void interruption() {
  Counter counter;
  auto owner = std::make_shared<int>(0);
  struct Stop {};
  bool caught = false;
  try {
    DeferredStorage arena;
    DeferredEmits first{arena}, second{arena};
    struct alignas(64) Check {
      std::array<int, 1024> data{};
      void operator()() const {
        require(reinterpret_cast<std::uintptr_t>(this) % alignof(Check) == 0, "misaligned handler");
        throw Stop{};
      }
    };
    first.emplace_back(Check{});
    first.emplace_back([owner] { ++*owner; });
    second.emplace_back([owner] { ++*owner; });
    first.Emit([] {});
  } catch (Stop&) {
    caught = true;
  }
  require(caught && *owner == 0, "continued emission after throw");
  require(counter.calls && !counter.live && owner.use_count() == 1, "leaked interrupted handlers");
}
}  // namespace

int main() {
  try {
    order_and_growth();
    allocation_failure();
    interruption();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "JIT deferred emission failed (%s)\n", e.what());
    return 1;
  }
}
