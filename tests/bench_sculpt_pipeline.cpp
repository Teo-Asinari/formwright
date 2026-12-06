#include "sculpt_pipeline_prototype.hpp"
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using Clock = std::chrono::steady_clock;
void require(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
double milliseconds(Clock::time_point begin) {
    return std::chrono::duration<double, std::milli>(Clock::now() - begin)
        .count();
}
dcc::SparseVoxelVolume sphere() {
    dcc::SparseVoxelVolume volume(0.01F);
    for (int z = -36; z <= 36; ++z)
        for (int y = -36; y <= 36; ++y)
            for (int x = -36; x <= 36; ++x) {
                const float d =
                    32.F -
                    std::sqrt(static_cast<float>(x * x + y * y + z * z));
                volume.set_density({x, y, z}, dcc::sculpt_density_of(d));
            }
    return volume;
}
std::vector<dcc::Vec3> points() {
    std::vector<dcc::Vec3> result;
    for (int i = 0; i < 12; ++i) {
        const float a = 0.2F + 0.05F * static_cast<float>(i);
        result.push_back({0.32F * std::cos(a), 0.32F * std::sin(a), 0.F});
    }
    return result;
}
void cache_experiment(const dcc::SparseVoxelVolume &fixture) {
    constexpr int reach = 16, span = 2 * reach + 5;
    sculpt_prototype::DistanceTiles cache;
    dcc::SculptSession session(fixture);
    dcc::SculptBrush brush;
    brush.radius = 0.16F;
    session.begin();
    double direct_ms{}, cache_ms{};
    std::vector<float> field;
    for (const auto point : points()) {
        const auto origin = [](float value) {
            return static_cast<int>(std::floor(value / 0.01F)) - reach - 2;
        };
        session.volume().gather(
            {origin(point.x), origin(point.y), origin(point.z)}, span, span,
            span, field);
        auto begin = Clock::now();
        const auto oracle =
            dcc::detail::sculpt_distance_probe(field, reach, 6.F);
        direct_ms += milliseconds(begin);
        begin = Clock::now();
        const auto cached = cache.evaluate(field, reach, 6.F);
        cache_ms += milliseconds(begin);
        require(cached == oracle, "distance cache changed reconstruction");
        (void)session.dab(point, brush);
        (void)session.take_chunk_changes();
    }
    session.finish();
    const auto drag_hits = cache.hits, drag_misses = cache.misses;
    const auto repeated = cache.evaluate(field, reach, 6.F);
    require(cache.hits == drag_hits + 1,
            "unchanged field did not reuse tiles");
    // A remote seed can affect a tile through propagation. Never reuse an
    // output merely because its immediate input halo happens to be unchanged.
    field[0] = field[0] == 0.F ? 0.55F : 0.F;
    const auto changed = cache.evaluate(field, reach, 6.F);
    require(cache.misses == drag_misses + 1,
            "changed dependency did not invalidate tiles");
    require(changed == dcc::detail::sculpt_distance_probe(field, reach, 6.F),
            "invalidated cache differs from oracle");
    (void)repeated;
    std::cout << "distance tiles: drag hits=" << drag_hits
              << " misses=" << drag_misses << " direct_ms=" << direct_ms
              << " cached_ms=" << cache_ms << '\n';
}
bool same_frame(const sculpt_prototype::Frame &frame,
                dcc::SculptSession &session) {
    const auto keys = session.chunk_keys();
    if (keys.size() != frame.chunks.size())
        return false;
    for (const auto key : keys) {
        const auto found = frame.chunks.find(key);
        const auto *expected = session.chunk(key);
        if (found == frame.chunks.end() || !expected)
            return false;
        const auto &actual = *found->second;
        if (actual.indices != expected->indices ||
            actual.cells != expected->cells ||
            actual.vertices.size() != expected->vertices.size())
            return false;
        for (std::size_t i = 0; i < actual.vertices.size(); ++i) {
            const auto &a = actual.vertices[i];
            const auto &b = expected->vertices[i];
            if (a.position.x != b.position.x || a.position.y != b.position.y ||
                a.position.z != b.position.z || a.normal.x != b.normal.x ||
                a.normal.y != b.normal.y || a.normal.z != b.normal.z)
                return false;
        }
    }
    return true;
}
void worker_experiment(const dcc::SparseVoxelVolume &fixture) {
    dcc::SculptBrush brush;
    brush.radius = 0.16F;
    brush.symmetry_x = true;
    const auto path = points();
    dcc::SculptSession reference(fixture);
    (void)reference.take_chunk_changes();
    auto begin = Clock::now();
    reference.begin();
    for (const auto point : path) {
        (void)reference.dab(point, brush, 0.7F);
        (void)reference.take_chunk_changes();
    }
    reference.finish();
    const auto sync_ms = milliseconds(begin);
    const auto expected = reference.volume().encode();
    require(reference.undo(), "reference undo failed");
    const auto undone = reference.volume().encode();
    require(reference.redo(), "reference redo failed");
    sculpt_prototype::Worker worker(fixture);
    worker.submit([&](auto &session) { worker.publish(session); }).get();
    const auto original_frame = worker.frame();
    begin = Clock::now();
    auto opened = worker.submit([](auto &session) { session.begin(); });
    std::vector<std::future<void>> dabs;
    for (const auto point : path)
        dabs.push_back(worker.submit([&, point, brush](auto &session) {
            (void)session.dab(point, brush, 0.7F);
            worker.publish(session);
        }));
    auto finished = worker.submit([](auto &session) {
        session.finish();
        return session.volume().encode();
    });
    const auto enqueue_ms = milliseconds(begin);
    opened.get();
    for (auto &dab : dabs)
        dab.get();
    require(finished.get() == expected,
            "worker changed ordered stroke results");
    const auto elapsed_ms = milliseconds(begin);
    require(same_frame(*worker.frame(), reference),
            "worker frame differs from synchronous surface");
    require(worker.frame()->revision > original_frame->revision,
            "worker failed to publish geometry");
    // Readers can retain an old complete immutable frame while new work runs.
    require(original_frame->chunks.size() > 0,
            "initial frame lost its geometry");
    auto undo = worker.submit([&](auto &session) {
        require(session.undo(), "worker undo failed");
        worker.publish(session);
        return session.volume().encode();
    });
    require(undo.get() == undone,
            "worker undo differs from synchronous session");
    auto redo = worker.submit([&](auto &session) {
        require(session.redo(), "worker redo failed");
        worker.publish(session);
        return session.volume().encode();
    });
    require(redo.get() == expected,
            "worker redo differs from synchronous session");
    require(same_frame(*worker.frame(), reference),
            "worker redo frame is incomplete");
    dcc::SculptSession initial(fixture);
    require(same_frame(*original_frame, initial),
            "publication mutated a retained old frame");
    auto failure =
        worker.submit([](auto &) { throw std::runtime_error("expected"); });
    bool received = false;
    try {
        failure.get();
    } catch (const std::runtime_error &) {
        received = true;
    }
    require(received, "worker lost command exception");
    require(worker.submit([](auto &session) {
                      return session.volume().encode();
                  }).get() == expected,
            "worker stopped after a command exception");
    std::cout << "ordered worker: sync_ms=" << sync_ms
              << " enqueue_ms=" << enqueue_ms
              << " completion_ms=" << elapsed_ms << " exact undo/redo=yes\n";
}
} // namespace
int main() {
    try {
        dcc::set_sculpt_threads(4);
        const auto fixture = sphere();
        cache_experiment(fixture);
        worker_experiment(fixture);
        auto drained = std::make_shared<std::atomic<unsigned>>(0);
        {
            sculpt_prototype::Worker worker(fixture);
            for (unsigned i = 0; i < 12; ++i)
                (void)worker.submit([drained](auto &) { ++*drained; });
        }
        require(*drained == 12, "worker shutdown discarded queued commands");
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
