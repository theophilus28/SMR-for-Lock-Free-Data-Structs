
#pragma once

#include "hazard_pointer.hpp"
#include "node.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
/* Harris w/ SCOT Interface */
class HarrisSCOTList
{
private:
    static constexpr std::size_t HP_SLOTS = 4;

    struct Window
    {
        std::atomic<std::uintptr_t> *prev_link;
        Node *curr;
        std::uintptr_t next_link;
    };

    HPReclaimer &reclaimer_;

    Node *head_;
    Node *tail_;

    Window find(
        int key,
        std::size_t tid,
        bool search);

    void clear_hazards(std::size_t tid);

    void retire_chain(
        Node *first,
        Node *stop,
        std::size_t tid);

    static std::size_t free_slot(
        std::size_t pred_slot,
        std::size_t first_slot,
        std::size_t curr_slot);

public:
    explicit HarrisSCOTList(HPReclaimer &r);

    ~HarrisSCOTList();

    HarrisSCOTList(const HarrisSCOTList &) = delete;

    HarrisSCOTList &operator=(
        const HarrisSCOTList &) = delete;

    bool insert(int key, std::size_t tid);

    bool remove(int key, std::size_t tid);

    bool contains(int key, std::size_t tid);
};
