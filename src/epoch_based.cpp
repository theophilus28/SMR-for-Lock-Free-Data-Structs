#include "epoch_based.hpp"
#include <cassert>
#include <stdexcept>
#include <utility>
#include <exception>

EBRReclaimer::EBRReclaimer(std::size_t max_threads)
    : max_threads_(max_threads), contexts_(std::make_unique<ThreadContext[]>(max_threads))
{
    if (!max_threads)
        throw std::invalid_argument("max_threads must be positive");
}
EBRReclaimer::~EBRReclaimer() { drain(); }

void EBRReclaimer::register_thread(std::size_t tid, std::size_t num)
{
    (void)num; // EBR does not use reservation slots.
    if (tid >= max_threads_)
        throw std::out_of_range("thread ID");
    assert((contexts_[tid].counter.load() & 1) == 0);
    // Never reset the counter: older snapshots may still reference it.
}
void EBRReclaimer::unregister_thread(std::size_t tid)
{
    auto &ctx = contexts_[tid];
    assert((ctx.counter.load() & 1) == 0);
    seal_batch(ctx);
    collect(ctx);
    // Keep unreclaimable batches until this ID is reused or drain().
}
void EBRReclaimer::op_begin(std::size_t tid)
{
    auto old = contexts_[tid].counter.fetch_add(1);
    assert((old & 1) == 0);
    (void)old;
}
void EBRReclaimer::op_end(std::size_t tid)
{
    auto &ctx = contexts_[tid];
    auto old = ctx.counter.fetch_add(1);
    assert((old & 1) != 0);
    (void)old;
    if (++ctx.operations % scan_interval_ == 0 ||
        ctx.pending_reclaims.size() >= batch_size_)
    {
        seal_batch(ctx);
        collect(ctx);
    }
}
std::uintptr_t EBRReclaimer::try_reserve(std::size_t tid, std::size_t slot,
                                         const std::atomic<std::uintptr_t> &link)
{
    (void)tid;
    (void)slot;
    return link.load(); // Preserve the logical deletion mark.
}
void EBRReclaimer::unreserve(std::size_t tid, std::size_t slot)
{
    (void)tid;
    (void)slot;
}
void EBRReclaimer::sched_for_reclaim(std::size_t tid, Node *node)
{
    assert((contexts_[tid].counter.load() & 1) != 0);
    contexts_[tid].pending_reclaims.push_back(node);
    retired_.fetch_add(1);
    auto count = outstanding_.fetch_add(1) + 1;
    auto peak = peak_.load();
    while (peak < count && !peak_.compare_exchange_weak(peak, count))
    {
    }
}
void EBRReclaimer::seal_batch(ThreadContext &ctx)
{
    if (ctx.pending_reclaims.empty())
        return;
    Batch batch;
    batch.snapshot.resize(max_threads_);
    // All nodes were physically unlinked before these observations.
    for (std::size_t i = 0; i < max_threads_; ++i)
        batch.snapshot[i] = contexts_[i].counter.load();
    ctx.deferred.push_back(std::move(batch));
    ctx.deferred.back().nodes.swap(ctx.pending_reclaims);
}
bool EBRReclaimer::safe(const Batch &batch) const
{
    for (std::size_t i = 0; i < max_threads_; ++i)
    {
        auto saved = batch.snapshot[i];
        if ((saved & 1) && contexts_[i].counter.load() == saved)
            return false;
    }
    return true;
}
void EBRReclaimer::collect(ThreadContext &ctx)
{
    // FIFO: a blocked older snapshot also blocks later batches
    // until that same operation finishes (assuming no counter wrap).
    while (!ctx.deferred.empty() && safe(ctx.deferred.front()))
    {
        for (Node *node : ctx.deferred.front().nodes)
            reclaim_node(node);
        ctx.deferred.pop_front();
    }
}
void EBRReclaimer::reclaim_node(Node *node)
{
    delete node;
    reclaimed_.fetch_add(1);
    outstanding_.fetch_sub(1);
}
void EBRReclaimer::drain()
{
    // Requires external quiescence, e.g. all workers joined.
    for (std::size_t i = 0; i < max_threads_; ++i)
        if (contexts_[i].counter.load() & 1)
            std::terminate();
    for (std::size_t i = 0; i < max_threads_; ++i)
    {
        auto &ctx = contexts_[i];
        for (Node *node : ctx.pending_reclaims)
            reclaim_node(node);
        ctx.pending_reclaims.clear();
        for (auto &batch : ctx.deferred)
            for (Node *node : batch.nodes)
                reclaim_node(node);
        ctx.deferred.clear();
    }
}
