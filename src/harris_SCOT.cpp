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

void HarrisSCOTList::retire_chain(
    Node* first,
    Node* stop,
    std::size_t tid)
{
    Node* curr = first;

    while (curr != stop)
    {
        // getUnmarked(curr->Next)
        Node* next = tagged::ptr(
            curr->next.load(std::memory_order_seq_cst));

        // smr_retire(curr)
        reclaimer_.sched_for_reclaim(tid, curr);

        curr = next;
    }
}

HarrisSCOTList::Window HarrisSCOTList::find(
    int key,
    std::size_t tid,
    bool search)
{
retry:

    clear_hazards(tid);

    std::uintptr_t prev_next = 0;

    // prev points to the link leading to curr.
    std::atomic<std::uintptr_t>* prev_link = &head_->next;

    // curr = hp.protect(Head, Hp1)
    Node* curr = head_;

    reclaimer_.protect_ptr(tid, HP_CURR, curr);

    // next = hp.protect(curr->Next, Hp0)
    std::uintptr_t next_link =
        reclaimer_.try_reserve(tid, HP_NEXT, curr->next);

    while (curr != nullptr)
    {
        // ------------------------------------------
        // Safe traversal: curr->next is not marked.
        // ------------------------------------------

        if (!tagged::marked(next_link))
        {
            if (curr->key >= key)
                break;

            // Advance the predecessor.
            prev_link = &curr->next;
            prev_next = next_link;

            // hp.dup(Hp1, Hp2)
            // Protect the last safe predecessor.
            reclaimer_.protect_ptr(
                tid, HP_LAST_SAFE, curr);

            // hp.dup(Hp0, Hp3)
            // Protect the first node after it.
            reclaimer_.protect_ptr(
                tid,
                HP_FIRST_UNSAFE,
                tagged::ptr(next_link));
        }
        else
        {
            // --------------------------------------
            // Dangerous zone: curr is logically
            // deleted.
            //
            // Verify the last safe predecessor still
            // points to the first unsafe node.
            // --------------------------------------

            std::uintptr_t observed =
                prev_link->load(std::memory_order_seq_cst);

            if (observed != prev_next)
                goto retry;
        }

        // curr = getUnmarked(next)
        curr = tagged::ptr(next_link);

        // hp.dup(Hp0, Hp1)
        // Transfer protection from next to curr.
        reclaimer_.protect_ptr(
            tid, HP_CURR, curr);

        // next = hp.protect(curr->Next, Hp0)
        next_link =
            reclaimer_.try_reserve(
                tid, HP_NEXT, curr->next);
    }

    // ----------------------------------------------
    // Physically remove the entire deleted chain.
    // Search() does not perform this cleanup.
    // ----------------------------------------------

    if (!search &&
        prev_next != 0 &&
        prev_next != tagged::raw(curr))
    {
        std::uintptr_t expected = prev_next;

        // CAS(prev, prev_next, curr)
        if (!prev_link->compare_exchange_strong(
                expected,
                tagged::raw(curr),
                std::memory_order_seq_cst,
                std::memory_order_seq_cst))
        {
            goto retry;
        }

        // Successfully unlinked the deleted chain.
        // Retire every node between prev_next and curr.
        retire_chain(
            tagged::ptr(prev_next),
            curr,
            tid);
    }

    return {
        prev_link,
        curr,
        next_link
    };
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
