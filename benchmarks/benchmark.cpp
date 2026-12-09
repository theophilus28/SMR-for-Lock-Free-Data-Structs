#include "reclaimer.hpp"
#include "leaky.hpp"
#include "epoch_based.hpp"
#include "hazard_pointer.hpp"
#include "harris_michael.hpp"
#include "harris_SCOT.hpp"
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
// Workload definitions
// --------------------------------------------------

struct Workload
{
    int contains_percent;
    int insert_percent;
    int remove_percent;
};

Workload get_workload(const std::string &name)
{
    if (name == "read-heavy")
        return {90, 5, 5};

    if (name == "balanced")
        return {50, 25, 25};

    if (name == "write-heavy")
        return {10, 45, 45};

    throw std::invalid_argument(
        "Unknown workload: " + name);
}

// --------------------------------------------------
// Reclaimer factory for Harris-Michael
// --------------------------------------------------

std::unique_ptr<Reclaimer> make_reclaimer(
    const std::string &scheme,
    std::size_t num_threads)
{
    if (scheme == "leaky")
        return std::make_unique<LeakyReclaimer>();

    if (scheme == "ebr")
        return std::make_unique<EBRReclaimer>(
            num_threads);

    if (scheme == "hp")
        return std::make_unique<HPReclaimer>(
            num_threads);

    throw std::invalid_argument(
        "Unknown reclamation scheme: " + scheme);
}

// --------------------------------------------------
// Shared benchmark function
// --------------------------------------------------

template <typename ListType, typename ReclaimerType>
void run_benchmark(
    ListType &list,
    ReclaimerType &reclaimer,
    const std::string &scheme,
    const std::string &workload_name,
    std::size_t num_threads,
    std::size_t ops_per_thread,
    int key_range,
    unsigned int seed,
    std::size_t reservation_slots)
{
    const Workload workload =
        get_workload(workload_name);

    const std::size_t main_tid = num_threads;

    // Register all worker threads and the main thread.
    // Registration is completed before workers start.

    for (std::size_t tid = 0;
         tid <= num_threads;
         ++tid)
    {
        reclaimer.register_thread(
            tid,
            reservation_slots);
    }

    // --------------------------------------------------
    // Initialize the list to approximately 50% occupancy
    // --------------------------------------------------

    for (int key = 0; key < key_range; key += 2)
    {
        list.insert(key, main_tid);
    }

    // --------------------------------------------------
    // Thread synchronization
    // --------------------------------------------------

    std::atomic<std::size_t> ready{0};
    std::atomic<std::size_t> finished{0};
    std::atomic<bool> start{false};

    std::vector<std::thread> workers;
    workers.reserve(num_threads);

    // --------------------------------------------------
    // Create worker threads
    // --------------------------------------------------

    for (std::size_t tid = 0;
         tid < num_threads;
         ++tid)
    {
        workers.emplace_back([&, tid]()
                             {
            // Each thread receives a reproducible
            // random number generator.

            std::seed_seq seed_sequence{
                seed,
                static_cast<unsigned int>(tid)
            };

            std::mt19937 rng(seed_sequence);

            std::uniform_int_distribution<int>
                key_dist(0, key_range - 1);

            std::uniform_int_distribution<int>
                op_dist(0, 99);

            ready.fetch_add(
                1,
                std::memory_order_release
            );

            // Wait until all workers are ready.

            while (!start.load(
                std::memory_order_acquire))
            {
                std::this_thread::yield();
            }

            // ------------------------------------------
            // Execute workload
            // ------------------------------------------

            for (std::size_t i = 0;
                 i < ops_per_thread;
                 ++i)
            {
                const int key = key_dist(rng);
                const int op = op_dist(rng);

                if (op < workload.contains_percent)
                {
                    list.contains(key, tid);
                }
                else if (
                    op < workload.contains_percent
                       + workload.insert_percent)
                {
                    list.insert(key, tid);
                }
                else
                {
                    list.remove(key, tid);
                }
            }

            finished.fetch_add(
                1,
                std::memory_order_release
            ); });
    }

    // --------------------------------------------------
    // Start timing
    // --------------------------------------------------

    while (ready.load(std::memory_order_acquire) != num_threads)
    {
        std::this_thread::yield();
    }

    const auto start_time =
        std::chrono::steady_clock::now();

    start.store(
        true,
        std::memory_order_release);

    // Wait for all workers to finish.

    while (finished.load(std::memory_order_acquire) != num_threads)
    {
        std::this_thread::yield();
    }

    const auto end_time =
        std::chrono::steady_clock::now();

    // Join all worker threads.

    for (auto &worker : workers)
    {
        worker.join();
    }

    // --------------------------------------------------
    // Calculate performance statistics
    // --------------------------------------------------

    const double elapsed_seconds =
        std::chrono::duration<double>(
            end_time - start_time)
            .count();

    const std::uint64_t total_ops =
        static_cast<std::uint64_t>(num_threads) * ops_per_thread;

    const double throughput =
        static_cast<double>(total_ops) / elapsed_seconds;

    // --------------------------------------------------
    // Collect memory reclamation statistics
    // --------------------------------------------------

    const std::size_t retired =
        reclaimer.retired_count();

    const std::size_t reclaimed =
        reclaimer.reclaimed_count();

    const std::size_t unreclaimed =
        reclaimer.unreclaimed_count();

    const std::size_t peak_unreclaimed =
        reclaimer.peak_unreclaimed();

    const std::size_t peak_bytes =
        peak_unreclaimed * sizeof(Node);

    // --------------------------------------------------
    // Print results
    // --------------------------------------------------

    std::cout << std::fixed
              << std::setprecision(6);

    std::cout
        << "\nBenchmark Results\n"
        << "-----------------------------\n"
        << "Scheme: " << scheme << '\n'
        << "Workload: " << workload_name << '\n'
        << "Threads: " << num_threads << '\n'
        << "Reservation slots: "
        << reservation_slots << '\n'
        << "Operations per thread: "
        << ops_per_thread << '\n'
        << "Total operations: "
        << total_ops << '\n'
        << "Key range: " << key_range << '\n'
        << "Seed: " << seed << '\n'
        << "Elapsed seconds: "
        << elapsed_seconds << '\n'
        << "Throughput (ops/sec): "
        << throughput << '\n'
        << "Retired nodes: "
        << retired << '\n'
        << "Reclaimed nodes: "
        << reclaimed << '\n'
        << "Unreclaimed nodes: "
        << unreclaimed << '\n'
        << "Peak unreclaimed nodes: "
        << peak_unreclaimed << '\n'
        << "Peak unreclaimed bytes: "
        << peak_bytes << '\n';

    // --------------------------------------------------
    // Print CSV output
    // --------------------------------------------------

    std::cout
        << "\nCSV_HEADER,"
        << "scheme,"
        << "workload,"
        << "threads,"
        << "ops_per_thread,"
        << "total_ops,"
        << "key_range,"
        << "seed,"
        << "elapsed_seconds,"
        << "throughput,"
        << "retired,"
        << "reclaimed,"
        << "unreclaimed,"
        << "peak_unreclaimed,"
        << "peak_bytes\n";

    std::cout
        << "CSV,"
        << scheme << ','
        << workload_name << ','
        << num_threads << ','
        << ops_per_thread << ','
        << total_ops << ','
        << key_range << ','
        << seed << ','
        << elapsed_seconds << ','
        << throughput << ','
        << retired << ','
        << reclaimed << ','
        << unreclaimed << ','
        << peak_unreclaimed << ','
        << peak_bytes << '\n';

    // --------------------------------------------------
    // Unregister all threads after collecting statistics
    // --------------------------------------------------

    for (std::size_t tid = 0;
         tid <= num_threads;
         ++tid)
    {
        reclaimer.unregister_thread(tid);
    }
}

