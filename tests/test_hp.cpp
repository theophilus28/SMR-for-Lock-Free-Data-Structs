
#include "hazard_pointer.hpp"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <future>

using namespace std::chrono_literals;

static void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << std::endl;
        std::exit(EXIT_FAILURE);
    }
}

static void test_basic() {
    HPReclaimer r(1);
    r.register_thread(0, 3);

    Node* node = new Node(42);

    r.op_begin(0);
    r.sched_for_reclaim(0, node);
    r.op_end(0);

    check(r.retired_count() == 1, "one retirement");
    check(r.reclaimed_count() == 1, "unreserved node reclaimed");
    check(r.unreclaimed_count() == 0, "no outstanding nodes");

    r.unregister_thread(0);
}

// A reader protects a node while another thread retires it.
static void test_reservation() {
    HPReclaimer r(2);

    // Register contexts before starting concurrent operations.
    r.register_thread(0, 3);
    r.register_thread(1, 3);

    Node* node = new Node(123);
    std::atomic<std::uintptr_t> link{tagged::raw(node)};

    std::promise<void> ready, release;
    auto ready_f = ready.get_future();
    auto release_f = release.get_future();

    std::thread reader([&] {
        r.op_begin(0);

        Node* held = tagged::ptr(r.try_reserve(0, 0, link));

        ready.set_value();
        release_f.wait();

        check(held->key == 123,
              "reader can access node while hazard pointer is active");

        r.unreserve(0, 0);
        r.op_end(0);
    });

    ready_f.wait();

    // Writer unlinks and retires the node.
    r.op_begin(1);
    link.store(0);
    r.sched_for_reclaim(1, node);
    r.op_end(1);

    check(r.retired_count() == 1, "node retired");
    check(r.reclaimed_count() == 0,
          "hazard pointer prevents reclamation");
    check(r.unreclaimed_count() == 1,
          "protected node remains outstanding");

    release.set_value();
    reader.join();

    // A later scan should now reclaim the node.
    r.op_begin(1);
    r.op_end(1);

    check(r.reclaimed_count() == 1,
          "node reclaimed after hazard pointer cleared");
    check(r.unreclaimed_count() == 0,
          "no outstanding nodes after release");

    r.unregister_thread(0);
    r.unregister_thread(1);
}

// A stalled reader protects one node while many other nodes are retired.
static void test_stalled_reader() {
    HPReclaimer r(2);

    r.register_thread(0, 3);
    r.register_thread(1, 3);

    constexpr int count = 128;

    Node* held_node = new Node(-1);
    std::atomic<std::uintptr_t> link{tagged::raw(held_node)};

    std::promise<void> ready, release;
    auto ready_f = ready.get_future();
    auto release_f = release.get_future();

    std::thread reader([&] {
        r.op_begin(0);

        Node* held = tagged::ptr(r.try_reserve(0, 0, link));

        ready.set_value();
        release_f.wait();

        check(held->key == -1,
              "stalled reader can still access protected node");

        r.unreserve(0, 0);
        r.op_end(0);
    });

    ready_f.wait();

    // Retire the protected node and many unrelated nodes.
    r.op_begin(1);

    link.store(0);
    r.sched_for_reclaim(1, held_node);

    for (int i = 0; i < count; ++i) {
        r.sched_for_reclaim(1, new Node(i));
    }

    r.op_end(1);

    check(r.retired_count() == count + 1,
          "all nodes retired");

    // HP should reclaim every unprotected node.
    check(r.reclaimed_count() == count,
          "unprotected nodes reclaimed despite stalled reader");

    check(r.unreclaimed_count() == 1,
          "only protected node remains outstanding");

    check(r.peak_unreclaimed() >= 1,
          "peak outstanding count tracked");

    release.set_value();
    reader.join();

    // Scan again after the reader releases its hazard pointer.
    r.op_begin(1);
    r.op_end(1);

    check(r.reclaimed_count() == count + 1,
          "protected node reclaimed after reader releases it");

    check(r.unreclaimed_count() == 0,
          "all nodes eventually reclaimed");

    r.unregister_thread(0);
    r.unregister_thread(1);
}

int main() {
    test_basic();
    std::cout << "PASS: basic reclamation\n";

    test_reservation();
    std::cout << "PASS: hazard pointer reservation\n";

    test_stalled_reader();
    std::cout << "PASS: stalled-reader reclamation\n";

    std::cout << "All HP tests passed.\n";
}
