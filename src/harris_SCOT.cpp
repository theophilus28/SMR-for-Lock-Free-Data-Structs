#include "harris_SCOT.hpp"

#include <stdexcept>

HarrisSCOTList::HarrisSCOTList(HPReclaimer& r)
    : reclaimer_(r)
{
    tail_ = new Node(std::numeric_limits<int>::max());
    head_ = new Node(std::numeric_limits<int>::min());

    head_->next.store(
        tagged::raw(tail_),
        std::memory_order_relaxed);
}

HarrisSCOTList::~HarrisSCOTList()
{
    // All worker threads must have stopped before destruction.
    Node* curr = head_;

    while (curr)
    {
        Node* next = tagged::ptr(
            curr->next.load(std::memory_order_relaxed));

        delete curr;

        if (!next)
            break;

        curr = next;
    }
}

void HarrisSCOTList::clear_hazards(std::size_t tid)
{
    for (std::size_t i = 0; i < HP_SLOTS; ++i)
        reclaimer_.unreserve(tid, i);
}

// Retire every node in an already-unlinked chain.
// The successor is read before the current node is retired.
void HarrisSCOTList::retire_chain(
    Node* first,
    Node* stop,
    std::size_t tid)
{
    Node* curr = first;

    while (curr != stop)
    {
        std::uintptr_t link =
            curr->next.load(std::memory_order_seq_cst);

        Node* next = tagged::ptr(link);

        reclaimer_.sched_for_reclaim(tid, curr);

        curr = next;
    }
}

// SCOT traversal.
//
// search = true:
//     Optimistic read-only traversal. Does not unlink chains.
//
// search = false:
//     Traversal may unlink an entire chain of marked nodes.
HarrisSCOTList::Window HarrisSCOTList::find(
    int key,
    std::size_t tid,
    bool search)
{
retry:

    clear_hazards(tid);

    std::uintptr_t prev_next = 0;

    std::atomic<std::uintptr_t>* prev_link =
        &head_->next;

    Node* curr = head_;

    // HP1 protects current.
    reclaimer_.protect_ptr(tid, HP_CURR, curr);

    // HP0 protects next.
    std::uintptr_t next_link =
        reclaimer_.try_reserve(
            tid, HP_NEXT, curr->next);

    for (;;)
    {
        // ------------------------------------------
        // Phase 1: Normal / safe traversal
        // ------------------------------------------

        while (!tagged::marked(next_link))
        {
            if (curr->key >= key)
                goto cleanup;

            // Remember the exact tagged link from prev_link to the next node.
            prev_next = next_link;
            prev_link = &curr->next;

            // HP3 protects the last safe predecessor.
            reclaimer_.protect_ptr(
                tid, HP_LAST_SAFE, curr);

            // Advance to next.
            curr = tagged::ptr(next_link);

            reclaimer_.protect_ptr(
                tid, HP_CURR, curr);

            next_link =
                reclaimer_.try_reserve(
                    tid, HP_NEXT, curr->next);
        }

        // ------------------------------------------
        // Phase 2: Dangerous zone
        //
        // curr is now the first logically deleted
        // node in a chain, and prev_next holds the
        // tagged pointer to curr in *prev_link.
        // ------------------------------------------

        reclaimer_.protect_ptr(
            tid, HP_FIRST_UNSAFE, curr);

        do
        {
            // Move through the deleted chain.
            curr = tagged::ptr(next_link);

            reclaimer_.protect_ptr(
                tid, HP_CURR, curr);

            next_link =
                reclaimer_.try_reserve(
                    tid, HP_NEXT, curr->next);

            // Validate that the last safe predecessor
            // still holds the same tagged link into the chain.
            std::uintptr_t observed =
                prev_link->load(
                    std::memory_order_seq_cst);

            if (observed != prev_next)
            {
                prev_next = observed;
                goto local_recovery;
            }

        } while (tagged::marked(next_link));
    }

cleanup:

    // Ensure curr itself is not logically deleted before returning.
    if (tagged::marked(next_link))
        goto retry;

    // ------------------------------------------
    // Remove an entire chain of marked nodes
    // with one CAS.
    // ------------------------------------------

    if (!search &&
        prev_next != 0 &&
        tagged::ptr(prev_next) != curr)
    {
        std::uintptr_t expected = prev_next;

        if (!prev_link->compare_exchange_strong(
                expected,
                tagged::raw(curr),
                std::memory_order_seq_cst,
                std::memory_order_seq_cst))
        {
            prev_next = expected;
            goto local_recovery;
        }

        // We successfully unlinked the chain.
        // Only this successful CAS owner retires it.
        retire_chain(
            tagged::ptr(prev_next),
            curr,
            tid);
    }
    else if (!search && prev_next != 0)
    {
        // Confirm *prev_link still points to curr without a concurrent change.
        std::uintptr_t observed =
            prev_link->load(std::memory_order_seq_cst);

        if (tagged::marked(observed) || tagged::ptr(observed) != curr)
        {
            prev_next = observed;
            goto local_recovery;
        }
    }

    return {
        prev_link,
        curr,
        next_link
    };

local_recovery:

    // The predecessor link changed while traversing
    // the dangerous zone or unlinking a chain.
    //
    // Recover by protecting the new target and
    // validating the link again.

    for (;;)
    {
        std::uintptr_t observed =
            prev_link->load(
                std::memory_order_seq_cst);

        // The last safe predecessor was also deleted.
        // Restart from the head.
        if (tagged::marked(observed))
            goto retry;

        Node* candidate = tagged::ptr(observed);

        // Publish before validating the source link.
        reclaimer_.protect_ptr(
            tid, HP_FIRST_UNSAFE, candidate);

        if (prev_link->load(
                std::memory_order_seq_cst) == observed)
        {
            prev_next = observed;
            curr = candidate;
            reclaimer_.protect_ptr(
                tid, HP_CURR, curr);
            break;
        }
    }

    next_link =
        reclaimer_.try_reserve(
            tid, HP_NEXT, curr->next);

    // Resume the dangerous-zone traversal.
    while (tagged::marked(next_link))
    {
        curr = tagged::ptr(next_link);

        reclaimer_.protect_ptr(
            tid, HP_CURR, curr);

        next_link =
            reclaimer_.try_reserve(
                tid, HP_NEXT, curr->next);

        if (prev_link->load(
                std::memory_order_seq_cst) != prev_next)
        {
            goto local_recovery;
        }
    }

    goto cleanup;
}

