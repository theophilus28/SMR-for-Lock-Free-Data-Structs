
#include "harris_SCOT.hpp"

#include <stdexcept>

// --------------------------------------------------
// CONSTRUCTOR
// --------------------------------------------------

HarrisSCOTList::HarrisSCOTList(HPReclaimer &r)
    : reclaimer_(r)
{
    tail_ = new Node(std::numeric_limits<int>::max());
    head_ = new Node(std::numeric_limits<int>::min());

    head_->next.store(
        tagged::raw(tail_),
        std::memory_order_relaxed);
}

// --------------------------------------------------
// DESTRUCTOR
// --------------------------------------------------

HarrisSCOTList::~HarrisSCOTList()
{
    // All worker threads must have stopped.
    Node *curr = head_;

    while (curr)
    {
        Node *next = tagged::ptr(
            curr->next.load(std::memory_order_relaxed));

        delete curr;
        curr = next;
    }
}

// --------------------------------------------------
// HAZARD POINTER HELPERS
// --------------------------------------------------

void HarrisSCOTList::clear_hazards(std::size_t tid)
{
    for (std::size_t i = 0; i < HP_SLOTS; ++i)
    {
        reclaimer_.unreserve(tid, i);
    }
}

std::size_t HarrisSCOTList::free_slot(
    std::size_t pred_slot,
    std::size_t first_slot,
    std::size_t curr_slot)
{
    for (std::size_t i = 0; i < HP_SLOTS; ++i)
    {
        if (i != pred_slot &&
            i != first_slot &&
            i != curr_slot)
        {
            return i;
        }
    }

    throw std::logic_error(
        "SCOT: No available hazard pointer slot");
}

// --------------------------------------------------
// RETIRE A PHYSICALLY UNLINKED CHAIN
// --------------------------------------------------

void HarrisSCOTList::retire_chain(
    Node *first,
    Node *stop,
    std::size_t tid)
{
    Node *curr = first;

    while (curr != stop)
    {
        Node *next = tagged::ptr(
            curr->next.load(std::memory_order_seq_cst));

        reclaimer_.sched_for_reclaim(tid, curr);

        curr = next;
    }
}

// --------------------------------------------------
// FIND
// --------------------------------------------------

HarrisSCOTList::Window HarrisSCOTList::find(
    int key,
    std::size_t tid,
    bool search)
{
retry:

    clear_hazards(tid);

    // Last known safe predecessor.
    Node *pred = head_;

    // Dynamic hazard pointer roles.
    std::size_t pred_slot = 0;
    std::size_t first_slot = 1;
    std::size_t curr_slot = 1;

    // The head sentinel is never reclaimed,
    // so pred_slot does not initially need publication.

    // Protect the first node after the predecessor.
    std::uintptr_t prev_next =
        reclaimer_.try_reserve(
            tid,
            first_slot,
            pred->next);

    Node *curr = tagged::ptr(prev_next);

    // Attempt to recover from the currently protected
    // predecessor without restarting from the head.
    auto local_recovery = [&]() -> bool
    {
        // pred remains protected throughout recovery.
        // Its key must precede the target.
        if (pred->key >= key)
        {
            return false;
        }

        // Reuse a slot other than the predecessor slot.
        const std::size_t recovery_slot =
            (pred_slot + 1) % HP_SLOTS;

        const std::uintptr_t observed =
            reclaimer_.try_reserve(
                tid,
                recovery_slot,
                pred->next);

        // A marked predecessor cannot be used as
        // a safe recovery point.
        if (tagged::marked(observed))
        {
            return false;
        }

        Node *recovered = tagged::ptr(observed);

        if (recovered == nullptr)
        {
            return false;
        }

        // Restart traversal immediately after pred.
        prev_next = observed;
        curr = recovered;

        first_slot = recovery_slot;
        curr_slot = recovery_slot;

        return true;
    };

    for (;;)
    {
        if (curr == nullptr)
        {
            goto retry;
        }

        // Find a physical slot that does not protect
        // pred, the first unsafe node, or curr.
        const std::size_t next_slot =
            free_slot(
                pred_slot,
                first_slot,
                curr_slot);

        // Publish the successor's hazard pointer.
        const std::uintptr_t next_link =
            reclaimer_.try_reserve(
                tid,
                next_slot,
                curr->next);

        Node *next = tagged::ptr(next_link);

        // IMPORTANT:
        // Validate the anchor AFTER reserving the
        // successor, before advancing to it.
        //
        // This detects a concurrently detached chain.
        if (pred->next.load(
                std::memory_order_seq_cst) != prev_next)
        {
            if (local_recovery())
            {
                continue;
            }

            goto retry;
        }

        // ------------------------------------------
        // SAFE ZONE: current node is not marked.
        // ------------------------------------------

        if (!tagged::marked(next_link))
        {
            if (curr->key >= key)
            {
                // A marked chain exists between pred
                // and curr if prev_next != curr.
                if (!search &&
                    prev_next != tagged::raw(curr))
                {
                    std::uintptr_t expected = prev_next;

                    // Physically unlink the entire
                    // marked chain.
                    if (!pred->next.compare_exchange_strong(
                            expected,
                            tagged::raw(curr),
                            std::memory_order_seq_cst,
                            std::memory_order_seq_cst))
                    {
                        if (local_recovery())
                        {
                            continue;
                        }

                        goto retry;
                    }

                    // Only the successful unlinking
                    // thread retires the detached chain.
                    retire_chain(
                        tagged::ptr(prev_next),
                        curr,
                        tid);
                }

                // pred and curr remain protected.
                return {
                    &pred->next,
                    curr,
                    next_link};
            }

            // Advance the safe predecessor.
            //
            // Instead of copying hazard pointers,
            // rotate their logical roles.
            pred = curr;
            pred_slot = curr_slot;

            prev_next = next_link;

            // The next node becomes both the first
            // potentially unsafe node and current node.
            first_slot = next_slot;

            curr = next;
            curr_slot = next_slot;
        }

        // ------------------------------------------
        // DANGEROUS ZONE: current node is marked.
        // ------------------------------------------

        else
        {
            // Keep the predecessor and first unsafe
            // node protected in their original slots.
            //
            // Advance curr using the already protected
            // successor, without copying the pointer.
            curr = next;
            curr_slot = next_slot;
        }
    }
}

