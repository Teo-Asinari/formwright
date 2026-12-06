// Voxel engine cost at sculpture densities: mesh -> volume conversion,
// storage, and full surface extraction, on an uneven mesh like a dyntopo
// sculpt -- a densely tessellated part beside a coarse one.
//
//   dcc_voxel_engine_bench [cells across ...]   (default 96 200 400)
//
// Run by hand, not by ctest. Medians of three runs after one warm-up.
#include "dcc/surface_sculpt.hpp"
#include "dcc/voxel_sculpt.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double ms_since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start)
        .count();
}

// A dense icosphere (the sculpted part) and a coarse one beside it.
dcc::Mesh uneven_mesh() {
    auto mesh = dcc::make_surface_icosphere(1.F, 7);
    const auto coarse = dcc::make_surface_icosphere(1.5F, 2);
    const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
    for (auto v : coarse.vertices) {
        v.position.x += 2.7F;
        mesh.vertices.push_back(v);
    }
    for (const auto i : coarse.indices)
        mesh.indices.push_back(base + i);
    return mesh;
}

template <class F> double median_ms(F &&run) {
    run(); // warm-up
    std::vector<double> times;
    for (int i = 0; i < 3; ++i) {
        const auto start = Clock::now();
        run();
        times.push_back(ms_since(start));
    }
    std::sort(times.begin(), times.end());
    return times[1];
}

} // namespace

int main(int argc, char **argv) {
    std::vector<int> densities;
    for (int i = 1; i < argc; ++i)
        densities.push_back(std::atoi(argv[i]));
    if (densities.empty())
        densities = {96, 200, 400};
    const auto mesh = uneven_mesh();
    float lo[3]{1e30F, 1e30F, 1e30F}, hi[3]{-1e30F, -1e30F, -1e30F};
    for (const auto &v : mesh.vertices) {
        const float p[3]{v.position.x, v.position.y, v.position.z};
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], p[k]);
            hi[k] = std::max(hi[k], p[k]);
        }
    }
    const float longest =
        std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
    std::printf("mesh: %zu triangles, longest side %.2f\n",
                mesh.indices.size() / 3, static_cast<double>(longest));
    std::printf("%6s %12s %12s %10s %12s %12s %12s\n", "cells", "voxelize ms",
                "extract ms", "bricks", "active", "storage MB", "bbox cells");
    for (const int cells : densities) {
        const float voxel = longest / static_cast<float>(cells);
        dcc::SparseVoxelVolume volume;
        const double voxelize = median_ms(
            [&] { volume = dcc::SparseVoxelVolume::voxelize(mesh, voxel); });
        std::size_t triangles = 0;
        const double extract = median_ms([&] {
            triangles =
                volume.extract_surface(dcc::MeshId{1}).indices.size() / 3;
        });
        // Every stored density, in order: an optimisation must not move it.
        std::uint64_t checksum = 1469598103934665603ULL;
        for (const auto &[cell, density] : volume.cells()) {
            for (const auto part : {cell.x, cell.y, cell.z})
                checksum = (checksum ^ static_cast<std::uint32_t>(part)) *
                           1099511628211ULL;
            checksum = (checksum ^ std::bit_cast<std::uint32_t>(density)) *
                       1099511628211ULL;
        }
        double bbox = 1;
        for (int k = 0; k < 3; ++k)
            bbox *= (hi[k] - lo[k]) / voxel + 2 * (dcc::kSculptBand + 1);
        std::printf("%6d %12.1f %12.1f %10zu %12zu %12.1f %12.0f   (%zu "
                    "output triangles, checksum %016llx)\n",
                    cells, voxelize, extract, volume.active_brick_count(),
                    volume.active_voxel_count(),
                    static_cast<double>(volume.memory_bytes()) / 1048576.0,
                    bbox, triangles,
                    static_cast<unsigned long long>(checksum));
    }
    // Strokes at sculpture brush sizes over the surface at 200 cells across,
    // and a checksum of what they leave: an optimisation of the brush path
    // must not move a single density.
    {
        const float voxel = longest / 200.F;
        auto volume = dcc::SparseVoxelVolume::voxelize(mesh, voxel);
        std::printf("\n%-12s %6s %10s   %s\n", "brush", "radius", "ms/dab",
                    "checksum after");
        const std::pair<dcc::SculptBrushMode, const char *> modes[]{
            {dcc::SculptBrushMode::add, "add"},
            {dcc::SculptBrushMode::subtract, "subtract"},
            {dcc::SculptBrushMode::smooth, "smooth"},
            {dcc::SculptBrushMode::flatten, "flatten"},
            {dcc::SculptBrushMode::clay_strips, "clay strips"}};
        for (const int reach : {8, 32, 64})
            for (const auto &[mode, name] : modes) {
                dcc::SculptBrush brush;
                brush.mode = mode;
                brush.radius = static_cast<float>(reach) * voxel;
                brush.symmetry_x = true;
                // Across the dense sphere's top, near its pole.
                std::vector<dcc::SculptSample> line;
                for (int i = 0; i <= 8; ++i)
                    line.push_back(
                        {{-0.3F + 0.06F * static_cast<float>(i), 0.95F, 0.1F},
                         1.F});
                const auto start = Clock::now();
                const auto tx = dcc::apply_sculpt_stroke(volume, line, brush);
                const double ms = ms_since(start);
                const auto dabs = dcc::sample_sculpt_stroke(
                                      line, brush.radius * brush.spacing)
                                      .size();
                std::uint64_t checksum = 1469598103934665603ULL;
                for (const auto &[cell, density] : volume.cells()) {
                    for (const auto part : {cell.x, cell.y, cell.z})
                        checksum =
                            (checksum ^ static_cast<std::uint32_t>(part)) *
                            1099511628211ULL;
                    checksum =
                        (checksum ^ std::bit_cast<std::uint32_t>(density)) *
                        1099511628211ULL;
                }
                std::printf("%-12s %6d %10.2f   %016llx (%zu changes)\n", name,
                            reach,
                            ms / static_cast<double>(
                                     std::max<std::size_t>(dabs * 2, 1)),
                            static_cast<unsigned long long>(checksum),
                            tx.changes.size());
            }
    }
    return 0;
}
