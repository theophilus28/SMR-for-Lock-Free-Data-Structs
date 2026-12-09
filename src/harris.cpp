#include "harris.hpp"

#include <limits>
#include <stdexcept>

namespace {
constexpr std::size_t kPredSlot = 0;
constexpr std::size_t kCurrSlot = 1;
constexpr std::size_t kSuccSlot = 2;
}  // namespace

HarrisList::HarrisList(Reclaimer& r) : reclaimer_(r) {
    tail_ = new Node(std::numeric_limits<int>::max());
    head_ = new Node(std::numeric_limits<int>::min());
    head_->next.store(tagged::raw(tail_), std::memory_order_relaxed);
}

HarrisList::~HarrisList() {
    Node* n = head_;
    while (n != nullptr) {
        Node* next = tagged::ptr(n->next.load(std::memory_order_relaxed));
        delete n;
        n = next;
    }
}

void HarrisList::release_slots(std::size_t tid) {
    reclaimer_.unreserve(tid, kPredSlot);
    reclaimer_.unreserve(tid, kCurrSlot);
    reclaimer_.unreserve(tid, kSuccSlot);
}

// Harris (2001) traversal:
// Finds (pred, curr) such that pred is the last unmarked node with key < target
// and curr is the first unmarked node with key >= target, excising any
// contiguous chain of marked nodes between pred and curr in a single CAS.
HarrisList::Window HarrisList::find(int key, std::size_t tid) {
retry:
    release_slots(tid);

    std::size_t pred_slot = kPredSlot;
    std::size_t curr_slot = kCurrSlot;
    std::size_t succ_slot = kSuccSlot;

    Node* pred = head_;
    std::uintptr_t pred_next = reclaimer_.try_reserve(tid, pred_slot, head_->next);
    if (tagged::marked(pred_next)) {
        goto retry;
    }

    Node* curr = tagged::ptr(pred_next);
    std::uintptr_t curr_next = reclaimer_.try_reserve(tid, curr_slot, curr->next);

    // Advance past any marked nodes or nodes with key < target.
    while (tagged::marked(curr_next) || (curr != tail_ && curr->key < key)) {
        if (!tagged::marked(curr_next)) {
            pred = curr;
            pred_next = curr_next;
            reclaimer_.unreserve(tid, pred_slot);
            const std::size_t old_pred_slot = pred_slot;
            pred_slot = curr_slot;
            curr_slot = succ_slot;
            succ_slot = old_pred_slot;
        } else {
            reclaimer_.unreserve(tid, curr_slot);
            const std::size_t old_curr_slot = curr_slot;
            curr_slot = succ_slot;
            succ_slot = old_curr_slot;
        }

        curr = tagged::ptr(curr_next);
        if (curr == nullptr) {
            goto retry;
        }
        curr_next = reclaimer_.try_reserve(tid, curr_slot, curr->next);
    }

    // If no marked nodes were skipped, pred's next already points to curr.
    if (tagged::ptr(pred_next) == curr) {
        if (curr != tail_ && tagged::marked(curr->next.load(std::memory_order_seq_cst))) {
            goto retry;
        }
        return {pred, pred_next, curr, pred_slot, curr_slot};
    }

    // Excise the entire contiguous marked chain between pred and curr with one CAS.
    std::uintptr_t expected = pred_next;
    const std::uintptr_t desired = tagged::raw(curr);
    if (!pred->next.compare_exchange_strong(
            expected, desired,
            std::memory_order_seq_cst, std::memory_order_seq_cst)) {
        goto retry;
    }

    // Retire every marked node in the unlinked chain after reading its successor.
    Node* walker = tagged::ptr(pred_next);
    while (walker != nullptr && walker != curr) {
        Node* next = tagged::ptr(walker->next.load(std::memory_order_seq_cst));
        reclaimer_.sched_for_reclaim(tid, walker);
        walker = next;
    }

    if (curr != tail_ && tagged::marked(curr->next.load(std::memory_order_seq_cst))) {
        goto retry;
    }

    return {pred, desired, curr, pred_slot, curr_slot};
}

bool HarrisList::insert(int key, std::size_t tid) {
    if (key == std::numeric_limits<int>::min() ||
        key == std::numeric_limits<int>::max()) {
        throw std::invalid_argument("sentinel key");
    }

    reclaimer_.op_begin(tid);
    Node* fresh = new Node(key);

    for (;;) {
        Window window = find(key, tid);
        if (window.curr != tail_ && window.curr->key == key) {
            delete fresh;
            release_slots(tid);
            reclaimer_.op_end(tid);
            return false;
        }

        fresh->next.store(tagged::raw(window.curr), std::memory_order_relaxed);
        std::uintptr_t expected = tagged::raw(window.curr);
        if (window.pred->next.compare_exchange_strong(
                expected, tagged::raw(fresh),
                std::memory_order_seq_cst, std::memory_order_seq_cst)) {
            release_slots(tid);
            reclaimer_.op_end(tid);
            return true;
        }
    }
}

bool HarrisList::remove(int key, std::size_t tid) {
    if (key == std::numeric_limits<int>::min() ||
        key == std::numeric_limits<int>::max()) {
        return false;
    }

    reclaimer_.op_begin(tid);

    for (;;) {
        Window window = find(key, tid);
        if (window.curr == tail_ || window.curr->key != key) {
            release_slots(tid);
            reclaimer_.op_end(tid);
            return false;
        }

        Node* target = window.curr;
        std::uintptr_t succ_link = target->next.load(std::memory_order_seq_cst);
        if (tagged::marked(succ_link)) {
            continue;
        }

        if (!target->next.compare_exchange_strong(
                succ_link, succ_link | tagged::MARK,
                std::memory_order_seq_cst, std::memory_order_seq_cst)) {
            continue;
        }

        // Best-effort single-node physical unlink; remaining marked nodes are
        // excised and retired by subsequent find() calls.
        std::uintptr_t expected = tagged::raw(target);
        const std::uintptr_t target_next = tagged::raw(tagged::ptr(succ_link));
        if (window.pred->next.compare_exchange_strong(
                expected, target_next,
                std::memory_order_seq_cst, std::memory_order_seq_cst)) {
            reclaimer_.sched_for_reclaim(tid, target);
        }

        release_slots(tid);
        reclaimer_.op_end(tid);
        return true;
    }
}

bool HarrisList::contains(int key, std::size_t tid) {
    if (key == std::numeric_limits<int>::min() ||
        key == std::numeric_limits<int>::max()) {
        return false;
    }

    reclaimer_.op_begin(tid);
    Window window = find(key, tid);
    const bool found =
        (window.curr != tail_) &&
        (window.curr->key == key) &&
        !tagged::marked(window.curr->next.load(std::memory_order_seq_cst));
    release_slots(tid);
    reclaimer_.op_end(tid);
    return found;
}