// --------------------------------------------------
// Main
// --------------------------------------------------

int main(int argc, char *argv[])
{
    if (argc < 5 || argc > 7)
    {
        std::cerr
            << "Usage:\n"
            << "benchmark "
            << "<leaky|ebr|hp|scot> "
            << "<threads> "
            << "<ops_per_thread> "
            << "<read-heavy|balanced|write-heavy> "
            << "[key_range] [seed]\n";

        return 1;
    }

    try
    {
        const std::string scheme = argv[1];

        const std::size_t num_threads =
            std::stoull(argv[2]);

        const std::size_t ops_per_thread =
            std::stoull(argv[3]);

        const std::string workload_name = argv[4];

        const int key_range =
            argc >= 6
                ? std::stoi(argv[5])
                : 1024;

        const unsigned int seed =
            argc >= 7
                ? static_cast<unsigned int>(
                      std::stoul(argv[6]))
                : 42;

        if (num_threads == 0 ||
            ops_per_thread == 0 ||
            key_range <= 0)
        {
            throw std::invalid_argument(
                "Threads, operations, and key range "
                "must be positive.");
        }

        // Validate workload before creating threads.

        get_workload(workload_name);

        // One additional thread context is needed
        // for main-thread list initialization.

        const std::size_t num_contexts =
            num_threads + 1;

        // ----------------------------------------------
        // SCOT: Original Harris list + hazard pointers
        // ----------------------------------------------

        if (scheme == "scot")
        {
            HPReclaimer reclaimer(num_contexts);

            HarrisSCOTList list(reclaimer);

            constexpr std::size_t reservation_slots = 4;

            run_benchmark(
                list,
                reclaimer,
                scheme,
                workload_name,
                num_threads,
                ops_per_thread,
                key_range,
                seed,
                reservation_slots);
        }

        // ----------------------------------------------
        // Harris-Michael: Leaky, EBR, or HP
        // ----------------------------------------------

        else
        {
            auto reclaimer = make_reclaimer(
                scheme,
                num_contexts);

            HarrisMichaelList list(*reclaimer);

            constexpr std::size_t reservation_slots = 3;

            run_benchmark(
                list,
                *reclaimer,
                scheme,
                workload_name,
                num_threads,
                ops_per_thread,
                key_range,
                seed,
                reservation_slots);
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