// --------------------------------------------------
// INSERT
// --------------------------------------------------

bool HarrisSCOTList::insert(int key, std::size_t tid)
{
    if (key == std::numeric_limits<int>::min() ||
        key == std::numeric_limits<int>::max())
    {
        throw std::invalid_argument("Sentinel key");
    }

    reclaimer_.op_begin(tid);

    Node* fresh = new Node(key);

    for (;;)
    {
        Window window = find(key, tid, false);

        Node* curr = window.curr;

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

        // The window changed. Retry.
    }
}

// --------------------------------------------------
// REMOVE
// --------------------------------------------------

bool HarrisSCOTList::remove(int key, std::size_t tid)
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

        Node* curr = window.curr;

        if (curr->key != key)
        {
            reclaimer_.op_end(tid);
            return false;
        }

        // Logical deletion.
        std::uintptr_t next =
            curr->next.load(std::memory_order_seq_cst);

        if (tagged::marked(next))
            continue;

        if (!curr->next.compare_exchange_strong(
                next,
                next | tagged::MARK,
                std::memory_order_seq_cst,
                std::memory_order_seq_cst))
        {
            continue;
        }

        // Attempt to physically unlink curr.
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

bool HarrisSCOTList::contains(int key, std::size_t tid)
{
    if (key == std::numeric_limits<int>::min() ||
        key == std::numeric_limits<int>::max())
    {
        return false;
    }

    reclaimer_.op_begin(tid);

    // Read-only optimistic traversal.
    Window window = find(key, tid, true);

    Node* curr = window.curr;

    bool found =
        curr->key == key &&
        !tagged::marked(
            curr->next.load(std::memory_order_seq_cst));

    reclaimer_.op_end(tid);

    return found;
}
