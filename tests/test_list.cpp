#include "epoch_based.hpp"
#include "harris_michael.hpp"
#include "hazard_pointer.hpp"
#include "harris_SCOT.hpp"

#include <atomic>
#include <cassert>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr std::size_t kHPRequiredSlots = 3;

// --------------------------------------------------
// 1. Basic & Edge-Case Correctness
// --------------------------------------------------
template <typename ReclaimerType>
void test_basic_and_edge_cases(const std::string& scheme_name, ReclaimerType& reclaimer)
{
    HarrisMichaelList list(reclaimer);
    reclaimer.register_thread(0, kHPRequiredSlots);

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
    std::cout << "PASS [HarrisMichael + " << scheme_name << "]: Basic & edge cases\n";
}

// --------------------------------------------------
// 2. Concurrent Disjoint Insert & Remove
// --------------------------------------------------
template <typename ReclaimerType>
void test_concurrent_disjoint(const std::string& scheme_name,
                             ReclaimerType& reclaimer,
                             std::size_t num_threads)
{
    constexpr int kPerThread = 1000;
    HarrisMichaelList list(reclaimer);

    for (std::size_t tid = 0; tid < num_threads; ++tid) {
        reclaimer.register_thread(tid, kHPRequiredSlots);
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

    std::cout << "PASS [HarrisMichael + " << scheme_name << "]: Concurrent disjoint insert/remove\n";
}

// --------------------------------------------------
// 3. Contended Mixed Workloads (Read / Balanced / Write)
// --------------------------------------------------
template <typename ReclaimerType>
void test_workload_mix(const std::string& scheme_name,
                       const std::string& mix_label,
                       ReclaimerType& reclaimer,
                       std::size_t num_threads,
                       int read_pct,
                       int insert_pct)
{
    constexpr int kOpsPerThread = 3000;
    constexpr int kKeySpace = 256;
    HarrisMichaelList list(reclaimer);

    for (std::size_t tid = 0; tid < num_threads; ++tid) {
        reclaimer.register_thread(tid, kHPRequiredSlots);
    }

    for (int k = 0; k < kKeySpace; k += 2) {
        list.insert(k, 0);
    }

    std::vector<std::atomic<int>> key_balance(kKeySpace);
    for (int k = 0; k < kKeySpace; ++k) {
        key_balance[k].store((k % 2 == 0) ? 1 : 0, std::memory_order_relaxed);
    }

    std::vector<std::thread> threads;
    for (std::size_t tid = 0; tid < num_threads; ++tid) {
        threads.emplace_back([&, tid] {
            std::mt19937 rng(static_cast<unsigned>(4242 + tid * 131));
            std::uniform_int_distribution<int> op_dist(0, 99);
            std::uniform_int_distribution<int> key_dist(0, kKeySpace - 1);

            for (int i = 0; i < kOpsPerThread; ++i) {
                int op = op_dist(rng);
                int key = key_dist(rng);

                if (op < read_pct) {
                    (void)list.contains(key, tid);
                } else if (op < read_pct + insert_pct) {
                    if (list.insert(key, tid)) {
                        key_balance[key].fetch_add(1, std::memory_order_relaxed);
                    }
                } else {
                    if (list.remove(key, tid)) {
                        key_balance[key].fetch_sub(1, std::memory_order_relaxed);
                    }
                }
            }
        });
    }

    for (auto& t : threads) {
        t.join();
    }

    for (int k = 0; k < kKeySpace; ++k) {
        int bal = key_balance[k].load();
        assert(bal == 0 || bal == 1);
        assert(list.contains(k, 0) == (bal == 1));
    }

    for (std::size_t tid = 0; tid < num_threads; ++tid) {
        reclaimer.unregister_thread(tid);
    }

    std::cout << "PASS [HarrisMichael + " << scheme_name << "]: " << mix_label << "\n";
}

// --------------------------------------------------
// 4. Stalled-Thread Robustness Check
// --------------------------------------------------
void test_hp_stalled_thread()
{
    constexpr std::size_t kNumThreads = 4;
    constexpr int kChurnIters = 1500;

    HPReclaimer hp(kNumThreads);
    HarrisMichaelList list(hp);

    for (std::size_t tid = 0; tid < kNumThreads; ++tid) {
        hp.register_thread(tid, kHPRequiredSlots);
    }

    // Stall thread 0 inside an active operation holding a hazard pointer
    hp.op_begin(0);
    auto* pinned_node = new Node(9999);
    std::atomic<std::uintptr_t> link{tagged::raw(pinned_node)};
    (void)hp.try_reserve(0, 0, link);

    std::vector<std::thread> workers;
    for (std::size_t tid = 1; tid < kNumThreads; ++tid) {
        workers.emplace_back([&, tid] {
            for (int i = 0; i < kChurnIters; ++i) {
                int key = 2000 + static_cast<int>(tid) * kChurnIters + i;
                list.insert(key, tid);
                list.remove(key, tid);
            }
        });
    }
    for (auto& w : workers) {
        w.join();
    }

    const std::size_t retired = hp.retired_count();
    const std::size_t unreclaimed = hp.unreclaimed_count();
    assert(retired == (kNumThreads - 1) * kChurnIters);
    // HP flushes pending reclaims periodically, keeping unreclaimed nodes bounded
    assert(unreclaimed <= kNumThreads * 32 + 1);

    hp.unreserve(0, 0);
    hp.op_end(0);
    delete pinned_node;

    for (std::size_t tid = 0; tid < kNumThreads; ++tid) {
        hp.unregister_thread(tid);
    }

    assert(hp.unreclaimed_count() == 0);
    std::cout << "PASS [HarrisMichael + HP]: Stalled-thread bounded reclamation\n";
}

void test_ebr_stalled_thread()
{
    constexpr std::size_t kNumThreads = 4;
    constexpr int kChurnIters = 1500;

    EBRReclaimer ebr(kNumThreads);
    HarrisMichaelList list(ebr);

    for (std::size_t tid = 0; tid < kNumThreads; ++tid) {
        ebr.register_thread(tid, kHPRequiredSlots);
    }

    // Stall thread 0 in an active epoch
    ebr.op_begin(0);

    std::vector<std::thread> workers;
    for (std::size_t tid = 1; tid < kNumThreads; ++tid) {
        workers.emplace_back([&, tid] {
            for (int i = 0; i < kChurnIters; ++i) {
                int key = 2000 + static_cast<int>(tid) * kChurnIters + i;
                list.insert(key, tid);
                list.remove(key, tid);
            }
        });
    }
    for (auto& w : workers) {
        w.join();
    }

    const std::size_t retired = ebr.retired_count();
    assert(retired == (kNumThreads - 1) * kChurnIters);
    // While thread 0 stays in its active epoch, EBR cannot reclaim retired batches
    assert(ebr.unreclaimed_count() == retired);

    ebr.op_end(0);
    for (std::size_t tid = 0; tid < kNumThreads; ++tid) {
        ebr.unregister_thread(tid);
    }
    ebr.drain();

    assert(ebr.unreclaimed_count() == 0);
    assert(ebr.reclaimed_count() == retired);
    std::cout << "PASS [HarrisMichael + EBR]: Stalled-thread blocks until quiescent drain\n";
}

void run_hp_tests()
{
    constexpr std::size_t kThreads = 4;

    {
        HPReclaimer hp(kThreads);
        test_basic_and_edge_cases("HP", hp);
    }
    {
        HPReclaimer hp(kThreads);
        test_concurrent_disjoint("HP", hp, kThreads);
        assert(hp.unreclaimed_count() == 0);
    }
    {
        HPReclaimer hp(kThreads);
        test_workload_mix("HP", "Read-heavy (90/5/5)", hp, kThreads, 90, 5);
    }
    {
        HPReclaimer hp(kThreads);
        test_workload_mix("HP", "Balanced (50/25/25)", hp, kThreads, 50, 25);
    }
    {
        HPReclaimer hp(kThreads);
        test_workload_mix("HP", "Write-heavy (10/45/45)", hp, kThreads, 10, 45);
    }

    test_hp_stalled_thread();
}

void run_ebr_tests()
{
    constexpr std::size_t kThreads = 4;

    {
        EBRReclaimer ebr(kThreads);
        test_basic_and_edge_cases("EBR", ebr);
        ebr.drain();
    }
    {
        EBRReclaimer ebr(kThreads);
        test_concurrent_disjoint("EBR", ebr, kThreads);
        ebr.drain();
        assert(ebr.unreclaimed_count() == 0);
    }
    {
        EBRReclaimer ebr(kThreads);
        test_workload_mix("EBR", "Read-heavy (90/5/5)", ebr, kThreads, 90, 5);
        ebr.drain();
    }
    {
        EBRReclaimer ebr(kThreads);
        test_workload_mix("EBR", "Balanced (50/25/25)", ebr, kThreads, 50, 25);
        ebr.drain();
    }
    {
        EBRReclaimer ebr(kThreads);
        test_workload_mix("EBR", "Write-heavy (10/45/45)", ebr, kThreads, 10, 45);
        ebr.drain();
    }

    test_ebr_stalled_thread();
}

} // namespace


int main()
{
    run_hp_tests();
    run_ebr_tests();

    std::cout << "\nAll Harris-Michael HP and EBR tests passed\n";
    return 0;
}