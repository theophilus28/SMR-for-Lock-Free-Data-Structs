#include "harris_michael.hpp"
#include "hazard_pointer.hpp"
#include "leaky.hpp"

#include <atomic>
#include <cassert>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

// --------------------------------------------------
// LeakyReclaimer tests
// --------------------------------------------------

void test_leaky_basic()
{
    LeakyReclaimer r;
    HarrisMichaelList list(r);

    r.register_thread(0, 2);

    assert(list.insert(10, 0));
    assert(!list.insert(10, 0));
    assert(list.contains(10, 0));
    assert(list.remove(10, 0));
    assert(!list.contains(10, 0));

    r.unregister_thread(0);

    std::cout << "PASS: Leaky basic operations\n";
}

void test_leaky_concurrent_inserts()
{
    constexpr int N = 4;
    constexpr int PER = 1000;

    LeakyReclaimer r;
    HarrisMichaelList list(r);
    std::vector<std::thread> threads;

    for (int tid = 0; tid < N; ++tid)
    {
        threads.emplace_back([&, tid]
        {
            r.register_thread(tid, 2);

            for (int i = 0; i < PER; ++i)
            {
                int key = 100 + tid * PER + i;
                assert(list.insert(key, tid));
            }

            r.unregister_thread(tid);
        });
    }

    for (auto& thread : threads)
        thread.join();

    r.register_thread(0, 2);

    for (int i = 100; i < 100 + N * PER; ++i)
        assert(list.contains(i, 0));

    r.unregister_thread(0);

    std::cout << "PASS: Leaky concurrent inserts\n";
}

void test_leaky_statistics()
{
    LeakyReclaimer r;
    HarrisMichaelList list(r);

    r.register_thread(0, 3);

    for (int i = 0; i < 100; ++i)
        list.insert(i, 0);

    for (int i = 0; i < 100; ++i)
        list.remove(i, 0);

    if (r.retired_count() != 100 ||
        r.reclaimed_count() != 0 ||
        r.unreclaimed_count() != 100 ||
        r.peak_unreclaimed() != 100)
    {
        throw std::runtime_error("Leaky statistics test failed");
    }

    r.unregister_thread(0);

    std::cout << "PASS: Leaky statistics\n";
}

// --------------------------------------------------
// HPReclaimer tests
// --------------------------------------------------

void test_hp_basic()
{
    HPReclaimer r(1);
    HarrisMichaelList list(r);

    r.register_thread(0, 3);

    assert(list.insert(10, 0));
    assert(!list.insert(10, 0));
    assert(list.contains(10, 0));
    assert(list.remove(10, 0));
    assert(!list.contains(10, 0));

    r.unregister_thread(0);

    std::cout << "PASS: HP basic operations\n";
}

void test_hp_concurrent_inserts()
{
    constexpr std::size_t N = 4;
    constexpr int PER = 1000;

    HPReclaimer r(N);
    HarrisMichaelList list(r);

    // Register every context before starting concurrent operations.
    for (std::size_t tid = 0; tid < N; ++tid)
        r.register_thread(tid, 3);

    std::vector<std::thread> threads;
    std::atomic<bool> inserts_ok{true};

    for (std::size_t tid = 0; tid < N; ++tid)
    {
        threads.emplace_back([&, tid]
        {
            for (int i = 0; i < PER; ++i)
            {
                int key = 100 + static_cast<int>(tid) * PER + i;

                if (!list.insert(key, tid))
                    inserts_ok.store(false);
            }
        });
    }

    for (auto& thread : threads)
        thread.join();

    assert(inserts_ok.load());

    // Verify all inserted keys.
    for (int i = 100; i < 100 + static_cast<int>(N) * PER; ++i)
        assert(list.contains(i, 0));

    for (std::size_t tid = 0; tid < N; ++tid)
        r.unregister_thread(tid);

    std::cout << "PASS: HP concurrent inserts\n";
}

void test_hp_concurrent_stress()
{
    constexpr std::size_t N = 4;

    HPReclaimer r(N);
    HarrisMichaelList list(r);

    // Register before starting workers so the context table
    // is not being modified while other threads scan reservations.
    for (std::size_t tid = 0; tid < N; ++tid)
        r.register_thread(tid, 3);

    std::vector<std::thread> threads;

    for (std::size_t tid = 0; tid < N; ++tid)
    {
        threads.emplace_back([&, tid]
        {
            for (int i = 0; i < 3000; ++i)
            {
                int key =
                    (i * 17 + static_cast<int>(tid) * 101) % 500;

                list.insert(key, tid);
                list.contains(key, tid);

                if (i % 3 == 0)
                    list.remove(key, tid);
            }
        });
    }

    for (auto& thread : threads)
        thread.join();

    for (std::size_t tid = 0; tid < N; ++tid)
        r.unregister_thread(tid);

    std::cout << "PASS: HP concurrent stress test\n";
}

// --------------------------------------------------
// Main
// --------------------------------------------------

int main()
{
    test_leaky_basic();
    test_leaky_concurrent_inserts();
    test_leaky_statistics();

    test_hp_basic();
    test_hp_concurrent_inserts();
    test_hp_concurrent_stress();

    std::cout << "\nAll reclaimer tests passed\n";

    return 0;
}