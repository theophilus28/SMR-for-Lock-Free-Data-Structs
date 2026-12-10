#pragma once
#include "reclaimer.hpp"
/* Leaky Interface, methods are primarily no-ops */
class LeakyReclaimer final : public Reclaimer
{
public:
    void register_thread(std::size_t, std::size_t) override {}
    void unregister_thread(std::size_t) override {}
    void op_begin(std::size_t) override {}
    void op_end(std::size_t) override {}
    std::uintptr_t try_reserve(std::size_t, std::size_t,
                               const std::atomic<std::uintptr_t> &link) override
    {
        return link.load(std::memory_order_seq_cst);
    }
    void unreserve(std::size_t, std::size_t) override {}
    void sched_for_reclaim(std::size_t tid, Node *node) override
    {
        (void)tid;
        (void)node;

        retired_count_.fetch_add(1, std::memory_order_relaxed);
    }
    std::size_t retired_count() const override
    {
        return retired_count_.load(std::memory_order_relaxed);
    }
    std::size_t reclaimed_count() const override
    {
        return 0;
    }
    std::size_t unreclaimed_count() const override
    {
        return retired_count();
    }
    std::size_t peak_unreclaimed() const override
    {
        return retired_count();
    }

private:
    std::atomic<std::size_t> retired_count_{0};
};
