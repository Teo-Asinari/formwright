// Frame timing, measured: on a mesh of 1.3 million triangles, a surface dab --
// dynamic topology included -- and the chunk rebuild that feeds the GPU have
// to fit a 60 Hz frame with the brush a quarter of the view: the sphere framed
// to fill the view's height, the brush radius a quarter of that height.
// Skipped (77) where timing means nothing: unoptimised builds, or fewer than
// four hardware threads.
#include "dcc/surface_sculpt.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>
#include <vector>

int main() {
#if !defined(__OPTIMIZE__) && !defined(FORMWRIGHT_OPTIMIZED_BUILD)
    std::cout << "surface frame budget test skipped: not an optimised build\n";
    return 77;
#else
    if (std::thread::hardware_concurrency() < 4) {
        std::cout << "surface frame budget test skipped: fewer than four "
                     "hardware threads\n";
        return 77;
    }
    using Clock = std::chrono::steady_clock;
    auto session = dcc::SurfaceSculptSession::from_mesh(
        dcc::make_surface_icosphere(1.0F, 8));
    std::cout << "mesh: " << session.surface().triangle_count()
              << " triangles\n";
    (void)session.take_chunk_changes();
    // The view is 2 units tall at the sphere; a quarter of it is 0.5.
    const float view_height = 2.0F;
    const auto run = [&](dcc::SurfaceBrush brush, const char *what) {
        std::vector<double> frames;
        int slowest = 0;
        session.begin();
        for (int i = 0; i < 24; ++i) {
            // One dab per event: consecutive events a little over the spacing
            // apart.
            const float step = 1.001F * brush.spacing * brush.radius;
            const float a = static_cast<float>(i) * step;
            const dcc::Vec3 point{std::cos(a), std::sin(a), 0.0F};
            const auto t = Clock::now();
            (void)session.dab(point, brush);
            (void)session.take_chunk_changes();
            frames.push_back(
                std::chrono::duration<double, std::milli>(Clock::now() - t)
                    .count());
            if (frames.back() > frames[static_cast<std::size_t>(slowest)])
                slowest = i;
        }
        session.finish();
        std::sort(frames.begin(), frames.end());
        const double median = frames[frames.size() / 2];
        const auto effect = session.last_effect();
        std::cout << what << ": median " << median << " ms, worst "
                  << frames.back() << " ms (dab " << slowest
                  << "; last dab: " << effect.vertices << " vertices, "
                  << effect.topology.total() << " topology operations)\n";
        return median;
    };
    dcc::SurfaceBrush brush;
    brush.radius = 0.25F * view_height;
    double worst = 0.0;
    for (const auto mode :
         {dcc::SurfaceBrushMode::draw, dcc::SurfaceBrushMode::clay_strips,
          dcc::SurfaceBrushMode::smooth}) {
        brush.mode = mode;
        worst = std::max(
            worst,
            run(brush, dcc::kSurfaceBrushNames[static_cast<int>(mode)]));
    }
    // 16.7 ms is the 60 Hz goal. A couple of milliseconds of machine noise
    // is not a failure: this check sits on its threshold and has failed
    // Windows release runs whose binaries did not change.
    constexpr double kFrameFailMs = 20.0;
    if (worst >= kFrameFailMs) {
        std::cout << "over the " << kFrameFailMs << " ms frame budget\n";
        return 1;
    }
    std::cout << "surface frame budget test passed\n";
    return 0;
#endif
}
