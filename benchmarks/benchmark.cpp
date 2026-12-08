
#include "reclaimer.hpp"
#include "leaky.hpp"
#include "epoch_based.hpp"
#include "hazard_pointer.hpp"
#include "harris_michael.hpp"
#include "node.hpp"

#include <iostream>
#include <iomanip>
#include <vector>
#include <thread>
#include <atomic>
#include <chrono>
#include <random>
#include <memory>
#include <string>
#include <stdexcept>
#include <limits>
#include <cstdint>

// Workload configuration
struct Workload
{
    int contains_percent;
    int insert_percent;
    int remove_percent;
};

Workload get_workload(const std::string &name)
{
    if (name == "read-heavy")
    {
        return {90, 5, 5};
    }

    if (name == "balanced")
    {
        return {50, 25, 25};
    }

    if (name == "write-heavy")
    {
        return {10, 45, 45};
    }

    throw std::invalid_argument("Unknown workload: " + name);
}

// Construct the selected reclamation scheme
std::unique_ptr<Reclaimer> make_reclaimer(
    const std::string &scheme,
    std::size_t num_threads)
{
    if (scheme == "leaky")
    {
        return std::make_unique<LeakyReclaimer>();
    }

    if (scheme == "ebr")
    {
        return std::make_unique<EBRReclaimer>(num_threads);
    }

    if (scheme == "hp")
    {
        return std::make_unique<HPReclaimer>(num_threads);
    }

    throw std::invalid_argument(
        "Unknown reclamation scheme: " + scheme);
}

