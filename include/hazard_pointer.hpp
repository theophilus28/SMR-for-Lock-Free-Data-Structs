#pragma once
#include "reclaimer.hpp"
#include "node.hpp"

#include <vector>
#include <memory>
#include <mutex>
#include <atomic>
#include <cstddef>
/* Hazard Pointer header file, establishes thread context and mantains counts for reclaimed nodes */
class HPReclaimer final : public Reclaimer
{

private:
    struct ThreadContext
    {
        std::vector<Node *> pending_reclaims;
        std::unique_ptr<std::atomic<Node *>[]> reservations;
        const std::size_t num;
        ThreadContext(std::size_t n);
    };
    std::vector<std::unique_ptr<ThreadContext>> contexts;
    std::mutex contexts_mutex;
    bool is_reserved(Node *node);
    void wait_until_unreserved(Node *node);
    void reclaim_pending(std::size_t thread_id);

    std::atomic<std::size_t> retired_{0};
    std::atomic<std::size_t> reclaimed_{0};
    std::atomic<std::size_t> outstanding_{0};
    std::atomic<std::size_t> peak_{0};

public:
    explicit HPReclaimer(std::size_t max_threads);
    ~HPReclaimer() override;

    void register_thread(std::size_t, std::size_t) override;
    void unregister_thread(std::size_t) override;
    void op_begin(std::size_t) override;
    void op_end(std::size_t) override;
    std::uintptr_t try_reserve(std::size_t, std::size_t,
                               const std::atomic<std::uintptr_t> &link) override;
    void unreserve(std::size_t, std::size_t) override;
    void sched_for_reclaim(std::size_t, Node *) override;
    void protect_ptr(std::size_t tid, std::size_t slot, Node* node);

    std::size_t retired_count() const
    {
        return retired_.load();
    }

    std::size_t reclaimed_count() const
    {
        return reclaimed_.load();
    }

    std::size_t unreclaimed_count() const
    {
        return outstanding_.load();
    }

    std::size_t peak_unreclaimed() const
    {
        return peak_.load();
    }
};