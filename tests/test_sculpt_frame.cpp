// Frame timing, measured: the biggest brush the session allows, on a sculpt
// 250 voxels across, has to fit a 60 Hz frame -- the dab and the chunk refresh
// that feeds the GPU together. Skipped (77) where timing means nothing: builds
// without optimisation, or machines too small for the thread pool to matter.
#include "dcc/sculpt_session.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>
#include <utility>
#include <vector>

int main() {
// Tests keep their asserts (-UNDEBUG), so optimisation is read from the
// compiler, or from the build type where the compiler does not say.
#if !defined(__OPTIMIZE__) && !defined(FORMWRIGHT_OPTIMIZED_BUILD)
    std::cout << "frame budget test skipped: not an optimised build\n";
    return 77;
#else
    if (std::thread::hardware_concurrency() < 4) {
        std::cout
            << "frame budget test skipped: fewer than four hardware threads\n";
        return 77;
    }
    using Clock = std::chrono::steady_clock;
    const float voxel = 0.01F;
    const int radius = 125;
    dcc::SparseVoxelVolume volume(voxel);
    const int reach = radius + static_cast<int>(dcc::kSculptBand) + 1;
    for (int z = -reach; z <= reach; ++z)
        for (int y = -reach; y <= reach; ++y)
            for (int x = -reach; x <= reach; ++x) {
                const float d =
                    static_cast<float>(radius) -
                    std::sqrt(static_cast<float>(x * x + y * y + z * z));
                if (const float density = dcc::sculpt_density_of(d);
                    density > 0.F)
                    volume.set_density({x, y, z}, density);
            }
    (void)volume.take_chunk_changes();
    dcc::SculptBrush brush; // default strength and spacing: what a user gets
    brush.radius = dcc::kSculptBrushMaxVoxels * voxel;
    // A round is sixteen dabs round the sphere; its median is the frame cost.
    // Other work on the machine slows every dab of a round alike, so up to
    // three rounds are run and the best one judged: what the code can do,
    // not what the machine had spare at that moment. A real regression is
    // slow in every round and still fails.
    const auto round = [&](int first) {
        std::vector<double> frames;
        for (int i = first; i < first + 16; ++i) {
            const float angle = static_cast<float>(i) * brush.radius /
                                (static_cast<float>(radius) * voxel);
            const float r = static_cast<float>(radius) * voxel;
            const dcc::SculptSample s{
                {r * std::cos(angle), r * std::sin(angle), 0.1F * r}, 1.0F};
            const auto t = Clock::now();
            (void)dcc::apply_sculpt_stroke(
                volume, std::span{&s, std::size_t{1}}, brush);
            (void)volume.take_chunk_changes();
            frames.push_back(
                std::chrono::duration<double, std::milli>(Clock::now() - t)
                    .count());
        }
        std::sort(frames.begin(), frames.end());
        return std::pair{frames[frames.size() / 2], frames.back()};
    };
    constexpr double kBudget = 1000.0 / 60.0;
    double median = 1e30;
    for (int attempt = 0; attempt < 3 && median >= kBudget; ++attempt) {
        const auto [m, worst] = round(attempt * 16);
        std::cout << "48-voxel dab + chunk refresh, round " << attempt + 1
                  << ": median " << m << " ms, worst " << worst << " ms\n";
        median = std::min(median, m);
    }
    if (median >= kBudget) {
        std::cout << "over the 16.7 ms frame budget in every round\n";
        return 1;
    }
    std::cout << "frame budget test passed\n";
    return 0;
#endif
}
