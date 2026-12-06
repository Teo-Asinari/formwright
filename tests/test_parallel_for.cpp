// The sculpt thread pool under the pattern that used to deadlock it: many
// short runs back to back, so a worker still finishing one run overlaps the
// next run's start. Every item must be visited exactly once per run, and the
// whole thing must finish -- a watchdog fails the test rather than letting a
// deadlock hang the suite.
#include "dcc/voxel_sculpt.hpp"
#include "parallel_for.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

int main() {
    std::atomic<bool> done{false};
    std::thread watchdog([&] {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(120);
        while (!done.load()) {
            if (std::chrono::steady_clock::now() > deadline) {
                std::cerr << "parallel_for did not finish within 120 s: the "
                             "pool deadlocked\n";
                std::_Exit(1);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });
    dcc::set_sculpt_threads(16);
    constexpr std::size_t kItems =
        97; // an odd count leaves a short last block
    std::vector<std::atomic<std::uint32_t>> visits(kItems);
    constexpr int kRuns = 200000;
    for (int run = 0; run < kRuns; ++run)
        dcc::detail::parallel_for(
            kItems, 1, [&](std::size_t begin, std::size_t end) {
                for (std::size_t i = begin; i < end; ++i)
                    visits[i].fetch_add(1, std::memory_order_relaxed);
            });
    done = true;
    watchdog.join();
    for (std::size_t i = 0; i < kItems; ++i)
        if (visits[i].load() != static_cast<std::uint32_t>(kRuns)) {
            std::cerr << "item " << i << " visited " << visits[i].load()
                      << " times, not " << kRuns << "\n";
            return 1;
        }
    std::cout << kRuns << " back-to-back runs on " << dcc::sculpt_threads()
              << " threads, every item visited once per run\nparallel_for "
                 "tests passed\n";
    return 0;
}
