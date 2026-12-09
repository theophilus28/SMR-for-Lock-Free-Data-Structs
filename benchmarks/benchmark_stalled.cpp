#include "reclaimer.hpp"
#include "leaky.hpp"
#include "epoch_based.hpp"
#include "hazard_pointer.hpp"
#include "harris_michael.hpp"
#include "harris_SCOT.hpp"
#include "harris.hpp"
#include "node.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// --------------------------------------------------
// Reclaimer factory
// --------------------------------------------------

std::unique_ptr<Reclaimer> make_reclaimer(
    const std::string &scheme,
    std::size_t num_contexts)
{
    if (scheme == "leaky")
        return std::make_unique<LeakyReclaimer>();

    if (scheme == "ebr")
        return std::make_unique<EBRReclaimer>(
            num_contexts);

    if (scheme == "hp")
        return std::make_unique<HPReclaimer>(
            num_contexts);

    throw std::invalid_argument(
        "Unknown scheme: " + scheme);
}

// --------------------------------------------------
// Stalled-thread experiment
// --------------------------------------------------

template <typename ListType, typename ReclaimerType>
void run_stalled_benchmark(
    ListType &list,
    ReclaimerType &reclaimer,
    const std::string &scheme,
    std::size_t num_threads,
    int duration_seconds,
    int sample_interval_ms,
    int key_range,
    unsigned int seed,
    std::size_t reservation_slots,
    bool stall_enabled)
{
    using Clock = std::chrono::steady_clock;

    // num_threads includes the stalled thread.
    //
    // Thread 0: stalled thread
    // Threads 1 ... num_threads - 1: active workers
    // Thread num_threads: main thread

    const std::size_t stalled_tid = 0;
    const std::size_t main_tid = num_threads;

    const std::size_t num_workers =
        num_threads - 1;

    // --------------------------------------------------
    // Register all thread contexts
    // --------------------------------------------------

    for (std::size_t tid = 0;
         tid <= num_threads;
         ++tid)
    {
        reclaimer.register_thread(
            tid,
            reservation_slots);
    }

    // --------------------------------------------------
    // Initialize list to approximately 50% occupancy
    // --------------------------------------------------

    for (int key = 0; key < key_range; key += 2)
    {
        list.insert(key, main_tid);
    }

    // --------------------------------------------------
    // Create a separate probe node.
    //
    // The stalled thread will reserve this node.
    // The main thread will subsequently retire it.
    // --------------------------------------------------

    Node *probe = new Node(-1);

    std::atomic<std::uintptr_t> probe_link{
        tagged::raw(probe)};

    // --------------------------------------------------
    // Synchronization variables
    // --------------------------------------------------

    std::atomic<bool> stalled_ready{false};
    std::atomic<bool> release_stalled{false};

    std::atomic<bool> start{false};
    std::atomic<bool> stop{false};

    std::atomic<std::size_t> ready_workers{0};

    // Per-thread completed operation counters.
    // Only one worker writes to each counter.

    std::vector<std::atomic<std::uint64_t>>
        completed_ops(num_threads);

    for (auto &counter : completed_ops)
    {
        counter.store(
            0,
            std::memory_order_relaxed);
    }

    // --------------------------------------------------
    // Create stalled thread
    // --------------------------------------------------

    std::thread stalled_thread([&]()
                               {
        if (stall_enabled)
        {
            // Enter reclamation protocol.

            reclaimer.op_begin(stalled_tid);

            // Reserve a real node.

            reclaimer.try_reserve(
                stalled_tid,
                0,
                probe_link
            );
        }

        // Notify main thread that the stalled
        // thread is in the desired state.

        stalled_ready.store(
            true,
            std::memory_order_release
        );

        // Remain stalled for the entire experiment.
        //
        // Sleeping avoids wasting a CPU core
        // through continuous busy-waiting.

        while (!release_stalled.load(
            std::memory_order_acquire))
        {
            std::this_thread::sleep_for(
                std::chrono::milliseconds(1)
            );
        }

        // Release only after measurement is complete.

        if (stall_enabled)
        {
            reclaimer.unreserve(stalled_tid, 0);

            reclaimer.op_end(stalled_tid);
        } });

    // Wait until the stalled thread is ready.

    while (!stalled_ready.load(
        std::memory_order_acquire))
    {
        std::this_thread::yield();
    }

    // --------------------------------------------------
    // Unlink and retire the probe node.
    //
    // In HP, the stalled thread's reservation should
    // prevent this specific node from being reclaimed.
    //
    // In EBR, the stalled thread remains active.
    // --------------------------------------------------

    reclaimer.op_begin(main_tid);

    const std::uintptr_t old_link =
        probe_link.exchange(
            0,
            std::memory_order_seq_cst);

    reclaimer.sched_for_reclaim(
        main_tid,
        tagged::ptr(old_link));

    reclaimer.op_end(main_tid);

    // --------------------------------------------------
    // Create active worker threads
    // --------------------------------------------------

    std::vector<std::thread> workers;

    workers.reserve(num_workers);

    for (std::size_t tid = 1;
         tid < num_threads;
         ++tid)
    {
        workers.emplace_back([&, tid]()
                             {
            std::seed_seq seed_sequence{
                seed,
                static_cast<unsigned int>(tid)
            };

            std::mt19937 rng(seed_sequence);

            std::uniform_int_distribution<int>
                key_dist(0, key_range - 1);

            std::uniform_int_distribution<int>
                op_dist(0, 99);

            std::uint64_t local_ops = 0;

            ready_workers.fetch_add(
                1,
                std::memory_order_release
            );

            // Wait for experiment start.

            while (!start.load(
                std::memory_order_acquire))
            {
                std::this_thread::yield();
            }

            // ------------------------------------------
            // Write-heavy workload:
            //
            // 10% contains
            // 45% insert
            // 45% remove
            // ------------------------------------------

            while (!stop.load(
                std::memory_order_acquire))
            {
                const int key = key_dist(rng);
                const int op = op_dist(rng);

                if (op < 10)
                {
                    list.contains(key, tid);
                }
                else if (op < 55)
                {
                    list.insert(key, tid);
                }
                else
                {
                    list.remove(key, tid);
                }

                ++local_ops;

                // Publish progress periodically to
                // reduce instrumentation overhead.

                if (local_ops % 256 == 0)
                {
                    completed_ops[tid].store(
                        local_ops,
                        std::memory_order_relaxed
                    );
                }
            }

            // Publish final operation count.

            completed_ops[tid].store(
                local_ops,
                std::memory_order_relaxed
            ); });
    }

    // Wait until all workers are ready.

    while (ready_workers.load(
               std::memory_order_acquire) != num_workers)
    {
        std::this_thread::yield();
    }

    // --------------------------------------------------
    // CSV output
    // --------------------------------------------------

    std::cout << std::fixed
              << std::setprecision(6);

    std::cout
        << "CSV_HEADER,"
        << "scheme,"
        << "stalled,"
        << "threads,"
        << "active_workers,"
        << "seed,"
        << "phase,"
        << "elapsed_seconds,"
        << "total_ops,"
        << "retired,"
        << "reclaimed,"
        << "unreclaimed,"
        << "peak_unreclaimed,"
        << "unreclaimed_bytes,"
        << "peak_bytes\n";

    // --------------------------------------------------
    // Function for recording a memory sample
    // --------------------------------------------------

    auto record_sample = [&](
                             double elapsed,
                             const std::string &phase)
    {
        std::uint64_t total_ops = 0;

        for (std::size_t tid = 1;
             tid < num_threads;
             ++tid)
        {
            total_ops += completed_ops[tid].load(
                std::memory_order_relaxed);
        }

        const std::size_t retired =
            reclaimer.retired_count();

        const std::size_t reclaimed =
            reclaimer.reclaimed_count();

        const std::size_t unreclaimed =
            reclaimer.unreclaimed_count();

        const std::size_t peak_unreclaimed =
            reclaimer.peak_unreclaimed();

        const std::size_t unreclaimed_bytes =
            unreclaimed * sizeof(Node);

        const std::size_t peak_bytes =
            peak_unreclaimed * sizeof(Node);

        std::cout
            << "CSV,"
            << scheme << ','
            << (stall_enabled ? 1 : 0) << ','
            << num_threads << ','
            << num_workers << ','
            << seed << ','
            << phase << ','
            << elapsed << ','
            << total_ops << ','
            << retired << ','
            << reclaimed << ','
            << unreclaimed << ','
            << peak_unreclaimed << ','
            << unreclaimed_bytes << ','
            << peak_bytes
            << std::endl;
    };

    // --------------------------------------------------
    // Begin experiment
    // --------------------------------------------------

    const auto start_time = Clock::now();

    record_sample(0.0, "initial");

    start.store(
        true,
        std::memory_order_release);

    const auto deadline =
        start_time +
        std::chrono::seconds(duration_seconds);

    auto next_sample =
        start_time +
        std::chrono::milliseconds(
            sample_interval_ms);

    // --------------------------------------------------
    // Periodically record unreclaimed memory
    // --------------------------------------------------

    while (Clock::now() < deadline)
    {
        const auto wake_time =
            next_sample < deadline
                ? next_sample
                : deadline;

        std::this_thread::sleep_until(wake_time);

        const double elapsed =
            std::chrono::duration<double>(
                Clock::now() - start_time)
                .count();

        record_sample(elapsed, "running");

        next_sample +=
            std::chrono::milliseconds(
                sample_interval_ms);
    }

    // --------------------------------------------------
    // Stop active workers
    // --------------------------------------------------

    stop.store(
        true,
        std::memory_order_release);

    for (auto &worker : workers)
    {
        worker.join();
    }

    const double final_elapsed =
        std::chrono::duration<double>(
            Clock::now() - start_time)
            .count();

    // Record final statistics BEFORE releasing
    // the stalled thread.

    record_sample(
        final_elapsed,
        "before_release");

    // --------------------------------------------------
    // Release stalled thread
    // --------------------------------------------------

    release_stalled.store(
        true,
        std::memory_order_release);

    stalled_thread.join();

    record_sample(
        std::chrono::duration<double>(
            Clock::now() - start_time)
            .count(),
        "after_release");

    // --------------------------------------------------
    // Cleanup
    // --------------------------------------------------

    for (std::size_t tid = 0;
         tid <= num_threads;
         ++tid)
    {
        reclaimer.unregister_thread(tid);
    }

    std::cerr
        << "Stalled-thread experiment completed: "
        << scheme << '\n';
}