int main(int argc, char *argv[])
{
    if (argc < 5 || argc > 7)
    {
        std::cerr
            << "Usage: benchmark <scheme> <threads> "
            << "<ops_per_thread> <workload> "
            << "[key_range] [seed]\n";

        return 1;
    }

    try
    {
        // Parse command-line arguments
        const std::string scheme = argv[1];

        const std::size_t nthreads =
            std::stoull(argv[2]);

        const std::size_t ops_per_thread =
            std::stoull(argv[3]);

        const std::string workload_name = argv[4];

        const int key_range =
            argc > 5 ? std::stoi(argv[5]) : 1024;

        const unsigned int seed =
            argc > 6 ? std::stoul(argv[6]) : 42;

        if (nthreads == 0 ||
            ops_per_thread == 0 ||
            key_range < 2 ||
            nthreads == std::numeric_limits<std::size_t>::max() ||
            ops_per_thread >
                std::numeric_limits<std::size_t>::max() / nthreads)
        {
            throw std::invalid_argument(
                "Invalid benchmark parameters");
        }

        const Workload workload =
            get_workload(workload_name);

        // One additional thread ID for initialization
        auto reclaimer =
            make_reclaimer(scheme, nthreads + 1);

        HarrisMichaelList list(*reclaimer);

        constexpr std::size_t reservation_slots = 3;

        const std::size_t main_tid = nthreads;

        // Register all threads before concurrent operations
        for (std::size_t tid = 0; tid <= nthreads; ++tid)
        {
            reclaimer->register_thread(
                tid, reservation_slots);
        }

        // Populate approximately half of the key space
        for (int key = 0; key < key_range; key += 2)
        {
            list.insert(key, main_tid);
        }

        // Synchronization for benchmark timing
        std::atomic<std::size_t> ready{0};
        std::atomic<std::size_t> finished{0};
        std::atomic<bool> start{false};

        std::vector<std::thread> workers;
        workers.reserve(nthreads);

        // Create worker threads
        for (std::size_t tid = 0; tid < nthreads; ++tid)
        {
            workers.emplace_back([&, tid]()
                                 {

                // Independent, reproducible random stream
                std::seed_seq thread_seed{
                    seed,
                    static_cast<unsigned int>(tid)
                };

                std::mt19937 rng(thread_seed);

                std::uniform_int_distribution<int>
                    key_dist(0, key_range - 1);

                std::uniform_int_distribution<int>
                    op_dist(0, 99);

                // Signal that initialization is complete
                ready.fetch_add(1);

                // Wait for benchmark to begin
                while (!start.load()) {
                    std::this_thread::yield();
                }

                for (std::size_t i = 0;
                     i < ops_per_thread; ++i) {

                    const int key = key_dist(rng);
                    const int op = op_dist(rng);

                    if (op < workload.contains_percent) {
                        list.contains(key, tid);
                    }
                    else if (
                        op < workload.contains_percent +
                             workload.insert_percent
                    ) {
                        list.insert(key, tid);
                    }
                    else {
                        list.remove(key, tid);
                    }
                }

                // Signal that timed operations are complete
                finished.fetch_add(1); });
        }

        // Wait until every worker is ready
        while (ready.load() < nthreads)
        {
            std::this_thread::yield();
        }

        // Start timing
        const auto start_time =
            std::chrono::steady_clock::now();

        start.store(true);

        // Wait for all operations to finish
        while (finished.load() < nthreads)
        {
            std::this_thread::yield();
        }

        const auto end_time =
            std::chrono::steady_clock::now();

        // Join workers outside the timed region
        for (auto &worker : workers)
        {
            worker.join();
        }

        // Calculate performance statistics
        const double elapsed =
            std::chrono::duration<double>(
                end_time - start_time)
                .count();

        const std::size_t total_ops =
            nthreads * ops_per_thread;

        const double throughput =
            static_cast<double>(total_ops) / elapsed;

        // Collect memory statistics before teardown
        const std::size_t retired =
            reclaimer->retired_count();

        const std::size_t reclaimed =
            reclaimer->reclaimed_count();

        const std::size_t unreclaimed =
            reclaimer->unreclaimed_count();

        const std::size_t peak_unreclaimed =
            reclaimer->peak_unreclaimed();

        const std::size_t peak_bytes =
            peak_unreclaimed * sizeof(Node);

        // Print benchmark results
        std::cout << std::fixed << std::setprecision(6);

        std::cout << "\n===== Benchmark Results =====\n";

        std::cout << "Scheme:              "
                  << scheme << '\n';

        std::cout << "Workload:            "
                  << workload_name << '\n';

        std::cout << "Threads:             "
                  << nthreads << '\n';

        std::cout << "Operations/thread:   "
                  << ops_per_thread << '\n';

        std::cout << "Total operations:    "
                  << total_ops << '\n';

        std::cout << "Key range:           "
                  << key_range << '\n';

        std::cout << "Seed:                "
                  << seed << '\n';

        std::cout << "Elapsed seconds:     "
                  << elapsed << '\n';

        std::cout << "Throughput (ops/s):  "
                  << throughput << '\n';

        std::cout << "Retired nodes:       "
                  << retired << '\n';

        std::cout << "Reclaimed nodes:     "
                  << reclaimed << '\n';

        std::cout << "Unreclaimed nodes:   "
                  << unreclaimed << '\n';

        std::cout << "Peak unreclaimed:    "
                  << peak_unreclaimed << '\n';

        std::cout << "Peak bytes:          "
                  << peak_bytes << '\n';

        std::cout << "Peak memory (KiB):   "
                  << peak_bytes / 1024.0 << '\n';

        // Machine-readable output for plotting
        std::cout << "\nCSV_HEADER,"
                  << "scheme,workload,threads,"
                  << "ops_per_thread,total_ops,"
                  << "key_range,seed,elapsed_seconds,"
                  << "throughput,retired,reclaimed,"
                  << "unreclaimed,peak_unreclaimed,"
                  << "peak_bytes\n";

        std::cout << "CSV,"
                  << scheme << ','
                  << workload_name << ','
                  << nthreads << ','
                  << ops_per_thread << ','
                  << total_ops << ','
                  << key_range << ','
                  << seed << ','
                  << elapsed << ','
                  << throughput << ','
                  << retired << ','
                  << reclaimed << ','
                  << unreclaimed << ','
                  << peak_unreclaimed << ','
                  << peak_bytes << '\n';

        // Cleanup outside the measured region
        for (std::size_t tid = 0; tid <= nthreads; ++tid)
        {
            reclaimer->unregister_thread(tid);
        }

        return 0;
    }
    catch (const std::exception &e)
    {
        std::cerr << "Benchmark error: "
                  << e.what() << '\n';

        return 1;
    }
}
