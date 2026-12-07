#include "harris_michael.hpp"
#include "leaky.hpp"
#include <cassert>
#include <iostream>
#include <thread>
#include <vector>
#include <stdexcept>

static void test_leaky_statistics()
{
    LeakyReclaimer r;
    HarrisMichaelList list(r);

    r.register_thread(0, 3);

    for (int i = 0; i < 100; ++i)
    {
        list.insert(i, 0);
    }

    for (int i = 0; i < 100; ++i)
    {
        list.remove(i, 0);
    }

    if (r.retired_count() != 100 ||
        r.reclaimed_count() != 0 ||
        r.unreclaimed_count() != 100 ||
        r.peak_unreclaimed() != 100)
    {

        throw std::runtime_error(
            "Leaky statistics test failed");
    }

    r.unregister_thread(0);

    std::cout << "PASS: leaky statistics\n";
}

int main()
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

    constexpr int N = 4, PER = 1000;
    std::vector<std::thread> threads;
    for (int t = 0; t < N; ++t)
    {
        threads.emplace_back([&, t]
                             {
            r.register_thread(t,2);
            for (int i = 0; i < PER; ++i) assert(list.insert(100 + t * PER + i, t));
            r.unregister_thread(t); });
    }
    for (auto &t : threads)
        t.join();
    r.register_thread(0, 2);
    for (int i = 100; i < 100 + N * PER; ++i)
        assert(list.contains(i, 0));
    r.unregister_thread(0);
    test_leaky_statistics();
    std::cout << "All starter tests passed\n";
}