// --------------------------------------------------
// INSERT
// --------------------------------------------------

bool HarrisSCOTList::insert(
    int key,
    std::size_t tid)
{
    if (key == std::numeric_limits<int>::min() ||
        key == std::numeric_limits<int>::max())
    {
        throw std::invalid_argument("Sentinel key");
    }

    reclaimer_.op_begin(tid);

    Node *fresh = new Node(key);

    for (;;)
    {
        Window window = find(key, tid, false);

        Node *curr = window.curr;

        if (curr->key == key)
        {
            delete fresh;

            reclaimer_.op_end(tid);

            return false;
        }

        fresh->next.store(
            tagged::raw(curr),
            std::memory_order_relaxed);

        std::uintptr_t expected =
            tagged::raw(curr);

        if (window.prev_link->compare_exchange_strong(
                expected,
                tagged::raw(fresh),
                std::memory_order_seq_cst,
                std::memory_order_seq_cst))
        {
            reclaimer_.op_end(tid);

            return true;
        }

        // Window changed. Retry with the same
        // allocated node.
    }
}

// --------------------------------------------------
// REMOVE
// --------------------------------------------------

bool HarrisSCOTList::remove(
    int key,
    std::size_t tid)
{
    if (key == std::numeric_limits<int>::min() ||
        key == std::numeric_limits<int>::max())
    {
        return false;
    }

    reclaimer_.op_begin(tid);

    for (;;)
    {
        Window window = find(key, tid, false);

        Node *curr = window.curr;

        if (curr->key != key)
        {
            reclaimer_.op_end(tid);

            return false;
        }

        // Logical deletion.
        std::uintptr_t next =
            curr->next.load(std::memory_order_seq_cst);

        if (tagged::marked(next))
        {
            continue;
        }

        if (!curr->next.compare_exchange_strong(
                next,
                next | tagged::MARK,
                std::memory_order_seq_cst,
                std::memory_order_seq_cst))
        {
            continue;
        }

        // Best-effort physical deletion.
        std::uintptr_t expected =
            tagged::raw(curr);

        if (window.prev_link->compare_exchange_strong(
                expected,
                tagged::raw(tagged::ptr(next)),
                std::memory_order_seq_cst,
                std::memory_order_seq_cst))
        {
            reclaimer_.sched_for_reclaim(tid, curr);
        }

        reclaimer_.op_end(tid);

        return true;
    }
}

// --------------------------------------------------
// CONTAINS
// --------------------------------------------------

bool HarrisSCOTList::contains(
    int key,
    std::size_t tid)
{
    if (key == std::numeric_limits<int>::min() ||
        key == std::numeric_limits<int>::max())
    {
        return false;
    }

    reclaimer_.op_begin(tid);

    // Read-only traversal. Do not physically
    // unlink marked chains.
    Window window = find(key, tid, true);

    Node *curr = window.curr;

    const bool found =
        curr->key == key &&
        !tagged::marked(
            curr->next.load(
                std::memory_order_seq_cst));

    reclaimer_.op_end(tid);

    return found;
}
