#include "epoch_based.hpp"
#include "harris.hpp"
#include "harris_michael.hpp"
#include "harris_SCOT.hpp"
#include "hazard_pointer.hpp"

#include <atomic>
#include <cassert>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

constexpr std::size_t kDefaultRequiredSlots = 3;
constexpr std::size_t kSCOTRequiredSlots = 4;

// --------------------------------------------------
// 1. Basic & Edge-Case Correctness
// --------------------------------------------------
template <typename ListType, typename ReclaimerType>
void test_basic_and_edge_cases(const std::string& label,
                               ReclaimerType& reclaimer,
                               std::size_t num_slots)
{
    ListType list(reclaimer);
    reclaimer.register_thread(0, num_slots);

    // Empty list lookups and removals
    assert(!list.contains(10, 0));
    assert(!list.remove(10, 0));

    // Sentinel boundary keys
    bool threw_min = false;
    try {
        list.insert(std::numeric_limits<int>::min(), 0);
    } catch (const std::invalid_argument&) {
        threw_min = true;
    }
    assert(threw_min);
    assert(!list.contains(std::numeric_limits<int>::min(), 0));
    assert(!list.remove(std::numeric_limits<int>::max(), 0));

    // Insert, duplicate reject, contains, remove
    assert(list.insert(10, 0));
    assert(!list.insert(10, 0));
    assert(list.contains(10, 0));
    assert(list.remove(10, 0));
    assert(!list.remove(10, 0));
    assert(!list.contains(10, 0));

    // Out-of-order inserts and selective removals
    for (int k : {50, 20, 40, 10, 30}) {
        assert(list.insert(k, 0));
    }

    assert(list.remove(10, 0));
    assert(list.remove(30, 0));
    assert(list.remove(50, 0));

    assert(!list.contains(10, 0));
    assert(list.contains(20, 0));
    assert(!list.contains(30, 0));
    assert(list.contains(40, 0));
    assert(!list.contains(50, 0));

    assert(list.remove(20, 0));
    assert(list.remove(40, 0));
    assert(!list.contains(20, 0));

    reclaimer.unregister_thread(0);
    std::cout << "PASS [" << label << "]: Basic & edge cases\n";
}

// --------------------------------------------------
// 2. Concurrent Disjoint Insert & Remove
// --------------------------------------------------
template <typename ListType, typename ReclaimerType>
void test_concurrent_disjoint(const std::string& label,
                             ReclaimerType& reclaimer,
                             std::size_t num_threads,
                             std::size_t num_slots)
{
    constexpr int kPerThread = 1000;
    ListType list(reclaimer);

    for (std::size_t tid = 0; tid < num_threads; ++tid) {
        reclaimer.register_thread(tid, num_slots);
    }

    std::vector<std::thread> threads;
    std::atomic<bool> ok{true};

    for (std::size_t tid = 0; tid < num_threads; ++tid) {
        threads.emplace_back([&, tid] {
            for (int i = 0; i < kPerThread; ++i) {
                int key = 100 + static_cast<int>(tid) * kPerThread + i;
                if (!list.insert(key, tid)) {
                    ok.store(false, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto& t : threads) {
        t.join();
    }
    threads.clear();
    assert(ok.load());

    for (int k = 100; k < 100 + static_cast<int>(num_threads) * kPerThread; ++k) {
        assert(list.contains(k, 0));
    }

    for (std::size_t tid = 0; tid < num_threads; ++tid) {
        threads.emplace_back([&, tid] {
            for (int i = 0; i < kPerThread; ++i) {
                int key = 100 + static_cast<int>(tid) * kPerThread + i;
                if (!list.remove(key, tid)) {
                    ok.store(false, std::memory_order_relaxed);
                }
            }
        });
    }
    for (auto& t : threads) {
        t.join();
    }
    assert(ok.load());

    for (int k = 100; k < 100 + static_cast<int>(num_threads) * kPerThread; ++k) {
        assert(!list.contains(k, 0));
    }

    for (std::size_t tid = 0; tid < num_threads; ++tid) {
        reclaimer.unregister_thread(tid);
    }

    std::cout << "PASS [" << label << "]: Concurrent disjoint insert/remove\n";
}

template <typename ListType>
void run_hp_suite(const std::string& list_name, std::size_t num_slots)
{
    constexpr std::size_t kThreads = 4;
    const std::string label = list_name + " + HP";

    {
        HPReclaimer hp(kThreads);
        test_basic_and_edge_cases<ListType>(label, hp, num_slots);
    }
    {
        HPReclaimer hp(kThreads);
        test_concurrent_disjoint<ListType>(label, hp, kThreads, num_slots);
        assert(hp.unreclaimed_count() == 0);
    }
}

template <typename ListType>
void run_ebr_suite(const std::string& list_name, std::size_t num_slots)
{
    constexpr std::size_t kThreads = 4;
    const std::string label = list_name + " + EBR";

    {
        EBRReclaimer ebr(kThreads);
        test_basic_and_edge_cases<ListType>(label, ebr, num_slots);
        ebr.drain();
    }
    {
        EBRReclaimer ebr(kThreads);
        test_concurrent_disjoint<ListType>(label, ebr, kThreads, num_slots);
        ebr.drain();
        assert(ebr.unreclaimed_count() == 0);
    }
}

void run_scot_hp_suite()
{
    constexpr std::size_t kThreads = 4;
    constexpr std::string_view kListName = "HarrisSCOT";
    const std::string label = std::string(kListName) + " + HP";

    {
        HPReclaimer hp(kThreads);
        test_basic_and_edge_cases<HarrisSCOTList>(label, hp, kSCOTRequiredSlots);
    }
    {
        HPReclaimer hp(kThreads);
        test_concurrent_disjoint<HarrisSCOTList>(label, hp, kThreads, kSCOTRequiredSlots);
        assert(hp.unreclaimed_count() == 0);
    }
}

} // namespace

int main()
{
    run_hp_suite<HarrisMichaelList>("HarrisMichael", kDefaultRequiredSlots);
    run_ebr_suite<HarrisMichaelList>("HarrisMichael", kDefaultRequiredSlots);

    run_hp_suite<HarrisList>("Harris", kDefaultRequiredSlots);
    run_ebr_suite<HarrisList>("Harris", kDefaultRequiredSlots);

    // run_scot_hp_suite();

    std::cout << "\nAll basic and concurrent tests passed\n";
    return 0;
}