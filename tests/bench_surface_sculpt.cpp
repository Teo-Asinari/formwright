// Surface dab timings across mesh sizes and brush radii; run by hand, not by
// ctest. Each row is the median of 24 dabs along a great circle of a unit
// sphere, the chunk rebuild included, with default detail.
#include "dcc/surface_sculpt.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    using Clock = std::chrono::steady_clock;
    std::printf("%10s %8s %10s %10s %12s\n", "triangles", "radius",
                "median ms", "worst ms", "topology/dab");
    for (const int level : {6, 7, 8}) {
        for (const float radius : {0.05F, 0.1F, 0.25F, 0.5F}) {
            auto s = dcc::SurfaceSculptSession::from_mesh(
                dcc::make_surface_icosphere(1.0F, level));
            (void)s.take_chunk_changes();
            dcc::SurfaceBrush b;
            b.radius = radius;
            std::vector<double> ms;
            std::size_t ops = 0;
            s.begin();
            for (int i = 0; i < 24; ++i) {
                const float a =
                    static_cast<float>(i) * 1.001F * b.spacing * radius;
                const auto t = Clock::now();
                (void)s.dab({std::cos(a), std::sin(a), 0.0F}, b);
                (void)s.take_chunk_changes();
                ms.push_back(
                    std::chrono::duration<double, std::milli>(Clock::now() - t)
                        .count());
                ops += s.last_effect().topology.total();
            }
            s.finish();
            std::sort(ms.begin(), ms.end());
            std::printf("%10zu %8.2f %10.2f %10.2f %12zu\n",
                        s.surface().triangle_count(),
                        static_cast<double>(radius), ms[ms.size() / 2],
                        ms.back(), ops / 24);
        }
    }
}
