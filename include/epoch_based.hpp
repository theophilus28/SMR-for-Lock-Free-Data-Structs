#pragma once
#include "reclaimer.hpp"
#include "node.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>
/* EBR header*/
// Nonblocking counter-snapshot variant of Chapter 19, Fig. 19.8.
class EBRReclaimer final : public Reclaimer
{
    struct Batch
    {
        std::vector<Node *> nodes;
        std::vector<std::uint64_t> snapshot;
    };
    struct alignas(64) ThreadContext
    {
        std::atomic<std::uint64_t> counter{0};
        std::vector<Node *> pending_reclaims;
        std::deque<Batch> deferred;
        std::size_t operations{0};
    };
    const std::size_t max_threads_;
    std::unique_ptr<ThreadContext[]> contexts_;
    static constexpr std::size_t batch_size_ = 64;
    static constexpr std::size_t scan_interval_ = 64;
    std::atomic<std::size_t> retired_{0}, reclaimed_{0};
    std::atomic<std::size_t> outstanding_{0}, peak_{0};
    void seal_batch(ThreadContext &ctx);
    bool safe(const Batch &batch) const;
    void collect(ThreadContext &ctx);
    void reclaim_node(Node *node);

public:
    explicit EBRReclaimer(std::size_t max_threads);
    ~EBRReclaimer() override;
    void register_thread(std::size_t thread_id, std::size_t num) override;
    void unregister_thread(std::size_t thread_id) override;
    void op_begin(std::size_t thread_id) override;
    void op_end(std::size_t thread_id) override;
    std::uintptr_t try_reserve(std::size_t thread_id, std::size_t slot,
                               const std::atomic<std::uintptr_t> &link) override;
    void unreserve(std::size_t thread_id, std::size_t slot) override;
    void sched_for_reclaim(std::size_t thread_id, Node *node) override;
    // Call only after every worker has stopped accessing the list.
    void drain();
    std::size_t retired_count() const override { return retired_.load(); }
    std::size_t reclaimed_count() const override { return reclaimed_.load(); }
    std::size_t unreclaimed_count() const override { return outstanding_.load(); }
    std::size_t peak_unreclaimed() const override { return peak_.load(); }
};
