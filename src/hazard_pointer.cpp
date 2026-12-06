
#include "hazard_pointer.hpp"
#include "harris_michael.hpp"

#include <stdexcept>
#include <thread>
#include <algorithm>

// ---------------- ThreadContext ----------------

HPReclaimer::ThreadContext::ThreadContext(std::size_t n)
    : reservations(std::make_unique<std::atomic<Node*>[]>(n)),
      num(n) {

    for (std::size_t i = 0; i < num; ++i) {
        reservations[i].store(nullptr);
    }
}

// ---------------- Constructor / Destructor ----------------

HPReclaimer::HPReclaimer(std::size_t max_threads) : contexts(max_threads) {}

HPReclaimer::~HPReclaimer() {
    // Assumes all worker threads have stopped.
    for (auto& ctx : contexts) {
        if (!ctx) continue;

        for (Node* node : ctx->pending_reclaims) {
            delete node;
        }

        ctx->pending_reclaims.clear();
    }
}

// ---------------- Thread Registration ----------------

void HPReclaimer::register_thread(std::size_t tid, std::size_t num) {
    std::lock_guard<std::mutex> lock(contexts_mutex);

    if (tid >= contexts.size()) {
        throw std::out_of_range("Invalid thread ID");
    }

    if (contexts[tid]) {
        throw std::logic_error("Thread already registered");
    }

    contexts[tid] = std::make_unique<ThreadContext>(num);
}

void HPReclaimer::unregister_thread(std::size_t tid) {
    if (tid >= contexts.size() || !contexts[tid]) {
        throw std::logic_error("Thread not registered");
    }

    // Clear any remaining reservations.
    for (std::size_t i = 0; i < contexts[tid]->num; ++i) {
        contexts[tid]->reservations[i].store(nullptr);
    }

    // Finish reclaiming this thread's pending nodes.
    reclaim_pending(tid);

    // Keep the context allocated because other threads may
    // still inspect its reservations.
}

// ---------------- Operation Management ----------------

void HPReclaimer::op_begin(std::size_t tid) {
    if (tid >= contexts.size() || !contexts[tid]) {
        throw std::logic_error("Thread not registered");
    }

    // Nothing required at operation start for hazard pointers.
}

void HPReclaimer::op_end(std::size_t tid) {
    if (tid >= contexts.size() || !contexts[tid]) {
        throw std::logic_error("Thread not registered");
    }

    auto& ctx = *contexts[tid];

    // Clear all hazard pointer reservations.
    for (std::size_t i = 0; i < ctx.num; ++i) {
        ctx.reservations[i].store(nullptr);
    }

    // Attempt to reclaim retired nodes.
    reclaim_pending(tid);
}

// ---------------- Hazard Pointer Reservation ----------------

std::uintptr_t HPReclaimer::try_reserve(std::size_t tid, std::size_t slot, const std::atomic<std::uintptr_t>& link) {
    if (tid >= contexts.size() || !contexts[tid]) {
        throw std::logic_error("Thread not registered");
    }

    auto& ctx = *contexts[tid];

    if (slot >= ctx.num) {
        throw std::out_of_range("Invalid hazard pointer slot");
    }

    auto& hazard = ctx.reservations[slot];

    std::uintptr_t value;

    for (;;) {
        // Read the original tagged pointer.
        value = link.load();

        // Extract the actual Node pointer.
        Node* ptr = tagged::ptr(value);

        // Publish the hazard pointer.
        hazard.store(ptr);

        // Validate that the link has not changed.
        if (link.load() == value) {
            return value;
        }

        // The link changed, so remove our reservation and retry.
        hazard.store(nullptr);
    }
}

// ---------------- Remove Reservation ----------------

void HPReclaimer::unreserve(std::size_t tid, std::size_t slot) {
    if (tid >= contexts.size() || !contexts[tid]) {
        throw std::logic_error("Thread not registered");
    }

    if (slot >= contexts[tid]->num) {
        throw std::out_of_range("Invalid hazard pointer slot");
    }

    contexts[tid]->reservations[slot].store(nullptr);
}

// ---------------- Schedule Reclamation ----------------

void HPReclaimer::sched_for_reclaim(
    std::size_t tid,
    Node* node
) {
    if (tid >= contexts.size() || !contexts[tid]) {
        throw std::logic_error("Thread not registered");
    }

    if (node == nullptr) return;

    contexts[tid]->pending_reclaims.push_back(node);
}

// ---------------- Check Reservations ----------------

bool HPReclaimer::is_reserved(Node* node) {
    for (const auto& ctx : contexts) {
        if (!ctx) continue;

        for (std::size_t i = 0; i < ctx->num; ++i) {
            if (ctx->reservations[i].load() == node) {
                return true;
            }
        }
    }

    return false;
}

// ---------------- Wait Until Unreserved ----------------

void HPReclaimer::wait_until_unreserved(Node* node) {
    while (is_reserved(node)) {
        std::this_thread::yield();
    }
}

// ---------------- Reclaim Pending Nodes ----------------

void HPReclaimer::reclaim_pending(std::size_t tid) {
    auto& pending = contexts[tid]->pending_reclaims;

    auto it = pending.begin();

    while (it != pending.end()) {
        Node* node = *it;

        wait_until_unreserved(node);

        delete node;

        it = pending.erase(it);
    }
}
