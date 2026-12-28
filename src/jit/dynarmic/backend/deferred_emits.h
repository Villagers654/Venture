// SPDX-FileCopyrightText: Copyright 2026 Venture contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <memory>
#include <memory_resource>
#include <type_traits>
#include <utility>

namespace Dynarmic::Backend {

// Most blocks have only a few handlers. Use the context's inline
// space before growing on the heap. No need to zero it on entry.
struct DeferredStorage {
    DeferredStorage() : resource(buffer, sizeof(buffer)) {}

    alignas(std::max_align_t) std::byte buffer[1024];
    std::pmr::monotonic_buffer_resource resource;
};

// A block's delayed emitters have one lifetime. Keep closures stable
// while appending more work and release their storage together.
class DeferredEmits {
    struct Node {
        Node* next = nullptr;
        virtual void Invoke() = 0;
        virtual ~Node() = default;
    };
    template<typename F>
    struct Task final : Node {
        template<typename U>
        explicit Task(U&& f) : function(std::forward<U>(f)) {}
        void Invoke() override { function(); }
        F function;
    };

public:
    explicit DeferredEmits(DeferredStorage& arena) : storage(arena.resource) {}
    DeferredEmits(const DeferredEmits&) = delete;
    DeferredEmits& operator=(const DeferredEmits&) = delete;
    ~DeferredEmits() {
        // Also destroy uncalled handlers if code generation failed.
        while (first) {
            auto* node = first;
            first = first->next;
            std::destroy_at(node);
        }
    }
    bool empty() const noexcept { return !first; }

    template<typename Before>
    void Emit(Before before) {
        // Read next after Invoke. An ARM64 handler can append an abort exit.
        for (auto* node = first; node; node = node->next) {
            before();
            node->Invoke();
        }
    }

    template<typename F>
    void emplace_back(F&& function) {
        using Job = Task<std::decay_t<F>>;
        auto* memory = storage.allocate(sizeof(Job), alignof(Job));
        auto* job = std::construct_at(static_cast<Job*>(memory), std::forward<F>(function));
        *tail = job;
        tail = &job->next;
    }

private:
    std::pmr::monotonic_buffer_resource& storage;
    Node* first = nullptr;
    Node** tail = &first;
};

}  // namespace Dynarmic::Backend
