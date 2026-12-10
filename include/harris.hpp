#pragma once

#include "node.hpp"
#include "reclaimer.hpp"

#include <cstddef>
#include <cstdint>
/* Original Harris Interface */
class HarrisList {
public:
    explicit HarrisList(Reclaimer& reclaimer);
    ~HarrisList();

    HarrisList(const HarrisList&) = delete;
    HarrisList& operator=(const HarrisList&) = delete;

    bool insert(int key, std::size_t tid);
    bool remove(int key, std::size_t tid);
    bool contains(int key, std::size_t tid);

private:
    struct Window {
        Node* pred;
        std::uintptr_t pred_next;
        Node* curr;
        std::size_t pred_slot;
        std::size_t curr_slot;
    };

    Window find(int key, std::size_t tid);
    void release_slots(std::size_t tid);

    Reclaimer& reclaimer_;
    Node* head_;
    Node* tail_;
};