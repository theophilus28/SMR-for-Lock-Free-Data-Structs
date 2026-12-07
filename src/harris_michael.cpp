#include "harris_michael.hpp"
#include <limits>
#include <stdexcept>

namespace
{
    constexpr std::size_t kPredSlot = 0;
    constexpr std::size_t kCurrSlot = 1;
    constexpr std::size_t kSuccSlot = 2;
    constexpr std::size_t kRequiredSlots = 3;
}

HarrisMichaelList::HarrisMichaelList(Reclaimer &r) : reclaimer_(r)
{
    tail_ = new Node(std::numeric_limits<int>::max());
    head_ = new Node(std::numeric_limits<int>::min());
    head_->next.store(tagged::raw(tail_), std::memory_order_relaxed);
}

HarrisMichaelList::~HarrisMichaelList()
{
    // The caller must stop all workers before destroying the list.
    Node *n = head_;
    while (n)
    {
        Node *next = tagged::ptr(n->next.load(std::memory_order_relaxed));
        delete n;
        n = next;
    }
}

HarrisMichaelList::Window HarrisMichaelList::find(int key, std::size_t tid)
{
    // Three rotating hazard slots protect pred, curr, and succ.  EBR and
    // the leaky reclaimer ignore the slots, but share this traversal.
retry:
    reclaimer_.unreserve(tid, 0);
    reclaimer_.unreserve(tid, 1);
    reclaimer_.unreserve(tid, 2);

    Node *pred = head_; // Sentinel is never reclaimed.
    std::size_t pred_slot = kPredSlot;
    std::size_t curr_slot = kCurrSlot;
    std::size_t succ_slot = kSuccSlot;

    auto first = reclaimer_.try_reserve(tid, curr_slot, pred->next);
    Node *curr = tagged::ptr(first);

    for (;;)
    {
        // curr is protected before its next link is read.  try_reserve
        // publishes succ and validates the tagged link.
        const std::uintptr_t succ_link =
            reclaimer_.try_reserve(tid, succ_slot, curr->next);
        Node *succ = tagged::ptr(succ_link);

        // Confirm that pred is still the predecessor of curr.  This also
        // detects a logically deleted predecessor (its next link is marked).
        if (pred->next.load(std::memory_order_seq_cst) != tagged::raw(curr))
            goto retry;

        if (tagged::marked(succ_link))
        {
            // Harris-Michael helping: physically unlink a logically deleted
            // curr.  Only the thread whose CAS succeeds retires the node.
            auto expected = tagged::raw(curr);
            if (!pred->next.compare_exchange_strong(
                    expected, tagged::raw(succ),
                    std::memory_order_seq_cst, std::memory_order_seq_cst))
                goto retry;

            reclaimer_.sched_for_reclaim(tid, curr);

            // pred stays the same; succ becomes curr.  Rotate the slots so
            // the old curr slot can protect the next successor.
            curr = succ;
            const std::size_t old_curr_slot = curr_slot;
            curr_slot = succ_slot;
            succ_slot = old_curr_slot;
            continue;
        }

        if (curr->key >= key)
            return {pred, curr, pred_slot, curr_slot};

        // Advance one node.  The old curr and succ are already protected;
        // rotate their slots into pred and curr roles.
        pred = curr;
        const std::size_t old_pred_slot = pred_slot;
        pred_slot = curr_slot;
        curr = succ;
        curr_slot = succ_slot;
        succ_slot = old_pred_slot;
    }
}

bool HarrisMichaelList::insert(int key, std::size_t tid)
{
    if (key == std::numeric_limits<int>::min() || key == std::numeric_limits<int>::max())
        throw std::invalid_argument("sentinel key");

    reclaimer_.op_begin(tid);
    Node *fresh = new Node(key);

    for (;;)
    {
        const Window window = find(key, tid);
        Node *pred = window.pred;
        Node *curr = window.curr;

        if (curr->key == key)
        {
            delete fresh;
            reclaimer_.op_end(tid);
            return false;
        }

        fresh->next.store(tagged::raw(curr), std::memory_order_relaxed);
        auto expected = tagged::raw(curr);
        if (pred->next.compare_exchange_strong(
                expected, tagged::raw(fresh),
                std::memory_order_seq_cst, std::memory_order_seq_cst))
        {
            reclaimer_.op_end(tid);
            return true;
        }
        // The failed CAS means the window is stale; find a new one.
    }
}

bool HarrisMichaelList::remove(int key, std::size_t tid)
{
    if (key == std::numeric_limits<int>::min() || key == std::numeric_limits<int>::max())
        return false;

    reclaimer_.op_begin(tid);
    for (;;)
    {
        const Window window = find(key, tid);
        Node *pred = window.pred;
        Node *curr = window.curr;

        if (curr->key != key)
        {
            reclaimer_.op_end(tid);
            return false;
        }

        // Logical deletion is the linearization point.
        auto succ_link = curr->next.load(std::memory_order_seq_cst);
        if (tagged::marked(succ_link))
            continue;

        if (!curr->next.compare_exchange_strong(
                succ_link, succ_link | tagged::MARK,
                std::memory_order_seq_cst, std::memory_order_seq_cst))
            continue;

        // Best-effort physical unlink.  If it fails, find() or another
        // remover will help unlink and retire curr.
        auto expected = tagged::raw(curr);
        if (pred->next.compare_exchange_strong(
                expected, tagged::raw(tagged::ptr(succ_link)),
                std::memory_order_seq_cst, std::memory_order_seq_cst))
            reclaimer_.sched_for_reclaim(tid, curr);

        reclaimer_.op_end(tid);
        return true;
    }
}

bool HarrisMichaelList::contains(int key, std::size_t tid) {
    if (key == std::numeric_limits<int>::min() ||
        key == std::numeric_limits<int>::max())
        return false;

    reclaimer_.op_begin(tid);

retry:
    // Clear any hazard pointers left from a previous attempt.
    reclaimer_.unreserve(tid, 0);
    reclaimer_.unreserve(tid, 1);
    reclaimer_.unreserve(tid, 2);

    Node* pred = head_;  // Sentinel is never reclaimed.

    std::size_t pred_slot = 0;
    std::size_t curr_slot = 1;
    std::size_t succ_slot = 2;

    // Protect the first node.
    auto curr_link =
        reclaimer_.try_reserve(tid, curr_slot, pred->next);

    Node* curr = tagged::ptr(curr_link);

    while (curr->key < key) {
        // Protect the next node before advancing.
        auto succ_link =
            reclaimer_.try_reserve(tid, succ_slot, curr->next);

        Node* succ = tagged::ptr(succ_link);

        // Make sure curr is still reachable from pred.
        if (pred->next.load(std::memory_order_seq_cst)
            != tagged::raw(curr)) {
            goto retry;
        }

        // Advance the traversal and rotate hazard pointer slots.
        pred = curr;

        const std::size_t old_pred_slot = pred_slot;
        pred_slot = curr_slot;

        curr = succ;
        curr_slot = succ_slot;
        succ_slot = old_pred_slot;
    }

    // Check that the node exists and has not been logically deleted.
    const auto curr_next =
        curr->next.load(std::memory_order_seq_cst);

    const bool found =
        curr->key == key && !tagged::marked(curr_next);

    reclaimer_.op_end(tid);
    return found;
}