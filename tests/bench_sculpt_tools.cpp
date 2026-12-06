// Small reproducible sculpt comparison: dcc_sculpt_tools_bench
// [relative-detail]. Four workers; medians exclude setup and include surface
// chunk refresh.
#include "dcc/sculpt_session.hpp"
#include "dcc/surface_sculpt.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>
using Clock = std::chrono::steady_clock;
int main(int argc, char **argv) {
    dcc::set_sculpt_threads(4);
    for (int mode = 0; mode < 3; ++mode) {
        std::vector<double> times;
        for (int trial = 0; trial < 7; ++trial) {
            dcc::SparseVoxelVolume v(0.01F);
            auto start = Clock::now();
            if (mode < 2) {
                auto s = dcc::orient_stamp(mode == 0 ? dcc::StampShape::box
                                                     : dcc::StampShape::sphere,
                                           {}, {0, 1, 0}, 1.F, 0.F, false);
                (void)dcc::apply_stamp(v, s);
            } else
                (void)dcc::apply_tube(v, {}, .3F, {.6F, .1F, 0}, .2F, false);
            times.push_back(
                std::chrono::duration<double, std::milli>(Clock::now() - start)
                    .count());
        }
        std::sort(times.begin(), times.end());
        std::printf("shape (box/sphere/tapered tube) %d: %.3f ms\n", mode,
                    times[3]);
    }
    // Voxel brushes on a signed-distance sphere, including chunk refresh.
    dcc::SparseVoxelVolume sphere(0.01F);
    for (int z = -44; z <= 44; ++z)
        for (int y = -44; y <= 44; ++y)
            for (int x = -44; x <= 44; ++x) {
                const float d =
                    40.F -
                    std::sqrt(static_cast<float>(x * x + y * y + z * z));
                sphere.set_density({x, y, z}, dcc::sculpt_density_of(d));
            }
    (void)sphere.take_chunk_changes();
    for (const auto mode :
         {dcc::SculptBrushMode::add, dcc::SculptBrushMode::clay_add,
          dcc::SculptBrushMode::clay_strips}) {
        auto volume = sphere;
        dcc::SculptBrush brush;
        brush.mode = mode;
        brush.radius = 0.25F;
        std::vector<double> times;
        for (int i = 0; i < 24; ++i) {
            const float a = static_cast<float>(i) * 1.001F * brush.spacing;
            const dcc::SculptSample sample{
                {0.4F * std::cos(a), 0.4F * std::sin(a), 0.F}, 1.F};
            const auto start = Clock::now();
            (void)dcc::apply_sculpt_stroke(
                volume, std::span{&sample, std::size_t{1}}, brush);
            (void)volume.take_chunk_changes();
            times.push_back(
                std::chrono::duration<double, std::milli>(Clock::now() - start)
                    .count());
        }
        std::sort(times.begin(), times.end());
        std::printf("voxel (add/clay add/clay strips) %d: %.3f ms\n",
                    static_cast<int>(mode), times[12]);
    }
    for (auto mode : {dcc::SurfaceBrushMode::draw, dcc::SurfaceBrushMode::clay,
                      dcc::SurfaceBrushMode::clay_strips}) {
        auto s = dcc::SurfaceSculptSession::from_mesh(
            dcc::make_surface_icosphere(1.F, 6));
        s.detail().relative = argc > 1 ? std::strtof(argv[1], nullptr)
                                       : dcc::kSurfaceDefaultRelativeDetail;
        (void)s.take_chunk_changes();
        dcc::SurfaceBrush b;
        b.mode = mode;
        b.radius = .25F;
        s.begin();
        std::vector<double> times;
        for (int i = 0; i < 24; ++i) {
            const float a =
                static_cast<float>(i) * 1.001F * b.spacing * b.radius;
            auto start = Clock::now();
            (void)s.dab({std::cos(a), std::sin(a), 0}, b);
            (void)s.take_chunk_changes();
            times.push_back(
                std::chrono::duration<double, std::milli>(Clock::now() - start)
                    .count());
        }
        s.finish();
        std::sort(times.begin(), times.end());
        std::printf("surface %d: %.3f ms (%zu triangles)\n",
                    static_cast<int>(mode), times[12],
                    s.surface().triangle_count());
    }
}