// --------------------------------------------------
// Main
// --------------------------------------------------

int main(int argc, char *argv[])
{
    if (argc < 4 || argc > 8)
    {
        std::cerr
            << "Usage:\n"
            << "benchmark_stalled "
            << "<leaky|ebr|hp|harris|scot> "
            << "<threads> "
            << "<duration_seconds> "
            << "[sample_interval_ms] "
            << "[key_range] "
            << "[seed] "
            << "[stall_enabled]\n";

        return 1;
    }

    try
    {
        const std::string scheme = argv[1];

        const std::size_t num_threads =
            std::stoull(argv[2]);

        const int duration_seconds =
            std::stoi(argv[3]);

        const int sample_interval_ms =
            argc >= 5
                ? std::stoi(argv[4])
                : 100;

        const int key_range =
            argc >= 6
                ? std::stoi(argv[5])
                : 1024;

        const unsigned int seed =
            argc >= 7
                ? static_cast<unsigned int>(
                      std::stoul(argv[6]))
                : 42;

        const int stall_argument =
            argc >= 8
                ? std::stoi(argv[7])
                : 1;

        if (num_threads < 2 ||
            duration_seconds <= 0 ||
            sample_interval_ms <= 0 ||
            key_range <= 0 ||
            (stall_argument != 0 &&
             stall_argument != 1))
        {
            throw std::invalid_argument(
                "Invalid benchmark arguments.");
        }

        const bool stall_enabled =
            stall_argument == 1;

        const std::size_t num_contexts =
            num_threads + 1;

        // ----------------------------------------------
        // SCOT
        // ----------------------------------------------

        if (scheme == "scot")
        {
            HPReclaimer reclaimer(num_contexts);
            HarrisSCOTList list(reclaimer);

            run_stalled_benchmark(
                list,
                reclaimer,
                scheme,
                num_threads,
                duration_seconds,
                sample_interval_ms,
                key_range,
                seed,
                4,
                stall_enabled);
        }
        else if (scheme == "harris")
        {
            HPReclaimer reclaimer(num_contexts);
            HarrisList list(reclaimer);

            run_stalled_benchmark(
                list,
                reclaimer,
                scheme,
                num_threads,
                duration_seconds,
                sample_interval_ms,
                key_range,
                seed,
                3,
                stall_enabled);
        }
        else
        {
            auto reclaimer =
                make_reclaimer(scheme, num_contexts);

            HarrisMichaelList list(*reclaimer);

            run_stalled_benchmark(
                list,
                *reclaimer,
                scheme,
                num_threads,
                duration_seconds,
                sample_interval_ms,
                key_range,
                seed,
                3,
                stall_enabled);
        }

        return 0;
    }
    catch (const std::exception &e)
    {
        std::cerr
            << "Benchmark error: "
            << e.what()
            << '\n';

        return 1;
    }
}