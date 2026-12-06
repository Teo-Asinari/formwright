// Native remesh cost decomposition, including full-depth paint transfer.
// dcc_voxel_remesh_bench: medians of three warmed runs, no UI/frame wait.
#include "dcc/voxel_material.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
double elapsed(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start)
        .count();
}
double median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}
} // namespace

int main(int argc, char **argv) {
    constexpr float step = 0.02F;
    const float next_step =
        step * (argc > 1 ? std::strtof(argv[1], nullptr) : 0.5F);
    dcc::SparseVoxelVolume source(step);
    for (int z = -52; z <= 52; ++z)
        for (int y = -52; y <= 52; ++y)
            for (int x = -52; x <= 52; ++x) {
                const float d =
                    48.F -
                    std::sqrt(static_cast<float>(x * x + y * y + z * z));
                const float density = dcc::sculpt_density_of(d);
                if (density > 0.F)
                    source.set_density({x, y, z}, density);
            }
    (void)source.take_chunk_changes();
    const auto mesh_start = Clock::now();
    const auto mesh = source.remesh(dcc::MeshId{1});
    const double mesh_ms = elapsed(mesh_start);
    std::vector<double> voxelize_ms, extract_ms, total_ms;
    for (int trial = 0; trial < 4; ++trial) {
        const auto start = Clock::now();
        auto next = dcc::SparseVoxelVolume::voxelize(mesh, next_step);
        const double voxelize = elapsed(start);
        const auto extract_start = Clock::now();
        (void)next.take_chunk_changes();
        const double extract = elapsed(extract_start);
        if (trial != 0) {
            voxelize_ms.push_back(voxelize);
            extract_ms.push_back(extract);
            total_ms.push_back(voxelize + extract);
        }
    }
    const double geometry = median(total_ms) + mesh_ms;
    std::printf("96 -> %.0f voxels across, %zu source triangles, %u workers\n",
                static_cast<double>(96.F * step / next_step),
                mesh.indices.size() / 3, dcc::sculpt_threads());
    std::printf("geometry: source mesh %.3f ms, voxelize %.3f ms, extract "
                "%.3f ms, total %.3f ms\n",
                mesh_ms, median(voxelize_ms), median(extract_ms), geometry);
    for (int mode = 0; mode < 3; ++mode) {
        dcc::SparseVoxelMaterial paint;
        const int radii[]{8, 24, 48};
        const int depths[]{2, 8, 24};
        dcc::VoxelPbr red{{210, 30, 40, 255}, 120, 60};
        (void)paint.paint(
            source, {0.F, 0.96F, 0.F}, static_cast<float>(radii[mode]) * step,
            {0, 1, 0}, static_cast<float>(depths[mode]) * step, red, 1.F, {});
        std::vector<double> times;
        std::size_t output = 0;
        for (int trial = 0; trial < 4; ++trial) {
            const auto start = Clock::now();
            const auto transferred = paint.resampled(step, next_step);
            const double time = elapsed(start);
            output = transferred.sample_count();
            if (trial != 0)
                times.push_back(time);
        }
        const double transfer = median(times);
        std::printf("paint %d: %zu -> %zu samples, transfer %.3f ms, total "
                    "%.3f ms (+%.1f%%)\n",
                    mode, paint.sample_count(), output, transfer,
                    geometry + transfer, 100.0 * transfer / geometry);
    }
}
