#include "epoch_based.hpp"
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>
#include <future>
#include <chrono>

using namespace std::chrono_literals;

static void check(bool condition, const char *message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << std::endl;
        std::exit(EXIT_FAILURE);
    }
}

// Drive periodic collection without assuming the exact scan threshold.
static void poll(EBRReclaimer &r, std::size_t tid)
{
    for (int i = 0; i < 256; ++i)
    {
        r.op_begin(tid);
        r.op_end(tid);
    }
}

static void retire(EBRReclaimer &r, std::size_t tid, Node *node)
{
    r.op_begin(tid);
    r.sched_for_reclaim(tid, node);
    r.op_end(tid);
}

static void test_basic()
{
    EBRReclaimer r(1);
    r.register_thread(0, 2);
    retire(r, 0, new Node(42));
    poll(r, 0);
    check(r.retired_count() == 1, "one retirement");
    check(r.reclaimed_count() == 1, "one reclamation before drain");
    check(r.unreclaimed_count() == 0, "no outstanding nodes");
    r.unregister_thread(0);
}

static void test_reservation()
{
    EBRReclaimer r(1);
    r.register_thread(0, 2);
    Node *node = new Node(7);
    std::atomic<std::uintptr_t> link{tagged::raw(node) | tagged::MARK};
    r.op_begin(0);
    auto value = r.try_reserve(0, 0, link);
    check(tagged::ptr(value) == node && tagged::marked(value), "tagged pointer preserved");
    r.unreserve(0, 0);
    link.store(0);
    r.sched_for_reclaim(0, node);
    r.op_end(0);
    r.unregister_thread(0);
    r.drain();
}

// A reader holds a reference obtained before the writer unlinks it.
// When advance is true, the reader starts a new operation before collection.
static void test_reader(bool advance)
{
    EBRReclaimer r(2);
    Node *node = new Node(123);
    std::atomic<std::uintptr_t> link{tagged::raw(node)};
    std::promise<void> ready, release, progressed, finish;
    auto ready_f = ready.get_future();
    auto release_f = release.get_future();
    auto progressed_f = progressed.get_future();
    auto finish_f = finish.get_future();
    std::thread reader([&]
                       {
        r.register_thread(0, 2);
        r.op_begin(0);
        Node* held = tagged::ptr(r.try_reserve(0, 0, link));
        ready.set_value();
        release_f.wait();
        check(held->key == 123, "reader can still access retired node");
        r.unreserve(0, 0);
        r.op_end(0);
        if (advance) r.op_begin(0);
        progressed.set_value();
        finish_f.wait();
        if (advance) r.op_end(0);
        r.unregister_thread(0); });
    ready_f.wait();
    r.register_thread(1, 2);
    r.op_begin(1);
    auto removed = link.exchange(0);
    r.sched_for_reclaim(1, tagged::ptr(removed));
    r.op_end(1);
    poll(r, 1);
    check(r.reclaimed_count() == 0, "active reader prevents reclamation");
    release.set_value();
    progressed_f.wait();
    poll(r, 1);
    check(r.reclaimed_count() == 1, "old operation ended; node reclaimable");
    finish.set_value();
    reader.join();
    r.unregister_thread(1);
}

static void test_stalled()
{
    EBRReclaimer r(2);
    constexpr int count = 4096;
    r.register_thread(0, 2);
    r.op_begin(0); // Simulate an indefinitely delayed operation.
    std::promise<void> completed, resume;
    auto completed_f = completed.get_future();
    auto resume_f = resume.get_future();
    std::thread writer([&]
                       {
        r.register_thread(1, 2);
        for (int i = 0; i < count; ++i) retire(r, 1, new Node(i));
        poll(r, 1);
        completed.set_value();
        resume_f.wait();
        poll(r, 1);
        r.unregister_thread(1); });
    check(completed_f.wait_for(10s) == std::future_status::ready,
          "writer completes despite stalled thread (10 second timeout)");
    check(r.retired_count() == count, "all writer retirements completed");
    check(r.reclaimed_count() == 0, "stalled operation prevents reclamation");
    check(r.unreclaimed_count() == count, "unreclaimed nodes accumulate");
    check(r.peak_unreclaimed() == count, "peak tracks accumulated nodes");
    r.op_end(0);
    r.unregister_thread(0);
    resume.set_value();
    writer.join();
    check(r.reclaimed_count() == count, "backlog reclaimed after stall ends");
    check(r.unreclaimed_count() == 0, "backlog cleared");
}

static void test_concurrent()
{
    constexpr std::size_t threads = 4, count = 2000;
    EBRReclaimer r(threads);
    std::vector<std::thread> workers;
    for (std::size_t t = 0; t < threads; ++t)
    {
        workers.emplace_back([&, t]
                             {
            r.register_thread(t, 2);
            for (std::size_t i = 0; i < count; ++i)
                retire(r, t, new Node(static_cast<int>(i)));
            poll(r, t);
            r.unregister_thread(t); });
    }
    for (auto &worker : workers)
        worker.join();
    check(r.retired_count() == threads * count, "all concurrent retirements counted");
    check(r.reclaimed_count() + r.unreclaimed_count() == r.retired_count(), "accounting after join");
    r.drain();
    check(r.reclaimed_count() == threads * count, "all nodes reclaimed after drain");
    check(r.unreclaimed_count() == 0, "no outstanding nodes after drain");
    r.drain();
    check(r.reclaimed_count() == threads * count, "drain is idempotent");
}

int main()
{
    test_basic();
    std::cout << "PASS: basic reclamation\n";
    test_reservation();
    std::cout << "PASS: pointer reservation\n";
    test_reader(false);
    std::cout << "PASS: active thread protection\n";
    test_reader(true);
    std::cout << "PASS: epoch advancement\n";
    test_stalled();
    std::cout << "PASS: stalled-thread reclamation\n";
    test_concurrent();
    std::cout << "PASS: concurrent reclamation\n";
    std::cout << "All EBR tests passed.\n";
}
