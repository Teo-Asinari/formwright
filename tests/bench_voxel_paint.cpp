// Warm voxel-paint dabs on an unchanged signed-distance sphere. Run by hand:
// dcc_voxel_paint_bench. Timings include material writes and the undo record,
// exclude fixture creation and undo, and print a checksum of every change.
#include "dcc/voxel_material.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

int main() {
    constexpr float voxel = 0.01F;
    dcc::SparseVoxelVolume volume(voxel);
    for (int z = -104; z <= 104; ++z)
        for (int y = -104; y <= 104; ++y)
            for (int x = -104; x <= 104; ++x) {
                const float d =
                    100.F -
                    std::sqrt(static_cast<float>(x * x + y * y + z * z));
                const float density = dcc::sculpt_density_of(d);
                if (density > 0.F)
                    volume.set_density({x, y, z}, density);
            }
    // In the viewport the display has already extracted these chunks.
    (void)volume.take_chunk_changes();
    std::puts(
        "mode radius depth direction median_ms first_ms changes checksum");
    for (const int radius : {8, 16, 32, 48, 64}) {
        std::vector<int> depths{-1, 1, 8, 32, radius};
        std::sort(depths.begin(), depths.end());
        depths.erase(std::unique(depths.begin(), depths.end()), depths.end());
        for (const int depth : depths)
            for (const bool tilted : {false, true}) {
                dcc::SparseVoxelMaterial material;
                const dcc::Vec3 normal = tilted ? dcc::Vec3{0.6F, 0.8F, 0.F}
                                                : dcc::Vec3{0.F, 1.F, 0.F};
                const dcc::Vec3 point{normal.x, normal.y, normal.z};
                dcc::VoxelPbr colour;
                colour.color = {200, 40, 80, 255};
                std::vector<double> times;
                std::uint64_t checksum = 0;
                std::size_t count = 0;
                double first_ms = 0;
                for (int trial = 0; trial < 10; ++trial) {
                    const auto start = std::chrono::steady_clock::now();
                    const auto changes =
                        depth < 0
                            ? material.paint_surface(
                                  volume, point,
                                  static_cast<float>(radius) * voxel, normal,
                                  colour, 0.6F, {})
                            : material.paint(
                                  volume, point,
                                  static_cast<float>(radius) * voxel, normal,
                                  static_cast<float>(depth) * voxel, colour,
                                  0.6F, {});
                    const double ms =
                        std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - start)
                            .count();
                    if (trial != 0)
                        times.push_back(ms);
                    else
                        first_ms = ms;
                    if (trial == 9) {
                        count = changes.size();
                        checksum = 1469598103934665603ULL;
                        for (const auto &change : changes) {
                            for (const auto part :
                                 {change.cell.x, change.cell.y, change.cell.z})
                                checksum = (checksum ^
                                            static_cast<std::uint32_t>(part)) *
                                           1099511628211ULL;
                            for (const auto byte :
                                 dcc::voxel_pbr_bytes(change.after))
                                checksum =
                                    (checksum ^ byte) * 1099511628211ULL;
                        }
                    }
                    material.undo(changes);
                }
                std::sort(times.begin(), times.end());
                std::printf("%-7s %6d %5d %-9s %9.3f %9.3f %7zu %016llx\n",
                            depth < 0 ? "surface" : "deep", radius, depth,
                            tilted ? "tilted" : "axis", times[4], first_ms,
                            count, static_cast<unsigned long long>(checksum));
            }
    }
}
