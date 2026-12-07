#pragma once
#include <cstddef>
#include <cstdint>
#include <atomic>

struct Node;

// Thread contexts will later hold EBR epoch state or hazard-pointer slots.
class Reclaimer
{
public:
    virtual ~Reclaimer() = default;
    virtual void register_thread(std::size_t thread_id, std::size_t num) = 0;
    virtual void unregister_thread(std::size_t thread_id) = 0;
    virtual void op_begin(std::size_t thread_id) = 0;
    virtual void op_end(std::size_t thread_id) = 0;
    // Protect and validate a tagged link; caller must validate traversal adjacency.
    virtual std::uintptr_t try_reserve(std::size_t thread_id, std::size_t slot,
                                       const std::atomic<std::uintptr_t> &link) = 0;
    virtual void unreserve(std::size_t thread_id, std::size_t slot) = 0;
    virtual void sched_for_reclaim(std::size_t thread_id, Node *node) = 0;
    // virtual std::size_t retired_count() const = 0;
    // virtual std::size_t reclaimed_count() const = 0;
    // virtual std::size_t unreclaimed_count() const = 0;
    // virtual std::size_t peak_unreclaimed() const = 0;
    virtual std::size_t retired_count() const
    {
        return 0;
    }

    virtual std::size_t reclaimed_count() const
    {
        return 0;
    }

    virtual std::size_t unreclaimed_count() const
    {
        return 0;
    }

    virtual std::size_t peak_unreclaimed() const
    {
        return 0;
    }
};
