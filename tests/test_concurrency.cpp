#include "dcc/core.hpp"
#include "dcc/synchronized.hpp"

#include <atomic>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace dcc;

void require(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}

int main() {
    constexpr std::size_t worker_count = 8;
    constexpr std::size_t commits_per_worker = 50;
    Synchronized<History> history;
    std::barrier start{static_cast<std::ptrdiff_t>(worker_count)};
    std::vector<std::thread> workers;
    workers.reserve(worker_count);

    for (std::size_t worker = 0; worker < worker_count; ++worker) {
        workers.emplace_back([worker, &history, &start] {
            start.arrive_and_wait();
            for (std::size_t item = 0; item < commits_per_worker; ++item) {
                const auto value = 1 + worker * commits_per_worker + item;
                const auto error = history.with_lock([&](History &locked) {
                    return locked.commit(
                        {{CreateMesh{{MeshId{value}, "parallel"}}}});
                });
                if (error)
                    throw std::runtime_error("serialized commit failed");
            }
        });
    }
    for (auto &worker : workers)
        worker.join();

    const auto state = history.with_lock([](const History &locked) {
        return locked.scene().canonical_state();
    });
    const auto mesh_count = history.with_lock(
        [](const History &locked) { return locked.scene().meshes().size(); });
    require(mesh_count == worker_count * commits_per_worker,
            "parallel commits were lost");

    Scene expected;
    for (std::size_t value = 1; value <= worker_count * commits_per_worker;
         ++value)
        require(!expected.apply({{CreateMesh{{MeshId{value}, "parallel"}}}}),
                "expected scene construction failed");
    require(state == expected.canonical_state(),
            "serialized access did not produce deterministic state");

    // Independent History instances model separate viewport/CLI processes. All
    // of them start from the same durable revision and race to create the same
    // ID. Refresh + validation + append must be one interprocess critical
    // section: exactly one record wins and the rest are rejected before
    // append.
    const auto unique = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto journal_path = std::filesystem::temp_directory_path() /
                              ("formwright_multi_writer_" + unique + ".journal");
    const auto lock_path =
        std::filesystem::path{journal_path.string() + ".lock"};
    std::filesystem::remove(journal_path);
    std::filesystem::remove(lock_path);
    {
        History seed{{}, Journal{journal_path}};
        require(!seed.commit({{CreateObject{
                    {ObjectId{1}, "Seed", std::nullopt, std::nullopt, {}}}}}),
                "multi-writer seed failed");
    }

    std::vector<History> writers;
    writers.reserve(worker_count);
    for (std::size_t i = 0; i < worker_count; ++i)
        writers.push_back(History::recover(Journal{journal_path}));
    std::barrier race_start{static_cast<std::ptrdiff_t>(worker_count)};
    std::atomic<std::size_t> accepted{};
    std::atomic<std::size_t> rejected{};
    workers.clear();
    for (std::size_t worker = 0; worker < worker_count; ++worker) {
        workers.emplace_back(
            [worker, &writers, &race_start, &accepted, &rejected] {
                race_start.arrive_and_wait();
                const auto error = writers[worker].commit(
                    {{CreateObject{{ObjectId{2},
                                    "Writer" + std::to_string(worker),
                                    std::nullopt,
                                    std::nullopt,
                                    {}}}}});
                if (error)
                    ++rejected;
                else
                    ++accepted;
            });
    }
    for (auto &worker : workers)
        worker.join();
    require(accepted == 1,
            "more than one stale writer appended a conflicting create");
    require(rejected == worker_count - 1,
            "stale writers were not rejected against the durable state");
    const auto recovered = History::recover(Journal{journal_path});
    require(recovered.scene().objects().size() == 2,
            "multi-writer journal did not recover to one serial state");
    std::filesystem::remove(journal_path);
    std::filesystem::remove(lock_path);
}
