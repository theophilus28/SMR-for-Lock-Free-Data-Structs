#include "hazard_pointer.hpp"
#include "node.hpp"

#include <stdexcept>
#include <thread>
#include <algorithm>
#include <unordered_set>

HPReclaimer::ThreadContext::ThreadContext(std::size_t n)
    : reservations(std::make_unique<std::atomic<Node *>[]>(n)), num(n)
{
    for (std::size_t i = 0; i < num; ++i)
        reservations[i].store(nullptr, std::memory_order_seq_cst);
}

HPReclaimer::HPReclaimer(std::size_t max_threads) : contexts(max_threads) {}

HPReclaimer::~HPReclaimer()
{
    // Requires all worker threads to have stopped and unregistered.
    for (auto &ctx : contexts)
    {
        if (!ctx)
            continue;
        for (Node *node : ctx->pending_reclaims)
            delete node;
        ctx->pending_reclaims.clear();
    }
}

void HPReclaimer::register_thread(std::size_t tid, std::size_t num)
{
    std::lock_guard<std::mutex> lock(contexts_mutex);
    if (tid >= contexts.size())
        throw std::out_of_range("Invalid thread ID");
    if (contexts[tid])
        throw std::logic_error("Thread already registered");
    if (num < 3)
        throw std::invalid_argument("Harris-Michael traversal requires 3 hazard slots");
    contexts[tid] = std::make_unique<ThreadContext>(num);
}

void HPReclaimer::unregister_thread(std::size_t tid)
{
    if (tid >= contexts.size() || !contexts[tid])
        throw std::logic_error("Thread not registered");
    auto &ctx = *contexts[tid];
    for (std::size_t i = 0; i < ctx.num; ++i)
        ctx.reservations[i].store(nullptr, std::memory_order_seq_cst);
    reclaim_pending(tid);
    // Keep the context allocated: other threads may scan its hazard slots.
}

void HPReclaimer::op_begin(std::size_t tid)
{
    if (tid >= contexts.size() || !contexts[tid])
        throw std::logic_error("Thread not registered");
}

void HPReclaimer::op_end(std::size_t tid)
{
    if (tid >= contexts.size() || !contexts[tid])
        throw std::logic_error("Thread not registered");
    auto &ctx = *contexts[tid];
    for (std::size_t i = 0; i < ctx.num; ++i)
        ctx.reservations[i].store(nullptr, std::memory_order_seq_cst);
    reclaim_pending(tid);
}

std::uintptr_t HPReclaimer::try_reserve(
    std::size_t tid, std::size_t slot,
    const std::atomic<std::uintptr_t> &link)
{
    if (tid >= contexts.size() || !contexts[tid])
        throw std::logic_error("Thread not registered");
    auto &ctx = *contexts[tid];
    if (slot >= ctx.num)
        throw std::out_of_range("Invalid hazard pointer slot");

    auto &hazard = ctx.reservations[slot];
    for (;;)
    {
        const std::uintptr_t value = link.load(std::memory_order_seq_cst);
        hazard.store(tagged::ptr(value), std::memory_order_seq_cst);
        if (link.load(std::memory_order_seq_cst) == value)
            return value;
        hazard.store(nullptr, std::memory_order_seq_cst);
    }
}

void HPReclaimer::unreserve(std::size_t tid, std::size_t slot)
{
    if (tid >= contexts.size() || !contexts[tid])
        throw std::logic_error("Thread not registered");
    if (slot >= contexts[tid]->num)
        throw std::out_of_range("Invalid hazard pointer slot");
    contexts[tid]->reservations[slot].store(nullptr, std::memory_order_seq_cst);
}

void HPReclaimer::sched_for_reclaim(std::size_t tid, Node *node)
{
    if (tid >= contexts.size() || !contexts[tid])
        throw std::logic_error("Thread not registered");
    if (!node)
        return;
    contexts[tid]->pending_reclaims.push_back(node);
    retired_.fetch_add(1);
    const std::size_t current = outstanding_.fetch_add(1) + 1;
    std::size_t peak = peak_.load();
    while (current > peak &&
           !peak_.compare_exchange_weak(peak, current))
    {
    }
    if (contexts[tid]->pending_reclaims.size() >= 32)
        reclaim_pending(tid);
}

bool HPReclaimer::is_reserved(Node *node)
{
    for (const auto &ctx : contexts)
    {
        if (!ctx)
            continue;
        for (std::size_t i = 0; i < ctx->num; ++i)
        {
            if (ctx->reservations[i].load(std::memory_order_seq_cst) == node)
                return true;
        }
    }
    return false;
}

void HPReclaimer::wait_until_unreserved(Node *node)
{
    while (is_reserved(node))
        std::this_thread::yield();
}

void HPReclaimer::reclaim_pending(std::size_t tid)
{
    auto &pending = contexts[tid]->pending_reclaims;
    auto it = pending.begin();
    while (it != pending.end())
    {
        if (is_reserved(*it))
        {
            ++it;
        }
        else
        {
            delete *it;
            reclaimed_.fetch_add(1);
            outstanding_.fetch_sub(1);
            it = pending.erase(it);
        }
    }
}

void HPReclaimer::protect_ptr(
    std::size_t tid,
    std::size_t slot,
    Node* node)
{
    if (tid >= contexts.size() || !contexts[tid])
        throw std::logic_error("Thread not registered");

    if (slot >= contexts[tid]->num)
        throw std::out_of_range("Invalid hazard pointer slot");

    contexts[tid]->reservations[slot].store(
        node, std::memory_order_seq_cst);
}