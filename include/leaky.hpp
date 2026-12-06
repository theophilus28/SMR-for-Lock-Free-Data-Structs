#pragma once
#include "reclaimer.hpp"

class LeakyReclaimer final : public Reclaimer {
public:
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
