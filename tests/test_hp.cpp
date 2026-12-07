#include "harris_michael.hpp"
#include "hazard_pointer.hpp"
#include <cassert>
#include <thread>
#include <vector>

int main() {
    constexpr std::size_t T = 4;
    HPReclaimer r(T);
    HarrisMichaelList list(r);
    std::vector<std::thread> workers;
    for (std::size_t tid = 0; tid < T; ++tid) {
        workers.emplace_back([&, tid] {
            r.register_thread(tid, 3);
            for (int i = 0; i < 3000; ++i) {
                const int key = (i * 17 + static_cast<int>(tid) * 101) % 500;
                list.insert(key, tid);
                list.contains(key, tid);
                if ((i % 3) == 0) list.remove(key, tid);
            }
            r.unregister_thread(tid);
        });
    }
    for (auto& worker : workers) worker.join();
}
