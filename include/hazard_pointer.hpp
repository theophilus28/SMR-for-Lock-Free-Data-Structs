#pragma once
#include "reclaimer.hpp"

#include <vector>
#include <memory>
#include <mutex>
#include <atomic>
#include <cstddef>

class HPReclaimer final : public Reclaimer {

private:
    struct ThreadContext {
        std::vector<Node*> pending_reclaims;
        std::unique_ptr<std::atomic<Node*>[]> reservations;
        const std::size_t num;
        ThreadContext(std::size_t n);
    };
    std::vector<std::unique_ptr<ThreadContext>> contexts;
    std::mutex contexts_mutex;
    bool is_reserved(Node* node);
    void wait_until_unreserved(Node* node);
    void reclaim_pending(std::size_t thread_id);


public:
    explicit HPReclaimer(std::size_t max_threads);

    void register_thread(std::size_t, std::size_t) override {}
    void unregister_thread(std::size_t) override {}
    void op_begin(std::size_t) override {}
    void op_end(std::size_t) override {}
    std::uintptr_t try_reserve(std::size_t, std::size_t,
                           const std::atomic<std::uintptr_t>& link) override {
        return link.load(std::memory_order_seq_cst);
    }
    void unreserve(std::size_t, std::size_t) override {}
    void sched_for_reclaim(std::size_t, Node*) override {} // Intentionally never frees nodes.
};